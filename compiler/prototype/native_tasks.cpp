#include "native_cell.hpp"
#include "cpu_job_pool.hpp"
#include "native_error.hpp"
#include "replay_fingerprint.hpp"
#include "scalar_io.hpp"
#include "task_runtime.hpp"
#include "schedule_path.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using salus::coop::StackTasks;
using salus::native::Array;
using salus::native::Text;

enum class Retained { None, SharedArray, SharedText };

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
        }
    }
    std::size_t capture_bytes() const {
        auto bytes = salus::native::add_capture_bytes(sizeof(Arguments), entries.size() * sizeof(Argument));
        for (const auto& arg : entries) {
            if (arg.retained == Retained::SharedArray)
                bytes = salus::native::add_capture_bytes(bytes, salus::native::capture_bytes(static_cast<Array*>(arg.value.handle())));
            if (arg.retained == Retained::SharedText)
                bytes = salus::native::add_capture_bytes(bytes, salus::native::capture_bytes(static_cast<Text*>(arg.value.handle())));
        }
        return bytes;
    }
    std::vector<Argument> entries;
};

using JobBody = std::int32_t (*)(Arguments*);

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
void spawn_job(std::int32_t scope, JobBody child, Arguments* captured, salus::Position pos,
               std::int32_t priority, bool allow_ahead) {
    auto args = std::shared_ptr<Arguments>(captured);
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
    const char* of(const salus::Position& pos) const { return paths[index(pos)]; }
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

// 세 진입 래퍼(기본, 선택한 스케줄 경로, 재생 지문)의 공통 구현이다. 진단은 그 위치의 파일 경로로 보고한다.
int run_tasks(int argc, const char* const* argv, std::int32_t (*entry)(), Sources sources, std::int32_t line,
              std::int32_t col, std::int32_t order, std::int32_t trace, salus::coop::TaskHit observe,
              void (*result)(std::int32_t), const char* default_path, const char* fingerprint_text) {
    const bool hit = static_cast<bool>(observe);
    salus::RunOptions options;
    options.child_first = order == 1;
    options.newest_first = order == 2;
    options.task_trace = trace ? &std::cerr : nullptr;
    const char* path = default_path;
    const char* input_file = nullptr;
    bool order_set = false;
    std::optional<unsigned> worker_override;
    bool workers_auto = false;
    const unsigned automatic_workers = std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--input" && !input_file && i + 1 < argc) input_file = argv[++i];
        else if (arg == "--schedule-path" && !order_set && i + 1 < argc) {
            path = argv[++i];
            order_set = true;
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
        } else {
            std::cerr << "usage: " << argv[0] << " [--schedule ORDER | --schedule-path TOKEN] [--input FILE]"
                      << " [--job-workers auto|0..64] [--job-worker-order GRADE[,GRADE] ...] [--job-stats]\n";
            return 2;
        }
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
        if (input_file) {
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
            value = StackTasks::run(options, std::move(observe), {line, col}, entry);
        } catch (const salus::native::Panic&) {
            if (choices) choices->finish();
            throw;
        }
        if (result) result(value);
        return 0;
    } catch (const salus::coop::ScheduleMismatch& mismatch) {
        std::cerr << "salus: " << mismatch.what() << '\n';
        return 2;
    } catch (const salus::native::Panic& panic) {
        salus_report_error(panic.source, panic.pos.line, panic.pos.column, panic.message.c_str());
    } catch (const salus::Diagnostic& diagnostic) {
        salus_report_error(sources.of(diagnostic.pos), diagnostic.pos.line, diagnostic.pos.column, diagnostic.message.c_str());
    } catch (const std::exception& error) {
        std::cerr << "salus: runtime error: " << error.what() << '\n';
    }
    return 1;
}


} // namespace

extern "C" {

Arguments* salus_args_new(std::int32_t count) { return new Arguments(count); }

void* salus_args_cell(Arguments* box, std::int32_t index) { return &box->entries.at(index).value; }

// 배열의 참조를 인수 상자에 보관한다. 워커가 나중에 입력을 읽더라도 호출자 쪽 배열 수명에 의존하지 않게 한다.
void salus_args_keep_array(Arguments* box, std::int32_t index, Array* array) {
    auto& arg = box->entries.at(index);
    arg.value.child = array;
    arg.retained = Retained::SharedArray;
    salus_array_retain(array);
}

void salus_args_keep_text(Arguments* box, std::int32_t index, Text* text) {
    auto& arg = box->entries.at(index);
    arg.value.text = text;
    arg.retained = Retained::SharedText;
    salus_text_retain(text);
}

// `_at` 진입점은 다중 파일 프로그램의 위치를 (파일, 행, 열)로 받는다. 파일 번호는 진입 래퍼
// salus_tasks_main_sources가 받은 경로 표의 색인이다. 이름에 `_at`이 없는 진입점은 이전에 방출된
// LLVM 모듈의 ABI이며, 시작 소스(파일 0)의 위치로 같은 구현을 부른다.
void salus_task_spawn_at(std::int32_t scope, void (*child)(Arguments*), Arguments* captured,
                         std::int32_t file, std::int32_t line, std::int32_t col) {
    StackTasks::spawn(scope, [child, args = std::shared_ptr<Arguments>(captured)] {
        child(args.get());
        return 0;
    }, located(file, line, col));
}

void salus_job_spawn_at(std::int32_t scope, JobBody child, Arguments* captured,
                        std::int32_t file, std::int32_t line, std::int32_t col, std::int32_t priority) {
    spawn_job(scope, child, captured, located(file, line, col), priority, false);
}

void salus_job_spawn_ahead_at(std::int32_t scope, JobBody child, Arguments* captured,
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

// ---- 단일 파일 ABI: 이전에 방출된 LLVM 모듈과 단일 파일 프로그램이 쓰는 행·열 진입점 ----

void salus_task_spawn(std::int32_t scope, void (*child)(Arguments*), Arguments* captured,
                      std::int32_t line, std::int32_t col) {
    salus_task_spawn_at(scope, child, captured, 0, line, col);
}

void salus_job_spawn(std::int32_t scope, JobBody child, Arguments* captured,
                     std::int32_t line, std::int32_t col, std::int32_t priority) {
    salus_job_spawn_at(scope, child, captured, 0, line, col, priority);
}

void salus_job_spawn_ahead(std::int32_t scope, JobBody child, Arguments* captured,
                           std::int32_t line, std::int32_t col, std::int32_t priority) {
    salus_job_spawn_ahead_at(scope, child, captured, 0, line, col, priority);
}

std::int32_t salus_job_next(std::int32_t scope, std::int32_t line, std::int32_t col) {
    return salus_job_next_at(scope, 0, line, col);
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
