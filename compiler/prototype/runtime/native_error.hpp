#pragma once

#include "syntax.hpp"

#include <cstdint>
#include <istream>
#include <string>
#include <string_view>

namespace salus::coop {
class ScheduleTape;
}

namespace salus::native {

// 발생 위치와 오류 종류를 정리 경로 너머로 전달한다. 런타임이 진단을 출력할 때 원래 Salus 소스의 위치를 사용할 수 있다.
struct Panic {
    const char* source;
    Position pos;
    std::string message;
};

struct RecordHooks {
    void (*on_terminal_panic)(const char* source, std::int32_t line, std::int32_t col);
    void (*on_terminal_note)();
};

extern const RecordHooks* g_record_hooks;

inline void notify_terminal_panic(const char* source, std::int32_t line, std::int32_t col) {
    if (g_record_hooks && g_record_hooks->on_terminal_panic) {
        g_record_hooks->on_terminal_panic(source, line, col);
    }
}

inline void notify_terminal_note() {
    if (g_record_hooks && g_record_hooks->on_terminal_note) {
        g_record_hooks->on_terminal_note();
    }
}

struct TaskRecordHooks {
    void* (*open)(std::string_view template_bytes, const char* destination, bool embed, const char* input_file,
                  const char* const* sources, std::int32_t count, bool child_first, bool newest_first,
                  std::istream** out_input, salus::coop::ScheduleTape** out_tape, std::string* out_error);
    bool (*on_result)(void* session, std::int32_t value);
    bool (*on_panic_source)(void* session, const char* source, std::int32_t line, std::int32_t col);
    bool (*on_panic_pos)(void* session, std::int32_t line, std::int32_t col, std::uint32_t file);
    void (*on_discard)(void* session);
    void (*on_note)(void* session);
    void (*close)(void* session);
};

using LegacyTaskHit = void (*)(const char*, std::int32_t, std::int32_t);
using LocatedTaskHit = void (*)(const char*, const char*, std::int32_t, std::int32_t, std::int32_t);

int run_tasks_entry(int argc, const char* const* argv, std::int32_t (*entry)(), const char* const* sources,
                    std::int32_t count, std::int32_t line, std::int32_t col, std::int32_t order, std::int32_t trace,
                    LegacyTaskHit hit, LocatedTaskHit located, void (*result)(std::int32_t),
                    const char* default_path, const char* fingerprint_text, std::string_view recording, bool checked,
                    const TaskRecordHooks* hooks);

bool check_call_guard(std::int32_t depth, bool in_destructor, const char* name,
                      const void* caller_fp, std::string& out_message);

} // namespace salus::native

extern "C" void salus_report_error(const char*, std::int32_t, std::int32_t, const char*);
