#include "cli_recording.hpp"

#include "analysis.hpp"
#include "cli_file.hpp"
#include "mir.hpp"
#include "mir_verify.hpp"
#include "schedule_path.hpp"

#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace salus::cli {
namespace {

// 재생이 외부 입력에서 기록이 소비한 size바이트만 읽는다(모든 기록: 완주·중단·여러 판, v1·v2). ifstream은 버퍼를 채우느라
// FIFO·파이프·/dev/stdin에서 그 뒤의 바이트까지 가져가므로, 버퍼 없는 read로 짧은 읽기와 EINTR을 다시 시도하며 그 수를 넘겨
// 읽지 않는다. 열 수 없으면(디렉터리 포함) nullopt이고, 그 수에 이르기 전의 EOF·읽기 오류는 그때까지 읽은(더 짧은) 바이트다.
// 정규 파일에서는 이전의 ifstream 읽기와 같은 바이트·진단이다. 소비한 바이트가 0이면 읽지 않으므로 O_NONBLOCK으로 열어 열 수
// 있는지만 본다(작성자 없는 FIFO에서 기다리지 않는다. 없는 파일·권한 없음은 이전과 같이 열 수 없음이다).
// rest를 주면(중단 기록의 디버거 재생) 닫지 않고 그 디스크립터를 넘긴다. 읽기 위치는 소비한 바이트 바로 뒤이며(정규 파일·
// 파이프·FIFO 같다), 끝난 자리에서 이어 가면 프로그램이 그 뒤를 읽는다. 차단하지 않게 연 디스크립터는 차단 모드로 되돌린다.
std::optional<std::string> consumed_prefix(const std::string& path, std::size_t size, int* rest = nullptr) {
    std::error_code error;
    if (std::filesystem::is_directory(path, error)) return std::nullopt;
#if defined(_WIN32)
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return std::nullopt;
    std::string bytes(size, '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(size));
    bytes.resize(static_cast<std::size_t>(in.gcount()));
    return bytes;
#else
    // 할당이 예외를 던져도 연 디스크립터가 남지 않도록 열기 전에 할당한다.
    std::string bytes(size, '\0');
    int fd = -1;
    const int flags = O_RDONLY | O_CLOEXEC | (size == 0 ? O_NONBLOCK : 0);
    do fd = ::open(path.c_str(), flags); while (fd < 0 && errno == EINTR);
    if (fd < 0) return std::nullopt;
    std::size_t got = 0;
    while (got < size) {
        const auto n = ::read(fd, bytes.data() + got, size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<std::size_t>(n);
    }
    if (rest) {
        if (size == 0) (void)::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) & ~O_NONBLOCK);
        *rest = fd;
    } else {
        ::close(fd);
    }
    bytes.resize(got);
    return bytes;
#endif
}

#if !defined(_WIN32)
// 끝난 자리에서 이어 간 프로그램이 읽는 --input의 나머지다(consumed_prefix의 rest). 디스크립터를 쥐고 닫는다.
class RestInput : public std::streambuf {
public:
    explicit RestInput(int fd) : fd_(fd) {}
    ~RestInput() override { ::close(fd_); }
    RestInput(const RestInput&) = delete;
    RestInput& operator=(const RestInput&) = delete;
private:
    int_type underflow() override {
        if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
        ssize_t n;
        do n = ::read(fd_, buffer_, sizeof buffer_); while (n < 0 && errno == EINTR);
        if (n <= 0) return traits_type::eof();
        setg(buffer_, buffer_, buffer_ + n);
        return traits_type::to_int_type(*gptr());
    }
    int fd_;
    char buffer_[4096];
};
#endif

// 외부 파일 또는 기록이 보유한 입력을 선택한다. 실행 전에 입력 지문을 비교해야 다른 데이터에 과거 스케줄을 적용하는 일을 막을 수 있다.
// rest를 주고 --input이 있으면 그 파일의 나머지를 읽을 디스크립터를 받는다(consumed_prefix). 진단 전에 닫지 않으므로 부른
// 쪽이 쥐고 닫는다.
std::string playback_input(const replay::Recording& r, const std::optional<std::string>& file, int* rest = nullptr) {
    std::string bytes;
    if (file) {
        // 소비한 앞부분만 읽는다. 문구와 순서는 이전 판의 ifstream 읽기와 같다(열 수 없음, 그다음 길이·지문).
        auto prefix = consumed_prefix(*file, r.input_size, rest);
        if (!prefix) throw replay::RecordError("cannot read replay input file");
        if (prefix->size() != r.input_size) throw replay::RecordError("replay input has changed");
        bytes = std::move(*prefix);
    } else if (r.embedded_input) bytes = *r.embedded_input;
    else if (r.input_size) throw replay::RecordError("replay requires --input FILE with the original consumed bytes");
    if (replay::input_digest(r.identity.source, bytes) != r.identity.input)
        throw replay::RecordError("replay input has changed");
    return bytes;
}

constexpr const char* playback_mismatch = "replay input consumption or outcome differs from the recording";

// 기록 중간의 EOF는 ReplayInput의 끝난 자리 감지까지 전달하지 않는다. 해당 읽기가 실제로 EOF를 받은 뒤, 기록한 수만큼
// 읽기가 끝나면 다음 읽기 직전에 스트림 상태를 지우고 같은 원천에서 이어 읽는다.
class BoundaryInput : public std::streambuf {
public:
    BoundaryInput(std::streambuf* source, const std::vector<replay::InputBoundary>& boundaries)
        : source_(source), boundaries_(boundaries) {}

