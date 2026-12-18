#include "cli_subcommands.hpp"
#include "cli_file.hpp"
#include "project.hpp"
#include "replay_fingerprint.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#ifndef _WIN32
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace salus::cli_sub {

int usage_error(std::string_view problem) {
    std::cerr << "salus: " << problem << "\nuse 'salus --help' for usage\n";
    return exit_usage;
}

void report(const std::string& path, const salus::Diagnostic& diagnostic) {
    std::cerr << salus::cli::diagnostic_line(path, diagnostic);
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
    return out;
}

std::string entry_file(const std::string& path) {
    if (!salus::project::is_manifest(path)) return path;
    const auto manifest = salus::project::load(path);
    const auto lock_path = std::filesystem::path(path).parent_path() / "salus.lock";
    std::error_code ec;
    if (std::filesystem::exists(lock_path, ec) && !ec) {
        salus::project::verify_lockfile(lock_path.string());
    }
    return manifest.entry;
}

namespace {
char stricter_safety_class(std::optional<char> a, std::optional<char> b) {
    auto rank = [](std::optional<char> c) { return c == 'C' ? 3 : c == 'B' ? 2 : c == 'A' ? 1 : 0; };
    const int ra = rank(a), rb = rank(b);
    const int r = ra >= rb ? ra : rb;
    return r == 3 ? 'C' : r == 2 ? 'B' : r == 1 ? 'A' : 0;
}

std::string_view trim_ws(std::string_view raw) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '\r' || raw.front() == '\n'))
        raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n'))
        raw.remove_suffix(1);
    return raw;
}

std::vector<std::string_view> split_top_level_types(std::string_view body) {
    std::vector<std::string_view> parts;
    int depth = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < body.size(); ++i) {
        const char c = body[i];
        if (c == '<' || c == '(' || c == '[') ++depth;
        else if ((c == '>' || c == ')' || c == ']') && depth > 0) --depth;
        else if (c == ',' && depth == 0) {
            parts.push_back(body.substr(start, i - start));
            start = i + 1;
        }
    }
    if (start <= body.size()) parts.push_back(body.substr(start));
    return parts;
}

bool is_bare_float_type(std::string_view raw) {
    raw = trim_ws(raw);
    if (raw.empty()) return false;
    if (raw.starts_with("&mut ")) return is_bare_float_type(raw.substr(5));
    if (raw.front() == '&') return is_bare_float_type(raw.substr(1));
    if (raw.back() == '?') return is_bare_float_type(raw.substr(0, raw.size() - 1));
    if (raw == "f64" || raw == "f32") return true;
    // Unit-qualified floats (f64[mg], f32[mL/h]) are explicit physical quantities, not bare floats.
    if ((raw.starts_with("f64[") || raw.starts_with("f32[")) && raw.back() == ']' &&
        raw.find(';') == std::string_view::npos) {
        return false;
    }
    if (raw.front() == '[' && raw.back() == ']') {
        const std::string_view inner = raw.substr(1, raw.size() - 2);
        const auto semi = inner.find(';');
        return is_bare_float_type(semi == std::string_view::npos ? inner : inner.substr(0, semi));
    }
    if (raw.front() == '(' && raw.back() == ')') {
        for (const auto part : split_top_level_types(raw.substr(1, raw.size() - 2))) {
            if (is_bare_float_type(part)) return true;
        }
        return false;
    }
    const auto lt = raw.find('<');
    if (lt != std::string_view::npos && raw.back() == '>') {
        const std::string_view inner = raw.substr(lt + 1, raw.size() - lt - 2);
        for (const auto part : split_top_level_types(inner)) {
            if (is_bare_float_type(part)) return true;
        }
    }
    return false;
}

bool is_dynamic_alloc_call(std::string_view path) {
    return path == "String::from" ||
           path == "bytes::new" || path == "bytes::from_text" || path == "map::new" ||
           (path.starts_with("Vec::<") && path.ends_with(">::new")) ||
           (path.starts_with("Arc::<") && path.ends_with(">::new")) ||
           path == "Vec::new" || path == "Arc::new";
}

bool is_plaintext_net_primitive(std::string_view path) {
    return path == "tcp::listen_loopback_plaintext" || path == "tcp::listen_addr" ||
           path == "tcp::connect_loopback_plaintext" || path == "tcp::try_connect_loopback_plaintext" ||
           path == "tcp::connect_addr" || path == "tcp::try_connect_addr" ||
           path == "http::request" ||
           path == "net::listen" || path == "net::connect" || path == "net::try_connect";
}

