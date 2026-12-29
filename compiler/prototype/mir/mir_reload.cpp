#include "mir_reload.hpp"
#include "mir_verify.hpp"
#include "cli_file.hpp"
#include "recording.hpp"
#include "reload_interface.hpp"
#include "replay_fingerprint.hpp"

#include <algorithm>

namespace salus::mir {
namespace {

// 후보 로더가 현재 판의 파일 목록에 없는 경로를 읽으려 했다. 새 모듈을 가져오는 편집이므로 파일 묶음이 바뀐다.
struct Unlisted {};

// 리로드 후보 파일의 바이트다(터미널·편집기의 reload, 단일 소스와 연결한 프로그램). 정규 파일만 읽는다. FIFO·장치처럼
// 정규 파일이 아닌 경로는 작성자를 기다리지 않고 읽을 수 없는 파일과 같다(replay::regular_file은 O_NONBLOCK으로 열어
// 종류를 먼저 보고, 링크는 따른다). 정규 파일의 바이트와 읽지 못하는 경우는 이전의 cli::read_file과 같다.
std::optional<std::string> read_candidate(const std::string& path) {
#if defined(_WIN32)
    return cli::read_file(path);
#else
    return replay::regular_file(path);
#endif
}

Module lower_single_revision(const Program& program) {
    if (!modules::imports_standard_geometry(program)) return lower(program, true);
    // 다음 판과 인터페이스를 대조하기 위해 실제 파일별 선언의 스냅숏을 보존한다.
    Program linked = program;
    modules::link_standard(linked);
    return lower(linked, true);
}

// 현재 판의 파일 목록 경로에서 읽은 후보 바이트 전체의 식별값이다. 모두 읽었으면 modules::digest와 같다. 읽지 못한
// 파일은 길이 대신 '!' 하나로 표시한다(길이 표기는 숫자로 시작하므로 겹치지 않는다). 편집기는 같은 규칙으로 계산한
// 값을 reload에 실어 보내므로, 둘이 다르면 디버거가 읽은 바이트가 편집기가 확인한 바이트가 아니다(stale).
std::string candidate_digest(const std::vector<std::optional<std::string>>& texts) {
    std::string framed = "salus-linked-sources-v1\n";
    for (const auto& text : texts) framed += text ? std::to_string(text->size()) + ':' + *text : std::string("!");
    return replay::source_digest(framed);
}

} // namespace

CodeRevision::CodeRevision(const Module& module, std::unique_ptr<Module> storage, unsigned number,
                           const Program& program, const std::vector<std::string_view>& texts, std::string digest)
    : owned(std::move(storage)), code(module), id(number), hash(std::move(digest)), rules(code) {
    for (const auto text : texts) columns.emplace_back(text);
    for (Index i = 0; i < code.functions.size(); ++i)
        if (!code.functions[i].block_local ||
            (code.functions[i].method_specialization && code.functions[i].name.starts_with('~')))
            functions.emplace(std::pair{code.functions[i].pos.file, code.functions[i].name}, i);
    for (const auto& function : program.functions)
        if (function.is_async) asynchronous.emplace(function.pos.file, function.name);
}

LiveCode::LiveCode(const Module& initial, const Program& program, const std::vector<modules::File>& files,
                   SessionKind kind, std::vector<ReloadPoint>* log)
    : path_(files.front().path), root_(std::filesystem::path(files.front().path).parent_path()), kind_(kind),
      linked_(files.size() > 1), log_(log) {
    // 단일 소스는 이전 판과 같이 원문에서 선언 표를 만든다. 핫 리로드가 새 원문과 같은 형태끼리 비교한다.
    // 연결한 프로그램의 모듈 뿌리는 드라이버와 같이 시작 소스의 디렉터리다(.salproj이면 그 entry의 디렉터리).
    declarations_ = linked_ ? program : parse(files.front().text);
    first_ = &files;
    std::vector<std::string_view> texts;
    for (const auto& file : files) {
        texts.push_back(file.text);
        sources_.emplace_back(file.path, file.module);
    }
    current_ = std::make_shared<CodeRevision>(initial, nullptr, 1, declarations_, texts, modules::digest(files));
    versions_.emplace(1, current_);
}

std::shared_ptr<int> LiveCode::retain_async(std::uint32_t file, const std::string& name) {
    const std::pair key{file, name};
    if (!current().asynchronous.contains(key)) return {};
    auto& weak = active_[key];
    auto lease = weak.lock();
    if (!lease) { lease = std::make_shared<int>(0); weak = lease; }
    return lease;
}

// 같은 함수 판의 활성 프레임은 조건 사본 하나를 공유한다. LiveCode는 약한 참조만
// 두므로 마지막 프레임이 끝난 뒤에는 이 사본이 다음 리로드를 막지 않는다.
std::shared_ptr<const CallRequirements> LiveCode::retain_call_requirements(const CallRequirements& requirements) {
    if (requirements.empty()) return {};
    auto& weak = active_calls_[&requirements];
    auto lease = weak.lock();
    if (!lease) {
        lease = std::make_shared<const CallRequirements>(requirements);
        weak = lease;
    }
    return lease;
}

bool LiveCode::resume_live(bool allow_reload) {
    if (log_ && keep) {
        // 재생 중 디스크 파일이 바뀌더라도 이미 검증한 앞부분은 메모리의 원문으로 보존한다.
        for (const auto& file : *first_) keep(file.text);
        for (const auto& revision : pending_)
            for (const auto& file : revision.files) keep(file.text);
        retain_before_reload_ = true;
    }
    if (!allow_reload || (log_ && !keep)) return false;
    kind_ = log_ ? SessionKind::Recording : SessionKind::Live;
    return true;
}

// 예외를 던질 수 있는 작업이 모두 끝난 뒤에 부른다. 바뀐 비동기 함수에 살아 있는 퓨처가 있으면 게시하지 않는다.
ReloadResult LiveCode::publish(std::unique_ptr<Module> module, const Program& program,
                               const std::vector<std::string_view>& texts, std::string hash,
                               const std::set<std::pair<std::uint32_t, std::string>>& changed_async,
                               const DebugSite* site) {
    if (module->inferred_results != current().code.inferred_results) return {"interface", {}, {}};
    for (const auto& entry : active_calls_) {
        const auto requirements = entry.second.lock();
        if (requirements && (!accepts_named_parameters(program, requirements->named) ||
                             !preserves_text_exclusions(module->returned_text, requirements->excluded_text) ||
                             !preserves_pure_targets(module->effectful_functions, requirements->pure_targets)))
            return {"interface", {}, {}};
    }
    for (const auto& key : changed_async) {
        const auto it = active_.find(key);
        if (it != active_.end() && !it->second.expired()) return {"async", {}, {}};
    }
    const Module& code = *module;
    auto next = std::make_shared<CodeRevision>(code, std::move(module), current().id + 1, program, texts, std::move(hash));
    for (const auto text : texts) {
        next->digests.push_back(replay::source_digest(text));
        next->sizes.push_back(text.size());
    }
    // 이 판에서 바로 앞 판과 바이트가 다른 파일이다(--keep-sources). 판 1의 해시는 드라이버가 읽은 바이트에서 센다.
    std::vector<std::string_view> changed;
    if (keep && kind_ != SessionKind::Playback) {
        for (std::size_t i = 0; i < texts.size(); ++i) {
            const bool first = current().digests.empty();
            if (first ? replay::source_digest((*first_)[i].text) != next->digests[i]
                      : current().digests[i] != next->digests[i]) changed.push_back(texts[i]);
        }
    }
    if (retain_before_reload_) {
        try {
            for (const auto text : changed) keep(text);
        } catch (const replay::RecordError&) {
            return {"store", {}, {}};
        }
    }
    // 실행 중인 디스패치 테이블을 교체하기 전에 예외를 던질 수 있는 모든 작업을 수행한다.
    std::erase_if(versions_, [](const auto& entry) { return entry.second.expired(); });
    std::erase_if(active_calls_, [](const auto& entry) { return entry.second.expired(); });
    versions_.insert_or_assign(next->id, next);
    if (log_ && kind_ != SessionKind::Playback) {
        // 정지 지점이 없는 리로드(첫 go 전)는 태스크·파일·행·열이 0이다. 게시한 판의 결합 식별값과 파일별 해시(단일 소스는
        // 그 바이트의 해시 하나), 그 정지의 실행 순번(첫 go 전은 0)을 함께 남긴다(표지 128, recording.cpp).
        ReloadPoint point{site ? site->task : 0, site ? site->revision : current().id, site ? site->pos : Position{0, 0}};
        point.identity = next->hash;
        point.digests = next->digests;
        point.sequence = site ? site->sequence : 0;
        log_->push_back(std::move(point));
    }
    current_ = std::move(next);
    if (!retain_before_reload_) for (const auto text : changed) keep(text);
    return {"applied", {}, {}};
}

// 파일 해시와 인터페이스 호환 여부를 확인하고 새 판을 게시한다. 실행 중인 프레임이 가리키는 이전 판은 참조가 남는 동안 보존한다.
ReloadResult LiveCode::reload(std::string_view expected_hash, const DebugSite* site) {
    if (kind_ == SessionKind::Playback) return {linked_ ? "replay-linked" : "replay", {}, {}};
    if (linked_ && !negotiated_) return {"linked", {}, {}};
    if (kind_ == SessionKind::Pinned) return {"replay", {}, {}};
    // 입력 대기는 이전 정지의 순번을 쓰므로, 여기서 적용한 리로드는 그 순번으로 재생할 수 없다.
    if (site && site->instruction && site->instruction->op == Op::ReadLine) return {"input", {}, {}};
    if (linked_) return reload_linked(expected_hash, site);
    const auto source = read_candidate(path_);
    if (!source) return {"unreadable", {}, {}};
    const auto hash = replay::source_digest(*source);
    if (!expected_hash.empty() && expected_hash != hash) return {"stale", {}, {}};
    if (hash == current().hash) return {"unchanged", {}, {}};
    try {
        auto fresh = parse(*source);
        const auto changes = compare_reload(declarations_, fresh);
        if (!changes.compatible) return {"interface", {}, {}};
        auto module = std::make_unique<Module>(lower_single_revision(fresh));
        std::set<std::pair<std::uint32_t, std::string>> changed;
        for (const auto& name : changes.changed_async) changed.emplace(0, name);
        auto result = publish(std::move(module), fresh, {*source}, hash, changed, site);
        if (result.status == "applied") declarations_ = std::move(fresh);
        return result;
    } catch (VerificationFailure& failure) {
        if (failure.sources.empty()) failure.sources.push_back(path_);
        throw;
    } catch (const Diagnostic& d) {
        return {"compile", d.pos, d.code};
    }
}

// 연결한 프로그램의 본문 교체다. 후보 전체를 읽고 연결·비교·검사·로워링하고 소스 표를 만든 뒤(prepare) 한 번에 게시한다(install).
// 기록하는 세션(Recording)은 게시할 때 교체 지점과 판의 해시를 v2 기록에 남긴다(publish). 일반 세션과 검사·거부가 같다.
// 판을 협상하지 않은 편집기 클라이언트(소스 목록 판 1만 승인)에는 직전 판과 같은 바이트로 답한다. 재생은 "replay-linked",
// 그 밖의 연결 세션(기록·경로 고정 포함)은 "linked"다. 사유를 구별하는 터미널과 판을 협상한 클라이언트만 새 사유를 받는다.
ReloadResult LiveCode::reload_linked(std::string_view expected_hash, const DebugSite* site) {
    std::vector<std::optional<std::string>> texts;
    for (const auto& source : sources_) texts.push_back(read_candidate(source.first));
    // 지문 대조가 먼저다. 편집기가 확인한 바이트와 다르면 어느 파일이든(시작 소스가 사라진 경우 포함) stale이고,
    // 편집기도 시작 소스를 읽지 못해 '!'로 계산했거나 터미널처럼 지문이 없을 때만 unreadable이다.
    const auto hash = candidate_digest(texts);
    if (!expected_hash.empty() && expected_hash != hash) return {"stale", {}, {}};
    if (!texts.front()) return {"unreadable", {}, {}};
    if (hash == current().hash) return {"unchanged", {}, {}};
    // 판 1의 파일별 선언은 처음 비교할 때 드라이버가 읽은 바이트에서 만든다(시작을 늦추지 않는다).
    if (parts_.empty()) parts_ = split_reload_interfaces(*first_);
    Candidate next;
    auto result = prepare(texts, declarations_, parts_, next);
    return result.status == "ready" ? install(std::move(next), site) : result;
}

ReloadResult LiveCode::prepare(const std::vector<std::optional<std::string>>& texts, const Program& base,
                               const std::vector<Program>& base_parts, Candidate& out) const {
    std::map<std::string, std::size_t> listed;
    for (std::size_t i = 0; i < sources_.size(); ++i) listed.emplace(sources_[i].first, i);
    auto& files = out.files;
    files = {{path_, *texts.front(), {}}};
    try {
        // 로더는 import를 따라 경로를 만들고 이 함수로만 원문을 얻는다. 디스크를 다시 읽지 않는다.
        const modules::Reader read = [&](const std::string& path) -> std::optional<std::string> {
            const auto it = listed.find(path);
            if (it == listed.end() || it->second == 0) throw Unlisted{};
            return texts[it->second];
        };
        const modules::Prober probe = [&](const std::string&, const std::string& path, bool declarations) -> modules::Probe {
            const auto it = listed.find(path);
            if (it == listed.end()) return {};
            return {true, declarations ? texts[it->second] : std::nullopt};
        };
        Program fresh = parse(files.front().text);
        modules::link(fresh, root_, files, read, probe);
        // 파일 번호·경로·논리 이름이 그대로여야 이전 판의 위치·중단점·스택이 같은 파일을 가리킨다.
        const bool same_files = files.size() == sources_.size() &&
            std::ranges::equal(files, sources_, [](const modules::File& file, const auto& source) {
                return file.path == source.first && file.module == source.second;
            });
        if (!same_files || !same_reload_graph(fresh.modules, base.modules)) return {"modules", {}, {}};
        auto parts = split_reload_interfaces(files);
        for (std::uint32_t i = 0; i < parts.size(); ++i) {
            const auto changes = compare_reload(base_parts[i], parts[i]);
            if (!changes.compatible) return {"interface", {}, {}};
            for (const auto& name : changes.changed_async) out.changed.emplace(i, name);
        }
        out.module = std::make_unique<Module>(lower(fresh, true));
        if (out.module->inferred_results != current().code.inferred_results) return {"interface", {}, {}};
        for (const auto& file : files) out.module->sources.push_back(file.path);
        out.program = std::move(fresh);
        out.parts = std::move(parts);
        return {"ready", {}, {}};
    } catch (VerificationFailure& failure) {
        if (failure.sources.empty()) {
            for (const auto& file : files) failure.sources.push_back(file.path);
            if (failure.sources.empty()) failure.sources.push_back(path_);
        }
        throw;
    } catch (const Unlisted&) {
        return {"modules", {}, {}};
    } catch (const Diagnostic& d) {
        // 진단의 파일 번호는 후보 로더의 순서다. 경로로 현재 판의 번호를 찾고, 열은 그 파일의 새 바이트로 센다.
        const std::size_t index = d.pos.file < files.size() ? d.pos.file : 0;
        const auto found = listed.find(files[index].path);
        ReloadResult result{"compile", d.pos, d.code};
        result.error.file = found != listed.end() ? static_cast<std::uint32_t>(found->second) : 0;
        result.column = editor::EditorColumns(files[index].text).get(d.pos);
        return result;
    }
}

// 준비한 판을 게시한다. 바뀐 비동기 함수에 살아 있는 퓨처가 있으면(async) 게시하지 않고 현재 판·선언을 그대로 둔다.
ReloadResult LiveCode::install(Candidate&& next, const DebugSite* site) {
    std::vector<std::string_view> views;
    for (const auto& file : next.files) views.push_back(file.text);
    auto result = publish(std::move(next.module), next.program, views, modules::digest(next.files), next.changed, site);
    if (result.status == "applied") {
        declarations_ = std::move(next.program);
        parts_ = std::move(next.parts);
    }
    return result;
}

// 단일 소스의 후보 판이다. 기록하는 세션의 reload(단일 소스)와 같이 원문을 파싱하고 앞 판의 선언과 비교(compare_reload)한 뒤
// 디버그 로워링한다. 파일 묶음은 시작 소스 하나다.
ReloadResult LiveCode::prepare_single(std::string text, const Program& base, Candidate& out) const {
    try {
        Program fresh = parse(text);
        const auto changes = compare_reload(base, fresh);
        if (!changes.compatible) return {"interface", {}, {}};
        for (const auto& name : changes.changed_async) out.changed.emplace(0, name);
        out.module = std::make_unique<Module>(lower_single_revision(fresh));
        if (out.module->inferred_results != current().code.inferred_results) return {"interface", {}, {}};
        out.files = {{path_, std::move(text), {}}};
        out.program = std::move(fresh);
        return {"ready", {}, {}};
    } catch (VerificationFailure& failure) {
        if (failure.sources.empty()) failure.sources.push_back(path_);
        throw;
    } catch (const Diagnostic& d) {
        return {"compile", d.pos, d.code};
    }
}

void LiveCode::schedule(const std::vector<ReloadPoint>& points, std::vector<std::vector<std::string>> texts) {
    if (kind_ != SessionKind::Playback || points.size() != texts.size())
        throw std::logic_error("LiveCode::schedule: expected a playback session");
    if (!linked_) {
        // 단일 소스는 판마다 앞 판의 선언에 이어 준비한다. 원문의 해시는 부른 쪽이 교체 지점과 대조했다.
        const Program* base = &declarations_;
        std::vector<Candidate> pending(points.size());
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto revision = static_cast<unsigned>(i + 2);
            if (texts[i].size() != 1) throw std::logic_error("LiveCode::schedule: expected one source per revision");
            const auto result = prepare_single(std::move(texts[i].front()), *base, pending[i]);
            if (result.status != "ready") throw ReplayDiverged(rebuild_failure(revision, result.status, result.diagnostic));
            if (modules::digest(pending[i].files) != points[i].identity)
                throw ReplayDiverged(rebuild_failure(revision, "files"));
            base = &pending[i].program;
        }
        points_ = points;
        pending_ = std::move(pending);
        next_ = 0;
        return;
    }
    const Program* base = &declarations_;
    const std::vector<Program> first = split_reload_interfaces(*first_);
    const std::vector<Program>* base_parts = &first;
    std::vector<Candidate> pending(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        std::vector<std::optional<std::string>> candidate(std::make_move_iterator(texts[i].begin()),
                                                          std::make_move_iterator(texts[i].end()));
        const auto result = prepare(candidate, *base, *base_parts, pending[i]);
        const auto revision = static_cast<unsigned>(i + 2);
        if (result.status != "ready") throw ReplayDiverged(rebuild_failure(revision, result.status, result.diagnostic));
        if (modules::digest(pending[i].files) != points[i].identity)
            throw ReplayDiverged(rebuild_failure(revision, "files"));
        base = &pending[i].program;
        base_parts = &pending[i].parts;
    }
    points_ = points;
    pending_ = std::move(pending);
    next_ = 0;
}

