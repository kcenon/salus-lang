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

// LLVM fills each typed cell before transferring the box into the queued task.
// A child can outlive its caller's frame or be cancelled before its first poll;
// the box (and every retained reference) is dropped whenever the task is.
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

void spawn_job(std::int32_t scope, JobBody child, Arguments* captured, salus::Position pos,
               std::int32_t priority, bool allow_ahead) {
    auto args = std::shared_ptr<Arguments>(captured);
    const auto bytes = StackTasks::pooled_jobs() ? args->capture_bytes() : 0;
    StackTasks::spawn_job(scope, [child, args = std::move(args)] {
        return child(args.get());
    }, pos, static_cast<salus::JobPriority>(priority), bytes, allow_ahead);
}

} // namespace

extern "C" {

Arguments* salus_args_new(std::int32_t count) { return new Arguments(count); }

void* salus_args_cell(Arguments* box, std::int32_t index) { return &box->entries.at(index).value; }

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

void salus_task_spawn(std::int32_t scope, void (*child)(Arguments*), Arguments* captured,
                      std::int32_t line, std::int32_t col) {
    StackTasks::spawn(scope, [child, args = std::shared_ptr<Arguments>(captured)] {
        child(args.get());
        return 0;
    }, {line, col});
}

void salus_job_spawn(std::int32_t scope, JobBody child, Arguments* captured,
                     std::int32_t line, std::int32_t col, std::int32_t priority) {
    spawn_job(scope, child, captured, {line, col}, priority, false);
}

void salus_job_spawn_ahead(std::int32_t scope, JobBody child, Arguments* captured,
                           std::int32_t line, std::int32_t col, std::int32_t priority) {
    spawn_job(scope, child, captured, {line, col}, priority, true);
}

void salus_job_poll() { salus::coop::poll_pool_job(); }

std::int32_t salus_job_next(std::int32_t scope, std::int32_t line, std::int32_t col) {
    return StackTasks::next_job(scope, {line, col});
}

std::int32_t salus_scope_open(std::int32_t line, std::int32_t col) {
    return StackTasks::open({line, col});
}

std::int32_t salus_timed_open(std::int32_t tick, std::int32_t line, std::int32_t col) {
    return StackTasks::timed_open(tick, {line, col});
}

std::int32_t salus_scope_close(std::int32_t scope, std::int32_t line, std::int32_t col) {
    return StackTasks::close(scope, {line, col});
}

std::int32_t salus_scope_expired(std::int32_t scope) { return StackTasks::expired(scope); }
std::int32_t salus_task_cancelled() { return StackTasks::cancelled(); }

std::int32_t salus_clock_now(std::int32_t, std::int32_t) { return StackTasks::now(); }

void salus_sleep_until(std::int32_t tick, std::int32_t line, std::int32_t col) {
    StackTasks::sleep_until(tick, {line, col});
}

std::int32_t salus_atomic_new(std::int32_t value, std::int32_t line, std::int32_t col) {
    return StackTasks::atomic(value, {line, col});
}

std::int32_t salus_atomic_load(std::int32_t cell, std::int32_t line, std::int32_t col) {
    return StackTasks::load(cell, {line, col});
}

void salus_atomic_store(std::int32_t cell, std::int32_t value, std::int32_t line, std::int32_t col) {
    StackTasks::store(cell, value, {line, col});
}

void salus_scope_join(std::int32_t scope, std::int32_t line, std::int32_t col) {
    StackTasks::join(scope, {line, col});
}

std::int32_t salus_channel_new(std::int32_t capacity, std::int32_t line, std::int32_t col) {
    return StackTasks::channel(capacity, {line, col});
}

void salus_channel_send(std::int32_t channel, std::int32_t value, std::int32_t line, std::int32_t col) {
    StackTasks::send(channel, value, {line, col});
}

std::int32_t salus_channel_receive(std::int32_t channel, std::int32_t line, std::int32_t col) {
    return StackTasks::receive(channel, {line, col});
}

int salus_tasks_main_pinned(int argc, const char* const* argv, std::int32_t (*entry)(), const char* source,
                     std::int32_t line, std::int32_t col, std::int32_t order, std::int32_t trace,
                     void (*hit)(const char*, std::int32_t, std::int32_t), void (*result)(std::int32_t),
                     const char* default_path, const char* fingerprint_text) {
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
            // Execute from the same bytes we check, even if another process rewrites the fixture.
            auto bytes = input_file ? salus::read_bytes(input) : std::optional<std::string>("");
            if (!bytes) { std::cerr << "salus: cannot read program input file\n"; return 2; }
            if (salus::replay::input_digest(expected->source, *bytes) != expected->input) {
                std::cerr << "salus: replay input has changed\n";
                return 2;
            }
            fixed.str(std::move(*bytes));
            options.input = &fixed;
        }
        salus::coop::TaskHit observe;
        if (hit) observe = [hit](const char* point, salus::Position pos) { hit(point, pos.line, pos.column); };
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
        salus_report_error(source, diagnostic.pos.line, diagnostic.pos.column, diagnostic.message.c_str());
    } catch (const std::exception& error) {
        std::cerr << "salus: runtime error: " << error.what() << '\n';
    }
    return 1;
}

// Preserve the entry ABIs used by previously emitted LLVM modules.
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
