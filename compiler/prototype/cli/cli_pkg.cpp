#include "cli_subcommands.hpp"
#include "cli_file.hpp"
#include "project.hpp"
#include "replay_fingerprint.hpp"
#include "syntax.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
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
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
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

void walk_program_ast(const salus::Program& program, const AstWalkCallbacks& callbacks) {
    std::function<void(const salus::Expr&, const std::string&, bool, bool)> walk_expr;
    std::function<void(const std::vector<salus::Statement>&, const std::string&, bool, bool)> walk_stmts;
    std::function<void(const salus::Function&, const std::string&)> walk_fn;

    walk_expr = [&](const salus::Expr& e, const std::string& fn_name, bool has_allow, bool in_loop) {
        if (callbacks.on_expr) callbacks.on_expr(e, fn_name, has_allow, in_loop);
        const bool is_closure = e.kind == salus::Expr::Kind::Closure ||
                                e.kind == salus::Expr::Kind::MoveClosure ||
                                e.kind == salus::Expr::Kind::AsyncMove;
        const bool is_loop = e.kind == salus::Expr::Kind::While || e.kind == salus::Expr::Kind::WhileLet ||
                             e.kind == salus::Expr::Kind::For || e.kind == salus::Expr::Kind::Loop;
        for (std::size_t ai = 0; ai < e.args.size(); ++ai) {
            bool arg_in_loop = in_loop;
            if (e.kind == salus::Expr::Kind::For) arg_in_loop = (ai == 1) ? true : in_loop;
            else if (is_loop) arg_in_loop = true;
            else if (is_closure) arg_in_loop = false;
            walk_expr(e.args[ai], fn_name, has_allow, arg_in_loop);
        }
        walk_stmts(e.body, fn_name, has_allow, is_closure ? false : (is_loop ? true : in_loop));
    };

    walk_stmts = [&](const std::vector<salus::Statement>& stmts, const std::string& fn_name,
                     bool parent_allow, bool in_loop) {
        for (const auto& st : stmts) {
            if (callbacks.on_stmt) callbacks.on_stmt(st, fn_name);
            const bool stmt_allow = parent_allow || st.plaintext_allow.has_value();
            for (const auto& v : st.values) walk_expr(v, fn_name, stmt_allow, in_loop);
            if (st.function) walk_fn(*st.function, fn_name + "::" + st.function->name);
        }
    };

    walk_fn = [&](const salus::Function& fn, const std::string& fn_name) {
        for (const auto& c : fn.contracts) walk_expr(c.predicate, fn_name, false, false);
        for (const auto& def : fn.defaults) {
            if (def) walk_fn(*def, fn_name + "::default");
        }
        walk_stmts(fn.body, fn_name, false, false);
    };

    for (const auto& fn : program.functions) walk_fn(fn, fn.name);
    for (const auto& st : program.structures) {
        if (st.destructor) walk_fn(*st.destructor, st.name + "::~" + st.name);
    }
}

bool expr_contains_method(const salus::Expr& root, std::string_view method_name) {
    bool found = false;
    std::function<void(const salus::Expr&)> visit_expr;
    std::function<void(const std::vector<salus::Statement>&)> visit_stmts;
    visit_expr = [&](const salus::Expr& e) {
        if (found) return;
        if (e.kind == salus::Expr::Kind::Method && e.text == method_name) {
            found = true;
            return;
        }
        for (const auto& a : e.args) {
            visit_expr(a);
            if (found) return;
        }
        visit_stmts(e.body);
    };
    visit_stmts = [&](const std::vector<salus::Statement>& stmts) {
        for (const auto& st : stmts) {
            if (found) return;
            for (const auto& v : st.values) {
                visit_expr(v);
                if (found) return;
            }
            if (st.function) {
                for (const auto& c : st.function->contracts) {
                    visit_expr(c.predicate);
                    if (found) return;
                }
                for (const auto& def : st.function->defaults) {
                    if (def) visit_stmts(def->body);
                    if (found) return;
                }
                visit_stmts(st.function->body);
            }
        }
    };
    visit_expr(root);
    return found;
}

void enforce_safety_class(const salus::Program& program, const salus::detail::Analysis* analysis,
                          const salus::detail::Callers* callers, std::optional<char> cli_cls) {
    salus::detail::enforce_safety_class(program, analysis, callers, cli_cls);
}

void enforce_safety_class(const salus::Program& program, std::optional<char> cli_cls) {
    salus::detail::enforce_safety_class(program, nullptr, nullptr, cli_cls);
}