void LiveCode::replay_due(const DebugSite* at, const std::function<void(unsigned)>& applied) {
    const std::uint64_t sequence = at ? at->sequence : 0;
    while (next_ < points_.size() && points_[next_].sequence == sequence) {
        const auto& point = points_[next_];
        const auto revision = std::to_string(next_ + 2);
        const bool same = at ? point.task == at->task && point.revision == at->revision && point.position == at->pos
                             : point.task == 0;
        if (!same) throw ReplayDiverged("replay reached the stop of recorded revision " + revision +
                                        " at a different place than the recording");
        const auto result = install(std::move(pending_[next_]), at);
        if (result.status != "applied")
            throw ReplayDiverged("replay could not apply recorded revision " + revision + ": " +
                                 reload_message(result.status));
        ++next_;
        if (applied) applied(current().id);
    }
}

std::string rebuild_failure(unsigned revision, std::string_view status, std::string_view code) {
    std::string message = "recorded revision " + std::to_string(revision) + " cannot be rebuilt: ";
    if (status == "compile") return message + "its sources failed checking [" + std::string(code) + "]";
    if (status == "files") return message + "the loader read a different set of files";
    return message + reload_message(status);
}

const char* reload_message(std::string_view status) {
    if (status == "applied") return "updated function bodies; existing calls keep their revision";
    if (status == "unchanged") return "source is unchanged";
    if (status == "interface") return "declarations, contracts or type layout changed; restart required";
    if (status == "modules")
        return "the linked source files, their module names, imports or load order changed; restart required";
    if (status == "async") return "an edited async function has a live or queued future; retry after it finishes";
    if (status == "replay") return "replay uses a fixed source; start a live debug session to reload";
    if (status == "linked")
        return "this editor client did not negotiate linked hot reload; update the Salus extension, "
               "or restart the debug session to run edited modules";
    if (status == "replay-linked")
        return "this replay debugs the recorded linked files as a fixed, read-only snapshot and cannot reload; "
               "debug edited modules with salus debug, then save a new run with salus run --record";
    if (status == "stale") return "source changed while preparing the reload; retry";
    if (status == "compile") return "edited source failed checking";
    if (status == "input") return "continue to a debugger stop before reloading";
    if (status == "store") return "cannot keep the edited source in the source store";
    return "cannot read the edited source";
}

} // namespace salus::mir