void enforce_function_safety_class(const salus::Function& fn, char cls,
                                   const std::set<std::string>& init_fns,
                                   bool in_destructor,
                                   std::vector<std::pair<std::string, salus::Position>>& callees_out) {
    if (cls != 'B' && cls != 'C') return;

    // Class B/C: exported non-test functions must carry #[req("...")] traceability.
    if (!in_destructor && !fn.is_test && fn.exported && fn.name != "main" && fn.trace.requirements.empty()) {
        throw salus::Diagnostic{
            fn.pos, "E_PROFILE",
            "IEC 62304 Class " + std::string(1, cls) + " requires #[req(\"...\")] on exported function `" +
                fn.name + "` [CL-13]"};
    }

    // Class C: async functions and bare f64/f32 public boundaries are forbidden.
    if (cls == 'C' && !fn.is_test && !in_destructor) {
        if (fn.is_async) {
            throw salus::Diagnostic{fn.pos, "E_PROFILE",
                                    "async fn is forbidden in IEC 62304 Class C [CL-13]"};
        }
        if (fn.exported) {
            for (const auto& p : fn.params) {
                if (is_bare_float_type(p.type.name)) {
                    throw salus::Diagnostic{
                        p.type.pos, "E_PROFILE",
                        "bare `" + p.type.name +
                            "` cannot cross an exported Class C boundary; use a range type or quantity [CL-13]"};
                }
            }
            if (is_bare_float_type(fn.result.name)) {
                throw salus::Diagnostic{
                    fn.result.pos, "E_PROFILE",
                    "bare `" + fn.result.name +
                        "` cannot cross an exported Class C boundary; use a range type or quantity [CL-13]"};
            }
        }
    }

    std::function<void(const salus::Expr&, bool)> walk_expr;
    std::function<void(const std::vector<salus::Statement>&, bool)> walk_stmts;
    walk_expr = [&](const salus::Expr& e, bool has_plaintext_allow) {
        if (cls == 'C' && e.is_unsafe) {
            throw salus::Diagnostic{e.pos, "E_TYPE", "unsafe block is forbidden in IEC 62304 Class C"};
        }
        if (!fn.is_test) {
            if (e.kind == salus::Expr::Kind::Call) {
                if (e.text == "panic") {
                    throw salus::Diagnostic{
                        e.pos, "E_PROFILE",
                        "explicit `panic` is forbidden in IEC 62304 Class " + std::string(1, cls) + " [CL-13]"};
                }
                if (is_plaintext_net_primitive(e.text)) {
                    if (cls == 'C') {
                        throw salus::Diagnostic{
                            e.pos, "E_PHI",
                            "plaintext network primitive `" + e.text + "` is forbidden in IEC 62304 Class C [CL-49]"};
                    }
                    if (!has_plaintext_allow) {
                        throw salus::Diagnostic{
                            e.pos, "E_PHI",
                            "plaintext network primitive `" + e.text +
                                "` requires an enclosing #[allow(plaintext, risk = \"...\", phi = \"...\", reason = \"...\")] in IEC 62304 Class B [CL-49]"};
                    }
                }
                if (cls == 'C') {
                    if (e.text.starts_with("task::")) {
                        throw salus::Diagnostic{e.pos, "E_PROFILE",
                                                "`" + e.text + "` is forbidden in IEC 62304 Class C [CL-13]"};
                    }
                    if (!fn.is_init && is_dynamic_alloc_call(e.text)) {
                        throw salus::Diagnostic{
                            e.pos, "E_PROFILE",
                            "dynamic allocation (`" + e.text +
                                "`) is only permitted inside #[init] functions in IEC 62304 Class C [CL-13]"};
                    }
                    if (!fn.is_init && fn.name != "main" && init_fns.contains(e.text)) {
                        throw salus::Diagnostic{
                            e.pos, "E_PROFILE",
                            "calling #[init] function `" + e.text +
                                "` is only permitted from main or another #[init] function in IEC 62304 Class C [CL-13]"};
                    }
                    callees_out.emplace_back(e.text, e.pos);
                }
            } else if (e.kind == salus::Expr::Kind::Method) {
                if (e.text == "unwrap" || e.text == "expect") {
                    throw salus::Diagnostic{
                        e.pos, "E_PROFILE",
                        "`." + e.text + "()` is forbidden in IEC 62304 Class " + std::string(1, cls) + " [CL-13]"};
                }
                if (cls == 'C') {
                    callees_out.emplace_back(e.text, e.pos);
                }
            } else if (cls == 'C') {
                if (e.kind == salus::Expr::Kind::Format && !fn.is_init && fn.name != "main") {
                    throw salus::Diagnostic{
                        e.pos, "E_PROFILE",
                        "dynamic string formatting is only permitted inside #[init] functions in IEC 62304 Class C [CL-13]"};
                }
                if (e.kind == salus::Expr::Kind::Await || e.kind == salus::Expr::Kind::AsyncMove || e.closure_async) {
                    throw salus::Diagnostic{e.pos, "E_PROFILE",
                                            "async/.await is forbidden in IEC 62304 Class C [CL-13]"};
                }
                if ((e.kind == salus::Expr::Kind::While || e.kind == salus::Expr::Kind::Loop) && !e.loop_bound) {
                    throw salus::Diagnostic{
                        e.pos, "E_PROFILE",
                        "unbounded loop is forbidden in IEC 62304 Class C; annotate with #[bounded(N)] [CL-13]"};
                }
            }
        }
        for (const auto& arg : e.args) walk_expr(arg, has_plaintext_allow);
        walk_stmts(e.body, has_plaintext_allow);
    };
    walk_stmts = [&](const std::vector<salus::Statement>& stmts, bool parent_plaintext_allow) {
        for (const auto& st : stmts) {
            bool stmt_allow = parent_plaintext_allow;
            if (st.plaintext_allow) {
                const auto& a = *st.plaintext_allow;
                if (cls == 'C') {
                    throw salus::Diagnostic{a.pos, "E_PHI",
                                            "plaintext network allowance is forbidden in IEC 62304 Class C [CL-49]"};
                }
                if (cls == 'B' && (!a.has_reason || a.reason.find_first_not_of(" \t\r\n") == std::string::npos)) {
                    throw salus::Diagnostic{
                        a.pos, "E_TYPE",
                        "IEC 62304 Class B requires a non-empty reason = \"...\" on #[allow(plaintext)]"};
                }
                stmt_allow = true;
            }
            for (const auto& v : st.values) walk_expr(v, stmt_allow);
            if (st.function) {
                std::vector<std::pair<std::string, salus::Position>> local_callees;
                enforce_function_safety_class(*st.function, cls, init_fns, false, local_callees);
                for (const auto& lc : local_callees) callees_out.push_back(lc);
            }
        }
    };
    walk_stmts(fn.body, false);
}
} // namespace

void enforce_safety_class(const salus::Program& program, std::optional<char> cli_cls) {
    std::set<std::string> init_fns;
    for (const auto& fn : program.functions) {
        if (fn.is_init) {
            init_fns.insert(fn.name);
            if (!fn.associated_type.empty()) init_fns.insert(fn.associated_type + "::" + fn.name);
        }
    }
    for (const auto& st : program.structures) {
        const std::optional<char> mod_cls =
            st.pos.file < program.modules.size() ? program.modules[st.pos.file].safety_class : program.safety_class;
        if (stricter_safety_class(mod_cls, cli_cls) == 'C' && st.exported) {
            for (const auto& fld : st.fields) {
                if (is_bare_float_type(fld.type.name)) {
                    throw salus::Diagnostic{
                        fld.type.pos, "E_PROFILE",
                        "bare `" + fld.type.name +
                            "` cannot appear in exported Class C struct `" + st.name + "` [CL-13]"};
                }
            }
        }
    }

    std::map<std::string, std::vector<std::pair<std::string, salus::Position>>> class_c_edges;
    std::map<std::string, salus::Position> class_c_fns;
    auto record_fn = [&](const salus::Function& fn, bool in_destructor) {
        const std::optional<char> mod_cls =
            fn.pos.file < program.modules.size() ? program.modules[fn.pos.file].safety_class : program.safety_class;
        const char eff = stricter_safety_class(mod_cls, cli_cls);
        std::vector<std::pair<std::string, salus::Position>> callees;
        enforce_function_safety_class(fn, eff, init_fns, in_destructor, callees);
        if (eff == 'C' && !fn.is_test) {
            class_c_fns.emplace(fn.name, fn.pos);
            class_c_edges[fn.name] = std::move(callees);
        }
    };
    for (const auto& fn : program.functions) {
        record_fn(fn, false);
    }
    for (const auto& st : program.structures) {
        if (st.destructor) record_fn(*st.destructor, true);
    }
    // Class C: detect direct and mutual recursion via DFS cycle detection (calls & methods).
    if (!class_c_fns.empty()) {
        std::map<std::string, std::set<std::string>> method_targets;
        for (const auto& fn : program.functions) {
            if (!fn.associated_type.empty() && class_c_fns.contains(fn.name)) {
                method_targets[fn.name].insert(fn.name);
            }
        }
        std::map<std::string, int> state; // 0=unvisited, 1=visiting, 2=done
        std::function<void(const std::string&)> dfs = [&](const std::string& name) {
            state[name] = 1;
            if (const auto it = class_c_edges.find(name); it != class_c_edges.end()) {
                for (const auto& [raw_callee, call_pos] : it->second) {
                    std::vector<std::string> targets;
                    if (class_c_fns.contains(raw_callee)) {
                        targets.push_back(raw_callee);
                    } else if (const auto sep = raw_callee.rfind("::"); sep != std::string::npos) {
                        const std::string short_name = raw_callee.substr(sep + 2);
                        if (class_c_fns.contains(short_name)) targets.push_back(short_name);
                    } else if (const auto mit = method_targets.find(raw_callee); mit != method_targets.end()) {
                        for (const auto& m : mit->second) targets.push_back(m);
                    }
                    for (const auto& callee : targets) {
                        const int st = state[callee];
                        if (st == 1) {
                            throw salus::Diagnostic{
                                call_pos, "E_PROFILE",
                                "recursion (`" + name + "` -> `" + callee +
                                    "`) is forbidden in IEC 62304 Class C [CL-13]"};
                        }
                        if (st == 0) dfs(callee);
                    }
                }
            }
            state[name] = 2;
        };
        for (const auto& [name, _] : class_c_fns) {
            if (state[name] == 0) dfs(name);
        }
    }
}

