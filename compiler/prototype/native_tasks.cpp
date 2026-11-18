#include "native_cell.hpp"
#include "native_error.hpp"
#include "task_runtime.hpp"

#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <string_view>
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
    std::vector<Argument> entries;
};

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

int salus_tasks_main(int argc, const char* const* argv, std::int32_t (*entry)(), const char* source,
                     std::int32_t line, std::int32_t col, std::int32_t order, std::int32_t trace,
                     void (*hit)(const char*, std::int32_t, std::int32_t), void (*result)(std::int32_t)) {
    salus::RunOptions options;
    options.child_first = order == 1;
    options.newest_first = order == 2;
    options.task_trace = trace ? &std::cerr : nullptr;
    if (argc != 1 && (argc != 3 || std::string_view(argv[1]) != "--schedule" ||
                      !salus::select_schedule(argv[2], options))) {
        std::cerr << "usage: " << argv[0] << " [--schedule receiver-first|sender-first|deadline-first|store-first|load-first]\n";
        return 2;
    }
    try {
        salus::coop::TaskHit observe;
        if (hit) observe = [hit](const char* point, salus::Position pos) { hit(point, pos.line, pos.column); };
        const int value = StackTasks::run(options, std::move(observe), {line, col}, entry);
        if (result) result(value);
        return 0;
    } catch (const salus::native::Panic& panic) {
        salus_report_error(panic.source, panic.pos.line, panic.pos.column, panic.message.c_str());
    } catch (const salus::Diagnostic& diagnostic) {
        salus_report_error(source, diagnostic.pos.line, diagnostic.pos.column, diagnostic.message.c_str());
    } catch (const std::exception& error) {
        std::cerr << "salus: runtime error: " << error.what() << '\n';
    }
    return 1;
}

} // extern "C"
