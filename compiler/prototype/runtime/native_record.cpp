#include "native_record.hpp"

#include "native_error.hpp"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <optional>

namespace salus::native {
namespace {

RecordSession* active = nullptr;

std::streambuf* open_input(std::ifstream& file, const char* path) {
    if (!path) return std::cin.rdbuf();
    std::error_code ec;
    if (!std::filesystem::is_directory(path, ec)) file.open(path, std::ios::binary);
    if (!file.is_open()) throw replay::RecordError("cannot read program input file");
    return file.rdbuf();
}

const RecordHooks kRecordHooks{
    &record_terminal_panic,
    &record_terminal_note,
};

} // namespace

RecordSession* active_record() { return active; }

// 입력을 연 뒤 목적지와 키를 준비하는 순서는 salus run --record와 같다(cli_recording.cpp).
RecordSession::RecordSession(std::string_view template_bytes, const char* destination, bool embed,
                             const char* input_file, const char* const* sources, std::int32_t count,
                             bool child_first, bool newest_first)
    : template_(replay::decode_native_template(template_bytes)), destination_(destination), embed_(embed),
      sources_(sources), count_(count), capture_(open_input(file_, input_file)), observed_(&capture_) {
    const auto files = template_.recording.sources.empty() ? 1u : template_.recording.sources.size();
    if (count_ < 1 || static_cast<std::size_t>(count_) != files) throw replay::RecordError("invalid native recording template");
    observed_.tie(&std::cout); // 입력을 기다리며 블록되기 전에 대화형 프롬프트가 보인다.
    replay::prepare_recording(destination_);
    template_.recording.child_first = child_first;
    template_.recording.newest_first = newest_first;
    coop::reset_host_limit();
    g_record_hooks = &kRecordHooks;
    active = this;
}

RecordSession::~RecordSession() {
    if (active == this) active = nullptr;
}

// 생성된 모듈은 파일마다 경로 상수 하나를 두고 같은 상수를 소스 표와 실패 호출에 넘긴다. 그래서 같은 이름의 파일이
// 여러 디렉터리에 있어도 포인터가 파일을 가린다. 같은 바이트의 다른 상수(직접 링크한 이전 모듈)는 내용으로 찾는다.
std::uint32_t RecordSession::file_of(const char* source) const {
    for (std::int32_t i = 0; i < count_; ++i)
        if (sources_[i] == source) return static_cast<std::uint32_t>(i);
    for (std::int32_t i = 0; source && i < count_; ++i)
        if (std::strcmp(sources_[i], source) == 0) return static_cast<std::uint32_t>(i);
    return 0;
}

bool RecordSession::result(std::int32_t value) {
    return publish(std::nullopt, {template_.entry_kind, value});
}

bool RecordSession::panic(Position pos) {
    const auto file = pos.file < static_cast<std::uint32_t>(count_) ? pos.file : 0u;
    return publish(replay::Recording::Failure{file, static_cast<std::uint32_t>(pos.line),
                                              static_cast<std::uint32_t>(pos.column)}, {});
}

bool RecordSession::panic(const char* source, std::int32_t line, std::int32_t col) {
    return panic(Position{line, col, file_of(source)});
}

// 소비한 입력·사건·결과를 한 번만 게시한다. 이중 패닉은 이미 게시를 시작한 세션에서 다시 쓰지 않는다.
// 기준 실행기(AST·MIR·--job-workers 0)에는 없는 실행 파일의 한계로 멈춘 실행은 재생이 같은 결과를 낼 수 없으므로
// 게시하지 않는다. 그 판정은 스케줄러가 한계에서 남긴 표지이며 진단 문구를 비교하지 않는다.
bool RecordSession::publish(std::optional<replay::Recording::Failure> failure, EntryOutcome outcome) {
    std::lock_guard lock(mutex_);
    if (done_) return true;
    done_ = true;
    if (const auto limit = coop::host_limit_reached(); failure && limit != coop::HostLimit::None) {
        discarded_ = true;
        cpu_pool_ = limit == coop::HostLimit::CpuPool;
        return true;
    }
    try {
        auto& r = template_.recording;
        tape_.finish();
        const auto& bytes = capture_.bytes();
        r.input_size = static_cast<std::uint32_t>(bytes.size());
        r.identity.input = replay::input_digest(r.identity.source, bytes);
        if (embed_) r.embedded_input = bytes;
        r.events = std::move(tape_).take_events();
        r.failure = failure;
        r.set_entry_outcome(outcome);
        replay::save_recording(destination_, r);
        return true;
    } catch (const std::exception& error) {
        std::cout.flush();
        std::cerr << "salus: " << error.what() << '\n';
        return false;
    }
}

void RecordSession::note() {
    std::lock_guard lock(mutex_);
    if (!discarded_) return;
    discarded_ = false;
    // 워커 풀의 한계만 기준 실행기(--job-workers 0)로 피할 수 있다. 호스트 스레드·자원의 실패에는 처방을 약속하지 않는다.
    if (cpu_pool_)
        std::cerr << "salus: no recording was saved: the native CPU worker pool stopped this run at a limit that "
                     "replay does not have; the same run with --job-workers 0 does not use the pool\n";
    else
        std::cerr << "salus: no recording was saved: this run stopped at a limit or failure of the host that "
                     "replay cannot reproduce\n";
}

void record_terminal_panic(const char* source, std::int32_t line, std::int32_t col) {
    if (active && !active->panic(source, line, col)) std::exit(2);
}

void record_terminal_note() {
    if (active) active->note();
}

} // namespace salus::native

