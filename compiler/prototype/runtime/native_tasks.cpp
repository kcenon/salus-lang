#include "../../../runtime/abi/salus_rt_pool.h"
#include "native_cell.hpp"
#include "cpu_job_pool.hpp"
#include "native_error.hpp"
#include "live_io.hpp"
#include "native_object.hpp"
#include "native_task_abi.hpp"
#include "native_text.hpp"
#include "replay_fingerprint.hpp"
#include "scalar_io.hpp"
#include "task_runtime.hpp"
#include "schedule_path.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

extern "C" void salus_owned_drop(salus::native::Object* ptr, std::int32_t depth);
extern "C" [[noreturn]] void salus_raise(const char*, std::int32_t, std::int32_t, const char*);

namespace {

using salus::coop::CoroTasks;
using salus::coop::StackTasks;
using salus::native::Array;
using salus::native::Object;
using salus::native::OwnedChild;
using salus::native::Text;

struct NativeChannelBox {
    salus::native::Cell cell{};
    OwnedChild kind = OwnedChild::Scalar;
    ~NativeChannelBox() {
        if (kind == OwnedChild::Owned && cell.handle()) {
            salus_owned_drop(static_cast<Object*>(cell.handle()), 0);
        } else if (kind == OwnedChild::SharedArray && cell.handle()) {
            salus_array_release(static_cast<Array*>(cell.handle()));
        } else if (kind == OwnedChild::SharedText && cell.handle()) {
            salus_text_release(static_cast<Text*>(cell.handle()));
        }
    }
};

struct ChannelBoxHolder {
    std::shared_ptr<NativeChannelBox> ptr;
};

struct CoroEntry {
    salus::coop::CoroEntryNewFn new_fn = nullptr;
    salus::coop::CoroPollFn poll = nullptr;
    salus::coop::CoroEntryResultFn result_fn = nullptr;
};

CoroEntry g_coro_entry{};

enum class Retained { None, SharedArray, SharedText, Owned };

struct Argument {
    salus::native::Cell value;
    Retained retained = Retained::None;
};

// LLVM은 박스를 대기열의 태스크로 이전하기 전에 각 타입 셀을 채운다.
// 자식은 호출자의 프레임보다 오래 살거나 첫 poll 전에 취소될 수 있다.
// 박스(와 유지된 모든 참조)는 태스크가 해제될 때 함께 해제된다.
struct Arguments {
    explicit Arguments(std::int32_t count) : entries(static_cast<std::size_t>(count)) {}
    ~Arguments() {
        for (const auto& arg : entries) {
            if (arg.retained == Retained::SharedArray) salus_array_release(static_cast<Array*>(arg.value.handle()));
            if (arg.retained == Retained::SharedText) salus_text_release(static_cast<Text*>(arg.value.handle()));
            if (arg.retained == Retained::Owned) salus_owned_drop(static_cast<Object*>(arg.value.handle()), 0);
        }
    }
    std::size_t capture_bytes() const {
        auto bytes = salus::native::add_capture_bytes(sizeof(Arguments), entries.size() * sizeof(Argument));
        for (const auto& arg : entries) {
            if (arg.retained == Retained::SharedArray)
                bytes = salus::native::add_capture_bytes(bytes, salus::native::capture_bytes(static_cast<Array*>(arg.value.handle())));
            if (arg.retained == Retained::SharedText)
                bytes = salus::native::add_capture_bytes(bytes, salus::native::capture_bytes(static_cast<Text*>(arg.value.handle())));
            if (arg.retained == Retained::Owned)
                bytes = salus::native::add_capture_bytes(bytes, sizeof(Object));
        }
        return bytes;
    }
    std::vector<Argument> entries;
};

// 공개 ABI의 불투명 핸들을 런타임 내부의 상자로 되돌린다. 상자는 salus_args_new만 만든다.
Arguments* box_of(void* box) { return static_cast<Arguments*>(box); }

std::optional<std::vector<salus::JobPriority>> parse_worker_order(std::string_view text) {
    std::vector<salus::JobPriority> order;
    for (;;) {
        const auto comma = text.find(',');
        const auto priority = salus::job_priority_named(text.substr(0, comma));
        if (!priority || std::find(order.begin(), order.end(), *priority) != order.end()) return std::nullopt;
        order.push_back(*priority);
        if (comma == std::string_view::npos) return order;
        text.remove_prefix(comma + 1);
    }
}

// 인수 상자를 잡의 수명에 묶는다. 일찍 취소되거나 호출자의 프레임이 사라져도 잡이 보유한 캡처는 정해진 시점에 해제된다.
// 본문은 방출된 i32(ptr) 타입 그대로 부른다(상자는 void*로 넘긴다).
void spawn_job(std::int32_t scope, salus_job_body child, void* captured, salus::Position pos,
               std::int32_t priority, bool allow_ahead) {
    auto args = std::shared_ptr<Arguments>(box_of(captured));
    const auto bytes = StackTasks::pooled_jobs() ? args->capture_bytes() : 0;
    StackTasks::spawn_job(scope, [child, args = std::move(args)] {
        return child(args.get());
    }, pos, static_cast<salus::JobPriority>(priority), bytes, allow_ahead);
}

// 방출된 파일 번호를 위치로 바꾼다. 음수는 생성기가 만들지 않지만 시작 소스로 본다.
salus::Position located(std::int32_t file, std::int32_t line, std::int32_t col) {
    return {line, col, file < 0 ? 0u : static_cast<std::uint32_t>(file)};
}

// 진입 래퍼가 받은 경로 표다. 진단의 파일 번호가 표 밖이면(이전 ABI의 표 하나 포함) 시작 소스 경로를 쓴다.
struct Sources {
    const char* const* paths;
    std::int32_t count;
    std::uint32_t index(const salus::Position& pos) const {
        return pos.file < static_cast<std::uint32_t>(std::max(count, 1)) ? pos.file : 0;
    }
    const char* of(const salus::Position& pos) const {
        if (!paths || count <= 0) return "<unknown>";
        return paths[index(pos)];
    }
};

using LegacyHit = void (*)(const char*, std::int32_t, std::int32_t);
using LocatedHit = void (*)(const char*, const char*, std::int32_t, std::int32_t, std::int32_t);

// 스케줄러 관찰자다. 이전 ABI의 훅은 행·열만 받고, 위치 인식 훅은 그 위치의 파일 번호와 경로를 함께 받는다.
salus::coop::TaskHit legacy_observer(LegacyHit hit) {
    if (!hit) return {};
    return [hit](const char* point, salus::Position pos) { hit(point, pos.line, pos.column); };
}

salus::coop::TaskHit located_observer(LocatedHit hit, Sources sources) {
    if (!hit) return {};
    return [hit, sources](const char* point, salus::Position pos) {
        const auto file = sources.index(pos);
        hit(point, sources.paths[file], static_cast<std::int32_t>(file), pos.line, pos.column);
    };
}

extern "C" std::int32_t salus_coop_external_trampoline(
    void* ctx, std::uint32_t worker, std::uint64_t order) noexcept {
    return salus::coop::CpuJobPool::external_trampoline(ctx, worker, order);
}

void configure_pool_backend() noexcept {
    static std::once_flag once;
    std::call_once(once, [] {
        const char* name = salus_rt_pool_backend_name();
        if (name && std::strcmp(name, "kcenon::thread") == 0) {
            static const salus::coop::CpuJobPool::ExternalPoolOps ops{
                +[]() { return salus_rt_pool_backend_name(); },
                +[](std::int32_t w) { return salus_rt_pool_create(w); },
                +[](std::int32_t w, const std::int32_t* p, const std::int32_t* c) {
                    return salus_rt_pool_create_ordered(w, p, c);
                },
                +[](std::int32_t h, std::int32_t p, void* ctx, std::int64_t* out_id) {
                    return salus_rt_pool_submit_with_claim(h, p, &salus_coop_external_trampoline, ctx, out_id);
                },
                +[](std::int32_t h, std::int64_t jid) { return salus_rt_pool_cancel_job(h, jid); },
                +[](std::int32_t h) { return salus_rt_pool_cancel_pending(h); },
                +[](std::int32_t h) { return salus_rt_pool_peak_active(h); },
                +[](std::int32_t h) { return salus_rt_pool_claims(h); },
                +[](std::int32_t h) { return salus_rt_pool_queued_count(h); },
                +[](std::int32_t h) { return salus_rt_pool_destroy(h); },
                +[](std::int32_t h, std::int64_t jid, std::int32_t* out) {
                    return salus_rt_pool_wait(h, jid, out);
                },
            };
            salus::coop::CpuJobPool::set_external_backend(&ops);
        }
    });
}

// 세 진입 래퍼(기본, 선택한 스케줄 경로, 재생 지문)의 공통 구현이다. 진단은 그 위치의 파일 경로로 보고한다.
// recording은 이 판의 생성 모듈이 넣은 빌드 틀이다. 비어 있으면(이전에 방출한 모듈) --record를 모르는 옵션으로 본다.
int run_tasks(int argc, const char* const* argv, std::int32_t (*entry)(), Sources sources, std::int32_t line,
              std::int32_t col, std::int32_t order, std::int32_t trace, salus::coop::TaskHit observe,
              void (*result)(std::int32_t), const char* default_path, const char* fingerprint_text,
              std::string_view recording = {}, bool checked = false,
              const salus::native::TaskRecordHooks* hooks = nullptr) {
    configure_pool_backend();
    const CoroEntry coro_entry = std::exchange(g_coro_entry, {});
    const bool hit = static_cast<bool>(observe);
    const bool recordable = hooks != nullptr && !recording.empty();
    salus::RunOptions options;
    options.child_first = order == 1;
    options.newest_first = order == 2;
    options.task_trace = trace ? &std::cerr : nullptr;
    const char* path = default_path;
    const char* input_file = nullptr;
    const char* record = nullptr;
    bool order_set = false, path_given = false, embed = false;
    std::optional<unsigned> worker_override;
    bool workers_auto = false;
    const unsigned automatic_workers = std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--input" && !input_file && i + 1 < argc) input_file = argv[++i];
        else if (arg == "--schedule-path" && !order_set && i + 1 < argc) {
            path = argv[++i];
            order_set = path_given = true;
        } else if (recordable && arg == "--record" && !record && i + 1 < argc) {
            record = argv[++i];
        } else if (recordable && arg == "--embed-input" && !embed) {
            embed = true;
        } else if (arg == "--schedule" && !order_set && i + 1 < argc && salus::select_schedule(argv[++i], options)) {
            path = nullptr;
            order_set = true;
        } else if (arg == "--job-stats" && !options.job_stats) {
            options.job_stats = &std::cerr;
        } else if (arg == "--job-worker-order" && i + 1 < argc) {
            auto order = parse_worker_order(argv[++i]);
            if (!order || options.worker_priorities.size() >= salus::coop::CpuJobPool::max_workers) {
                std::cerr << "salus: --job-worker-order expects distinct High, Normal or Low grades separated by commas, for up to 64 workers\n";
                return 2;
            }
            options.worker_priorities.push_back(std::move(*order));
        } else if (arg == "--job-workers" && !worker_override && i + 1 < argc) {
            const std::string_view text = argv[++i];
            unsigned count = automatic_workers;
            workers_auto = text == "auto";
            if (!workers_auto) {
                const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), count);
                if (error != std::errc{} || end != text.data() + text.size() || count > salus::coop::CpuJobPool::max_workers) {
                    std::cerr << "salus: --job-workers expects auto or an integer from 0 to 64\n";
                    return 2;
                }
            }
            worker_override = count;
        } else if (arg == "--") {
            std::vector<std::string> program_args;
            for (int k = i + 1; k < argc; ++k) program_args.emplace_back(argv[k] ? argv[k] : "");
            salus::live_io::set_program_args(std::move(program_args));
            break;
        } else {
            std::cerr << "usage: " << argv[0] << " [--schedule ORDER | --schedule-path TOKEN] [--input FILE]"
                      << " [--job-workers auto|0..64] [--job-worker-order GRADE[,GRADE] ...] [--job-stats]";
            if (recordable) std::cerr << " [--record SESSION.salrec [--embed-input]]";
            std::cerr << '\n';
            return 2;
        }
    }
    if (embed && !record) {
        std::cerr << "salus: --embed-input requires --record\n";
        return 2;
    }
    // 기록은 salus run --record와 같이 선택할 수 있는 이름 있는 스케줄의 일반 실행이다. 빌드나 실행에서 고정한
    // 스케줄 경로·재생 지문과는 함께 쓰지 않는다(그 실행은 이미 탐색 보고서가 재현한다).
    if (record && (path_given || default_path || fingerprint_text)) {
        std::cerr << "salus: --record requires an ordinary run with an optional named schedule\n";
        return 2;
    }
    const bool reference_trace = path || fingerprint_text || hit;
    options.job_workers = worker_override.value_or(reference_trace ? 0u : automatic_workers);
    if (!options.worker_priorities.empty()) {
        const auto workers = static_cast<unsigned>(options.worker_priorities.size());
        if (worker_override && !workers_auto && *worker_override != workers) {
            std::cerr << "salus: --job-workers must match the number of --job-worker-order lists\n";
            return 2;
        }
        options.job_workers = workers;
    }
    if (hit && options.job_workers > 0) {
        std::cerr << "salus: MIR hit traces require the reference executor (--job-workers 0)\n";
        return 2;
    }
    // 프로그램 효과보다 먼저 입력을 열고 목적지·키를 준비한다. 기록은 실제 워커 수(0·자동·지정)로 실행한 그대로다.
    struct TaskSessionGuard {
        const salus::native::TaskRecordHooks* hooks = nullptr;
        void* handle = nullptr;
        ~TaskSessionGuard() {
            if (handle && hooks && hooks->close) hooks->close(handle);
        }
        explicit operator bool() const noexcept { return handle != nullptr; }
    } session;
    if (record) {
        std::istream* recorded_input = nullptr;
        salus::coop::ScheduleTape* recorded_tape = nullptr;
        std::string open_error;
        session.hooks = hooks;
        session.handle = hooks->open(recording, record, embed, input_file, sources.paths, sources.count,
                                     options.child_first, options.newest_first, &recorded_input, &recorded_tape,
                                     &open_error);
        if (!session) {
            std::cerr << "salus: " << open_error << '\n';
            return 2;
        }
        options.input = recorded_input;
        options.tape = recorded_tape;
    }
    try {
        std::optional<salus::coop::ScheduleRun> choices;
        std::istringstream fixed;
        std::ifstream input;
        if (path) {
            auto parsed = salus::coop::parse_schedule_path(path);
            if (!parsed) { std::cerr << "salus: invalid schedule path\n"; return 2; }
            options.choices = &choices.emplace(std::move(*parsed));
            options.input = &fixed;
        }
        if (input_file && !session) {
            std::error_code ec;
            input.open(input_file, std::ios::binary);
            if (!input || std::filesystem::is_directory(input_file, ec)) {
                std::cerr << "salus: cannot read program input file\n";
                return 2;
            }
            options.input = &input;
        }
        if (fingerprint_text) {
            const auto expected = salus::replay::Fingerprint::parse(fingerprint_text);
            if (!expected) { std::cerr << "salus: invalid replay fingerprint\n"; return 2; }
            // 다른 프로세스가 fixture를 다시 쓰더라도 검사한 바로 그 바이트로 실행한다.
            auto bytes = input_file ? salus::read_bytes(input) : std::optional<std::string>("");
            if (!bytes) { std::cerr << "salus: cannot read program input file\n"; return 2; }
            if (salus::replay::input_digest(expected->source, *bytes) != expected->input) {
                std::cerr << "salus: replay input has changed\n";
                return 2;
            }
            fixed.str(std::move(*bytes));
            options.input = &fixed;
        }
        int value;
        try {
            value = coro_entry.poll
                ? CoroTasks::run(options, std::move(observe), {line, col}, coro_entry.new_fn, coro_entry.poll,
                                 coro_entry.result_fn)
                : StackTasks::run(options, std::move(observe), {line, col}, entry);
        } catch (const salus::native::Panic&) {
            if (choices) choices->finish();
            throw;
        }
        if (result) result(value);
        if (session && !hooks->on_result(session.handle, value)) return 2;
        return checked ? value : 0;
    } catch (const salus::coop::ScheduleMismatch& mismatch) {
        std::cerr << "salus: " << mismatch.what() << '\n';
        return 2;
    } catch (const salus::native::Panic& panic) {
        // 기록은 원래 진단보다 먼저 게시한다. 게시하지 못하면 salus run --record와 같이 종료 코드 2다.
        if (session && !hooks->on_panic_source(session.handle, panic.source, panic.pos.line, panic.pos.column)) return 2;
        salus_report_error(panic.source, panic.pos.line, panic.pos.column, panic.message.c_str());
    } catch (const salus::Diagnostic& diagnostic) {
        if (session && diagnostic.code != "E_RUNTIME") hooks->on_discard(session.handle);
        if (session &&
            !hooks->on_panic_pos(session.handle, diagnostic.pos.line, diagnostic.pos.column, sources.index(diagnostic.pos)))
            return 2;
        salus_report_error(sources.of(diagnostic.pos), diagnostic.pos.line, diagnostic.pos.column, diagnostic.message.c_str());
    } catch (const std::exception& error) {
        if (session) hooks->on_discard(session.handle); // 호스트의 실패는 기준 실행기가 재현하지 않는다.
        std::cerr << "salus: runtime error: " << error.what() << '\n';
    }
    if (session) hooks->on_note(session.handle);
    return 1;
}