    void before_read(std::istream& stream) {
        if (!finished() && reads_ == boundaries_[next_].reads) {
            if (!hit_) throw replay::RecordError(playback_mismatch);
            ++next_;
            hit_ = false;
            stream.clear();
        }
        if (reads_ == std::numeric_limits<std::uint64_t>::max())
            throw replay::RecordError(playback_mismatch);
        ++reads_;
    }
    bool finished() const { return next_ == boundaries_.size(); }
    std::uint64_t reads() const { return reads_; }

private:
    bool at_boundary() {
        if (finished() || offset_ != boundaries_[next_].offset) return false;
        hit_ = true;
        return true;
    }
    int_type underflow() override { return at_boundary() ? traits_type::eof() : source_->sgetc(); }
    int_type uflow() override {
        if (at_boundary()) return traits_type::eof();
        const auto c = source_->sbumpc();
        if (!finished() && !traits_type::eq_int_type(c, traits_type::eof())) ++offset_;
        return c;
    }

    std::streambuf* source_;
    const std::vector<replay::InputBoundary>& boundaries_;
    std::size_t next_ = 0;
    std::uint32_t offset_ = 0;
    std::uint64_t reads_ = 0;
    bool hit_ = false;
};

// --pseudonymize-phi 입력 필터: 한 줄 단위로 길이·문자 부류·Luhn 검사 자릿수를 보존하며 가명화한다(CL-47).
class PseudonymizeInput : public std::streambuf {
public:
    PseudonymizeInput(std::streambuf* source, std::array<std::uint8_t, 32> subkey)
        : source_(source), subkey_(subkey) {}
private:
    int_type underflow() override {
        if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
        std::string line;
        for (;;) {
            const int_type ch = source_->sbumpc();
            if (traits_type::eq_int_type(ch, traits_type::eof())) break;
            line.push_back(traits_type::to_char_type(ch));
            if (line.back() == '\n' || line.size() >= 65536) break;
        }
        if (line.empty()) return traits_type::eof();
        buf_ = replay::pseudonymize_phi_bytes(line, subkey_);
        setg(buf_.data(), buf_.data(), buf_.data() + buf_.size());
        return traits_type::to_int_type(*gptr());
    }
    std::streambuf* source_;
    std::array<std::uint8_t, 32> subkey_;
    std::string buf_;
};

} // namespace