namespace {

using salus::native::Panic;
using salus::native::RecordSession;
using salus::native::TaskRecordHooks;

// 기록 옵션이 없는 스칼라 실행 파일은 이전 판과 같이 인수를 읽지 않는다.
bool recording_option(std::string_view arg) { return arg == "--record" || arg == "--embed-input"; }

int scalar_usage(const char* program) {
    std::cerr << "usage: " << (program ? program : "program")
              << " [--record SESSION.salrec [--embed-input] [--input FILE] [--schedule ORDER]]\n";
    return 2;
}

void* open_task_record(std::string_view template_bytes, const char* destination, bool embed, const char* input_file,
                       const char* const* sources, std::int32_t count, bool child_first, bool newest_first,
                       std::istream** out_input, salus::coop::ScheduleTape** out_tape, std::string* out_error) {
    try {
        auto* session = new RecordSession(template_bytes, destination, embed, input_file, sources, count, child_first,
                                          newest_first);
        *out_input = &session->input();
        *out_tape = &session->tape();
        return session;
    } catch (const salus::replay::RecordError& error) {
        if (out_error) *out_error = error.what();
        return nullptr;
    }
}

bool task_record_result(void* raw, std::int32_t value) {
    return static_cast<RecordSession*>(raw)->result(value);
}

bool task_record_panic_source(void* raw, const char* source, std::int32_t line, std::int32_t col) {
    return static_cast<RecordSession*>(raw)->panic(source, line, col);
}

bool task_record_panic_pos(void* raw, std::int32_t line, std::int32_t col, std::uint32_t file) {
    return static_cast<RecordSession*>(raw)->panic(salus::Position{line, col, file});
}

void task_record_discard(void* raw) { static_cast<RecordSession*>(raw)->discard(); }

void task_record_note(void* raw) { static_cast<RecordSession*>(raw)->note(); }

void task_record_close(void* raw) { delete static_cast<RecordSession*>(raw); }

const TaskRecordHooks kTaskRecordHooks{
    &open_task_record,
    &task_record_result,
    &task_record_panic_source,
    &task_record_panic_pos,
    &task_record_discard,
    &task_record_note,
    &task_record_close,
};

} // namespace