void enforce_safety_class(const salus::Program& program, char cls) {
    enforce_safety_class(program, cls ? std::optional<char>(cls) : std::nullopt);
}
int pkg_command(int argc, char** argv) {
    if (argc < 3) return usage_error("expected pkg verify|lock|add|remove|update|install|tree|list ...");
    const std::string_view sub = argv[2];

    struct LockEntry {
        std::string name, path, digest, tree_digest, sig, git_url, git_rev, caps;
    };

    auto is_safe_pkg_name = [](std::string_view n) {
        if (n.empty() || n.size() > 128) return false;
        if (n == "salus" || n.starts_with("salus.")) return false;
        if (n == "." || n == ".." || n.find("..") != std::string_view::npos) return false;
        if (!std::isalnum(static_cast<unsigned char>(n.front()))) return false;
        for (const char c : n) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (!std::isalnum(u) && c != '_' && c != '-' && c != '.') return false;
        }
        return true;
    };

    auto parse_caps_set = [](std::string_view csv) {
        std::set<std::string> out;
        std::size_t pos = 0;
        while (pos < csv.size()) {
            const auto comma = csv.find(',', pos);
            std::string_view part = comma == std::string_view::npos ? csv.substr(pos) : csv.substr(pos, comma - pos);
            while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) part.remove_prefix(1);
            while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) part.remove_suffix(1);
            if (!part.empty()) out.emplace(part);
            if (comma == std::string_view::npos) break;
            pos = comma + 1;
        }
        return out;
    };

    auto sign_entry = [&](std::string_view key, const std::string& name, const std::string& rel,
                          const std::string& digest, const std::string& tree_digest,
                          const std::string& git_url, const std::string& git_rev, const std::string& caps_csv) {
        salus::project::LockedPackage lp;
        lp.name = name;
        lp.path = rel;
        lp.digest = digest;
        lp.tree_digest = tree_digest;
        lp.git_url = git_url;
        lp.git_rev = git_rev;
        lp.capabilities = parse_caps_set(caps_csv);
        lp.granted = lp.capabilities;
        return salus::project::package_entry_signature(key, lp);
    };

    auto copy_tree_no_symlinks = [](const std::filesystem::path& src_dir,
                                    const std::filesystem::path& dst_dir,
                                    std::error_code& ec) {
        std::filesystem::create_directories(dst_dir, ec);
        if (ec) return;
        for (auto it = std::filesystem::recursive_directory_iterator(
                 src_dir, std::filesystem::directory_options::none, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            const auto& entry_path = it->path();
            if (it->is_symlink(ec)) {
                if (it->is_directory(ec)) it.disable_recursion_pending();
                ec.clear();
                continue;
            }
            if (it->is_directory(ec) && entry_path.filename() == ".git") {
                it.disable_recursion_pending();
                continue;
            }
            const auto rel = std::filesystem::relative(entry_path, src_dir, ec);
            if (ec) {
                ec.clear();
                continue;
            }
            const auto target = dst_dir / rel;
            if (it->is_directory(ec)) {
                std::filesystem::create_directories(target, ec);
            } else if (it->is_regular_file(ec)) {
                std::filesystem::create_directories(target.parent_path(), ec);
                std::filesystem::copy_file(
                    entry_path, target, std::filesystem::copy_options::overwrite_existing, ec);
            }
            ec.clear();
        }
    };

    auto is_safe_child = [](const std::filesystem::path& base, const std::filesystem::path& child) {
        std::error_code ec;
        const auto c_base = std::filesystem::weakly_canonical(base, ec);
        if (ec) return false;
        const auto c_child = std::filesystem::weakly_canonical(child, ec);
        if (ec) return false;
        const auto rel = c_child.lexically_relative(c_base);
        return !rel.empty() && rel != "." && *rel.begin() != ".." && rel.is_relative();
    };

    auto is_valid_git_url_cli = [](std::string_view url) {
        if (url.empty() || url.front() == '-') return false;
        for (const char c : url) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (u < 0x21 || u == 0x7F) return false;
        }
        if (url.starts_with("ext::") || url.starts_with("fd::") || url.starts_with("git::")) return false;
        if (url.starts_with("https://") || url.starts_with("ssh://")) return true;
        if (url.starts_with("file://")) {
            const char* strict = std::getenv("SALUS_LOCK_STRICT");
            return !(strict && std::string_view(strict) == "1");
        }
        return false;
    };

    auto is_hex40_str = [](std::string_view rev) {
        if (rev.size() != 40) return false;
        for (const char c : rev) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        }
        return true;
    };

    auto is_safe_lock_str = [](std::string_view s) {
        for (const char c : s) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (u < 0x20 || u == 0x7f || c == '"' || c == '\\') return false;
        }
        return true;
    };

    auto run_git = [](const std::vector<std::string>& git_args, std::string* stdout_out = nullptr) -> bool {
        const char* strict = std::getenv("SALUS_LOCK_STRICT");
        std::vector<std::string> words{"git", "-c", "protocol.ext.allow=never", "-c", "protocol.fd.allow=never"};
        if (strict && std::string_view(strict) == "1") {
            words.emplace_back("-c");
            words.emplace_back("protocol.file.allow=never");
        }
        words.insert(words.end(), git_args.begin(), git_args.end());
#ifdef _WIN32
        (void)stdout_out;
        return false;
#else
        int pipefd[2]{-1, -1};
        if (stdout_out && ::pipe(pipefd) != 0) return false;
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        const int devnull_fd = ::open("/dev/null", O_WRONLY);
        if (stdout_out) {
            posix_spawn_file_actions_addclose(&fa, pipefd[0]);
            posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
            posix_spawn_file_actions_addclose(&fa, pipefd[1]);
        } else if (devnull_fd >= 0) {
            posix_spawn_file_actions_adddup2(&fa, devnull_fd, STDOUT_FILENO);
        }
        if (devnull_fd >= 0) {
            posix_spawn_file_actions_adddup2(&fa, devnull_fd, STDERR_FILENO);
            posix_spawn_file_actions_addclose(&fa, devnull_fd);
        }
        std::vector<char*> c_argv;
        c_argv.reserve(words.size() + 1);
        for (std::string& w : words) c_argv.push_back(w.data());
        c_argv.push_back(nullptr);
        pid_t pid = 0;
        const int src = ::posix_spawnp(&pid, "git", &fa, nullptr, c_argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        if (devnull_fd >= 0) ::close(devnull_fd);
        if (stdout_out) ::close(pipefd[1]);
        if (src != 0) {
            if (stdout_out) ::close(pipefd[0]);
            return false;
        }
        if (stdout_out) {
            stdout_out->clear();
            char buf[256];
            for (;;) {
                const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
                if (n < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (n == 0) break;
                stdout_out->append(buf, static_cast<std::size_t>(n));
            }
            ::close(pipefd[0]);
            while (!stdout_out->empty() &&
                   (stdout_out->back() == '\n' || stdout_out->back() == '\r' || stdout_out->back() == ' ')) {
                stdout_out->pop_back();
            }
        }
        int status = 0;
        pid_t waited = -1;
        do {
            waited = ::waitpid(pid, &status, 0);
        } while (waited < 0 && errno == EINTR);
        return waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
    };

    auto fetch_git_pkg = [&](const std::filesystem::path& lock_dir, const std::string& name,
                             const std::string& raw_url, const std::string& ref,
                             std::string& out_rel, std::string& out_rev) -> std::optional<std::string> {
        if (!is_safe_pkg_name(name)) return "invalid package name '" + name + "'";
        if (!is_valid_git_url_cli(raw_url)) return "invalid git URL '" + raw_url + "'";
        if (!ref.empty() && (ref.front() == '-' || !is_safe_lock_str(ref))) return "invalid git ref '" + ref + "'";
        std::error_code ec;
        const std::filesystem::path pkgs_dir = lock_dir / ".salus-build" / "pkgs";
        std::filesystem::create_directories(pkgs_dir, ec);
        if (ec) return "cannot create package cache directory";
        const std::filesystem::path dest = pkgs_dir / name;
        if (!is_safe_child(pkgs_dir, dest)) return "package destination escapes cache directory";
        if (std::filesystem::is_directory(dest / ".git", ec) && !ec) {
            std::vector<std::string> fetch_args{"-C", dest.string(), "fetch", "--depth", "1", "origin", "--"};
            if (!ref.empty()) fetch_args.push_back(ref);
            if (!run_git(fetch_args) || !run_git({"-C", dest.string(), "checkout", "--detach", "FETCH_HEAD"})) {
                return "git fetch failed for '" + raw_url + "'";
            }
        } else {
            if (std::filesystem::exists(dest, ec)) std::filesystem::remove_all(dest, ec);
            std::vector<std::string> clone_args{"clone", "--depth", "1"};
            if (!ref.empty()) {
                clone_args.emplace_back("--branch");
                clone_args.push_back(ref);
            }
            clone_args.emplace_back("--");
            clone_args.push_back(raw_url);
            clone_args.push_back(dest.string());
            if (!run_git(clone_args)) return "git clone failed for '" + raw_url + "'";
        }
        std::string rev;
        if (!run_git({"-C", dest.string(), "rev-parse", "HEAD"}, &rev) || rev.empty()) {
            return "cannot read git commit SHA for '" + name + "'";
        }
        out_rev = rev;
        const std::vector<std::filesystem::path> candidates{
            dest / (name + ".sal"),
            dest / "src" / (name + ".sal"),
            dest / "lib.sal",
            dest / "src" / "lib.sal",
        };
        for (const auto& c : candidates) {
            if (!std::filesystem::is_symlink(c, ec) && !ec &&
                std::filesystem::is_regular_file(c, ec) && !ec &&
                !std::filesystem::is_symlink(c.parent_path(), ec)) {
                out_rel = std::filesystem::relative(c, lock_dir, ec).generic_string();
                return std::nullopt;
            }
        }
        return "cannot locate entry .sal file in git repo for package '" + name + "'";
    };

    auto load_entries = [&](const std::string& lock_path, const std::string& key, bool verify_digests) {
        std::map<std::string, LockEntry> entries;
        std::error_code ec;
        if (std::filesystem::is_regular_file(lock_path, ec) && !ec) {
            for (const auto& p : salus::project::verify_lockfile(lock_path, key, verify_digests)) {
                std::string joined;
                for (const auto& c : p.capabilities) {
                    if (!joined.empty()) joined.push_back(',');
                    joined += c;
                }
                entries[p.name] = LockEntry{p.name, p.path, p.digest, p.tree_digest, p.signature, p.git_url, p.git_rev, joined};
            }
        }
        return entries;
    };

    auto write_entries = [&](const std::string& lock_path, const std::map<std::string, LockEntry>& entries) -> bool {
        std::ostringstream buf;
        buf << "# salus.lock v1\n";
        for (const auto& [k, e] : entries) {
            if (!is_safe_lock_str(e.name) || !is_safe_lock_str(e.path) ||
                !is_safe_lock_str(e.digest) || !is_safe_lock_str(e.tree_digest) ||
                !is_safe_lock_str(e.sig) || !is_safe_lock_str(e.git_url) ||
                !is_safe_lock_str(e.git_rev) || !is_safe_lock_str(e.caps)) {
                return false;
            }
            buf << "\n[package]\n"
                << "name = \"" << e.name << "\"\n"
                << "path = \"" << e.path << "\"\n"
                << "digest = \"" << e.digest << "\"\n";
            if (!e.tree_digest.empty()) buf << "tree_digest = \"" << e.tree_digest << "\"\n";
            buf << "signature = \"" << e.sig << "\"\n";
            if (!e.git_url.empty()) buf << "git_url = \"" << e.git_url << "\"\n";
            if (!e.git_rev.empty()) buf << "git_rev = \"" << e.git_rev << "\"\n";
            if (!e.caps.empty()) {
                buf << "capabilities = \"" << e.caps << "\"\n"
                    << "granted = \"" << e.caps << "\"\n";
            }
        }
        return salus::cli::write_file_atomic(lock_path, buf.str(), false);
    };

    if (sub == "verify" || sub == "list") {
        bool as_json = false;
        std::string key = salus::project::default_lock_key();
        int i = 3;
        while (i + 1 < argc) {
            const std::string_view flag = argv[i];
            if (flag == "--json" && !as_json) { as_json = true; ++i; }
            else if (flag == "--key" && i + 2 < argc) { key = argv[i + 1]; i += 2; }
            else break;
        }
        if (i != argc - 1)
            return usage_error("expected pkg " + std::string(sub) + " [--json] [--key KEY] FILE.salproj|salus.lock");
        std::string lock_path = argv[i];
        if (salus::project::is_manifest(lock_path)) {
            lock_path = (std::filesystem::path(lock_path).parent_path() / "salus.lock").string();
        }
        const auto packages = salus::project::verify_lockfile(lock_path, key);
        if (as_json) {
            std::cout << "{\"packages\":[";
            for (std::size_t idx = 0; idx < packages.size(); ++idx) {
                const auto& p = packages[idx];
                if (idx) std::cout << ',';
                std::cout << "{\"name\":" << json_escape(p.name)
                          << ",\"path\":" << json_escape(p.path)
                          << ",\"digest\":" << json_escape(p.digest);
                if (!p.git_url.empty()) std::cout << ",\"git_url\":" << json_escape(p.git_url);
                if (!p.git_rev.empty()) std::cout << ",\"git_rev\":" << json_escape(p.git_rev);
                std::cout << ",\"capabilities\":[";
                std::size_t cidx = 0;
                for (const auto& c : p.capabilities) {
                    if (cidx++) std::cout << ',';
                    std::cout << json_escape(c);
                }
                std::cout << "],\"granted\":[";
                std::size_t gidx = 0;
                for (const auto& g : p.granted) {
                    if (gidx++) std::cout << ',';
                    std::cout << json_escape(g);
                }
                std::cout << "]}";
            }
            std::cout << "]}\n";
        } else {
            std::cout << (sub == "list" ? "locked " : "verified ") << packages.size() << " package(s)\n";
            for (const auto& p : packages) {
                std::cout << "  " << p.name << " " << p.digest << " (" << p.path << ")";
                if (!p.git_rev.empty()) std::cout << " @" << p.git_rev.substr(0, 12);
                std::cout << '\n';
            }
        }
        return exit_ok;
    }
    if (sub == "add") {
        std::string key = salus::project::default_lock_key();
        int i = 3;
        while (i + 2 < argc) {
            if (std::string_view(argv[i]) == "--key") { key = argv[i + 1]; i += 2; }
            else break;
        }
        if (i + 1 != argc - 1)
            return usage_error("expected pkg add [--key KEY] FILE.salproj|salus.lock NAME=PATH[:CAP1,CAP2]|git+URL[#REF]");
        std::string lock_path = argv[i];
        if (salus::project::is_manifest(lock_path)) {
            lock_path = (std::filesystem::path(lock_path).parent_path() / "salus.lock").string();
        }
        const std::string spec = argv[i + 1];
        const auto eq = spec.find('=');
        if (eq == std::string::npos || eq == 0) return usage_error("invalid package spec '" + spec + "'");
        const std::string name = spec.substr(0, eq);
        if (!is_safe_pkg_name(name)) return usage_error("invalid package name '" + name + "'");
        const std::string rest = spec.substr(eq + 1);
        const std::filesystem::path lock_dir = std::filesystem::absolute(lock_path).parent_path();

        std::string rel;
        std::string caps;
        std::string git_url;
        std::string git_rev;
        if (rest.starts_with("git+")) {
            const std::string url_and_ref = rest.substr(4);
            const auto hash = url_and_ref.find('#');
            const std::string raw_url = hash == std::string::npos ? url_and_ref : url_and_ref.substr(0, hash);
            const std::string ref = hash == std::string::npos ? "" : url_and_ref.substr(hash + 1);
            git_url = url_and_ref;
            if (const auto err = fetch_git_pkg(lock_dir, name, raw_url, ref, rel, git_rev)) {
                return usage_error(*err);
            }
        } else {
            const auto colon = rest.find(':');
            rel = colon == std::string::npos ? rest : rest.substr(0, colon);
            caps = colon == std::string::npos ? "" : rest.substr(colon + 1);
        }

        const std::string full = (lock_dir / rel).lexically_normal().string();
        const auto bytes = salus::cli::read_file(full);
        if (!bytes) return usage_error("cannot read package source '" + full + "'");
        const std::string digest = salus::replay::source_digest(*bytes);
        const std::string tree_digest = salus::project::package_tree_digest(name, full, lock_dir.string());
        const std::string sig = sign_entry(key, name, rel, digest, tree_digest, git_url, git_rev, caps);

        auto entries = load_entries(lock_path, key, true);
        entries[name] = LockEntry{name, rel, digest, tree_digest, sig, git_url, git_rev, caps};
        if (!write_entries(lock_path, entries)) return usage_error("cannot write lockfile '" + lock_path + "'");
        std::cout << "locked " << name << " (" << digest << ") in " << lock_path << '\n';
        return exit_ok;
    }
    if (sub == "remove") {
        std::string key = salus::project::default_lock_key();
        int i = 3;
        while (i + 2 < argc) {
            if (std::string_view(argv[i]) == "--key") { key = argv[i + 1]; i += 2; }
            else break;
        }
        if (i + 1 != argc - 1)
            return usage_error("expected pkg remove [--key KEY] FILE.salproj|salus.lock NAME");
        std::string lock_path = argv[i];
        if (salus::project::is_manifest(lock_path)) {
            lock_path = (std::filesystem::path(lock_path).parent_path() / "salus.lock").string();
        }
        const std::string target = argv[i + 1];
        auto entries = load_entries(lock_path, key, false);
        if (entries.erase(target) == 0) return usage_error("package '" + target + "' not found in " + lock_path);
        if (!write_entries(lock_path, entries)) return usage_error("cannot write lockfile '" + lock_path + "'");
        std::cout << "removed " << target << " from " << lock_path << '\n';
        return exit_ok;
    }
    if (sub == "update") {
        std::string key = salus::project::default_lock_key();
        int i = 3;
        while (i + 1 < argc) {
            if (std::string_view(argv[i]) == "--key" && i + 2 < argc) { key = argv[i + 1]; i += 2; }
            else break;
        }
        if (i >= argc || i + 2 < argc)
            return usage_error("expected pkg update [--key KEY] FILE.salproj|salus.lock [NAME]");
        std::string lock_path = argv[i];
        if (salus::project::is_manifest(lock_path)) {
            lock_path = (std::filesystem::path(lock_path).parent_path() / "salus.lock").string();
        }
        const std::string filter = (i + 1 < argc) ? std::string(argv[i + 1]) : "";
        const std::filesystem::path lock_dir = std::filesystem::absolute(lock_path).parent_path();
        auto entries = load_entries(lock_path, key, false);
        std::size_t updated = 0;
        for (auto& [name, e] : entries) {
            if (!filter.empty() && name != filter) continue;
            if (!e.git_url.empty()) {
                const auto hash = e.git_url.find('#');
                const std::string raw_url = hash == std::string::npos ? e.git_url : e.git_url.substr(0, hash);
                const std::string ref = hash == std::string::npos ? "" : e.git_url.substr(hash + 1);
                if (const auto err = fetch_git_pkg(lock_dir, name, raw_url, ref, e.path, e.git_rev)) {
                    return usage_error(*err);
                }
            }
            const std::string full = (lock_dir / e.path).lexically_normal().string();
            const auto bytes = salus::cli::read_file(full);
            if (!bytes) return usage_error("cannot read package source '" + full + "'");
            e.digest = salus::replay::source_digest(*bytes);
            e.tree_digest = salus::project::package_tree_digest(name, full, lock_dir.string());
            e.sig = sign_entry(key, name, e.path, e.digest, e.tree_digest, e.git_url, e.git_rev, e.caps);
            ++updated;
        }
        if (!filter.empty() && updated == 0) return usage_error("package '" + filter + "' not found in " + lock_path);
        if (!write_entries(lock_path, entries)) return usage_error("cannot write lockfile '" + lock_path + "'");
        std::cout << "updated " << updated << " package(s) in " << lock_path << '\n';
        return exit_ok;
    }
    if (sub == "vendor") {
        std::string key = salus::project::default_lock_key();
        std::string out_dir;
        int i = 3;
        while (i + 1 < argc) {
            const std::string_view flag = argv[i];
            if (flag == "--key" && i + 2 < argc) { key = argv[i + 1]; i += 2; }
            else if (flag == "--out" && i + 2 < argc) { out_dir = argv[i + 1]; i += 2; }
            else break;
        }
        if (i != argc - 1)
            return usage_error("expected pkg vendor [--key KEY] [--out DIR] FILE.salproj|salus.lock");
        std::string root_lock = argv[i];
        if (salus::project::is_manifest(root_lock)) {
            root_lock = (std::filesystem::path(root_lock).parent_path() / "salus.lock").string();
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(root_lock, ec) || ec) {
            return usage_error("cannot read lockfile '" + root_lock + "'");
        }
        const std::filesystem::path root_abs = std::filesystem::absolute(root_lock, ec);
        const std::filesystem::path vendor_root =
            out_dir.empty() ? (root_abs.parent_path() / "vendor") : std::filesystem::absolute(out_dir, ec);
        std::filesystem::create_directories(vendor_root, ec);
        if (ec) return usage_error("cannot create vendor directory '" + vendor_root.string() + "'");

        std::vector<std::filesystem::path> queue{root_abs};
        std::set<std::string> visited;
        std::size_t vendored = 0;
        for (std::size_t qi = 0; qi < queue.size(); ++qi) {
            const auto lp = queue[qi];
            const auto canon = std::filesystem::weakly_canonical(lp, ec);
            const std::string vkey = ec ? lp.string() : canon.string();
            if (!visited.insert(vkey).second) continue;

            const auto lock_dir = lp.parent_path();
            const auto verified = salus::project::verify_lockfile(lp.string(), key, true);
            for (const auto& p : verified) {
                const std::filesystem::path resolved(p.resolved_path);
                std::filesystem::path src_dir = resolved.parent_path();
                if (!p.git_url.empty()) {
                    const std::filesystem::path pkg_root = lock_dir / ".salus-build" / "pkgs" / p.name;
                    if (std::filesystem::is_directory(pkg_root, ec) && !ec) src_dir = pkg_root;
                }
                const std::filesystem::path dst_dir = vendor_root / p.name;
                if (!is_safe_pkg_name(p.name) || !is_safe_child(vendor_root, dst_dir)) {
                    return usage_error("vendor: unsafe package name '" + p.name + "'");
                }
                std::filesystem::remove_all(dst_dir, ec);
                copy_tree_no_symlinks(src_dir, dst_dir, ec);
                ++vendored;
                const auto child = resolved.parent_path() / "salus.lock";
                if (std::filesystem::is_regular_file(child, ec) && !ec) queue.push_back(child);
            }
        }
        std::cout << "vendored " << vendored << " package(s) into " << vendor_root.string() << '\n';
        return exit_ok;
    }
    if (sub == "install") {
        std::string key = salus::project::default_lock_key();
        std::string vendor_opt;
        bool offline = false;
        int i = 3;
        while (i + 1 < argc) {
            const std::string_view flag = argv[i];
            if (flag == "--key" && i + 2 < argc) { key = argv[i + 1]; i += 2; }
            else if (flag == "--offline" && !offline) { offline = true; ++i; }
            else if (flag == "--vendor" && i + 2 < argc) { vendor_opt = argv[i + 1]; i += 2; }
            else break;
        }
        if (i != argc - 1)
            return usage_error("expected pkg install [--offline] [--vendor DIR] [--key KEY] FILE.salproj|salus.lock");
        std::string root_lock = argv[i];
        if (salus::project::is_manifest(root_lock)) {
            root_lock = (std::filesystem::path(root_lock).parent_path() / "salus.lock").string();
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(root_lock, ec) || ec) {
            return usage_error("cannot read lockfile '" + root_lock + "'");
        }
        const std::filesystem::path root_abs = std::filesystem::absolute(root_lock, ec);
        const std::filesystem::path vendor_root =
            vendor_opt.empty() ? (root_abs.parent_path() / "vendor") : std::filesystem::absolute(vendor_opt, ec);
#ifdef _WIN32
        const std::string devnull = " >NUL 2>&1";
#else
        const std::string devnull = " >/dev/null 2>&1";
#endif
        std::vector<std::filesystem::path> queue{root_abs};
        std::set<std::string> visited;
        std::size_t restored = 0;
        std::size_t verified_total = 0;
        for (std::size_t qi = 0; qi < queue.size(); ++qi) {
            const auto lp = queue[qi];
            const auto canon = std::filesystem::weakly_canonical(lp, ec);
            const std::string vkey = ec ? lp.string() : canon.string();
            if (!visited.insert(vkey).second) continue;

            const auto lock_dir = lp.parent_path();
            const auto raw_pkgs = salus::project::verify_lockfile(lp.string(), key, false);
            for (const auto& p : raw_pkgs) {
                if (!p.git_url.empty()) {
                    const std::filesystem::path pkgs_dir = lock_dir / ".salus-build" / "pkgs";
                    std::filesystem::create_directories(pkgs_dir, ec);
                    const std::filesystem::path dest = pkgs_dir / p.name;
                    if (!is_safe_pkg_name(p.name) || !is_safe_child(pkgs_dir, dest)) {
                        return usage_error("install: unsafe package name '" + p.name + "'");
                    }
                    if (offline) {
                        if (!std::filesystem::is_regular_file(p.resolved_path, ec) || ec) {
                            const std::filesystem::path vsrc = vendor_root / p.name;
                            if (!is_safe_child(vendor_root, vsrc) || !std::filesystem::is_directory(vsrc, ec) || ec) {
                                return usage_error("offline install: missing vendored package '" + p.name +
                                                   "' in '" + vendor_root.string() + "'");
                            }
                            std::filesystem::remove_all(dest, ec);
                            copy_tree_no_symlinks(vsrc, dest, ec);
                            if (ec) {
                                return usage_error("offline install: failed to copy vendored package '" + p.name + "'");
                            }
                            ++restored;
                        }
                        continue;
                    }
                    const auto hash = p.git_url.find('#');
                    const std::string raw_url = hash == std::string::npos ? p.git_url : p.git_url.substr(0, hash);
                    if (!is_valid_git_url_cli(raw_url)) {
                        return usage_error("install: invalid git URL '" + raw_url + "'");
                    }
                    if (!is_hex40_str(p.git_rev)) {
                        return usage_error("install: git package '" + p.name + "' requires a pinned 40-hex git_rev");
                    }
                    bool needs_checkout = true;
                    std::string cur;
                    if (std::filesystem::is_directory(dest / ".git", ec) && !ec &&
                        run_git({"-C", dest.string(), "rev-parse", "HEAD"}, &cur) && cur == p.git_rev) {
                        needs_checkout = false;
                    }
                    if (needs_checkout) {
                        if (!std::filesystem::is_directory(dest / ".git", ec) || ec) {
                            if (std::filesystem::exists(dest, ec)) std::filesystem::remove_all(dest, ec);
                            if (!run_git({"clone", "--", raw_url, dest.string()}))
                                return usage_error("git clone failed for '" + raw_url + "'");
                        } else {
                            if (!run_git({"-C", dest.string(), "fetch", "origin"}))
                                return usage_error("git fetch failed for '" + raw_url + "'");
                        }
                        if (!run_git({"-C", dest.string(), "checkout", "--detach", p.git_rev, "--"})) {
                            return usage_error("git checkout failed for pinned rev '" + p.git_rev + "'");
                        }
                        std::string post_rev;
                        if (!run_git({"-C", dest.string(), "rev-parse", "HEAD"}, &post_rev) || post_rev != p.git_rev) {
                            return usage_error("git HEAD mismatch after checkout for '" + p.name + "'");
                        }
                        ++restored;
                    }
                }
            }
            const auto verified = salus::project::verify_lockfile(lp.string(), key, true);
            verified_total += verified.size();
            for (const auto& p : verified) {
                const auto dep_dir = std::filesystem::path(p.resolved_path).parent_path();
                const auto child = dep_dir / "salus.lock";
                if (std::filesystem::is_regular_file(child, ec) && !ec) queue.push_back(child);
            }
        }
        std::cout << "installed " << restored
                  << (offline ? " vendored package(s), verified " : " git package(s), verified ")
                  << verified_total << " locked package(s)\n";
        return exit_ok;
    }
    if (sub == "tree") {
        bool as_json = false;
        std::string key = salus::project::default_lock_key();
        int i = 3;
        while (i + 1 < argc) {
            const std::string_view flag = argv[i];
            if (flag == "--json" && !as_json) { as_json = true; ++i; }
            else if (flag == "--key" && i + 2 < argc) { key = argv[i + 1]; i += 2; }
            else break;
        }
        if (i != argc - 1)
            return usage_error("expected pkg tree [--json] [--key KEY] FILE.salproj|salus.lock");
        std::string root_lock = argv[i];
        if (salus::project::is_manifest(root_lock)) {
            root_lock = (std::filesystem::path(root_lock).parent_path() / "salus.lock").string();
        }
        struct TreeNode {
            salus::project::LockedPackage pkg;
            std::vector<TreeNode> deps;
        };
        std::set<std::string> active;
        std::function<std::vector<TreeNode>(const std::filesystem::path&)> build_tree;
        build_tree = [&](const std::filesystem::path& lp) -> std::vector<TreeNode> {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(lp, ec) || ec) return {};
            const auto canon = std::filesystem::weakly_canonical(lp, ec);
            const std::string vkey = ec ? lp.string() : canon.string();
            if (!active.insert(vkey).second) return {};
            std::vector<TreeNode> nodes;
            for (const auto& p : salus::project::verify_lockfile(lp.string(), key, true)) {
                TreeNode node{p, {}};
                const auto child = std::filesystem::path(p.resolved_path).parent_path() / "salus.lock";
                if (std::filesystem::is_regular_file(child, ec) && !ec) {
                    node.deps = build_tree(child);
                }
                nodes.push_back(std::move(node));
            }
            active.erase(vkey);
            return nodes;
        };
        const auto nodes = build_tree(std::filesystem::path(root_lock));
        if (as_json) {
            std::function<void(const std::vector<TreeNode>&)> emit_json;
            emit_json = [&](const std::vector<TreeNode>& list) {
                std::cout << '[';
                for (std::size_t idx = 0; idx < list.size(); ++idx) {
                    const auto& n = list[idx];
                    if (idx) std::cout << ',';
                    std::cout << "{\"name\":" << json_escape(n.pkg.name)
                              << ",\"path\":" << json_escape(n.pkg.path)
                              << ",\"digest\":" << json_escape(n.pkg.digest);
                    if (!n.pkg.git_rev.empty()) std::cout << ",\"git_rev\":" << json_escape(n.pkg.git_rev);
                    std::cout << ",\"dependencies\":";
                    emit_json(n.deps);
                    std::cout << '}';
                }
                std::cout << ']';
            };
            std::cout << "{\"lockfile\":" << json_escape(root_lock) << ",\"packages\":";
            emit_json(nodes);
            std::cout << "}\n";
        } else {
            std::function<void(const std::vector<TreeNode>&, const std::string&)> emit_text;
            emit_text = [&](const std::vector<TreeNode>& list, const std::string& prefix) {
                for (std::size_t idx = 0; idx < list.size(); ++idx) {
                    const bool last = (idx + 1 == list.size());
                    const auto& n = list[idx];
                    std::cout << prefix << (last ? "\\- " : "|- ") << n.pkg.name << ' '
                              << n.pkg.digest.substr(0, std::min<std::size_t>(16, n.pkg.digest.size()));
                    if (!n.pkg.git_rev.empty()) std::cout << " @" << n.pkg.git_rev.substr(0, 12);
                    std::cout << '\n';
                    emit_text(n.deps, prefix + (last ? "   " : "|  "));
                }
            };
            std::cout << root_lock << '\n';
            emit_text(nodes, "");
        }
        return exit_ok;
    }
    if (sub == "lock") {
        std::string key = salus::project::default_lock_key();
        std::string out_path;
        std::vector<std::string> specs;
        for (int i = 3; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--key" && i + 1 < argc) { key = argv[++i]; }
            else if (arg == "-o" && i + 1 < argc) { out_path = argv[++i]; }
            else specs.emplace_back(arg);
        }
        if (out_path.empty() || specs.empty())
            return usage_error("expected pkg lock [--key KEY] -o salus.lock NAME=PATH[:CAP1,CAP2] ...");
        const std::filesystem::path lock_dir = std::filesystem::absolute(out_path).parent_path();
        std::ostringstream buf;
        buf << "# salus.lock v1\n";
        std::sort(specs.begin(), specs.end());
        for (const auto& spec : specs) {
            const auto eq = spec.find('=');
            if (eq == std::string::npos || eq == 0) return usage_error("invalid package spec '" + spec + "'");
            const std::string name = spec.substr(0, eq);
            if (!is_safe_pkg_name(name)) return usage_error("invalid package name '" + name + "'");
            const std::string rest = spec.substr(eq + 1);
            const auto colon = rest.find(':');
            const std::string rel = colon == std::string::npos ? rest : rest.substr(0, colon);
            const std::string caps = colon == std::string::npos ? "" : rest.substr(colon + 1);
            if (!is_safe_lock_str(rel) || !is_safe_lock_str(caps)) {
                return usage_error("unsafe character in package lock entry '" + name + "'");
            }
            const std::filesystem::path rel_p(rel);
            if (rel_p.is_absolute()) {
                return usage_error("absolute package path '" + rel + "' is not allowed in salus.lock");
            }
            const std::string full = (lock_dir / rel).lexically_normal().string();
            const auto bytes = salus::cli::read_file(full);
            if (!bytes) return usage_error("cannot read package source '" + full + "'");
            const std::string digest = salus::replay::source_digest(*bytes);
            const std::string tree_digest = salus::project::package_tree_digest(name, full, lock_dir.string());
            const std::string sig = sign_entry(key, name, rel, digest, tree_digest, "", "", caps);
            buf << "\n[package]\n"
                << "name = \"" << name << "\"\n"
                << "path = \"" << rel << "\"\n"
                << "digest = \"" << digest << "\"\n";
            if (!tree_digest.empty()) buf << "tree_digest = \"" << tree_digest << "\"\n";
            buf << "signature = \"" << sig << "\"\n";
            if (!caps.empty()) {
                buf << "capabilities = \"" << caps << "\"\n"
                    << "granted = \"" << caps << "\"\n";
            }
        }
        return salus::cli::write_file_atomic(out_path, buf.str(), false) ? exit_ok : exit_usage;
    }
    return usage_error("expected pkg verify, lock, add, remove, update, install, tree or list");
}