mir::Module lower_linked(const Program& program, const std::vector<modules::File>& files, bool debug,
                         std::optional<char> safety_class, bool allow_precise_io) {
    try {
        auto module = mir::lower(program, debug, safety_class, allow_precise_io);
        if (files.size() > 1) for (const auto& file : files) module.sources.push_back(file.path);
        return module;
    } catch (mir::VerificationFailure& failure) {
        if (failure.sources.empty()) {
            failure.sources.reserve(files.size());
            for (const auto& file : files) failure.sources.push_back(file.path);
        }
        throw;
    }
}

void check_replay_sources(const replay::Recording& r, const std::vector<modules::File>& files) {
    bool same = r.sources.empty() ? files.size() == 1 : files.size() == r.sources.size();
    for (std::size_t i = 0; same && i < r.sources.size(); ++i)
        same = files[i].module == r.sources[i].module && replay::source_digest(files[i].text) == r.sources[i].digest;
    if (!same || modules::digest(files) != r.identity.source) throw replay::RecordError("replay source has changed");
}

std::string revision_source(const replay::SourceReader& store, unsigned revision, std::size_t file,
                            const std::string& digest, const std::string& path) {
    // 일반 경로가 읽을 수 있는 정규 파일이 아니면(FIFO·디렉터리·소켓·열 수 없음) 기다리지 않고 저장소로 넘어간다.
    if (!store.authenticated())
        if (auto disk = replay::regular_file(path); disk && replay::source_digest(*disk) == digest) return std::move(*disk);
    const auto where = "replay source for revision " + std::to_string(revision) + ", file " + std::to_string(file);
    auto kept = store.read(digest);
    if (!kept) throw replay::RecordError(where + (store.authenticated() ? " is missing from the authenticated source store"
                                          : " is neither at its path nor in the --sources-from directory"));
    if (replay::source_digest(*kept) != digest)
        throw replay::RecordError(where + " in the --sources-from directory does not match the recording");
    return std::move(*kept);
}

std::string native_template(const std::vector<modules::File>& files, const RunOptions& options, EntryKind kind) {
    replay::Recording r;
    r.source_path = std::filesystem::absolute(files.front().path).string();
    r.identity.source = modules::digest(files);
    r.identity.input = replay::input_digest(r.identity.source, ""); // 실행 파일이 소비한 입력으로 바꾼다.
    if (files.size() > 1)
        for (const auto& file : files) r.sources.push_back({file.module, replay::source_digest(file.text)});
    r.child_first = options.child_first;
    r.newest_first = options.newest_first;
    r.native = true;
    return replay::encode_native_template(r, kind);
}