extern "C" {

// 태스크 없는 프로그램의 진입 래퍼다. entry는 진입 함수를 실행해 i32 결과(unit이면 0)를 돌려주고, 되감기 모듈의
// 패닉은 프레임을 정리한 뒤 여기서 잡는다(이전 salus_try_main과 같은 종료 상태). sources는 파일별 경로 상수 표,
// order는 빌드한 기본 스케줄(태스크가 없으므로 기록의 표지로만 쓴다), recording은 빌드 틀이다.
static std::int32_t run_native_main(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                                    std::int32_t count, std::int32_t order, const char* recording, std::int64_t size,
                                    bool checked) {
    bool wanted = false;
    for (int i = 1; i < argc; ++i) wanted |= recording_option(argv[i]);
    std::optional<RecordSession> session;
    if (wanted && size == 0) {
        std::cerr << "salus: binary I/O is unavailable in recording or replay\n";
        return 2;
    }
    if (wanted) {
        const char *destination = nullptr, *input = nullptr;
        bool embed = false, order_set = false;
        salus::RunOptions options;
        options.child_first = order == 1;
        options.newest_first = order == 2;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--record" && !destination && i + 1 < argc) destination = argv[++i];
            else if (arg == "--input" && !input && i + 1 < argc) input = argv[++i];
            else if (arg == "--embed-input" && !embed) embed = true;
            else if (arg == "--schedule" && !order_set && i + 1 < argc && salus::select_schedule(argv[++i], options))
                order_set = true;
            else return scalar_usage(argv[0]);
        }
        if (!destination) {
            // 기록 옵션이 다른 옵션의 값으로만 왔다(--input --record). 그때는 사용법 오류이고, 이 문구는 --embed-input만 쓴다.
            if (!embed) return scalar_usage(argv[0]);
            std::cerr << "salus: --embed-input requires --record\n";
            return 2;
        }
        try {
            session.emplace(std::string_view(recording, static_cast<std::size_t>(size)), destination, embed, input,
                            sources, count, options.child_first, options.newest_first);
        } catch (const salus::replay::RecordError& error) {
            std::cerr << "salus: " << error.what() << '\n';
            return 2;
        }
    }
    // 프로그램의 io::read_line이 읽는 표준 입력을 기록 세션의 캡처로 바꾼다. 끝나면 되돌린다.
    struct Restore {
        std::streambuf* previous;
        ~Restore() { if (previous) std::cin.rdbuf(previous); }
    } restore{session ? std::cin.rdbuf(session->buffer()) : nullptr};
    std::int32_t value;
    try {
        value = entry();
    } catch (const Panic& panic) {
        if (session && !session->panic(panic.source, panic.pos.line, panic.pos.column)) return 2;
        salus_report_error(panic.source, panic.pos.line, panic.pos.column, panic.message.c_str());
        if (session) session->note();
        return 1;
    }
    if (session && !session->result(value)) return 2;
    return checked ? value : 0;
}

std::int32_t salus_native_main(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                               std::int32_t count, std::int32_t order, const char* recording, std::int64_t size) {
    return run_native_main(argc, argv, entry, sources, count, order, recording, size, false);
}

std::int32_t salus_native_main_result(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                                      std::int32_t count, std::int32_t order, const char* recording, std::int64_t size) {
    return run_native_main(argc, argv, entry, sources, count, order, recording, size, true);
}

int salus_tasks_main_native(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                            std::int32_t count, std::int32_t line, std::int32_t col, std::int32_t order,
                            std::int32_t trace, salus::native::LegacyTaskHit hit, salus::native::LocatedTaskHit located,
                            void (*result)(std::int32_t), const char* default_path, const char* fingerprint_text,
                            const char* recording, std::int64_t size) {
    return salus::native::run_tasks_entry(argc, argv, entry, sources, count, line, col, order, trace, hit, located,
                                          result, default_path, fingerprint_text,
                                          std::string_view(recording, static_cast<std::size_t>(size)), false,
                                          &kTaskRecordHooks);
}

int salus_tasks_main_native_result(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                                   std::int32_t count, std::int32_t line, std::int32_t col, std::int32_t order,
                                   std::int32_t trace, salus::native::LegacyTaskHit hit,
                                   salus::native::LocatedTaskHit located, void (*result)(std::int32_t),
                                   const char* default_path, const char* fingerprint_text, const char* recording,
                                   std::int64_t size) {
    return salus::native::run_tasks_entry(argc, argv, entry, sources, count, line, col, order, trace, hit, located,
                                          result, default_path, fingerprint_text,
                                          std::string_view(recording, static_cast<std::size_t>(size)), true,
                                          &kTaskRecordHooks);
}

} // extern "C"
