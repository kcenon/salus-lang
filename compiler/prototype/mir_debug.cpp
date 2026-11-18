// Source debugger sessions over the MIR interpreter.
//
// Both frontends observe the same interpreter hooks (mir::Debugger) on a
// debug-lowered module. The terminal frontend decides itself where to stop
// (breakpoints and stepping); the editor bridge reports every site and leaves
// those decisions to the editor.
//
// Editor bridge, a private contract for macOS and Linux: descriptor 3 carries
// ASCII newline-terminated commands, descriptor 4 one flushed JSON object per line.
//   {"event":"ready","lines":[...]}  after debug lowering, then waits for `go`
//   {"event":"site","task":T,"frame":F,"depth":D,"line":L,"column":C}  waits
//   {"event":"stack","frames":[...]} answers `stack` and stays paused
//   {"event":"taskEnd","task":T}     does not wait
// Editor columns are one-based UTF-16 offsets in the compiled source snapshot. The interpreter masks strings of
// every kind before a session sees them. Program I/O keeps descriptors 0-2, and
// a closed channel ends the session instead of the process.

#include "mir.hpp"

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
constexpr std::size_t command_limit = 4096; // Longer command lines are discarded.

// Unwinds the running program once the client has ended the session. It is
// not a Diagnostic, so no further Salus code, cleanup included, runs.
struct SessionEnded {};

using Stack = std::function<std::vector<DebugFrame>()>;

std::vector<int> executable_lines(const Module& module) {
    std::set<int> lines;
    for (const Function& fn : module.functions) {
        for (const Instruction& inst : fn.code) {
            if (inst.op == Op::Site) lines.insert(inst.pos.line);
        }
    }
    return {lines.begin(), lines.end()};
}

#if !defined(_WIN32)
// Salus columns count Unicode scalars. DAP counts UTF-16 code units.
// Keep only the positions that add a second code unit, never the source text.
class EditorColumns {
public:
    explicit EditorColumns(std::string_view source) {
        if (source.starts_with("\xEF\xBB\xBF")) source.remove_prefix(3);
        Position pos;
        for (const unsigned char c : source) {
            if (c == '\n') {
                ++pos.line;
                pos.column = 1;
            } else if ((c & 0xC0) != 0x80) {
                if (c >= 0xF0 && c <= 0xF4) supplementary_[pos.line].push_back(pos.column);
                ++pos.column;
            }
        }
    }

    int get(Position pos) const {
        const auto row = supplementary_.find(pos.line);
        if (row == supplementary_.end()) return pos.column;
        const auto& columns = row->second;
        const auto before = std::lower_bound(columns.begin(), columns.end(), pos.column);
        return pos.column + static_cast<int>(before - columns.begin());
    }

private:
    std::map<int, std::vector<int>> supplementary_;
};

void json_string(std::string& out, std::string_view text) {
    out += '"';
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < 0x20 || byte == 0x7F) {
            char escape[8];
            std::snprintf(escape, sizeof escape, "\\u%04x", static_cast<unsigned>(byte));
            out += escape;
        } else {
            out += c;
        }
    }
    out += '"';
}

#endif

// Shared state of both frontends. Hooks arrive from one cooperative task at a
// time; the mutex still orders them across the worker threads.
class Session : public Debugger {
public:
    Session(const Module& module, std::ostream& out) : lines_(executable_lines(module)), out_(out) {}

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

    std::vector<int> lines_;
    std::ostream& out_;
    std::mutex mutex_;
    std::uint64_t tasks_ = 0;
    bool ended_ = false;
};

// -- Editor bridge ------------------------------------------------------------

#if !defined(_WIN32)
class EditorBridge final : public Session {
public:
    EditorBridge(const Module& module, std::string_view source, std::ostream& out)
        : Session(module, out), columns_(source) {
#ifdef F_SETNOSIGPIPE
        (void)fcntl(event_fd, F_SETNOSIGPIPE, 1);
#endif
    }

    bool launch() override {
        std::string event = R"({"event":"ready","lines":[)";
        for (std::size_t i = 0; i < lines_.size(); ++i) {
            if (i > 0) event += ',';
            event += std::to_string(lines_[i]);
        }
        event += "]}";
        const std::lock_guard lock(mutex_);
        if (emit(event) && serve(nullptr)) return true;
        ended_ = true;
        return false;
    }

