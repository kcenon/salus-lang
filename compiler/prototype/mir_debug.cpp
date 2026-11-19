// Source debugger sessions over the MIR interpreter.
//
// Both frontends observe the same interpreter hooks (mir::Debugger) on a
// debug-lowered module. The terminal frontend decides itself where to stop
// (breakpoints and stepping); the editor bridge reports every site and leaves
// those decisions to the editor.
//
// Editor bridge, a private contract for macOS and Linux: descriptor 3 carries
// ASCII newline-terminated commands, descriptor 4 one flushed JSON object per line.
//   {"event":"ready","lines":[...],"breakpointRules":true,"panicBreakpoints":true} waits for `go`
//   {"event":"site","task":T,"frame":F,"depth":D,"line":L,"column":C}  waits
//   {"event":"stack","frames":[...]} answers `stack` and stays paused
//   {"event":"taskEnd","task":T}     does not wait
//   `bp ID LINE<TAB>hHIT<TAB>cEXPR` checks a rule and replies with `bound`.
//   `delbp ID` removes it. At a site `match` returns matching ids and error ids.
//   `panic on` subscribes to panic events with site coordinates, a fixed kind
//   and an unwinding flag. A panic accepts stack/go before any cleanup runs.
//   `watch CELL` subscribes to committed changes of that AtomicI32. Each event accepts
//   stack/go with the writer suspended at the exact store instruction.
// Editor columns are one-based UTF-16 offsets in the compiled source snapshot. The interpreter masks strings of
// every kind before a session sees them. Program I/O keeps descriptors 0-2, and
// a closed channel ends the session instead of the process.

#include "mir_breakpoints.hpp"
#include "mir_reload.hpp"
#include "editor_text.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace salus::mir {
namespace {

constexpr int command_fd = 3;
constexpr int event_fd = 4;
constexpr std::size_t command_limit = 4096;

// Unwinds the running program once the client has ended the session. It is
// not a Diagnostic, so no further Salus code, cleanup included, runs.
struct SessionEnded {};

int positive_int(std::string_view text) {
    if (text.empty()) return 0;
    int value = 0;
    const char* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end && value > 0 ? value : 0;
}

const char* rule_message(std::string_view problem) {
    if (problem == "line") return "line has no executable statement";
    if (problem == "hit") return "hit count must be N, >=N or %N with a positive 32-bit integer";
    if (problem == "limit") return "breakpoint condition or hit count is too long";
    if (problem == "syntax") return "invalid Salus condition syntax";
    if (problem == "scope") return "a condition name is outside the scope of this line";
    if (problem == "scalar") return "only bool, i32 and f64 locals can be used in a condition";
    if (problem == "unit") return "incompatible units in breakpoint condition";
    if (problem == "type") return "condition must be a well-typed bool expression";
    return "condition allows only scalar literals and locals, arithmetic, comparisons, boolean operators, "
           "numeric casts, and pure scalar match or if let expressions";
}

using editor::json_string;


// Shared state of both frontends. Hooks arrive from one cooperative task at a
// time; the mutex still orders them across the worker threads.
class Session : public Debugger {
public:
    Session(LiveCode& code, std::ostream& out) : out_(out) { live = &code; }

    // Runs before the program starts; false when the session already ended.
    virtual bool launch() = 0;
    virtual void finished() {}
    virtual void ended() {}

    std::uint64_t task_started() override {
        const std::lock_guard lock(mutex_);
        return ++tasks_;
    }

protected:
    [[noreturn]] void end() {
        ended_ = true;
        throw SessionEnded{};
    }

    BreakpointRules& rules() { return live->current().rules; }
    std::ostream& out_;
    std::mutex mutex_;
    std::uint64_t tasks_ = 0;
    bool ended_ = false;
    bool break_panics_ = false;
};

// -- Editor bridge ------------------------------------------------------------

#if !defined(_WIN32)
class EditorBridge final : public Session {
public:
    EditorBridge(LiveCode& code, std::ostream& out) : Session(code, out) {
#ifdef F_SETNOSIGPIPE
        (void)fcntl(event_fd, F_SETNOSIGPIPE, 1);
#endif
    }