int bindgen_command(int argc, char** argv) {
    bool as_json = false;
    int i = 2;
    while (i + 1 < argc) {
        if (std::string_view(argv[i]) == "--json" && !as_json) { as_json = true; ++i; }
        else break;
    }
    if (i != argc - 1) return usage_error("expected bindgen [--json] HEADER.h");
    const std::string path = argv[i];
    const auto text = salus::cli::read_file(path);
    if (!text) return usage_error("cannot read C header '" + path + "'");

    auto trim_sv = [](std::string_view s) -> std::string {
        const auto a = s.find_first_not_of(" \t\r\n");
        if (a == std::string_view::npos) return {};
        const auto b = s.find_last_not_of(" \t\r\n");
        return std::string(s.substr(a, b - a + 1));
    };

    auto map_c_type = [&](std::string raw, int line) -> std::optional<std::string> {
        raw = trim_sv(raw);
        bool is_const = false;
        if (raw.starts_with("const ")) { is_const = true; raw = trim_sv(raw.substr(6)); }
        bool is_ptr = false;
        if (!raw.empty() && raw.back() == '*') {
            is_ptr = true;
            raw.pop_back();
            raw = trim_sv(raw);
            if (raw.starts_with("const ")) { is_const = true; raw = trim_sv(raw.substr(6)); }
        }
        if (raw.find('*') != std::string::npos) {
            report(path, {{line, 1}, "E_SYNTAX", "multi-level pointer '" + raw + "' is not representable in Salus C ABI"});
            return std::nullopt;
        }
        std::string base;
        if (raw == "void") base = is_ptr ? "u8" : "void";
        else if (raw == "int" || raw == "int32_t") base = "i32";
        else if (raw == "long" || raw == "int64_t" || raw == "size_t") base = "i64";
        else if (raw == "uint8_t" || raw == "unsigned char" || raw == "char") base = "u8";
        else if (raw == "uint16_t") base = "u16";
        else if (raw == "uint32_t" || raw == "unsigned int") base = "u32";
        else if (raw == "uint64_t" || raw == "unsigned long" || raw == "unsigned long long") base = "u64";
        else if (raw == "double") base = "f64";
        else if (raw == "float") base = "f32";
        else if (raw == "bool" || raw == "_Bool") base = "bool";
        else if (raw.starts_with("struct ")) base = trim_sv(raw.substr(7));
        else {
            report(path, {{line, 1}, "E_SYNTAX", "unsupported C type '" + raw + "' in bindgen"});
            return std::nullopt;
        }
        if (is_ptr) return (is_const ? "*const " : "*mut ") + base;
        return base;
    };

    struct Decl {
        std::string name;
        int line;
        std::vector<std::pair<std::string, std::string>> params;
        std::string ret;
    };
    std::vector<Decl> decls;
    std::set<std::string> opaque_structs;

    std::istringstream in(*text);
    std::string raw_line;
    int line_no = 0;
    while (std::getline(in, raw_line)) {
        ++line_no;
        std::string line = trim_sv(raw_line);
        if (line.empty() || line.starts_with("//") || line.starts_with("#") || line.starts_with("/*")) continue;
        if (line.find("union ") != std::string::npos || line.starts_with("union ")) {
            report(path, {{line_no, 1}, "E_SYNTAX", "C union declarations are not representable in safe Salus FFI"});
            return exit_diagnosed;
        }
        if (line.find("...") != std::string::npos) {
            report(path, {{line_no, 1}, "E_SYNTAX", "C variadic functions ('...') are not representable in Salus FFI"});
            return exit_diagnosed;
        }
        if (line.find("(*") != std::string::npos) {
            report(path, {{line_no, 1}, "E_SYNTAX", "C function pointer declarations are not representable in Salus FFI"});
            return exit_diagnosed;
        }
        if (line.starts_with("struct ") && line.ends_with(';') && line.find('(') == std::string::npos) {
            std::string sname = trim_sv(line.substr(7, line.size() - 8));
            if (!sname.empty()) opaque_structs.insert(sname);
            continue;
        }
        const auto open = line.find('(');
        const auto close = line.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close < open || !line.ends_with(';')) continue;
        const std::string header = trim_sv(line.substr(0, open));
        const auto split = header.find_last_of(" \t*");
        if (split == std::string::npos) continue;
        const std::string ret_raw = trim_sv(header.substr(0, split + (header[split] == '*' ? 1 : 0)));
        const std::string fn_name = trim_sv(header.substr(split + 1));
        const auto ret_mapped = map_c_type(ret_raw, line_no);
        if (!ret_mapped) return exit_diagnosed;

        Decl d{fn_name, line_no, {}, *ret_mapped};
        const std::string params_raw = trim_sv(line.substr(open + 1, close - open - 1));
        if (!params_raw.empty() && params_raw != "void") {
            std::size_t pos = 0;
            int idx = 0;
            while (pos <= params_raw.size()) {
                const auto comma = params_raw.find(',', pos);
                std::string p = trim_sv(comma == std::string::npos ? params_raw.substr(pos)
                                                                   : params_raw.substr(pos, comma - pos));
                const auto psplit = p.find_last_of(" \t*");
                if (psplit == std::string::npos) {
                    report(path, {{line_no, 1}, "E_SYNTAX", "malformed C parameter '" + p + "'"});
                    return exit_diagnosed;
                }
                std::string ptype_raw = trim_sv(p.substr(0, psplit + (p[psplit] == '*' ? 1 : 0)));
                std::string pname = trim_sv(p.substr(psplit + 1));
                if (pname.empty()) pname = "arg" + std::to_string(idx);
                const auto ptype = map_c_type(ptype_raw, line_no);
                if (!ptype) return exit_diagnosed;
                d.params.emplace_back(pname, *ptype);
                ++idx;
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        }
        decls.push_back(std::move(d));
    }

    const std::string stem = std::filesystem::path(path).stem().string();
    if (as_json) {
        std::cout << "{\"module\":" << json_escape("ffi." + stem) << ",\"opaque_structs\":[";
        std::size_t si = 0;
        for (const auto& s : opaque_structs) { if (si++) std::cout << ','; std::cout << json_escape(s); }
        std::cout << "],\"functions\":[";
        for (std::size_t di = 0; di < decls.size(); ++di) {
            const auto& d = decls[di];
            if (di) std::cout << ',';
            std::cout << "{\"name\":" << json_escape(d.name) << ",\"line\":" << d.line
                      << ",\"return\":" << json_escape(d.ret) << ",\"params\":[";
            for (std::size_t pi = 0; pi < d.params.size(); ++pi) {
                if (pi) std::cout << ',';
                std::cout << "{\"name\":" << json_escape(d.params[pi].first)
                          << ",\"type\":" << json_escape(d.params[pi].second) << '}';
            }
            std::cout << "]}";
        }
        std::cout << "]}\n";
    } else {
        std::cout << "module ffi." << stem << ";\n\n";
        for (const auto& s : opaque_structs) std::cout << "struct " << s << ";\n";
        if (!opaque_structs.empty()) std::cout << '\n';
        std::cout << "extern \"C\" {\n";
        for (const auto& d : decls) {
            std::cout << "    fn " << d.name << '(';
            for (std::size_t pi = 0; pi < d.params.size(); ++pi) {
                if (pi) std::cout << ", ";
                std::cout << d.params[pi].first << ": " << d.params[pi].second;
            }
            std::cout << ')';
            if (d.ret != "void") std::cout << " -> " << d.ret;
            std::cout << ";\n";
        }
        std::cout << "}\n";
    }
    return exit_ok;
}

} // namespace salus::cli_sub