void enforce_safety_class(const salus::Program& program, char cls) {
    salus::detail::enforce_safety_class(program, nullptr, nullptr, cls ? std::optional<char>(cls) : std::nullopt);
}
int pkg_command(int argc, char** argv) {
    if (argc < 3) return usage_error("expected pkg verify|lock|add|remove|update|install|tree|list|vendor ...");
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

    auto require_lock_key = [](const std::string& key) -> bool {
        if (!key.empty()) return true;
        std::cerr << "error [E_PROJECT]: lockfile signing key is required; set SALUS_LOCK_KEY or pass --key\n";
        return false;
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
        if (!require_lock_key(key)) return exit_diagnosed;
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
        if (!require_lock_key(key)) return exit_diagnosed;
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
        if (!require_lock_key(key)) return exit_diagnosed;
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
        if (!require_lock_key(key)) return exit_diagnosed;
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
        if (!require_lock_key(key)) return exit_diagnosed;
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
        if (!require_lock_key(key)) return exit_diagnosed;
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
        if (!require_lock_key(key)) return exit_diagnosed;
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
        if (!require_lock_key(key)) return exit_diagnosed;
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
    return usage_error("expected pkg verify, lock, add, remove, update, install, tree, list or vendor");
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
        const auto a = s.find_first_not_of(" \t\r\n\f\v");
        if (a == std::string_view::npos) return {};
        const auto b = s.find_last_not_of(" \t\r\n\f\v");
        return std::string(s.substr(a, b - a + 1));
    };

    auto is_c_keyword = [](std::string_view t) {
        return t == "auto" || t == "break" || t == "case" || t == "char" || t == "const" ||
               t == "continue" || t == "default" || t == "do" || t == "double" || t == "else" ||
               t == "enum" || t == "extern" || t == "float" || t == "for" || t == "goto" ||
               t == "if" || t == "inline" || t == "int" || t == "long" || t == "register" ||
               t == "restrict" || t == "return" || t == "short" || t == "signed" ||
               t == "sizeof" || t == "static" || t == "struct" || t == "switch" ||
               t == "typedef" || t == "union" || t == "unsigned" || t == "void" ||
               t == "volatile" || t == "while" || t == "bool" || t == "_Alignas" ||
               t == "_Alignof" || t == "_Atomic" || t == "_Bool" || t == "_Complex" ||
               t == "_Generic" || t == "_Imaginary" || t == "_Noreturn" ||
               t == "_Static_assert" || t == "_Thread_local";
    };

    auto is_valid_c_ident = [](std::string_view s) {
        if (s.empty()) return false;
        const unsigned char first = static_cast<unsigned char>(s[0]);
        if (!std::isalpha(first) && s[0] != '_') return false;
        return std::ranges::all_of(s, [](unsigned char c) { return std::isalnum(c) || c == '_'; });
    };

    struct CTypeMap {
        std::optional<std::string> mapped;
        bool known_unsupported = false;
        std::optional<std::string> struct_tag{};
        std::string c_compat{};
        std::string ret_c_compat{};
    };

    auto canonical_c_int_kind = []<typename T>() -> std::string {
        if constexpr (std::is_same_v<T, signed char>) return "schar";
        else if constexpr (std::is_same_v<T, unsigned char>) return "uchar";
        else if constexpr (std::is_same_v<T, char>) return "char";
        else if constexpr (std::is_same_v<T, short>) return "short";
        else if constexpr (std::is_same_v<T, unsigned short>) return "ushort";
        else if constexpr (std::is_same_v<T, int>) return "int";
        else if constexpr (std::is_same_v<T, unsigned int>) return "uint";
        else if constexpr (std::is_same_v<T, long>) return "long";
        else if constexpr (std::is_same_v<T, unsigned long>) return "ulong";
        else if constexpr (std::is_same_v<T, long long>) return "llong";
        else if constexpr (std::is_same_v<T, unsigned long long>) return "ullong";
        return "unknown";
    };

    auto map_c_type = [&](std::string raw, int line, bool emit_diag = true) -> CTypeMap {
        raw = trim_sv(raw);
        std::vector<std::string> tokens;
        for (std::size_t k = 0; k < raw.size();) {
            if (std::isspace(static_cast<unsigned char>(raw[k]))) {
                ++k;
                continue;
            }
            if (raw[k] == '*') {
                tokens.emplace_back("*");
                ++k;
                continue;
            }
            std::size_t end = k;
            while (end < raw.size() && !std::isspace(static_cast<unsigned char>(raw[end])) && raw[end] != '*') ++end;
            tokens.push_back(raw.substr(k, end - k));
            k = end;
        }
        std::size_t stars = 0;
        std::size_t star_pos = tokens.size();
        for (std::size_t k = 0; k < tokens.size(); ++k) {
            if (tokens[k] == "*") {
                ++stars;
                if (star_pos == tokens.size()) star_pos = k;
            }
        }
        if (stars > 1) {
            if (emit_diag)
                report(path, {{line, 1}, "E_SYNTAX", "multi-level pointer '" + raw + "' is not representable in Salus C ABI"});
            return {std::nullopt, true};
        }
        auto is_qualifier = [](std::string_view t) {
            return t == "const" || t == "volatile" || t == "restrict";
        };
        bool is_ptr = (stars == 1);
        bool is_const = false;
        bool is_volatile = false;
        bool top_const = false;
        bool top_volatile = false;
        bool top_restrict = false;
        std::vector<std::string> base_tokens;
        const std::size_t scan_end = is_ptr ? star_pos : tokens.size();
        for (std::size_t k = 0; k < scan_end; ++k) {
            const std::string& tk = tokens[k];
            if (tk == "restrict") {
                if (emit_diag)
                    report(path, {{line, 1}, "E_SYNTAX", "'restrict' qualifier requires a pointer type in bindgen"});
                return {std::nullopt, true};
            }
            if (tk == "struct" && (k + 1 >= scan_end || is_qualifier(tokens[k + 1]))) {
                if (emit_diag)
                    report(path, {{line, 1}, "E_SYNTAX", "unsupported C struct type '" + raw + "' in bindgen"});
                return {std::nullopt, true};
            }
        }
        if (is_ptr) {
            for (std::size_t k = star_pos + 1; k < tokens.size(); ++k) {
                if (!is_qualifier(tokens[k])) {
                    if (emit_diag) report(path, {{line, 1}, "E_SYNTAX", "unsupported C type '" + raw + "' in bindgen"});
                    return {std::nullopt, false};
                }
                if (tokens[k] == "const") top_const = true;
                else if (tokens[k] == "volatile") top_volatile = true;
                else if (tokens[k] == "restrict") top_restrict = true;
            }
            for (std::size_t k = 0; k < star_pos; ++k) {
                if (tokens[k] == "const") is_const = true;
                else if (tokens[k] == "volatile") is_volatile = true;
                else if (!is_qualifier(tokens[k])) base_tokens.push_back(tokens[k]);
            }
        } else {
            for (const auto& t : tokens) {
                if (t == "const") top_const = true;
                else if (t == "volatile") top_volatile = true;
                else if (!is_qualifier(t)) base_tokens.push_back(t);
            }
        }
        auto is_int_spec = [](std::string_view t) {
            return t == "signed" || t == "unsigned" || t == "char" || t == "short" || t == "int" || t == "long";
        };
        std::string base;
        std::string c_base;
        std::optional<std::string> struct_tag;
        if (base_tokens.size() == 1 && !is_int_spec(base_tokens[0])) {
            const std::string& bk = base_tokens[0];
            if (bk == "void") {
                base = is_ptr ? "u8" : "void";
                c_base = "void";
            } else if (bk == "int32_t") {
                base = "i32";
                c_base = canonical_c_int_kind.template operator()<std::int32_t>();
            } else if (bk == "int64_t") {
                base = "i64";
                c_base = canonical_c_int_kind.template operator()<std::int64_t>();
            } else if (bk == "size_t") {
                base = "usize";
                c_base = canonical_c_int_kind.template operator()<std::size_t>();
            } else if (bk == "int8_t") {
                base = "i8";
                c_base = canonical_c_int_kind.template operator()<std::int8_t>();
            } else if (bk == "int16_t") {
                base = "i16";
                c_base = canonical_c_int_kind.template operator()<std::int16_t>();
            } else if (bk == "uint8_t") {
                base = "u8";
                c_base = canonical_c_int_kind.template operator()<std::uint8_t>();
            } else if (bk == "uint16_t") {
                base = "u16";
                c_base = canonical_c_int_kind.template operator()<std::uint16_t>();
            } else if (bk == "uint32_t") {
                base = "u32";
                c_base = canonical_c_int_kind.template operator()<std::uint32_t>();
            } else if (bk == "uint64_t") {
                base = "u64";
                c_base = canonical_c_int_kind.template operator()<std::uint64_t>();
            } else if (bk == "double") {
                base = "f64";
                c_base = "double";
            } else if (bk == "float") {
                base = "f32";
                c_base = "float";
            } else if (bk == "bool" || bk == "_Bool") {
                base = "bool";
                c_base = "bool";
            } else {
                if (emit_diag) report(path, {{line, 1}, "E_SYNTAX", "unsupported C type '" + raw + "' in bindgen"});
                return {std::nullopt, is_c_keyword(bk)};
            }
        } else if (base_tokens.size() == 2 && base_tokens[0] == "struct") {
            if (!is_valid_c_ident(base_tokens[1]) || is_c_keyword(base_tokens[1]) ||
                salus::is_reserved_keyword_or_unsupported_primitive(base_tokens[1]) ||
                salus::is_reserved_builtin_type_name(base_tokens[1])) {
                if (emit_diag) report(path, {{line, 1}, "E_SYNTAX", "unsupported C struct type '" + raw + "' in bindgen"});
                return {std::nullopt, true};
            }
            if (!is_ptr) {
                if (emit_diag)
                    report(path, {{line, 1}, "E_SYNTAX",
                                  "C struct '" + base_tokens[1] + "' by value is not representable in Salus FFI; pass by pointer ('struct " +
                                      base_tokens[1] + "*')"});
                return {std::nullopt, true};
            }
            base = base_tokens[1];
            struct_tag = base;
            c_base = "struct:" + base_tokens[1];
        } else if (!base_tokens.empty() && std::ranges::all_of(base_tokens, is_int_spec)) {
            int n_signed = 0, n_unsigned = 0, n_char = 0, n_short = 0, n_int = 0, n_long = 0;
            for (const auto& t : base_tokens) {
                if (t == "signed") ++n_signed;
                else if (t == "unsigned") ++n_unsigned;
                else if (t == "char") ++n_char;
                else if (t == "short") ++n_short;
                else if (t == "int") ++n_int;
                else if (t == "long") ++n_long;
            }
            const bool bad_combo = n_signed > 1 || n_unsigned > 1 || (n_signed && n_unsigned) ||
                                   n_char > 1 || n_short > 1 || n_int > 1 || n_long > 2 ||
                                   (n_char && (n_short || n_int || n_long)) || (n_short && n_long);
            if (bad_combo) {
                if (emit_diag) report(path, {{line, 1}, "E_SYNTAX", "unsupported C type '" + raw + "' in bindgen"});
                return {std::nullopt, true};
            }
            if (n_char) {
                if (n_signed) {
                    base = "i8";
                    c_base = "schar";
                } else if (n_unsigned || is_ptr) {
                    base = "u8";
                    c_base = n_unsigned ? "uchar" : "char";
                } else {
                    if (emit_diag)
                        report(path, {{line, 1}, "E_SYNTAX",
                                      "plain C 'char' by value has target-dependent signedness; use 'signed char'/'int8_t' (i8) or 'unsigned char'/'uint8_t' (u8) in bindgen"});
                    return {std::nullopt, true};
                }
            } else if (n_short) {
                base = n_unsigned ? "u16" : "i16";
                c_base = n_unsigned ? "ushort" : "short";
            } else if (n_long) {
                base = n_unsigned ? "u64" : "i64";
                if (n_long == 1) c_base = n_unsigned ? "ulong" : "long";
                else c_base = n_unsigned ? "ullong" : "llong";
            } else {
                base = n_unsigned ? "u32" : "i32";
                c_base = n_unsigned ? "uint" : "int";
            }
        } else {
            const bool all_kw = !base_tokens.empty() && std::ranges::all_of(base_tokens, is_c_keyword);
            if (emit_diag) report(path, {{line, 1}, "E_SYNTAX", "unsupported C type '" + raw + "' in bindgen"});
            return {std::nullopt, all_kw};
        }
        std::string c_compat = is_ptr
            ? ("ptr[" + std::string(is_const ? "const " : "") + std::string(is_volatile ? "volatile " : "") + "]" +
               c_base)
            : c_base;
        std::string ret_c_compat = "top[" + std::string(top_const ? "const " : "") +
                                   std::string(top_volatile ? "volatile " : "") +
                                   std::string(top_restrict ? "restrict " : "") + "]" + c_compat;
        if (is_ptr) {
            return {(is_const ? "*const " : "*mut ") + base, false, struct_tag,
                    std::move(c_compat), std::move(ret_c_compat)};
        }
        return {base, false, struct_tag, std::move(c_compat), std::move(ret_c_compat)};
    };

    struct Decl {
        std::string name;
        int line;
        std::vector<std::pair<std::string, std::string>> params;
        std::string ret;
        std::vector<std::string> param_c_compat;
        std::string ret_c_compat;
    };
    std::vector<Decl> decls;
    std::set<std::string> opaque_structs;
    std::set<std::string> file_scope_structs;
    std::set<std::string> defined_structs;
    std::unordered_map<std::string, std::size_t> proto_scoped_structs;
    std::size_t proto_seq = 0;

    auto is_valid_tag = [&](std::string_view s) {
        return is_valid_c_ident(s) && !is_c_keyword(s) &&
               !salus::is_reserved_keyword_or_unsupported_primitive(s) &&
               !salus::is_reserved_builtin_type_name(s);
    };
    auto register_file_scope_tag = [&](const std::string& tag, bool is_def, bool add_opaque, int ln) -> bool {
        if (proto_scoped_structs.contains(tag)) {
            report(path, {{ln, 1}, "E_SYNTAX",
                          "C struct tag '" + tag + "' is used in both prototype scope and file scope "
                          "(incompatible C types); forward-declare 'struct " + tag +
                              ";' before using it in parameters"});
            return false;
        }
        if (is_def && !defined_structs.insert(tag).second) {
            report(path, {{ln, 1}, "E_SYNTAX", "duplicate C struct definition 'struct " + tag + "' in bindgen"});
            return false;
        }
        file_scope_structs.insert(tag);
        if (add_opaque) opaque_structs.insert(tag);
        return true;
    };
    auto register_param_tag = [&](const std::string& tag, std::size_t decl_proto_id, int ln) -> bool {
        if (!file_scope_structs.contains(tag)) {
            if (const auto it = proto_scoped_structs.find(tag);
                it != proto_scoped_structs.end() && it->second != decl_proto_id) {
                report(path, {{ln, 1}, "E_SYNTAX",
                              "C struct tag '" + tag + "' appears in multiple function prototype scopes "
                              "without a file-scope 'struct " + tag + ";' declaration (incompatible C types)"});
                return false;
            }
            proto_scoped_structs.emplace(tag, decl_proto_id);
        }
        opaque_structs.insert(tag);
        return true;
    };

    // Pass 0: apply C11 translation-phase backslash-newline line splicing and normalize CRLF/CR,
    // retaining a byte-level mapping back to 1-based physical lines.
    std::string spliced;
    std::vector<int> spliced_lines;
    spliced.reserve(text->size());
    spliced_lines.reserve(text->size());
    int eof_line = 1;
    {
        const std::string_view raw = *text;
        int phys_line = 1;
        for (std::size_t idx = 0; idx < raw.size();) {
            if (raw[idx] == '\\' && idx + 1 < raw.size() &&
                (raw[idx + 1] == '\n' || raw[idx + 1] == '\r')) {
                const bool crlf = (raw[idx + 1] == '\r' && idx + 2 < raw.size() && raw[idx + 2] == '\n');
                idx += crlf ? 3 : 2;
                ++phys_line;
                continue;
            }
            if (raw[idx] == '\r') {
                spliced.push_back('\n');
                spliced_lines.push_back(phys_line);
                ++phys_line;
                idx += (idx + 1 < raw.size() && raw[idx + 1] == '\n') ? 2 : 1;
                continue;
            }
            if (raw[idx] == '\n') {
                spliced.push_back('\n');
                spliced_lines.push_back(phys_line);
                ++phys_line;
                ++idx;
                continue;
            }
            spliced.push_back(raw[idx]);
            spliced_lines.push_back(phys_line);
            ++idx;
        }
        eof_line = phys_line;
    }

    auto line_of = [&](const std::vector<int>& lines, std::size_t idx) -> int {
        return idx < lines.size() ? lines[idx] : eof_line;
    };
    auto advance_quoted = [&](std::string_view src, const std::vector<int>* in_lines,
                              std::size_t& idx, std::string* out, std::vector<int>* out_lines,
                              bool report_unterminated) -> bool {
        const char quote = src[idx];
        const int start_line = in_lines ? line_of(*in_lines, idx) : 1;
        auto emit = [&](std::size_t pos) {
            if (out) out->push_back(src[pos]);
            if (out_lines) out_lines->push_back(in_lines ? line_of(*in_lines, pos) : 1);
        };
        emit(idx++);
        while (idx < src.size()) {
            const char p = src[idx];
            if (p == '\\' && idx + 1 < src.size()) {
                if (src[idx + 1] == '\n') break;
                emit(idx++);
                emit(idx++);
                continue;
            }
            if (p == '\n') break;
            emit(idx++);
            if (p == quote) return true;
        }
        if (report_unterminated) {
            report(path, {{start_line, 1}, "E_SYNTAX", "unterminated literal in C header in bindgen"});
        }
        return false;
    };
    auto advance_line_comment = [](std::string_view src, std::size_t& idx) {
        idx += 2;
        while (idx < src.size() && src[idx] != '\n') ++idx;
    };
    auto advance_block_comment = [&](std::string_view src, const std::vector<int>& in_lines,
                                     std::size_t& idx, bool& crossed_newline) -> bool {
        const int start_line = line_of(in_lines, idx);
        idx += 2;
        while (idx < src.size()) {
            if (src[idx] == '*' && idx + 1 < src.size() && src[idx + 1] == '/') {
                idx += 2;
                return true;
            }
            if (src[idx] == '\n') crossed_newline = true;
            ++idx;
        }
        report(path, {{start_line, 1}, "E_SYNTAX", "unterminated C block comment in bindgen"});
        return false;
    };

    // Pass 1: strip preprocessor lines and C comments while preserving physical line numbers.
    std::string stripped;
    std::vector<int> stripped_lines;
    stripped.reserve(spliced.size());
    stripped_lines.reserve(spliced.size());
    {
        const std::string_view src = spliced;
        bool at_line_start = true;
        for (std::size_t idx = 0; idx < src.size();) {
            const char ch = src[idx];
            if (ch == '\n') {
                stripped.push_back('\n');
                stripped_lines.push_back(spliced_lines[idx]);
                at_line_start = true;
                ++idx;
                continue;
            }
            if (at_line_start && ch == '#') {
                while (idx < src.size() && src[idx] != '\n') {
                    const char p = src[idx];
                    if (p == '/' && idx + 1 < src.size() && src[idx + 1] == '/') {
                        advance_line_comment(src, idx);
                        continue;
                    }
                    if (p == '/' && idx + 1 < src.size() && src[idx + 1] == '*') {
                        bool dummy_nl = false;
                        if (!advance_block_comment(src, spliced_lines, idx, dummy_nl)) return exit_diagnosed;
                        continue;
                    }
                    if (p == '"' || p == '\'') {
                        (void)advance_quoted(src, &spliced_lines, idx, nullptr, nullptr, false);
                        continue;
                    }
                    ++idx;
                }
                at_line_start = false;
                continue;
            }
            if (ch == '/' && idx + 1 < src.size() && src[idx + 1] == '/') {
                stripped.push_back(' ');
                stripped_lines.push_back(spliced_lines[idx]);
                advance_line_comment(src, idx);
                at_line_start = false;
                continue;
            }
            if (ch == '/' && idx + 1 < src.size() && src[idx + 1] == '*') {
                stripped.push_back(' ');
                stripped_lines.push_back(spliced_lines[idx]);
                bool crossed_nl = false;
                if (!advance_block_comment(src, spliced_lines, idx, crossed_nl)) return exit_diagnosed;
                if (crossed_nl) at_line_start = true;
                continue;
            }
            if (ch == '"' || ch == '\'') {
                if (!advance_quoted(src, &spliced_lines, idx, &stripped, &stripped_lines, true)) return exit_diagnosed;
                at_line_start = false;
                continue;
            }
            if (ch == ' ' || ch == '\t' || ch == '\f' || ch == '\v') {
                stripped.push_back(' ');
                stripped_lines.push_back(spliced_lines[idx]);
                ++idx;
                continue;
            }
            stripped.push_back(ch);
            stripped_lines.push_back(spliced_lines[idx]);
            at_line_start = false;
            ++idx;
        }
    }

    auto tokenize_c = [&](std::string_view sv) {
        std::vector<std::string> toks;
        for (std::size_t idx = 0; idx < sv.size();) {
            const unsigned char ch = static_cast<unsigned char>(sv[idx]);
            if (std::isspace(ch)) { ++idx; continue; }
            if (sv[idx] == '"' || sv[idx] == '\'') {
                std::string lit;
                (void)advance_quoted(sv, nullptr, idx, &lit, nullptr, false);
                toks.push_back(std::move(lit));
                continue;
            }
            if (idx + 2 < sv.size() && sv[idx] == '.' && sv[idx + 1] == '.' && sv[idx + 2] == '.') {
                toks.emplace_back("...");
                idx += 3;
                continue;
            }
            if (std::isalnum(ch) || ch == '_') {
                std::size_t end = idx;
                while (end < sv.size()) {
                    const unsigned char ec = static_cast<unsigned char>(sv[end]);
                    if (!std::isalnum(ec) && ec != '_') break;
                    ++end;
                }
                toks.emplace_back(sv.substr(idx, end - idx));
                idx = end;
                continue;
            }
            toks.emplace_back(1, sv[idx]);
            ++idx;
        }
        return toks;
    };
    auto reject_unrepresentable = [&](const std::vector<std::string>& toks, int ln) -> bool {
        if (std::ranges::find(toks, "union") != toks.end()) {
            report(path, {{ln, 1}, "E_SYNTAX", "C union declarations are not representable in safe Salus FFI"});
            return true;
        }
        if (std::ranges::find(toks, "...") != toks.end()) {
            report(path, {{ln, 1}, "E_SYNTAX", "C variadic functions ('...') are not representable in Salus FFI"});
            return true;
        }
        for (std::size_t k = 0; k + 1 < toks.size(); ++k) {
            if (toks[k] == "(" && toks[k + 1] == "*") {
                report(path, {{ln, 1}, "E_SYNTAX", "C function pointer declarations are not representable in Salus FFI"});
                return true;
            }
        }
        return false;
    };
    auto scan_struct_tags_in_tokens = [&](const std::vector<std::string>& toks, int ln) -> bool {
        for (std::size_t k = 0; k < toks.size(); ++k) {
            if (toks[k] != "struct") continue;
            if (k + 1 < toks.size() && toks[k + 1] == "{") continue;
            if (k + 1 >= toks.size() || !is_valid_tag(toks[k + 1])) {
                report(path, {{ln, 1}, "E_SYNTAX", "invalid C struct declaration in bindgen"});
                return false;
            }
            const bool is_def = (k + 2 < toks.size() && toks[k + 2] == "{");
            if (!register_file_scope_tag(toks[k + 1], is_def, false, ln)) return false;
        }
        return true;
    };
    auto find_matching_brace_pos = [&](std::string_view sv, std::size_t open_pos) -> std::size_t {
        int depth = 0;
        for (std::size_t idx = open_pos; idx < sv.size();) {
            if (sv[idx] == '"' || sv[idx] == '\'') {
                (void)advance_quoted(sv, nullptr, idx, nullptr, nullptr, false);
                continue;
            }
            if (sv[idx] == '{') ++depth;
            else if (sv[idx] == '}' && --depth == 0) return idx;
            ++idx;
        }
        return std::string_view::npos;
    };

    // Pass 2: split top-level C declarations by ';' and finalize top-level C function definitions at closing '}'.
    struct RawDecl {
        int line;
        std::string text;
        bool is_fn_def = false;
    };
    std::vector<RawDecl> raw_decls;
    {
        int brace_depth = 0;
        int open_brace_line = 1;
        int paren_depth = 0;
        int bkt_depth = 0;
        int decl_line = 0;
        bool has_top_eq = false;
        bool saw_top_tok = false;
        bool saw_top_fn_parens = false;
        bool cur_block_is_fn_body = false;
        char last_top_non_ws = '\0';
        std::string cur;
        auto reset_decl_state = [&]() {
            cur.clear();
            decl_line = 0;
            paren_depth = 0;
            bkt_depth = 0;
            has_top_eq = false;
            saw_top_tok = false;
            saw_top_fn_parens = false;
            cur_block_is_fn_body = false;
            last_top_non_ws = '\0';
        };
        for (std::size_t idx = 0; idx < stripped.size();) {
            const int line_now = line_of(stripped_lines, idx);
            if (stripped[idx] == '\n') {
                if (!cur.empty() && cur.back() != ' ') cur.push_back(' ');
                ++idx;
                continue;
            }
            const char ch = stripped[idx];
            if (ch == '"' || ch == '\'') {
                if (decl_line == 0) decl_line = line_now;
                if (brace_depth == 0) {
                    if (paren_depth == 0) saw_top_tok = true;
                    last_top_non_ws = ch;
                }
                (void)advance_quoted(stripped, nullptr, idx, &cur, nullptr, false);
                continue;
            }
            if (ch == ' ' && cur.empty()) { ++idx; continue; }
            if (decl_line == 0) decl_line = line_now;
            if (brace_depth == 0) {
                if (ch == '{') {
                    open_brace_line = line_now;
                    cur_block_is_fn_body =
                        (paren_depth == 0 && bkt_depth == 0 && !has_top_eq &&
                         saw_top_fn_parens && last_top_non_ws == ')');
                    brace_depth = 1;
                    cur.push_back(ch);
                    ++idx;
                    continue;
                }
                if (ch == '}') {
                    report(path, {{line_now, 1}, "E_SYNTAX", "unmatched '}' in C header in bindgen"});
                    return exit_diagnosed;
                }
                if (ch == ';') {
                    cur.push_back(';');
                    std::string trimmed = trim_sv(cur);
                    if (!trimmed.empty() && trimmed != ";") {
                        raw_decls.push_back({decl_line, std::move(trimmed), false});
                    }
                    reset_decl_state();
                    ++idx;
                    continue;
                }
                if (ch == '=') {
                    if (paren_depth == 0 && bkt_depth == 0) has_top_eq = true;
                    last_top_non_ws = '=';
                } else if (ch == '[') {
                    ++bkt_depth;
                    last_top_non_ws = '[';
                } else if (ch == ']') {
                    if (bkt_depth > 0) --bkt_depth;
                    last_top_non_ws = ']';
                } else if (ch == '(') {
                    if (paren_depth == 0 && bkt_depth == 0 && saw_top_tok) saw_top_fn_parens = true;
                    ++paren_depth;
                    last_top_non_ws = '(';
                } else if (ch == ')') {
                    if (paren_depth > 0) --paren_depth;
                    last_top_non_ws = ')';
                } else if (ch != ' ') {
                    if (paren_depth == 0 && bkt_depth == 0) saw_top_tok = true;
                    last_top_non_ws = ch;
                }
                cur.push_back(ch);
                ++idx;
                continue;
            }
            if (ch == '{') {
                ++brace_depth;
                cur.push_back(ch);
                ++idx;
                continue;
            }
            if (ch == '}') {
                --brace_depth;
                cur.push_back(ch);
                if (brace_depth == 0) {
                    if (cur_block_is_fn_body) {
                        std::string trimmed = trim_sv(cur);
                        if (!trimmed.empty()) {
                            raw_decls.push_back({decl_line, std::move(trimmed), true});
                        }
                        reset_decl_state();
                    } else {
                        saw_top_tok = true;
                        saw_top_fn_parens = false;
                        paren_depth = 0;
                        last_top_non_ws = '}';
                    }
                }
                ++idx;
                continue;
            }
            cur.push_back(ch);
            ++idx;
        }
        const std::string trailing = trim_sv(cur);
        if (!trailing.empty()) {
            const auto trailing_toks = tokenize_c(trailing);
            if (reject_unrepresentable(trailing_toks, decl_line ? decl_line : eof_line)) {
                return exit_diagnosed;
            }
        }
        if (brace_depth != 0) {
            report(path, {{open_brace_line, 1}, "E_SYNTAX", "unterminated '{' in C header in bindgen"});
            return exit_diagnosed;
        }
        if (!trailing.empty()) {
            report(path, {{decl_line ? decl_line : eof_line, 1}, "E_SYNTAX",
                          "unterminated C declaration missing ';' in bindgen"});
            return exit_diagnosed;
        }
    }

    // Pass 3: classify each declaration, register C11 file-scope struct tags, and parse prototypes.
    auto is_decl_qualifier = [](std::string_view t) {
        return t == "const" || t == "volatile" || t == "restrict" || t == "_Atomic";
    };
    auto is_storage_or_spec = [&](std::string_view t) {
        return is_decl_qualifier(t) || t == "static" || t == "extern" || t == "inline" ||
               t == "_Noreturn";
    };
    auto is_non_decl_ident_kw = [&](std::string_view t) {
        return is_c_keyword(t) || is_storage_or_spec(t) || t == "struct" || t == "union" ||
               t == "enum" || t == "typedef" || t == "void" || t == "char" || t == "short" ||
               t == "int" || t == "long" || t == "float" || t == "double" || t == "signed" ||
               t == "unsigned" || t == "_Bool" || t == "_Complex" || t == "_Imaginary" ||
               t == "auto" || t == "register" || t == "_Alignas" || t == "_Static_assert" ||
               t == "_Thread_local";
    };
    auto is_valid_decl_suffix = [&](const std::vector<std::string>& suf_toks) -> bool {
        if (suf_toks.empty() || suf_toks.back() != ";") return false;
        if (suf_toks.size() == 1) return true;
        std::size_t k = 0;
        const std::size_t n = suf_toks.size() - 1;
        while (k < n) {
            while (k < n && (suf_toks[k] == "*" || is_decl_qualifier(suf_toks[k]))) ++k;
            if (k >= n || !is_valid_c_ident(suf_toks[k]) || is_non_decl_ident_kw(suf_toks[k])) return false;
            ++k;
            while (k < n && suf_toks[k] == "[") {
                int bkt = 1;
                ++k;
                while (k < n && bkt > 0) {
                    if (suf_toks[k] == "[") ++bkt;
                    else if (suf_toks[k] == "]") --bkt;
                    else if (suf_toks[k] == ";" || suf_toks[k] == "{" || suf_toks[k] == "}") return false;
                    ++k;
                }
                if (bkt != 0) return false;
            }
            if (k < n && suf_toks[k] == "=") {
                ++k;
                int bdepth = 0;
                int pdepth = 0;
                int sdepth = 0;
                const std::size_t init_start = k;
                while (k < n) {
                    const std::string& t = suf_toks[k];
                    if (t == ";") return false;
                    if (t == "," && bdepth == 0 && pdepth == 0 && sdepth == 0) break;
                    if (t == "{") ++bdepth;
                    else if (t == "}") { if (--bdepth < 0) return false; }
                    else if (t == "(") ++pdepth;
                    else if (t == ")") { if (--pdepth < 0) return false; }
                    else if (t == "[") ++sdepth;
                    else if (t == "]") { if (--sdepth < 0) return false; }
                    ++k;
                }
                if (k == init_start || bdepth != 0 || pdepth != 0 || sdepth != 0) return false;
            }
            if (k < n) {
                if (suf_toks[k] != "," || k + 1 >= n) return false;
                ++k;
            }
        }
        return true;
    };
    auto find_trailing_brace_open = [&](std::string_view sv) -> std::size_t {
        if (sv.empty() || sv.back() != '}') return std::string_view::npos;
        int depth = 0;
        std::size_t last_open = std::string_view::npos;
        for (std::size_t idx = 0; idx < sv.size();) {
            if (sv[idx] == '"' || sv[idx] == '\'') {
                (void)advance_quoted(sv, nullptr, idx, nullptr, nullptr, false);
                continue;
            }
            if (sv[idx] == '{') {
                if (depth == 0) last_open = idx;
                ++depth;
            } else if (sv[idx] == '}') {
                if (depth > 0) --depth;
            }
            ++idx;
        }
        return depth == 0 ? last_open : std::string_view::npos;
    };

    for (auto& [line_no, raw_line, is_fn_def] : raw_decls) {
        std::string line = raw_line;
        if (is_fn_def) {
            const auto body_open = find_trailing_brace_open(line);
            if (body_open == std::string_view::npos) {
                report(path, {{line_no, 1}, "E_SYNTAX", "unmatched '{' in C header in bindgen"});
                return exit_diagnosed;
            }
            line = trim_sv(line.substr(0, body_open));
        }
        const auto toks = tokenize_c(line);
        if (toks.empty()) continue;
        if (reject_unrepresentable(toks, line_no)) return exit_diagnosed;

        std::size_t brace_tok = toks.size();
        std::size_t paren_tok = toks.size();
        int tok_bdepth = 0;
        int tok_bkt_depth = 0;
        int tok_pdepth = 0;
        for (std::size_t k = 0; k < toks.size(); ++k) {
            if (toks[k] == "{") {
                if (tok_bdepth == 0 && brace_tok == toks.size()) brace_tok = k;
                ++tok_bdepth;
            } else if (toks[k] == "}") {
                if (tok_bdepth > 0) --tok_bdepth;
            } else if (tok_bdepth == 0) {
                if (toks[k] == "[") ++tok_bkt_depth;
                else if (toks[k] == "]") { if (tok_bkt_depth > 0) --tok_bkt_depth; }
                else if (toks[k] == "(") {
                    if (tok_bkt_depth == 0 && tok_pdepth == 0 && paren_tok == toks.size()) paren_tok = k;
                    ++tok_pdepth;
                } else if (toks[k] == ")") {
                    if (tok_pdepth > 0) --tok_pdepth;
                }
            }
        }

        std::size_t spec_start = 0;
        while (spec_start < toks.size() && is_storage_or_spec(toks[spec_start])) ++spec_start;
        if (spec_start < toks.size() && toks[spec_start] == "struct" &&
            (paren_tok == toks.size() || brace_tok < paren_tok)) {
            if (brace_tok == spec_start + 1 || brace_tok == spec_start + 2) {
                std::optional<std::string> outer_tag;
                if (brace_tok == spec_start + 2) {
                    if (!is_valid_tag(toks[spec_start + 1])) {
                        report(path, {{line_no, 1}, "E_SYNTAX",
                                      "invalid C struct declaration '" + raw_line + "' in bindgen"});
                        return exit_diagnosed;
                    }
                    outer_tag = toks[spec_start + 1];
                    if (!register_file_scope_tag(*outer_tag, true, false, line_no)) return exit_diagnosed;
                }

                const auto open_brace = line.find('{');
                const auto close_brace = find_matching_brace_pos(line, open_brace);
                if (close_brace == std::string::npos) {
                    report(path, {{line_no, 1}, "E_SYNTAX",
                                  "invalid C struct declaration '" + raw_line + "' in bindgen"});
                    return exit_diagnosed;
                }
                const auto body_toks = tokenize_c(std::string_view(line).substr(
                    open_brace + 1, close_brace - open_brace - 1));
                if (!scan_struct_tags_in_tokens(body_toks, line_no)) return exit_diagnosed;

                const std::string suffix = trim_sv(line.substr(close_brace + 1));
                if (paren_tok == toks.size()) {
                    const auto suf_toks = tokenize_c(suffix);
                    if (!is_valid_decl_suffix(suf_toks)) {
                        report(path, {{line_no, 1}, "E_SYNTAX",
                                      "invalid C declaration after struct definition '" + raw_line + "' in bindgen"});
                        return exit_diagnosed;
                    }
                    continue;
                }
                if (is_fn_def) continue;
                if (!outer_tag) {
                    report(path, {{line_no, 1}, "E_SYNTAX",
                                  "unsupported anonymous C struct return type in bindgen"});
                    return exit_diagnosed;
                }
                std::string qual_prefix;
                for (std::size_t q = 0; q < spec_start; ++q) {
                    qual_prefix += toks[q];
                    qual_prefix.push_back(' ');
                }
                line = qual_prefix + "struct " + *outer_tag + " " + suffix;
            } else {
                if (spec_start + 1 >= toks.size() || !is_valid_tag(toks[spec_start + 1])) {
                    report(path, {{line_no, 1}, "E_SYNTAX",
                                  "invalid C opaque struct declaration '" + raw_line + "' in bindgen"});
                    return exit_diagnosed;
                }
                if (spec_start == 0 && toks.size() == 3 && toks[2] == ";") {
                    if (!register_file_scope_tag(toks[1], false, true, line_no)) return exit_diagnosed;
                    continue;
                }
                if (spec_start + 2 < toks.size()) {
                    std::vector<std::string> suf_toks(
                        toks.begin() + static_cast<std::ptrdiff_t>(spec_start + 2), toks.end());
                    if (is_valid_decl_suffix(suf_toks)) {
                        if (!register_file_scope_tag(toks[spec_start + 1], false, false, line_no)) {
                            return exit_diagnosed;
                        }
                        continue;
                    }
                }
                report(path, {{line_no, 1}, "E_SYNTAX",
                              "invalid C opaque struct declaration '" + raw_line + "' in bindgen"});
                return exit_diagnosed;
            }
        } else if (brace_tok < toks.size() && paren_tok == toks.size()) {
            if (!scan_struct_tags_in_tokens(toks, line_no)) return exit_diagnosed;
            const auto open_brace = line.find('{');
            const auto close_brace = find_matching_brace_pos(line, open_brace);
            if (close_brace == std::string::npos) {
                report(path, {{line_no, 1}, "E_SYNTAX",
                              "invalid C brace declaration '" + raw_line + "' in bindgen"});
                return exit_diagnosed;
            }
            const auto suf_toks = tokenize_c(trim_sv(line.substr(close_brace + 1)));
            if (!is_valid_decl_suffix(suf_toks)) {
                report(path, {{line_no, 1}, "E_SYNTAX",
                              "invalid C declaration after brace block '" + raw_line + "' in bindgen"});
                return exit_diagnosed;
            }
            continue;
        }

        if (is_fn_def) {
            const auto open = line.find('(');
            if (open != std::string::npos) {
                const std::string header = trim_sv(line.substr(0, open));
                if (!scan_struct_tags_in_tokens(tokenize_c(header), line_no)) return exit_diagnosed;
            }
            continue;
        }

        const auto open = line.find('(');
        const auto close = line.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close < open || !line.ends_with(';')) continue;
        const std::string header = trim_sv(line.substr(0, open));
        if (header.find('=') != std::string::npos) continue;
        if (!trim_sv(line.substr(close + 1, line.size() - close - 2)).empty()) {
            report(path, {{line_no, 1}, "E_SYNTAX",
                          "unsupported trailing tokens in C prototype '" + line + "' in bindgen"});
            return exit_diagnosed;
        }
        const auto split = header.find_last_of(" \t*");
        if (split == std::string::npos) continue;
        const std::string ret_raw = trim_sv(header.substr(0, split + (header[split] == '*' ? 1 : 0)));
        const std::string fn_name = trim_sv(header.substr(split + 1));
        if (!is_valid_c_ident(fn_name) || is_c_keyword(fn_name) ||
            salus::is_reserved_keyword_or_unsupported_primitive(fn_name) ||
            salus::is_reserved_builtin_type_name(fn_name)) {
            report(path, {{line_no, 1}, "E_SYNTAX", "invalid C function identifier '" + fn_name + "' in bindgen"});
            return exit_diagnosed;
        }
        const auto ret_mapped = map_c_type(ret_raw, line_no);
        if (!ret_mapped.mapped) return exit_diagnosed;
        if (ret_mapped.struct_tag) {
            if (!register_file_scope_tag(*ret_mapped.struct_tag, false, true, line_no)) return exit_diagnosed;
        }

        const std::size_t decl_proto_id = ++proto_seq;
        auto scoped_param_compat = [&](const CTypeMap& tm) -> std::string {
            if (tm.struct_tag && !file_scope_structs.contains(*tm.struct_tag)) {
                const std::string needle = "struct:" + *tm.struct_tag;
                std::string out = tm.c_compat;
                if (const auto pos = out.rfind(needle); pos != std::string::npos) {
                    out.replace(pos, needle.size(),
                                "proto#" + std::to_string(decl_proto_id) + ":" + *tm.struct_tag);
                }
                return out;
            }
            return tm.c_compat;
        };

        Decl d{fn_name, line_no, {}, *ret_mapped.mapped, {}, ret_mapped.ret_c_compat};
        const std::string params_raw = trim_sv(line.substr(open + 1, close - open - 1));
        if (!params_raw.empty() && params_raw != "void") {
            std::vector<std::pair<std::string, std::string>> raw_params;
            std::set<std::string> used_names;
            std::set<std::string> seen_c_param_names;
            std::size_t pos = 0;
            while (pos <= params_raw.size()) {
                const auto comma = params_raw.find(',', pos);
                std::string p = trim_sv(comma == std::string::npos ? params_raw.substr(pos)
                                                                   : params_raw.substr(pos, comma - pos));
                if (p.empty()) {
                    report(path, {{line_no, 1}, "E_SYNTAX", "malformed empty C parameter in bindgen"});
                    return exit_diagnosed;
                }
                if (p.find('[') != std::string::npos || p.find(']') != std::string::npos) {
                    report(path, {{line_no, 1}, "E_SYNTAX", "unsupported C array declarator '" + p + "' in bindgen; pass a pointer instead"});
                    return exit_diagnosed;
                }
                const auto bare = map_c_type(p, line_no, false);
                if (bare.mapped) {
                    if (*bare.mapped == "void") {
                        report(path, {{line_no, 1}, "E_SYNTAX", "invalid 'void' parameter in bindgen; only a lone '(void)' parameter list is allowed"});
                        return exit_diagnosed;
                    }
                    if (bare.struct_tag) {
                        if (!register_param_tag(*bare.struct_tag, decl_proto_id, line_no)) return exit_diagnosed;
                    }
                    raw_params.emplace_back("", *bare.mapped);
                    d.param_c_compat.push_back(scoped_param_compat(bare));
                } else if (bare.known_unsupported) {
                    (void)map_c_type(p, line_no, true);
                    return exit_diagnosed;
                } else {
                    const auto psplit = p.find_last_of(" \t*");
                    if (psplit == std::string::npos) {
                        report(path, {{line_no, 1}, "E_SYNTAX", "malformed C parameter '" + p + "'"});
                        return exit_diagnosed;
                    }
                    std::string ptype_raw = trim_sv(p.substr(0, psplit + (p[psplit] == '*' ? 1 : 0)));
                    std::string pname = trim_sv(p.substr(psplit + 1));
                    if (!is_valid_c_ident(pname) || is_c_keyword(pname)) {
                        report(path, {{line_no, 1}, "E_SYNTAX", "unsupported C parameter '" + p + "' in bindgen"});
                        return exit_diagnosed;
                    }
                    const auto ptype = map_c_type(ptype_raw, line_no, true);
                    if (!ptype.mapped) return exit_diagnosed;
                    if (*ptype.mapped == "void") {
                        report(path, {{line_no, 1}, "E_SYNTAX", "invalid 'void' parameter '" + p + "' in bindgen"});
                        return exit_diagnosed;
                    }
                    if (!seen_c_param_names.insert(pname).second) {
                        report(path, {{line_no, 1}, "E_SYNTAX",
                                      "duplicate C parameter name '" + pname + "' in bindgen"});
                        return exit_diagnosed;
                    }
                    if (ptype.struct_tag) {
                        if (!register_param_tag(*ptype.struct_tag, decl_proto_id, line_no)) return exit_diagnosed;
                    }
                    if (!salus::is_reserved_keyword_or_unsupported_primitive(pname)) used_names.insert(pname);
                    raw_params.emplace_back(pname, *ptype.mapped);
                    d.param_c_compat.push_back(scoped_param_compat(ptype));
                }
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
            for (std::size_t idx = 0; idx < raw_params.size(); ++idx) {
                auto& [pname, ptype] = raw_params[idx];
                if (pname.empty()) {
                    std::size_t n = idx;
                    while (used_names.contains("arg" + std::to_string(n))) ++n;
                    pname = "arg" + std::to_string(n);
                    used_names.insert(pname);
                } else if (salus::is_reserved_keyword_or_unsupported_primitive(pname)) {
                    std::string cand = pname + "_";
                    for (std::size_t k = 1; used_names.contains(cand); ++k) {
                        cand = pname + "_" + std::to_string(k);
                    }
                    pname = std::move(cand);
                    used_names.insert(pname);
                }
                d.params.emplace_back(pname, ptype);
            }
        }
        bool duplicate = false;
        for (const auto& prev : decls) {
            if (prev.name != d.name) continue;
            const bool same_sig = (prev.ret_c_compat == d.ret_c_compat && prev.param_c_compat == d.param_c_compat);
            if (!same_sig) {
                report(path, {{line_no, 1}, "E_SYNTAX",
                              "conflicting C prototype redeclaration for '" + d.name + "' in bindgen"});
                return exit_diagnosed;
            }
            duplicate = true;
            break;
        }
        if (!duplicate) decls.push_back(std::move(d));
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