    bool launch() override {
        std::string event = R"({"event":"ready","breakpointRules":true,"panicBreakpoints":true,"dataBreakpoints":true,"hotReload":)";
        event += live->locked() ? "false" : "true";
        event += revision_fields() + '}';
        const std::lock_guard lock(mutex_);
        if (emit(event) && serve(nullptr, nullptr, nullptr)) return true;
        ended_ = true;
        return false;
    }

    void site(const DebugSite& at, const DebugStack& stack, const DebugEvaluate& evaluate) override {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        const std::string event = R"({"event":"site")" + coordinates(at) +
                                  ",\"lineEntry\":" + (at.line_entry ? "true}" : "false}");
        if (!emit(event) || !serve(&stack, &at, &evaluate)) end();
    }

    void panic(const DebugSite& at, const char* kind, bool unwinding, const DebugStack& stack) override {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        if (!break_panics_) return;
        std::string event = R"({"event":"panic")" + coordinates(at) + ",\"kind\":";
        json_string(event, kind);
        event += unwinding ? ",\"unwinding\":true}" : ",\"unwinding\":false}";
        if (!emit(event) || !serve(&stack, &at, nullptr)) end();
    }

    void data_change(const DebugSite& at, std::int32_t cell, std::int32_t previous,
                     std::int32_t value, const DebugStack& stack) override {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        if (!observed_cells_.contains(cell)) return;
        out_.flush();
        const auto event = R"({"event":"data")" + coordinates(at) + ",\"cell\":" + std::to_string(cell) +
                           ",\"previous\":" + std::to_string(previous) + ",\"value\":" + std::to_string(value) + '}';
        if (!emit(event) || !serve(&stack, &at, nullptr)) end();
    }

    void task_finished(std::uint64_t task) noexcept override {
        try {
            const std::lock_guard lock(mutex_);
            if (!ended_) emit(R"({"event":"taskEnd","task":)" + std::to_string(task) + '}');
        } catch (...) {
            // A task end must not disturb the unwinding of its task.
        }
    }

private:
    std::string revision_fields() const {
        const auto& image = live->current();
        return ",\"revision\":" + std::to_string(image.id) + ",\"hash\":\"" + image.hash +
               "\",\"lines\":" + ids(image.rules.lines());
    }

    std::string coordinates(const DebugSite& at) const {
        return ",\"task\":" + std::to_string(at.task) + ",\"frame\":" + std::to_string(at.frame) +
               ",\"depth\":" + std::to_string(at.depth) + ",\"line\":" + std::to_string(at.pos.line) +
               ",\"column\":" + std::to_string(live->revision(at.revision)->columns.get(at.pos)) +
               (live->current().id == 1 ? "" : ",\"revision\":" + std::to_string(at.revision));
    }

    // bp ID LINE<TAB>hHIT<TAB>cCONDITION. Prefixes keep empty fields unambiguous.
    bool bind(std::string_view fields) {
        const auto space = fields.find(' ');
        const auto first = fields.find('\t');
        const auto second = first == fields.npos ? fields.npos : fields.find('\t', first + 1);
        if (space >= first || second == fields.npos) return false;
        const int id = positive_int(fields.substr(0, space));
        const int line = positive_int(fields.substr(space + 1, first - space - 1));
        const auto hit = fields.substr(first + 1, second - first - 1);
        const auto condition = fields.substr(second + 1);
        if (!id || !line || !hit.starts_with('h') || !condition.starts_with('c')) return false;
        const auto problem = rules().set(id, line, condition.substr(1), hit.substr(1));
        std::string event = R"({"event":"bound","id":)" + std::to_string(id) + ",\"problem\":";
        json_string(event, problem);
        return emit(event + '}');
    }