// 소스와 실행 중 소비한 입력, 태스크 선택을 같은 실행의 증거로 묶는다. 재생 경로도 여기서 같은 입력 조건을 거친다.
int recorded_run(const Program& program, const std::vector<modules::File>& files,
                  const std::optional<std::string>& destination, replay::Recording* playback,
                  const std::optional<std::string>& input_file, bool embed, bool mir,
                  bool debug, bool editor, std::ostream* hits, RunOptions options,
                  const std::optional<std::filesystem::path>& keep,
                  const replay::SourceReader* sources_from, ResumedRecordNotice* notice, bool authenticate,
                  std::optional<char> safety_class, bool pseudonymize_phi) {
    const auto& path = files.front().path;
    // 여러 판 기록의 재생(--sources-from)은 디버거가 있든 없든 디버그 로워링한 MIR을 디버그 세션의 VM 경로로 실행한다.
    // 교체 지점의 순번은 그 경로에서만 센다(mir.hpp의 DebugSite::sequence).
    const bool revised = playback && !playback->reloads.empty() && sources_from;
    // 여러 판의 재생은 리비전별 검사에서 기존 진단을 유지하며 모든 판의 준비가 끝난 뒤 입력을 연다.
    // 그 밖의 기록과 재생에서는 외부 입력이나 새 기록 목적지를 열기 전에 이진 I/O를 거부한다.
    if (!revised && detail::analyze(program, true, nullptr, nullptr, nullptr, safety_class).live_io)
        throw replay::RecordError("binary I/O is unavailable in recording or replay");
    const bool authenticated_input = sources_from && sources_from->authenticated();
    // 끝난 자리를 담은 중단 기록의 재생도 같은 경로로 실행해 그 순번에서 끝낸다(mir.hpp의 Ending).
    const bool ending = playback && playback->end.has_value();
    mir::Revisions revisions;
    revisions.authenticated_sources = authenticated_input;
    if (ending) revisions.silent = !debug;
    // 판 2 이후의 모든 파일을 프로그램 효과 전에 읽고 해시를 확인한다. 경로는 판 1(로더가 읽은 파일)의 일반 경로다.
    if (revised) {
        revisions.points = &playback->reloads;
        revisions.silent = !debug;
        for (std::size_t i = 0; i < playback->reloads.size(); ++i) {
            std::vector<std::string> texts;
            for (std::size_t file = 0; file < files.size(); ++file)
                texts.push_back(revision_source(*sources_from, static_cast<unsigned>(i + 2), file,
                                                playback->reloads[i].digests[file], files[file].path));
            revisions.texts.push_back(std::move(texts));
        }
    }
    // 원문 저장소는 목적지 검사 뒤에 한 번 연 디렉터리이며, 세션이 끝날 때까지 쥔다(replay::SourceStore).
    std::optional<replay::SourceStore> store;
    // 일반 디버그는 종료할 때 원문 보존 실패를 보고한다. 이어 간 실행을 기록할 때에는 리로드마다 원문을 먼저 보존해야 한다.
    bool unkept = false;
    if (keep)
        revisions.keep = [&](std::string_view text) {
            if (playback) {
                if (!store) store.emplace(*keep, authenticate || authenticated_input);
                store->keep(text);
                return;
            }
            try {
                store->keep(text);
            } catch (const replay::RecordError&) {
                unkept = true;
            }
        };
    const auto keep_first = [&] {
        if (store) for (const auto& file : files) store->keep(file.text);
    };
    replay::Recording fresh;
    auto& r = playback ? *playback : fresh;
    std::ifstream fixture;
    std::istringstream replay_input;
    // 끝난 자리를 담은 중단 기록의 디버거 재생(--debug, 터미널·편집기)은 사용자가 요청하면 끝난 자리에서 실제 실행으로 이어
    // 간다(mir.hpp의 Ending::resume). 그 뒤의 프로그램 입력은 --input의 소비한 뒤 부분이고, 내장 입력이나 입력 없는 기록이면
    // 더 읽을 것이 없으므로 곧바로 EOF다. 명령을 읽는 터미널 표준 입력은 프로그램 입력으로 쓰지 않는다.
    const bool resumable = ending && debug;
    // 이어 간 세션을 새 기록으로 남기는 재생이다(replay R --debug [--editor] --record NEW, 끝난 자리를 담은 중단 기록만. main.cpp가
    // 그 밖의 조합을 거부한다). 새 기록은 프로그램 시작부터 세션의 끝까지다. 끝난 자리까지는 원 기록과 대조한 같은 사건·입력을,
    // 이어 간 뒤에는 실제 실행의 사건·입력을 이어 적는다. 원 기록 파일·키·저장소는 읽기만 한다.
    const bool chained = resumable && destination.has_value();
    std::vector<ReloadPoint> chained_reloads;
    if (chained) chained_reloads = r.reloads;
    // 이어 가지 않고 끝난 세션(끝난 자리 전의 q·EOF·불일치, 끝난 자리의 q·EOF·resume 없는 go)은 새 기록을 남기지 않는다.
    // 그 한 줄은 명령이 끝날 때 main.cpp가 쓴다(ResumedRecordNotice). 여기서는 알리지 않을 경우만 정한다.
    // 이어 가기 전에 프로그램의 읽기가 앞부분의 EOF를 보았으면 이음매의 위치와 읽기 수를 기억한다.
    std::optional<replay::InputBoundary> resumed_boundary;
    int rest_fd = -1;
#if !defined(_WIN32)
    std::optional<RestInput> rest;
    struct Owner {
        int& fd;
        std::optional<RestInput>& rest;
        ~Owner() { if (!rest && fd >= 0) ::close(fd); }
    } owner{rest_fd, rest};
#endif
    std::istream* input = &std::cin;
    // 기록하는 편집기 세션은 표준 입력을 직접 읽어, 입력을 기다리는 동안 편집기의 중지(명령 채널 EOF)도 본다(mir.hpp).
    std::optional<mir::EditorInput> controlled;
    coop::ScheduleTape tape;
    // 새 기록은 목적지 검사, 세션 성립, 게시의 세 단계다. 성립 전에 끝난 세션은 기록하지 않는다. 연결한 프로그램의
    // 편집기 세션은 클라이언트가 소스 목록 판 1을 승인해야 성립하므로, 그때(프로그램 효과보다 먼저) 키를 준비한다.
    // 승인하지 않는 이전 클라이언트에는 기록 파일도 키도 만들지 않는다. 그 밖의 세션은 이전처럼 시작 전에 준비한다.
    const bool negotiated = !playback && debug && editor && files.size() > 1;
    bool established = !negotiated;
    if (playback) {
        // 목적지 검사와 키 준비는 debug --record와 같이 프로그램 효과(와 외부 입력 읽기) 전이다. 키 파일은 원 기록을 열 때 읽었으므로
        // 보통 있고, 게시할 때 다시 읽는다(세션 도중 바뀐 키면 새 기록은 바뀐 키로 쓴다). 게시는 세션이 끝난 뒤 덮어쓰지 않는
        // 링크다(replay::save_recording).
        // 목적지 검사의 실패는 그 문구가 이유이므로 미저장 한 줄을 더하지 않는다. 키 준비의 실패는 더한다.
        if (chained) {
            try {
                replay::prepare_destination(*destination);
            } catch (...) {
                if (notice) notice->settled = true;
                throw;
            }
            replay::prepare_recording(*destination);
        }
        options.child_first = r.child_first;
        options.newest_first = r.newest_first;
        tape = coop::ScheduleTape(std::move(r.events));
        // 여러 판 기록의 재생은 판 1의 검사·로워링과 판 2 이후의 준비를 모두 마친 뒤(mir::Revisions::ready) 외부 입력을
        // 읽는다. 어느 판이든 다시 만들지 못하면 파이프·표준 입력의 바이트를 소비하지 않고 끝난다.
        int* keep_rest = resumable ? &rest_fd : nullptr;
        if (revised) revisions.ready = [&, keep_rest] { replay_input.str(playback_input(r, input_file, keep_rest)); };
        else replay_input.str(playback_input(r, input_file, keep_rest));
        input = &replay_input;
    } else {
        if (input_file) {
            if (!open_binary(fixture, *input_file)) throw replay::RecordError("cannot read program input file");
            input = &fixture;
        } else if (debug && editor) controlled.emplace();
        // 원문 저장소는 목적지 검사 뒤, 키 준비 전에 검사·생성하고 연다.
        if (keep) {
            replay::prepare_destination(*destination);
            if (!authenticate || !negotiated) store.emplace(*keep, authenticate);
        }
        if (negotiated) replay::prepare_destination(*destination);
        else {
            replay::prepare_recording(*destination);
            keep_first();
        }
        r.source_path = std::filesystem::absolute(path).string();
        // 파일이 하나면 modules::digest는 source_digest와 같으므로 v1 기록의 지문은 이전 판과 같다.
        r.identity.source = modules::digest(files);
        if (files.size() > 1)
            for (const auto& file : files) r.sources.push_back({file.module, replay::source_digest(file.text)});
        r.child_first = options.child_first;
        r.newest_first = options.newest_first;
        r.mir = mir;
    }

    // 입력을 기다리던 자리에서 끝난 중단 기록의 재생은 기록한 앞부분을 다 읽은 뒤의 읽기에서 끝낸다(mir.hpp의 ReplayInput).
    // 이어 갈 수 있는 재생도 같은 버퍼로 앞부분을 내주고, 이어 갈 때 원천을 나머지로 바꾼다(ReplayInput::resume).
    const bool reading = ending && playback->end->kind == SessionEnd::Kind::Input;
    std::optional<mir::ReplayInput> waiting;
    std::streambuf* source = controlled ? &*controlled : input->rdbuf();
    if (reading || resumable) source = &waiting.emplace(source);
    std::optional<BoundaryInput> boundaries;
    if (chained || !r.input_boundaries.empty()) source = &boundaries.emplace(source, r.input_boundaries);
    std::optional<PseudonymizeInput> pseudo;
    if (!playback && pseudonymize_phi) source = &pseudo.emplace(source, replay::recording_pseudonym_key());
    replay::CaptureInput capture(source);
    std::istream observed(&capture);
    observed.tie(&std::cout); // 프로그램이 입력을 기다리며 블록되기 전에 대화형 프롬프트가 보인다.
    // 입력을 기다리다 끝난 세션의 예외를 getline이 입력 오류로 바꾸지 않고 그대로 내보낸다. 소비한 바이트는 이미 캡처했다.
    if (controlled || reading) observed.exceptions(std::ios::badbit);
    options.input = &observed;
    if (boundaries) options.before_input = [&] { boundaries->before_read(observed); };
    options.tape = &tape;
    EntryOutcome result;
    std::optional<replay::Recording::Failure> failure;
    std::exception_ptr panic;
    // 재생이 자연히 끝나면(정상 반환 또는 E_RUNTIME 패닉) 남은 스케줄 사건, 실제로 소비한 입력과 결과(반환값 또는
    // 패닉의 파일 번호·행·열)를 기록과 대조한다. 디버거 재생은 이 대조를 완료 알림보다 먼저 하므로, 다르면 터미널에
    // [program finished]를 쓰지 않고 종료 코드 2로 끝난다. 사용자가 중간에 끝낸 세션은 대조하지 않는다.
    bool settled = false;
    const auto settle = [&] {
        settled = true;
        tape.finish();
        if ((boundaries && !boundaries->finished()) ||
            replay::input_digest(r.identity.source, capture.bytes()) != r.identity.input || failure != r.failure ||
            result != r.entry_outcome())
            throw replay::RecordError(playback_mismatch);
    };
    const auto establish = [&] {
        replay::prepare_recording(*destination);
        if (keep && !store) store.emplace(*keep, authenticate);
        keep_first();
        established = true;
    };
    // 기록하는 MIR 디버그 세션은 끝나기 전에 멈춘 자리를, 끝난 자리를 담은 중단 기록의 재생은 그 자리와 대조를 넘긴다.
    // 끝난 자리에서는 그때까지 관찰한 사건 수(세션을 끝낸 뒤 되감기가 남기는 사건은 세지 않는다)와 소비한 입력을 대조하고,
    // 되감기 뒤에는 완주 기록과 같이 남은 사건이 없는지 본다.
    mir::Ending interruption;
    interruption.events = [&] { return tape.position(); };
    if (ending) {
        interruption.expected = &*playback->end;
        interruption.input = reading ? &*waiting : nullptr;
        // 이어 갈 때 테이프의 대조를 끝낸다. 새 기록을 요청했으면 실제 선택을 이어 적고, 입력은 소비한 뒤의 바이트가 된다.
        if (resumable)
            interruption.resume = [&] {
                if (chained) {
                    if (notice) notice->settled = true;
                    if (waiting->drained())
                        resumed_boundary = replay::InputBoundary{r.input_size, boundaries->reads()};
                    tape.record_from_here();
                } else {
                    tape.detach();
                }
                // 기록이 소비한 앞부분의 끝에서 읽기가 EOF를 보았으면(줄 끝 없이 끝난 앞부분, 끝까지 읽은 입력) 그 스트림 상태가
                // 남아 다음 읽기가 원천을 보지 않고 빈 값이 된다. 그 EOF는 앞부분의 끝일 뿐 실제 입력의 끝이 아니므로 지운다.
                // 이어 가지 않는 재생은 부르지 않으므로 상태가 그대로다.
                observed.clear();
#if !defined(_WIN32)
                if (rest_fd >= 0) rest.emplace(rest_fd);
                waiting->resume(rest ? &*rest : nullptr);
#else
                waiting->resume(nullptr);
#endif
            };
        interruption.reach = [&] {
            if (tape.position() != r.end->events)
                throw coop::ScheduleMismatch("Schedule replay mismatch: the scheduling events before the end of the "
                                             "interrupted recording differ from the recording.");
            if ((boundaries && !boundaries->finished()) ||
                replay::input_digest(r.identity.source, capture.bytes()) != r.identity.input)
                throw replay::RecordError("replay input consumption differs from the interrupted recording at its end");
        };
    }
    const auto report_panic = [&] {
        if (panic) {
            try { std::rethrow_exception(panic); }
            catch (const Diagnostic& d) { std::cerr << diagnostic_line(modules::path_of(files, d, path), d); }
        }
    };
    const auto save = [&](replay::Recording& recording, bool inherit_store = false) {
        const bool authenticated_output = store ? store->authenticated() : inherit_store;
        try {
            if (unkept && authenticated_output)
                throw replay::RecordError("no recording was saved: cannot retain all authenticated source revisions");
            if (store) store->save(*destination, recording);
            else if (inherit_store) sources_from->save(*destination, recording);
            else replay::save_recording(*destination, recording);
        } catch (const replay::RecordError&) {
            if (authenticated_output) report_panic();
            throw;
        }
    };
    // 이어 간 세션의 새 기록을 게시한다. 원 기록의 소스 식별·파일 목록·스케줄 선택·교체 지점(순번·판)을 그대로 담고 새 교체 지점을 잇는다. 입력은 세션
    // 전체에서 소비한 바이트다(원 기록이 입력을 담았으면 새 기록도 담는다. 이어 간 뒤의 입력은 --input이 없으면 EOF다).
    // stopped이면 이어 간 뒤에 처음 끝난 자리를 담은 중단 기록, 아니면 결과(반환값 또는 패닉 위치)를 담은 완주 기록이다.
    const auto save_chained = [&](bool stopped) {
        tape.finish();
        const auto& bytes = capture.bytes();
        replay::Recording next;
        next.source_path = std::filesystem::absolute(path).string();
        next.identity.source = r.identity.source;
        next.sources = r.sources;
        next.child_first = r.child_first;
        next.newest_first = r.newest_first;
        next.mir = r.mir;
        next.input_size = static_cast<std::uint32_t>(bytes.size());
        next.input_boundaries = r.input_boundaries;
        // 이어 간 뒤 소비한 바이트가 있어야 앞부분의 EOF를 별도로 재현할 필요가 있다.
        if (resumed_boundary && bytes.size() > r.input_size) next.input_boundaries.push_back(*resumed_boundary);
        next.identity.input = replay::input_digest(next.identity.source, bytes);
        if (r.embedded_input) next.embedded_input = bytes;
        next.events = std::move(tape).take_events();
        next.reloads = std::move(chained_reloads);
        next.sequenced = !next.reloads.empty();
        if (stopped) {
            if (!interruption.observed) throw replay::RecordError("the resumed session did not record where it ended");
            next.interrupted = true;
            next.end = interruption.observed;
        } else {
            next.failure = failure;
            next.set_entry_outcome(result);
        }
        save(next, authenticated_input);
    };
    try {
        if (mir) {
            // 여러 판 기록의 재생에서 판 1을 검사·로워링하지 못하는 것도 재생 검증 실패다(판 2 이후와 같은 문구, 종료 코드 2).
            auto module = [&] {
                if (!revised) return lower_linked(program, files, debug || ending, safety_class);
                try {
                    return lower_linked(program, files, true, safety_class);
                } catch (const Diagnostic& d) {
                    throw replay::RecordError(mir::rebuild_failure(1, "compile", d.code));
                }
            }();
            if (module.live_io) throw replay::RecordError("binary I/O is unavailable in recording or replay");
            if (options.task_trace) module.tasks = true;
            if (debug || revised || ending) {
                bool finished = false;
                try {
                    finished = mir::debug(module, program, files, editor, std::cout, std::cerr, hits, options, &result,
                                          playback != nullptr, chained ? &chained_reloads : playback ? nullptr : &r.reloads,
                                          playback ? std::function<void()>(settle) : std::function<void()>{},
                                          negotiated ? std::function<void()>(establish) : std::function<void()>{},
                                          controlled ? &*controlled : nullptr, &revisions,
                                          ending || !playback ? &interruption : nullptr);
                } catch (const mir::ReplayDiverged& diverged) {
                    std::cout.flush();
                    throw replay::RecordError(diverged.what());
                }
                if (!finished) {
                    // 재생은 읽기 전용이다. 끝내지 않은 나머지 사건과 결과는 확인하지 않았고 기록도 바꾸지 않는다.
                    // 중단 기록의 끝난 자리에 이른 재생은 되감기 뒤 남은 사건이 없는지 본 뒤에 그 자리를 한 줄로 알린다.
                    if (playback) {
                        // 끝난 자리에서 이어 간 재생은 기록하지 않는 debug와 같이 끝난다(대조도 끝난 자리의 한 줄도 없다).
                        // 새 기록을 남기면 이어 간 뒤에 처음 끝난 자리를 담은 중단 기록이다(debug --record의 중단과 같다).
                        if (interruption.resumed) {
                            if (chained) save_chained(true);
                            return 0;
                        }
                        if (!interruption.reached) return 0;
                        tape.finish();
                        if (!interruption.message.empty()) std::cerr << "salus: " << interruption.message << '\n';
                        return 0;
                    }
                    if (!established) {
                        // 프로그램을 시작하지 않았으므로 효과·입력이 없다. 이전 디버그 세션의 종료와 같이 0으로 끝낸다.
                        std::cerr << "salus: no recording was saved: the editor closed the debug session before "
                                     "accepting linked source table 1\n";
                        return 0;
                    }
                    // 끝나기 전에 멈춘 세션이다. 관찰한 사건과 소비한 입력의 앞부분만 남기고 결과는 쓰지 않는다.
                    // 끝난 자리를 담아 그 자리까지 재생한다(연결한 프로그램 v2와 단일 소스 v1).
                    r.interrupted = true;
                    r.end = interruption.observed;
                }
            } else result = mir::run(module, std::cout, std::cerr, hits, options);
        } else {
            const auto analysis = detail::analyze(program, true, nullptr, nullptr, nullptr, safety_class);
            if (analysis.live_io) throw replay::RecordError("binary I/O is unavailable in recording or replay");
            result = detail::execute_checked(analysis, std::cout, std::cerr, options);
        }
    } catch (const Diagnostic& diagnostic) {
        if (diagnostic.code != "E_RUNTIME") throw;
        failure = replay::Recording::Failure{diagnostic.pos.file, static_cast<std::uint32_t>(diagnostic.pos.line),
                                             static_cast<std::uint32_t>(diagnostic.pos.column)};
        panic = std::current_exception();
    }

    if (playback) {
        if (!settled && !interruption.resumed) settle();
        // 이어 간 세션이 자연히 끝났다(정상 반환이나 E_RUNTIME 패닉). 완주 기록이다.
        if (chained && interruption.resumed) save_chained(false);
    } else {
        tape.finish();
        const auto& bytes = capture.bytes();
        r.input_size = static_cast<std::uint32_t>(bytes.size());
        r.identity.input = replay::input_digest(r.identity.source, bytes);
        if (embed) r.embedded_input = bytes;
        r.events = std::move(tape).take_events();
        r.failure = failure;
        r.set_entry_outcome(result);
        // 이 판의 여러 판 기록은 늘 교체 지점마다 정지의 실행 순번과 게시한 판의 해시를 담는다(표지 128, v1·v2).
        r.sequenced = !r.reloads.empty();
        save(r);
        if (unkept) {
            // 기록은 게시했다. 패닉으로 끝난 세션이면 그 진단을 먼저 쓴 뒤 저장하지 못한 원문을 알린다(종료 코드 2).
            report_panic();
            throw replay::RecordError("the recording was saved, but the sources of a reloaded revision could not be "
                                      "kept in the --keep-sources directory");
        }
    }
    if (panic) std::rethrow_exception(panic);
    return result.status();
}

} // namespace salus::cli