struct CoroSuperviseState {
    std::int32_t max_restarts = 0;
    std::int32_t within_ticks = 0;
    void* (*build)(void*) = nullptr;
    salus::coop::CoroPollFn poll = nullptr;
    std::shared_ptr<Arguments> args;
    salus_failure_notify on_failure = nullptr;
    std::deque<std::int32_t> failures;
    std::int32_t attempt = 0;
    void* child_frame = nullptr;

    ~CoroSuperviseState() {
        if (child_frame) {
            std::free(child_frame);
            child_frame = nullptr;
        }
    }
};

} // namespace

namespace salus::native {

int run_tasks_entry(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                    std::int32_t count, std::int32_t line, std::int32_t col, std::int32_t order, std::int32_t trace,
                    LegacyTaskHit hit, LocatedTaskHit located, void (*result)(std::int32_t),
                    const char* default_path, const char* fingerprint_text, std::string_view recording, bool checked,
                    const TaskRecordHooks* hooks) {
    const Sources table{sources, count};
    return run_tasks(argc, argv, entry, table, line, col, order, trace,
                     located ? located_observer(located, table) : legacy_observer(hit), result, default_path,
                     fingerprint_text, recording, checked, hooks);
}

} // namespace salus::native

extern "C" {

void* salus_coro_alloc(std::int64_t bytes) {
    const std::size_t size = bytes > 0 ? static_cast<std::size_t>(bytes) : 1u;
    void* mem = std::calloc(1, size);
    if (!mem) throw std::bad_alloc();
    return mem;
}

void salus_coro_free(void* frame) { std::free(frame); }

void salus_coro_free_with(void* ptr, void (*free_fn)(void*)) {
    if (ptr && free_fn) free_fn(ptr);
}

void salus_coro_register_entry(salus::coop::CoroEntryNewFn entry_new, salus::coop::CoroPollFn entry_poll,
                               salus::coop::CoroEntryResultFn entry_result) {
    g_coro_entry = {entry_new, entry_poll, entry_result};
}

std::int32_t salus_coro_take_reply(void* cx) {
    try {
        return CoroTasks::take_reply(cx);
    } catch (const salus::live_io::Error& error) {
        const char* source = nullptr;
        std::int32_t line = 0;
        std::int32_t col = 0;
        CoroTasks::last_live_io_site(cx, source, line, col);
        salus_raise(source ? source : "", line, col, error.what());
    } catch (const std::bad_alloc&) {
        const char* source = nullptr;
        std::int32_t line = 0;
        std::int32_t col = 0;
        CoroTasks::last_live_io_site(cx, source, line, col);
        salus_raise(source ? source : "", line, col, "binary I/O allocation failed");
    }
}

void salus_coro_req_send(void* cx, std::int32_t channel, std::int32_t value,
                         std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_send(cx, channel, value, located(file, line, col));
}

void salus_coro_req_recv(void* cx, std::int32_t channel,
                         std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_recv(cx, channel, located(file, line, col));
}

void salus_coro_req_send_box(void* cx, std::int32_t channel, void* raw_box,
                             std::int32_t file, std::int32_t line, std::int32_t col) {
    std::unique_ptr<ChannelBoxHolder> holder(static_cast<ChannelBoxHolder*>(raw_box));
    CoroTasks::req_send_payload(cx, channel, salus::coop::ChannelPayload{0, std::move(holder->ptr)},
                                located(file, line, col));
}

void salus_coro_req_recv_box(void* cx, std::int32_t channel,
                             std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_recv_payload(cx, channel, located(file, line, col));
}

void* salus_coro_take_box(void* cx) {
    auto p = CoroTasks::take_payload(cx);
    return new ChannelBoxHolder{std::static_pointer_cast<NativeChannelBox>(std::move(p.boxed))};
}

void salus_coro_req_join(void* cx, std::int32_t scope,
                         std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_join(cx, scope, located(file, line, col));
}

void salus_coro_req_close(void* cx, std::int32_t scope,
                          std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_close(cx, scope, located(file, line, col));
}

void salus_coro_req_spawn(void* cx, std::int32_t scope, void* (*build)(void*), salus::coop::CoroPollFn poll,
                          void* captured, std::int32_t file, std::int32_t line, std::int32_t col) {
    auto args = std::shared_ptr<Arguments>(box_of(captured));
    CoroTasks::req_spawn(
        cx, scope, [build, args = std::move(args)]() -> void* { return build(args.get()); }, poll,
        located(file, line, col));
}

void salus_coro_req_spawn_job(void* cx, std::int32_t scope, void* (*build)(void*), salus::coop::CoroPollFn poll,
                              salus_job_body sync_fn, void* captured, std::int32_t allow_ahead,
                              std::int32_t priority, std::int32_t file, std::int32_t line, std::int32_t col) {
    auto args = std::shared_ptr<Arguments>(box_of(captured));
    const auto bytes = StackTasks::pooled_jobs() ? args->capture_bytes() : 0;
    CoroTasks::req_spawn_job(
        cx, scope,
        [build, args]() -> void* { return build(args.get()); },
        poll,
        [sync_fn, args]() -> int { return sync_fn(args.get()); },
        static_cast<salus::JobPriority>(priority), bytes, allow_ahead != 0, located(file, line, col));
}

void salus_coro_req_next_job(void* cx, std::int32_t scope,
                             std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_next_job(cx, scope, located(file, line, col));
}

void salus_coro_req_sleep(void* cx, std::int32_t tick,
                          std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_sleep(cx, tick, located(file, line, col));
}

void salus_coro_req_load(void* cx, std::int32_t cell,
                         std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_load(cx, cell, located(file, line, col));
}

void salus_coro_req_store(void* cx, std::int32_t cell, std::int32_t value,
                          std::int32_t file, std::int32_t line, std::int32_t col) {
    CoroTasks::req_store(cx, cell, value, located(file, line, col));
}

void salus_coro_req_live_io(void* cx, std::int32_t op, std::int32_t a, std::int32_t b, std::int32_t c,
                            std::int32_t d, Object* first, Object* second, const Text* text,
                            const Text* extra_text, void* output, const char* source, std::int32_t line,
                            std::int32_t column) {
    const auto operation = static_cast<salus::live_io::Op>(op);
    if (salus::live_io::may_block(operation)) std::cout.flush();
    std::string input(text && text->size > 0 ? std::string_view(text->bytes, static_cast<std::size_t>(text->size))
                                             : std::string_view{});
    std::string extra(extra_text && extra_text->size > 0
                          ? std::string_view(extra_text->bytes, static_cast<std::size_t>(extra_text->size))
                          : std::string_view{});
    CoroTasks::req_live_io(
        cx, operation, {a, b, c, d},
        {first ? first->resource.get() : nullptr, second ? second->resource.get() : nullptr},
        std::move(input), std::move(extra), source, line, column,
        [output, line, column](salus::live_io::Result res) -> std::int32_t {
            if (res.resource) {
                auto object = std::make_unique<Object>();
                object->created = {line, column};
                object->resource = std::move(res.resource);
                *static_cast<Object**>(output) = object.release();
            } else if (res.text) {
                *static_cast<Text**>(output) = salus::native::make_text(std::move(*res.text));
            } else if (res.has_i64 && output) {
                *static_cast<std::int64_t*>(output) = res.integer64;
            }
            return res.integer;
        });
}

void* salus_coro_supervise_new(std::int32_t max_restarts, std::int32_t within_ticks, void* (*build)(void*),
                               salus::coop::CoroPollFn poll, void* captured, salus_failure_notify on_failure,
                               std::int32_t file, std::int32_t line, std::int32_t col) {
    auto args = std::shared_ptr<Arguments>(box_of(captured));
    const salus::Position pos = located(file, line, col);
    if (max_restarts < 0)
        throw salus::Diagnostic{pos, "E_RUNTIME", "supervisor max_restarts must be non-negative"};
    if (within_ticks < 0)
        throw salus::Diagnostic{pos, "E_RUNTIME", "supervisor within_ticks must be non-negative"};
    auto sup = std::make_unique<CoroSuperviseState>();
    sup->max_restarts = max_restarts;
    sup->within_ticks = within_ticks;
    sup->build = build;
    sup->poll = poll;
    sup->args = std::move(args);
    sup->on_failure = on_failure;
    return sup.release();
}

std::int32_t salus_coro_supervise_poll(void* raw_sup, void* cx, std::int32_t* out_ok) {
    auto* sup = static_cast<CoroSuperviseState*>(raw_sup);
    for (;;) {
        if (!sup->child_frame) {
            ++sup->attempt;
            sup->child_frame = sup->build(sup->args.get());
        }
        bool failed = false;
        struct NotifierReset {
            ~NotifierReset() { salus_set_panic_notifier(nullptr, 0); }
        } reset;
        salus_set_panic_notifier(sup->on_failure, sup->attempt);
        try {
            const std::int32_t st = sup->poll(sup->child_frame, cx);
            if (st != 0) return 1;
        } catch (const salus::native::Panic&) {
            if (CoroTasks::is_aborting(cx)) throw;
            failed = true;
        }
        std::free(sup->child_frame);
        sup->child_frame = nullptr;
        if (!failed) {
            *out_ok = 1;
            return 0;
        }
        const std::int32_t now = CoroTasks::now(cx);
        sup->failures.push_back(now);
        while (!sup->failures.empty() && (now - sup->failures.front()) > sup->within_ticks) {
            sup->failures.pop_front();
        }
        if (sup->max_restarts == 0 || static_cast<std::int32_t>(sup->failures.size()) > sup->max_restarts) {
            *out_ok = 0;
            return 0;
        }
    }
}

void salus_coro_supervise_free(void* raw_sup) {
    delete static_cast<CoroSuperviseState*>(raw_sup);
}

void* salus_args_new(std::int32_t count) { return new Arguments(count); }

void* salus_args_cell(void* box, std::int32_t index) { return &box_of(box)->entries.at(index).value; }

// 배열의 참조를 인수 상자에 보관한다. 워커가 나중에 입력을 읽더라도 호출자 쪽 배열 수명에 의존하지 않게 한다.
void salus_args_keep_array(void* box, std::int32_t index, Array* array) {
    auto& arg = box_of(box)->entries.at(index);
    arg.value.child = array;
    arg.retained = Retained::SharedArray;
    salus_array_retain(array);
}

void salus_args_keep_text(void* box, std::int32_t index, Text* text) {
    auto& arg = box_of(box)->entries.at(index);
    arg.value.text = text;
    arg.retained = Retained::SharedText;
    salus_text_retain(text);
}

void salus_args_keep_owned(void* box, std::int32_t index, Object* object) {
    auto& arg = box_of(box)->entries.at(index);
    arg.value.child = object;
    arg.retained = Retained::Owned;
}

void* salus_chan_box_new(std::int32_t kind) {
    auto ptr = std::make_shared<NativeChannelBox>();
    ptr->kind = static_cast<OwnedChild>(kind);
    return new ChannelBoxHolder{std::move(ptr)};
}

void* salus_chan_box_cell(void* raw_box) {
    return &static_cast<ChannelBoxHolder*>(raw_box)->ptr->cell;
}

void salus_chan_box_take(void* raw_box) {
    std::unique_ptr<ChannelBoxHolder> holder(static_cast<ChannelBoxHolder*>(raw_box));
    if (holder && holder->ptr) holder->ptr->kind = OwnedChild::Scalar;
}

// `_at` 진입점은 다중 파일 프로그램의 위치를 (파일, 행, 열)로 받는다. 파일 번호는 진입 래퍼
// salus_tasks_main_sources가 받은 경로 표의 색인이다. 이름에 `_at`이 없는 진입점은 이전에 방출된
// LLVM 모듈의 ABI이며, 시작 소스(파일 0)의 위치로 같은 구현을 부른다.
// 본문은 방출된 void(ptr), i32(ptr) 타입 그대로 부른다. 상자는 태스크·잡이 해제될 때 함께 해제된다.
void salus_task_spawn_at(std::int32_t scope, salus_task_body child, void* captured,
                         std::int32_t file, std::int32_t line, std::int32_t col) {
    StackTasks::spawn(scope, [child, args = std::shared_ptr<Arguments>(box_of(captured))] {
        child(args.get());
        return 0;
    }, located(file, line, col));
}

std::int32_t salus_task_supervise_at(std::int32_t max_restarts, std::int32_t within_ticks, salus_task_body child,
                                     void* captured, salus_failure_notify on_failure, std::int32_t file,
                                     std::int32_t line, std::int32_t col) {
    const auto args = std::shared_ptr<Arguments>(box_of(captured));
    const salus::Position pos = located(file, line, col);
    if (max_restarts < 0)
        throw salus::Diagnostic{pos, "E_RUNTIME", "supervisor max_restarts must be non-negative"};
    if (within_ticks < 0)
        throw salus::Diagnostic{pos, "E_RUNTIME", "supervisor within_ticks must be non-negative"};
    std::deque<std::int32_t> failures;
    std::int32_t attempt = 0;
    while (true) {
        ++attempt;
        bool failed = false;
        salus_set_panic_notifier(on_failure, attempt);
        try {
            child(args.get());
        } catch (const salus::native::Panic&) {
            failed = true;
        }
        salus_set_panic_notifier(nullptr, 0);
        if (!failed) return 1;
        const std::int32_t now = StackTasks::now();
        failures.push_back(now);
        while (!failures.empty() && (now - failures.front()) > within_ticks) failures.pop_front();
        if (max_restarts == 0 || static_cast<std::int32_t>(failures.size()) > max_restarts) return 0;
    }
}

void salus_job_spawn_at(std::int32_t scope, salus_job_body child, void* captured,
                        std::int32_t file, std::int32_t line, std::int32_t col, std::int32_t priority) {
    spawn_job(scope, child, captured, located(file, line, col), priority, false);
}

void salus_job_spawn_ahead_at(std::int32_t scope, salus_job_body child, void* captured,
                              std::int32_t file, std::int32_t line, std::int32_t col, std::int32_t priority) {
    spawn_job(scope, child, captured, located(file, line, col), priority, true);
}

void salus_job_poll() { salus::coop::poll_pool_job(); }

std::int32_t salus_job_next_at(std::int32_t scope, std::int32_t file, std::int32_t line, std::int32_t col) {
    return StackTasks::next_job(scope, located(file, line, col));
}

std::int32_t salus_scope_open_at(std::int32_t file, std::int32_t line, std::int32_t col) {
    return StackTasks::open(located(file, line, col));
}

std::int32_t salus_timed_open_at(std::int32_t tick, std::int32_t file, std::int32_t line, std::int32_t col) {
    return StackTasks::timed_open(tick, located(file, line, col));
}

std::int32_t salus_scope_close_at(std::int32_t scope, std::int32_t file, std::int32_t line, std::int32_t col) {
    return StackTasks::close(scope, located(file, line, col));
}

std::int32_t salus_scope_expired(std::int32_t scope) { return StackTasks::expired(scope); }
std::int32_t salus_task_cancelled() { return StackTasks::cancelled(); }

// 시계 읽기는 실패하지 않으므로 위치를 쓰지 않는다. 다른 연산과 같은 모양으로 받는다.
std::int32_t salus_clock_now_at(std::int32_t, std::int32_t, std::int32_t) { return StackTasks::now(); }

void salus_sleep_until_at(std::int32_t tick, std::int32_t file, std::int32_t line, std::int32_t col) {
    StackTasks::sleep_until(tick, located(file, line, col));
}

std::int32_t salus_atomic_new_at(std::int32_t value, std::int32_t file, std::int32_t line, std::int32_t col) {
    return StackTasks::atomic(value, located(file, line, col));
}

std::int32_t salus_atomic_load_at(std::int32_t cell, std::int32_t file, std::int32_t line, std::int32_t col) {
    return StackTasks::load(cell, located(file, line, col));
}

void salus_atomic_store_at(std::int32_t cell, std::int32_t value, std::int32_t file, std::int32_t line,
                           std::int32_t col) {
    StackTasks::store(cell, value, located(file, line, col));
}

void salus_scope_join_at(std::int32_t scope, std::int32_t file, std::int32_t line, std::int32_t col) {
    StackTasks::join(scope, located(file, line, col));
}

std::int32_t salus_channel_new_at(std::int32_t capacity, std::int32_t file, std::int32_t line, std::int32_t col) {
    return StackTasks::channel(capacity, located(file, line, col));
}

void salus_channel_send_at(std::int32_t channel, std::int32_t value, std::int32_t file, std::int32_t line,
                           std::int32_t col) {
    StackTasks::send(channel, value, located(file, line, col));
}

std::int32_t salus_channel_receive_at(std::int32_t channel, std::int32_t file, std::int32_t line, std::int32_t col) {
    return StackTasks::receive(channel, located(file, line, col));
}

void salus_channel_send_box_at(std::int32_t channel, void* raw_box, std::int32_t file, std::int32_t line,
                               std::int32_t col) {
    std::unique_ptr<ChannelBoxHolder> holder(static_cast<ChannelBoxHolder*>(raw_box));
    StackTasks::send_payload(channel, salus::coop::ChannelPayload{0, std::move(holder->ptr)},
                             located(file, line, col));
}

void* salus_channel_recv_box_at(std::int32_t channel, std::int32_t file, std::int32_t line, std::int32_t col) {
    auto p = StackTasks::receive_payload(channel, located(file, line, col));
    return new ChannelBoxHolder{std::static_pointer_cast<NativeChannelBox>(std::move(p.boxed))};
}

void salus_channel_send_box(std::int32_t channel, void* box, std::int32_t line, std::int32_t col) {
    salus_channel_send_box_at(channel, box, 0, line, col);
}

void* salus_channel_recv_box(std::int32_t channel, std::int32_t line, std::int32_t col) {
    return salus_channel_recv_box_at(channel, 0, line, col);
}

// ---- 단일 파일 ABI: 이전에 방출된 LLVM 모듈과 단일 파일 프로그램이 쓰는 행·열 진입점 ----

void salus_task_spawn(std::int32_t scope, salus_task_body child, void* captured,
                      std::int32_t line, std::int32_t col) {
    salus_task_spawn_at(scope, child, captured, 0, line, col);
}

void salus_job_spawn(std::int32_t scope, salus_job_body child, void* captured,
                     std::int32_t line, std::int32_t col, std::int32_t priority) {
    salus_job_spawn_at(scope, child, captured, 0, line, col, priority);
}

void salus_job_spawn_ahead(std::int32_t scope, salus_job_body child, void* captured,
                           std::int32_t line, std::int32_t col, std::int32_t priority) {
    salus_job_spawn_ahead_at(scope, child, captured, 0, line, col, priority);
}

std::int32_t salus_job_next(std::int32_t scope, std::int32_t line, std::int32_t col) {
    return salus_job_next_at(scope, 0, line, col);
}

salus::native::Text* salus_read_line() {
    // 입력을 기다리며 블록하기 전에 대기 중인 프롬프트를 표시한다.
    std::cout.flush();
    std::string line;
    if (!salus::read_text_line(StackTasks::input(), line)) return nullptr;
    return salus::native::make_text(std::move(line));
}

std::int32_t salus_scope_open(std::int32_t line, std::int32_t col) { return salus_scope_open_at(0, line, col); }

std::int32_t salus_timed_open(std::int32_t tick, std::int32_t line, std::int32_t col) {
    return salus_timed_open_at(tick, 0, line, col);
}

std::int32_t salus_scope_close(std::int32_t scope, std::int32_t line, std::int32_t col) {
    return salus_scope_close_at(scope, 0, line, col);
}

std::int32_t salus_clock_now(std::int32_t line, std::int32_t col) { return salus_clock_now_at(0, line, col); }

void salus_sleep_until(std::int32_t tick, std::int32_t line, std::int32_t col) {
    salus_sleep_until_at(tick, 0, line, col);
}

std::int32_t salus_atomic_new(std::int32_t value, std::int32_t line, std::int32_t col) {
    return salus_atomic_new_at(value, 0, line, col);
}

std::int32_t salus_atomic_load(std::int32_t cell, std::int32_t line, std::int32_t col) {
    return salus_atomic_load_at(cell, 0, line, col);
}

void salus_atomic_store(std::int32_t cell, std::int32_t value, std::int32_t line, std::int32_t col) {
    salus_atomic_store_at(cell, value, 0, line, col);
}

void salus_scope_join(std::int32_t scope, std::int32_t line, std::int32_t col) {
    salus_scope_join_at(scope, 0, line, col);
}

std::int32_t salus_channel_new(std::int32_t capacity, std::int32_t line, std::int32_t col) {
    return salus_channel_new_at(capacity, 0, line, col);
}

void salus_channel_send(std::int32_t channel, std::int32_t value, std::int32_t line, std::int32_t col) {
    salus_channel_send_at(channel, value, 0, line, col);
}

std::int32_t salus_channel_receive(std::int32_t channel, std::int32_t line, std::int32_t col) {
    return salus_channel_receive_at(channel, 0, line, col);
}

// 다중 파일 프로그램의 진입 래퍼다. sources는 연결 순서의 경로 표이며(0번이 시작 소스), 실행 파일에 문자열로
// 들어 있으므로 실행할 때 소스를 다시 읽지 않는다. default_path와 fingerprint_text는 없으면 null이다.
int salus_tasks_main_sources(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                             std::int32_t count, std::int32_t line, std::int32_t col, std::int32_t order,
                             std::int32_t trace, void (*hit)(const char*, std::int32_t, std::int32_t),
                             void (*result)(std::int32_t), const char* default_path, const char* fingerprint_text) {
    return run_tasks(argc, argv, entry, {sources, count}, line, col, order, trace, legacy_observer(hit), result,
                     default_path, fingerprint_text);
}

// --trace-mir로 방출한 다중 파일 프로그램의 진입 래퍼다. salus_tasks_main_sources와 인수가 같고, 적중 훅만
// salus_hit_at 모양(지점, 경로, 파일 번호, 행, 열)이다. 경로는 sources 표의 항목을 그대로 넘긴다.
int salus_tasks_main_located(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                             std::int32_t count, std::int32_t line, std::int32_t col, std::int32_t order,
                             std::int32_t trace, LocatedHit hit, void (*result)(std::int32_t),
                             const char* default_path, const char* fingerprint_text) {
    const Sources table{sources, count};
    return run_tasks(argc, argv, entry, table, line, col, order, trace, located_observer(hit, table), result,
                     default_path, fingerprint_text);
}

extern "C" void salus_release_harden();

int salus_tasks_main_result(int argc, const char* const* argv, std::int32_t (*entry)(),
                              const char* const* sources, std::int32_t count, std::int32_t line,
                              std::int32_t col, std::int32_t order, std::int32_t trace, LegacyHit hit,
                              LocatedHit located, void (*result)(std::int32_t), const char* default_path,
                              const char* fingerprint_text) {
    return salus::native::run_tasks_entry(argc, argv, entry, sources, count, line, col, order, trace, hit, located,
                                          result, default_path, fingerprint_text, {}, true, nullptr);
}

int salus_tasks_main_result_release(int argc, const char* const* argv, std::int32_t (*entry)(),
                                      const char* const* sources, std::int32_t count, std::int32_t line,
                                      std::int32_t col, std::int32_t order, std::int32_t trace, LegacyHit hit,
                                      LocatedHit located, void (*result)(std::int32_t), const char* default_path,
                                      const char* fingerprint_text) {
    salus_release_harden();
    return salus::native::run_tasks_entry(argc, argv, entry, sources, count, line, col, order, trace, hit, located,
                                          result, default_path, fingerprint_text, {}, true, nullptr);
}

// 이전에 방출된 LLVM 모듈과 단일 파일 프로그램이 사용하는 진입 ABI를 보존한다.
int salus_tasks_main_pinned(int argc, const char* const* argv, std::int32_t (*entry)(), const char* source,
                     std::int32_t line, std::int32_t col, std::int32_t order, std::int32_t trace,
                     void (*hit)(const char*, std::int32_t, std::int32_t), void (*result)(std::int32_t),
                     const char* default_path, const char* fingerprint_text) {
    return salus_tasks_main_sources(argc, argv, entry, &source, 1, line, col, order, trace, hit, result,
                                    default_path, fingerprint_text);
}

int salus_tasks_main_path(int argc, const char* const* argv, std::int32_t (*entry)(), const char* source,
                     std::int32_t line, std::int32_t col, std::int32_t order, std::int32_t trace,
                     void (*hit)(const char*, std::int32_t, std::int32_t), void (*result)(std::int32_t),
                     const char* default_path) {
    return salus_tasks_main_pinned(argc, argv, entry, source, line, col, order, trace, hit, result, default_path, nullptr);
}

int salus_tasks_main(int argc, const char* const* argv, std::int32_t (*entry)(), const char* source,
                     std::int32_t line, std::int32_t col, std::int32_t order, std::int32_t trace,
                     void (*hit)(const char*, std::int32_t, std::int32_t), void (*result)(std::int32_t)) {
    return salus_tasks_main_path(argc, argv, entry, source, line, col, order, trace, hit, result, nullptr);
}

} // extern "C"