    static std::string ids(const std::vector<int>& values) {
        std::string array = "[";
        for (int id : values) {
            if (array.size() > 1) array += ',';
            array += std::to_string(id);
        }
        return array + ']';
    }

    // Answers commands until `go`; false once the command channel has closed.
    bool serve(const DebugStack* stack, const DebugSite* at, const DebugEvaluate* evaluate) {
        std::optional<BreakpointMatches> matches;
        for (;;) {
            const std::optional<std::string> command = read_command();
            if (!command) return false;
            if (*command == "go") return true;
            if (command->starts_with("reload ")) {
                const auto result = live->reload(std::string_view(*command).substr(7), at);
                std::string event = R"({"event":"reloaded","status":")" + result.status + '"';
                if (result.status == "compile") {
                    event += ",\"line\":" + std::to_string(result.error.line) + ",\"column\":" +
                             std::to_string(result.error.column) + ",\"code\":\"" + result.diagnostic + '"';
                }
                if (!emit(event + revision_fields() + '}')) return false;
            }
            if (*command == "panic on") break_panics_ = true;
            if (*command == "panic off") break_panics_ = false;
            if (command->starts_with("watch ")) {
                if (const int cell = positive_int(std::string_view(*command).substr(6))) observed_cells_.insert(cell);
            }
            if (command->starts_with("bp ") && !bind(std::string_view(*command).substr(3))) return false;
            if (command->starts_with("delbp ")) rules().erase(positive_int(std::string_view(*command).substr(6)));
            if (*command == "match" && at && evaluate) {
                if (!matches) matches = rules().match(*at, *evaluate);
                if (!emit(R"({"event":"matches","ids":)" + ids(matches->hits) + ",\"errors\":" + ids(matches->errors) + '}')) return false;
            }
            if (*command == "stack" && !emit(stack_event(stack ? (*stack)() : std::vector<DebugFrame>{}))) {
                return false;
            }
            // Any other line is not part of the contract and is ignored.
        }
    }

