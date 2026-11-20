#include "mir_reload.hpp"
#include "cli_file.hpp"
#include "reload_interface.hpp"
#include "replay_fingerprint.hpp"

namespace salus::mir {

CodeRevision::CodeRevision(const Module& module, std::unique_ptr<Module> storage, unsigned number,
                           const Program& program, const std::vector<std::string_view>& texts, std::string digest)
    : owned(std::move(storage)), code(module), id(number), hash(std::move(digest)), rules(code) {
    for (const auto text : texts) columns.emplace_back(text);
    for (Index i = 0; i < code.functions.size(); ++i)
        functions.emplace(std::pair{code.functions[i].pos.file, code.functions[i].name}, i);
    for (const auto& function : program.functions)
        if (function.is_async) asynchronous.insert(function.name);
}

LiveCode::LiveCode(const Module& initial, const Program& program, const std::vector<modules::File>& files, bool locked,
                   std::vector<ReloadPoint>* log, bool recording)
    : path_(files.front().path), locked_(locked), linked_(files.size() > 1), recording_(recording), log_(log) {
    // 단일 소스는 이전 판과 같이 원문에서 선언 표를 만든다. 핫 리로드가 새 원문과 같은 형태끼리 비교한다.
    declarations_ = linked_ ? program : parse(files.front().text);
    std::vector<std::string_view> texts;
    for (const auto& file : files) texts.push_back(file.text);
    current_ = std::make_shared<CodeRevision>(initial, nullptr, 1, declarations_, texts, modules::digest(files));
    versions_.emplace(1, current_);
}

std::shared_ptr<int> LiveCode::retain_async(const std::string& name) {
    if (!current().asynchronous.contains(name)) return {};
    auto& weak = active_[name];
    auto lease = weak.lock();
    if (!lease) { lease = std::make_shared<int>(0); weak = lease; }
    return lease;
}

// 파일 해시와 인터페이스 호환 여부를 확인하고 새 판을 게시한다. 실행 중인 프레임이 가리키는 이전 판은 참조가 남는 동안 보존한다.
ReloadResult LiveCode::reload(std::string_view expected_hash, const DebugSite* site) {
    if (linked_) return {recording_ ? "replay-linked" : "linked", {}, {}};
    if (locked_) return {"replay", {}, {}};
    const auto source = cli::read_file(path_);
    if (!source) return {"unreadable", {}, {}};
    const auto hash = replay::source_digest(*source);
    if (!expected_hash.empty() && expected_hash != hash) return {"stale", {}, {}};
    if (hash == current().hash) return {"unchanged", {}, {}};
    try {
        auto fresh = parse(*source);
        const auto changes = compare_reload(declarations_, fresh);
        if (!changes.compatible) return {"interface", {}, {}};
        auto module = std::make_unique<Module>(lower(fresh, true));
        for (const auto& name : changes.changed_async) {
            const auto it = active_.find(name);
            if (it != active_.end() && !it->second.expired()) return {"async", {}, {}};
        }
        const Module& code = *module;
        auto next = std::make_shared<CodeRevision>(code, std::move(module), current().id + 1, fresh,
                                                   std::vector<std::string_view>{*source}, hash);
        // 실행 중인 디스패치 테이블을 교체하기 전에 예외를 던질 수 있는 모든 작업을 수행한다.
        std::erase_if(versions_, [](const auto& entry) { return entry.second.expired(); });
        versions_.insert_or_assign(next->id, next);
        if (log_) log_->push_back({site ? site->task : 0, site ? site->revision : current().id,
                                   site ? site->pos : Position{0, 0}});
        current_ = std::move(next);
        declarations_ = std::move(fresh);
        return {"applied", {}, {}};
    } catch (const Diagnostic& d) {
        return {"compile", d.pos, d.code};
    }
}

const char* reload_message(std::string_view status) {
    if (status == "applied") return "updated function bodies; existing calls keep their revision";
    if (status == "unchanged") return "source is unchanged";
    if (status == "interface") return "declarations, contracts or type layout changed; restart required";
    if (status == "async") return "an edited async function has a live or queued future; retry after it finishes";
    if (status == "replay") return "replay uses a fixed source; start a live debug session to reload";
    if (status == "linked")
        return "this program links several source files; hot reload supports single-file programs only, "
               "so restart the debug session to run edited modules";
    if (status == "replay-linked")
        return "this replay debugs the recorded linked files as a fixed, read-only snapshot and cannot reload; "
               "debug edited modules with salus debug, then save a new run with salus run --record";
    if (status == "stale") return "source changed while preparing the reload; retry";
    if (status == "compile") return "edited source failed checking";
    return "cannot read the edited source";
}

} // namespace salus::mir