    void site(const DebugSite& at, const Stack& stack) override {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        const std::string event = R"({"event":"site","task":)" + std::to_string(at.task) +
                                  ",\"frame\":" + std::to_string(at.frame) +
                                  ",\"depth\":" + std::to_string(at.depth) +
                                  ",\"line\":" + std::to_string(at.pos.line) +
                                  ",\"column\":" + std::to_string(columns_.get(at.pos)) + '}';
        if (!emit(event) || !serve(&stack)) end();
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
    // Answers commands until `go`; false once the command channel has closed.
    bool serve(const Stack* stack) {
        for (;;) {
            const std::optional<std::string> command = read_command();
            if (!command) return false;
            if (*command == "go") return true;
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
                     ",\"column\":" + std::to_string(columns_.get(frame.pos)) + ",\"locals\":[";
            for (std::size_t j = 0; j < frame.locals.size(); ++j) {
                const DebugLocal& local = frame.locals[j];
                if (j > 0) event += ',';
                event += "{\"name\":";
                json_string(event, local.name);
                event += ",\"type\":";
                json_string(event, local.type);
                event += ",\"value\":";
                json_string(event, local.value);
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
                std::string line = buffer_.substr(0, newline);
                buffer_.erase(0, newline == std::string::npos ? buffer_.size() : newline + 1);
                const std::size_t first = line.find_first_not_of(" \t\r");
                if (first == std::string::npos) return std::string{};
                return line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
            }
            if (eof_) return std::nullopt;
            if (buffer_.size() > command_limit) buffer_.clear(); // Not a contract command.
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

    EditorColumns columns_;
    std::string buffer_;
    bool eof_ = false;
};
#endif

// -- Terminal frontend ----------------------------------------------------------

constexpr std::string_view help_text =
    "commands:\n"
    "  c, continue   run until a breakpoint or the end of the program\n"
    "  s, step       step in: stop at the next statement of this task\n"
    "  n, next       step over: stop at the next statement of this frame or a caller\n"
    "  o, out        step out: stop at the next statement of a caller\n"
    "  b LINE        set a breakpoint on LINE in any task (b alone lists them)\n"
    "  d LINE        delete the breakpoint on LINE\n"
    "  bt            show the call stack of the stopped task\n"
    "  locals        show the visible locals of the current frame\n"
    "  q, quit       stop the program and end the session\n"
    "  h, help       show this help\n"
    "program output stays on standard output; strings are shown as <masked>\n";

class Terminal final : public Session {
public:
    Terminal(const Module& module, std::string path, std::ostream& out,
             std::istream& in, std::ostream& ui)
        : Session(module, out), path_(std::move(path)), in_(in), ui_(ui) {}

    bool launch() override {
        const std::lock_guard lock(mutex_);
        ui_ << "Salus debugger: " << path_ << ", " << lines_.size()
            << (lines_.size() == 1 ? " executable line" : " executable lines")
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

    void site(const DebugSite& at, const Stack& stack) override {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        const bool breakpoint = breakpoints_.contains(at.pos.line) && at.previous_line != at.pos.line;
        if (!breakpoint && !stepped(at)) return;
        mode_ = Mode::Run;
        std::vector<DebugFrame> frames = stack();
        out_.flush();
        ui_ << (breakpoint ? "[breakpoint] " : "[step] ") << (frames.empty() ? "?" : frames.front().name)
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
                } else if (!breakpoint_command(command, argument) && !general_command(command)) {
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

private:
    enum class Mode { Run, Step, Over, Out };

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

    bool general_command(const std::string& command) {
        if (command != "h" && command != "help") return false;
        ui_ << help_text << std::flush;
        return true;
    }

    // b [LINE] and d LINE; false for any other command.
    bool breakpoint_command(const std::string& command, const std::string& argument) {
        const bool add = command == "b" || command == "break";
        if (!add && command != "d" && command != "delete") return false;
        if (add && argument.empty()) {
            if (breakpoints_.empty()) {
                say("no breakpoints");
                return true;
            }
            std::string list = "breakpoints on line";
            list += breakpoints_.size() == 1 ? "" : "s";
            for (const int line : breakpoints_) list += ' ' + std::to_string(line);
            say(list);
            return true;
        }
        int line = 0;
        const auto [stop, error] = std::from_chars(argument.data(), argument.data() + argument.size(), line);
        if (error != std::errc{} || stop != argument.data() + argument.size() || line < 1) {
            say("expected a line number: " + command + " LINE");
        } else if (!add) {
            say(breakpoints_.erase(line) ? "deleted the breakpoint on line " + std::to_string(line)
                                         : "no breakpoint on line " + std::to_string(line));
        } else if (!std::binary_search(lines_.begin(), lines_.end(), line)) {
            say("line " + std::to_string(line) + " has no executable statement");
        } else {
            breakpoints_.insert(line);
            say("breakpoint on line " + std::to_string(line));
        }
        return true;
    }

    void backtrace(const std::vector<DebugFrame>& frames) {
        for (std::size_t i = 0; i < frames.size(); ++i) {
            ui_ << '#' << i << ' ' << frames[i].name << " at " << location(frames[i].pos) << " (frame "
                << frames[i].id << ")\n";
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
    std::set<int> breakpoints_;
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

void debug(const Module& module, const std::string& path, std::string_view source, bool editor,
           std::ostream& out, std::ostream& audit, std::ostream* hits, const RunOptions& options) {
    std::unique_ptr<Session> session;
    if (editor) {
#if defined(_WIN32)
        (void)source;
        throw std::logic_error("the editor debug bridge requires macOS or Linux");
#else
        session = std::make_unique<EditorBridge>(module, source, out);
#endif
    } else {
        session = std::make_unique<Terminal>(module, path, out, std::cin, std::cerr);
    }
    if (!session->launch()) {
        session->ended();
        return;
    }
    try {
        run(module, out, audit, hits, options, session.get());
    } catch (const SessionEnded&) {
        out.flush();
        session->ended();
        return;
    }
    session->finished();
}

} // namespace salus::mir