    std::string stack_event(const std::vector<DebugFrame>& frames) const {
        std::string event = R"({"event":"stack","frames":[)";
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const DebugFrame& frame = frames[i];
            if (i > 0) event += ',';
            event += "{\"id\":" + std::to_string(frame.id) + ",\"name\":";
            json_string(event, frame.name);
            event += ",\"line\":" + std::to_string(frame.pos.line) +
                     ",\"column\":" + std::to_string(live->revision(frame.revision)->columns.get(frame.pos)) +
                     (live->current().id == 1 ? "" : ",\"revision\":" + std::to_string(frame.revision)) + ",\"locals\":[";
            for (std::size_t j = 0; j < frame.locals.size(); ++j) {
                const DebugLocal& local = frame.locals[j];
                if (j > 0) event += ',';
                event += "{\"name\":";
                json_string(event, local.name);
                event += ",\"type\":";
                json_string(event, local.type);
                event += ",\"value\":";
                json_string(event, local.value);
                if (local.atomic) event += ",\"atomic\":" + std::to_string(local.atomic);
                event += '}';
            }
            event += "]}";
        }
        event += "]}";
        return event;
    }

    // One command line without its terminator and surrounding blanks.
    std::optional<std::string> read_command() {
        for (;;) {
            const std::size_t newline = buffer_.find('\n');
            if (newline != std::string::npos || (eof_ && !buffer_.empty())) {
                if (std::min(newline, buffer_.size()) > command_limit) return std::nullopt;
                std::string line = buffer_.substr(0, newline);
                buffer_.erase(0, newline == std::string::npos ? buffer_.size() : newline + 1);
                const std::size_t first = line.find_first_not_of(" \t\r");
                if (first == std::string::npos) return std::string{};
                return line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
            }
            if (eof_) return std::nullopt;
            if (buffer_.size() > command_limit) return std::nullopt;
            char chunk[512];
            const ssize_t n = ::read(command_fd, chunk, sizeof chunk);
            if (n > 0) {
                buffer_.append(chunk, static_cast<std::size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                eof_ = true;
            }
        }
    }

    // Writes one event line. A closed channel fails the write instead of
    // raising SIGPIPE: the signal is blocked in this thread around the write
    // and a pending one it caused is consumed.
    bool emit(std::string event) {
        if (ended_) return false;
        event += '\n';
        sigset_t pipe_signal, previous;
        sigemptyset(&pipe_signal);
        sigaddset(&pipe_signal, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &pipe_signal, &previous);
        std::string_view rest = event;
        int error = 0;
        while (!rest.empty()) {
            const ssize_t n = ::write(event_fd, rest.data(), rest.size());
            if (n > 0) {
                rest.remove_prefix(static_cast<std::size_t>(n));
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else {
                error = n < 0 ? errno : EIO;
                break;
            }
        }
        if (error == EPIPE) {
            sigset_t pending;
            int taken = 0;
            if (sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1) sigwait(&pipe_signal, &taken);
        }
        pthread_sigmask(SIG_SETMASK, &previous, nullptr);
        if (error != 0) ended_ = true;
        return error == 0;
    }

    std::string buffer_;
    bool eof_ = false;
    std::set<std::int32_t> observed_cells_;
};
#endif

// -- Terminal frontend ----------------------------------------------------------

constexpr std::string_view help_text =
    "commands:\n"
    "  c, continue   run until a breakpoint or the end of the program\n"
    "  s, step       step in: stop at the next statement of this task\n"
    "  n, next       step over: stop at the next statement of this frame or a caller\n"
    "  o, out        step out: stop at the next statement of a caller\n"
    "  b LINE [hit N|>=N|%N] [if EXPR]   break on matching visits in any task; b lists them\n"
    "  d LINE        delete the breakpoint on LINE\n"
    "  panic [on|off]  show or change whether to stop before a runtime panic unwinds\n"
    "  watch [NAME]  watch a visible AtomicI32 for value changes, or list watches\n"
    "  unwatch ID    remove a data breakpoint by its listed cell ID\n"
    "  reload        check and apply saved function bodies; existing calls finish in their revision\n"
    "  bt            show the call stack of the stopped task\n"
    "  locals        show the visible locals of the current frame\n"
    "  q, quit       stop the program and end the session\n"
    "  h, help       show this help\n"
    "program output stays on standard output; strings are shown as <masked>\n";

class Terminal final : public Session {
public:
    Terminal(LiveCode& code, std::string path, std::ostream& out,
             std::istream& in, std::ostream& ui)
        : Session(code, out), path_(std::move(path)), in_(in), ui_(ui) {}

    bool launch() override {
        const std::lock_guard lock(mutex_);
        const auto lines = rules().lines().size();
        ui_ << "Salus debugger: " << path_ << ", " << lines
            << (lines == 1 ? " executable line" : " executable lines")
            << ". Type 'help' for commands; 'c' starts the program.\n";
        for (;;) {
            const auto input = prompt();
            if (!input) break;
            const auto [command, argument] = split(*input);
            if (command.empty()) continue;
            if (command == "c" || command == "continue") return true;
            if (command == "s" || command == "step" || command == "n" || command == "next") {
                mode_ = Mode::Step; // The first statement of the program.
                return true;
            }
            if (breakpoint_command(command, argument) || general_command(command)) continue;
            if (command == "q" || command == "quit") break;
            if (command == "o" || command == "out" || command == "bt" || command == "backtrace" ||
                command == "locals") {
                say("the program is not running");
            } else {
                say("unknown command; type 'help'");
            }
        }
        ended_ = true;
        started_ = false;
        return false;
    }

    void finished() override { say("[program finished]"); }
    void ended() override { say(started_ ? "[session ended; program stopped]" : "[session ended]"); }

    void task_finished(std::uint64_t task) noexcept override {
        try {
            const std::lock_guard lock(mutex_);
            if (task == task_) alive_ = false;
            if (!ended_ && task > 1) say("[task " + std::to_string(task) + " finished]");
        } catch (...) {
            // A task end must not disturb the unwinding of its task.
        }
    }

    void site(const DebugSite& at, const DebugStack& stack, const DebugEvaluate& evaluate) override {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        const auto matches = at.revision == live->current().id ? rules().match(at, evaluate) : BreakpointMatches{};
        for (int id : matches.errors) say("condition error on line " + std::to_string(id) + "; skipped this visit");
        const bool breakpoint = !matches.hits.empty();
        if (!breakpoint && !stepped(at)) return;
        inspect(at, stack, breakpoint ? "[breakpoint]" : "[step]");
    }

    void panic(const DebugSite& at, const char* kind, bool unwinding, const DebugStack& stack) override {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        if (break_panics_) {
            const std::string reason = unwinding ? "[panic during unwind]" : "[panic]";
            inspect(at, stack, reason + " [E_RUNTIME] " + kind);
        }
    }

    void data_change(const DebugSite& at, std::int32_t cell, std::int32_t previous,
                     std::int32_t value, const DebugStack& stack) override {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        const auto watch = watches_.find(cell);
        if (watch != watches_.end()) {
            inspect(at, stack, "[data breakpoint] " + watch->second + " (#" + std::to_string(cell) + ") " +
                    std::to_string(previous) + " -> " + std::to_string(value));
        }
    }

private:
    enum class Mode { Run, Step, Over, Out };

    void inspect(const DebugSite& at, const DebugStack& stack, const std::string& reason) {
        mode_ = Mode::Run;
        std::vector<DebugFrame> frames = stack();
        out_.flush();
        ui_ << reason << ' ' << (frames.empty() ? "?" : frames.front().name)
            << " at " << location(at.pos) << " (task " << at.task << ", frame " << at.frame << ")\n";
        for (;;) {
            const auto input = prompt();
            if (!input) end();
            const auto [command, argument] = split(*input);
            if (command.empty()) continue;
            Mode mode = Mode::Run;
            if (command == "c" || command == "continue") {
                mode = Mode::Run;
            } else if (command == "s" || command == "step") {
                mode = Mode::Step;
            } else if (command == "n" || command == "next") {
                mode = Mode::Over;
            } else if (command == "o" || command == "out") {
                mode = Mode::Out;
            } else if (command == "q" || command == "quit") {
                end();
            } else {
                if (command == "bt" || command == "backtrace") {
                    backtrace(frames);
                } else if (command == "locals") {
                    locals(frames);
                } else if (!breakpoint_command(command, argument, frames.empty() ? nullptr : &frames.front()) &&
                           !general_command(command, &at)) {
                    say("unknown command; type 'help'");
                }
                continue;
            }
            // Stepping follows the stopped task while it lives, and remembers
            // the frame and its callers by their unique ids.
            mode_ = mode;
            task_ = at.task;
            alive_ = true;
            callers_.clear();
            for (auto frame = frames.rbegin(); frame != frames.rend(); ++frame) callers_.push_back(frame->id);
            return;
        }
    }

    // Step in stops at the next site of the task. Step over stops in the same
    // frame or a caller it returns to, never in a callee, a recursive
    // invocation or a later sibling call; step out only in a caller.
    bool stepped(const DebugSite& at) const {
        if (mode_ == Mode::Run) return false;
        if (!alive_) return true; // No selected task, or it has finished: any task.
        if (at.task != task_) return false;
        if (mode_ == Mode::Step || callers_.empty()) return true;
        const std::size_t limit = mode_ == Mode::Over ? callers_.size() : callers_.size() - 1;
        return at.depth >= 1 && at.depth <= limit && callers_[at.depth - 1] == at.frame;
    }

    // The first word of a command line and the trimmed rest.
    static std::pair<std::string, std::string> split(std::string_view line) {
        constexpr std::string_view blanks = " \t\r";
        const auto trim = [&](std::string_view text) {
            const std::size_t first = text.find_first_not_of(blanks);
            if (first == std::string_view::npos) return std::string_view{};
            return text.substr(first, text.find_last_not_of(blanks) - first + 1);
        };
        line = trim(line);
        const std::size_t gap = std::min(line.find_first_of(blanks), line.size());
        return {std::string(line.substr(0, gap)), std::string(trim(line.substr(gap)))};
    }

    std::optional<std::string> prompt() {
        out_.flush();
        ui_ << "(salus) " << std::flush;
        std::string line;
        if (!std::getline(in_, line)) {
            ui_ << '\n';
            return std::nullopt;
        }
        return line;
    }

    void say(const std::string& message) { ui_ << message << '\n' << std::flush; }

    std::string location(Position pos) const {
        return path_ + ':' + std::to_string(pos.line) + ':' + std::to_string(pos.column);
    }

    bool general_command(const std::string& command, const DebugSite* site = nullptr) {
        if (command == "reload") {
            const auto result = live->reload({}, site);
            std::string message = reload_message(result.status);
            if (result.status == "compile")
                message += " [" + result.diagnostic + "] at " + location(result.error);
            if (result.status == "applied") {
                for (const auto& [line, args] : breakpoints_) {
                    const auto problem = rules().set(line, line, args.condition, args.hit);
                    if (!problem.empty()) say("breakpoint on line " + std::to_string(line) + ": " + rule_message(problem));
                }
                message += " (revision " + std::to_string(live->current().id) + ")";
            }
            say(message);
            return true;
        }
        if (command != "h" && command != "help") return false;
        ui_ << help_text << std::flush;
        return true;
    }

    bool breakpoint_command(const std::string& command, const std::string& argument, const DebugFrame* frame = nullptr) {
        if (command == "watch") {
            if (argument.empty()) {
                if (watches_.empty()) say("no data breakpoints");
                for (const auto& [cell, name] : watches_) say(std::to_string(cell) + " " + name);
            } else {
                if (frame) for (const auto& local : frame->locals) {
                    if (local.name == argument && local.atomic) {
                        watches_.try_emplace(local.atomic, local.name);
                        say("watching " + argument + " (#" + std::to_string(local.atomic) + ")");
                        return true;
                    }
                }
                say("watch needs a visible AtomicI32 in the stopped frame");
            }
            return true;
        }
        if (command == "unwatch") {
            say(watches_.erase(positive_int(argument)) ? "deleted data breakpoint" : "unknown data breakpoint ID");
            return true;
        }
        if (command == "panic") {
            if (argument == "on" || argument == "off") break_panics_ = argument == "on";
            else if (!argument.empty()) { say("expected panic [on|off]"); return true; }
            say(break_panics_ ? "panic breakpoints on" : "panic breakpoints off");
            return true;
        }
        const bool add = command == "b" || command == "break";
        if (!add && command != "d" && command != "delete") return false;
        if (add && argument.empty()) {
            if (breakpoints_.empty()) {
                say("no breakpoints");
                return true;
            }
            std::string list = "breakpoints on line";
            list += breakpoints_.size() == 1 ? "" : "s";
            for (const auto& [line, spec] : breakpoints_) {
                list += " " + std::to_string(line) + spec.description();
            }
            say(list);
            return true;
        }
        const auto [number, options] = split(argument);
        const int line = positive_int(number);
        if (!line || (!add && !options.empty())) {
            say("expected a line number: " + command + " LINE");
        } else if (!add) {
            rules().erase(line);
            say(breakpoints_.erase(line) ? "deleted the breakpoint on line " + std::to_string(line)
                                         : "no breakpoint on line " + std::to_string(line));
        } else {
            auto [word, rest] = split(options);
            std::string hit, condition;
            if (word == "hit") {
                auto [value, tail] = split(rest);
                if (value == ">=" || value == "==" || value == "%") {
                    auto [digits, following] = split(tail);
                    value += digits;
                    tail = std::move(following);
                }
                if (value.empty()) { say(rule_message("hit")); return true; }
                hit = std::move(value);
                std::tie(word, rest) = split(tail);
            }
            if (word == "if" && !rest.empty()) condition = rest;
            else if (!word.empty()) { say("expected b LINE [hit N|>=N|%N] [if EXPR]"); return true; }
            const auto problem = rules().set(line, line, condition, hit);
            if (problem == "line") {
                say("line " + std::to_string(line) + " has no executable statement");
            } else if (!problem.empty()) {
                say(rule_message(problem));
            } else {
                breakpoints_[line] = {std::move(condition), std::move(hit)};
                const auto& spec = breakpoints_.at(line);
                say("breakpoint on line " + std::to_string(line) + spec.description());
            }
        }
        return true;
    }

    void backtrace(const std::vector<DebugFrame>& frames) {
        for (std::size_t i = 0; i < frames.size(); ++i) {
            ui_ << '#' << i << ' ' << frames[i].name << " at " << location(frames[i].pos) << " (frame "
                << frames[i].id << (frames[i].revision == live->current().id ? "" : ", revision " + std::to_string(frames[i].revision)) << ")\n";
        }
        ui_ << std::flush;
    }

    void locals(const std::vector<DebugFrame>& frames) {
        if (frames.empty() || frames.front().locals.empty()) {
            say("no locals in scope");
            return;
        }
        for (const DebugLocal& local : frames.front().locals) {
            ui_ << "  " << local.name << ": " << local.type << " = " << local.value << '\n';
        }
        ui_ << std::flush;
    }

    std::string path_;
    std::istream& in_;
    std::ostream& ui_;
    struct TerminalRule {
        std::string condition, hit;
        std::string description() const {
            std::string text;
            if (!hit.empty()) text = " [hit " + hit + "]";
            if (!condition.empty()) text += " [conditional]";
            return text;
        }
    };
    std::map<int, TerminalRule> breakpoints_;
    std::map<std::int32_t, std::string> watches_;
    bool started_ = true;
    Mode mode_ = Mode::Run;
    std::uint64_t task_ = 0;              // Selected task of the current step.
    std::vector<std::uint64_t> callers_;  // Frame ids from depth one to the stepped frame.
    bool alive_ = false;                  // The selected task has not finished.
};

} // namespace

bool editor_channels_open() {
#if defined(_WIN32)
    return false;
#else
    const int commands = fcntl(command_fd, F_GETFL);
    const int events = fcntl(event_fd, F_GETFL);
    return commands != -1 && events != -1 && (commands & O_ACCMODE) != O_WRONLY &&
           (events & O_ACCMODE) != O_RDONLY;
#endif
}

bool debug(const Module& module, const std::string& path, std::string_view source, bool editor,
           std::ostream& out, std::ostream& audit, std::ostream* hits, const RunOptions& options, std::optional<int>* result,
           bool playback, std::vector<ReloadPoint>* reloads) {
    LiveCode code(module, path, source, playback || options.choices, reloads);
    std::unique_ptr<Session> session;
    if (editor) {
#if defined(_WIN32)
        (void)source;
        throw std::logic_error("the editor debug bridge requires macOS or Linux");
#else
        session = std::make_unique<EditorBridge>(code, out);
#endif
    } else {
        session = std::make_unique<Terminal>(code, path, out, std::cin, std::cerr);
    }
    if (!session->launch()) {
        session->ended();
        return false;
    }
    try {
        const auto value = run(module, out, audit, hits, options, session.get());
        if (result) *result = value;
    } catch (const SessionEnded&) {
        out.flush();
        session->ended();
        return false;
    }
    session->finished();
    return true;
}

} // namespace salus::mir
