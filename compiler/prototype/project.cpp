#include "project.hpp"

#include "cli_file.hpp"
#include "replay_fingerprint.hpp"
#include "third_party/monocypher/monocypher.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <system_error>

namespace salus::project {
namespace {

std::string anchored(const std::filesystem::path& base, const std::string& text) {
    return (base / text).lexically_normal().string();
}

std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return std::string(s.substr(first, last - first + 1));
}

std::string unquote(std::string_view s, const std::string& file, int line) {
    const std::string t = trim(s);
    if (t.size() < 2 || t.front() != '"' || t.back() != '"')
        throw LoadError{file, {{line, 1}, "E_PROJECT", "expected a double-quoted string value in salus.lock"}, 1};
    return t.substr(1, t.size() - 2);
}

std::set<std::string> split_csv(std::string_view s) {
    std::set<std::string> out;
    std::size_t pos = 0;
    while (pos <= s.size()) {
        const auto comma = s.find(',', pos);
        const std::string item = trim(comma == std::string_view::npos ? s.substr(pos) : s.substr(pos, comma - pos));
        if (!item.empty()) out.insert(item);
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    return out;
}

} // namespace

// 편집기의 선언 문법 검사와 달리 실제 파일에서 읽은 상대 경로는 프로젝트 디렉터리를 기준으로 고정한다. 호출자의 작업 디렉터리에 의존하지 않는다.
Manifest load(const std::string& path) {
    const std::optional<std::string> source = cli::read_file(path);
    if (!source) throw LoadError{path, {{}, "E_PROJECT_IO", "cannot read the project manifest"}, 2};
    return load(path, *source);
}

Manifest load(const std::string& path, std::string_view source) {
    Manifest manifest;
    try {
        manifest = parse(source);
    } catch (const Diagnostic& d) {
        throw LoadError{path, d, 1};
    }

    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    if (ec) throw LoadError{path, {{}, "E_PROJECT_IO", "cannot resolve the manifest directory: " + ec.message()}, 2};
    const std::filesystem::path base = absolute.parent_path();

    manifest.entry = anchored(base, manifest.entry);
    manifest.checks = anchored(base, manifest.checks);
    if (manifest.requirements) manifest.requirements = anchored(base, *manifest.requirements);
    return manifest;
}

bool is_manifest(const std::string& path) {
    return std::filesystem::path(path).extension().string() == ".salproj";
}

std::string module_root(const Manifest& manifest) {
    return std::filesystem::path(manifest.entry).parent_path().string();
}

std::string default_lock_key() {
    if (const char* env_key = std::getenv("SALUS_LOCK_KEY"); env_key && *env_key) {
        return std::string(env_key);
    }
    return "salus-default-lock-key";
}

namespace {

std::string blake2b_keyed_hex(std::string_view key, std::string_view msg) {
    // RFC 7693 / Monocypher requires key_size <= 64; pre-hash longer keys to 64 bytes.
    std::uint8_t hashed_key[64] = {};
    const std::uint8_t* kptr = reinterpret_cast<const std::uint8_t*>(key.data());
    std::size_t klen = key.size();
    if (klen > sizeof(hashed_key)) {
        crypto_blake2b(hashed_key, sizeof(hashed_key), kptr, klen);
        kptr = hashed_key;
        klen = sizeof(hashed_key);
    }
    std::uint8_t mac[32];
    crypto_blake2b_keyed(
        mac, sizeof(mac),
        kptr, klen,
        reinterpret_cast<const std::uint8_t*>(msg.data()), msg.size());
    crypto_wipe(hashed_key, sizeof(hashed_key));
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(64, '\0');
    for (std::size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[(mac[i] >> 4) & 0x0F];
        out[i * 2 + 1] = kHex[mac[i] & 0x0F];
    }
    crypto_wipe(mac, sizeof(mac));
    return out;
}

bool ct_equal_str(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    volatile std::uint8_t diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff = static_cast<std::uint8_t>(diff | (static_cast<std::uint8_t>(a[i]) ^ static_cast<std::uint8_t>(b[i])));
    }
    return diff == 0;
}

} // namespace

std::string declared_module_name(std::string_view src) {
    std::size_t i = 0;
    const std::size_t n = src.size();
    auto skip_ws_and_comments = [&] {
        while (i < n) {
            const unsigned char c = static_cast<unsigned char>(src[i]);
            if (std::isspace(c)) {
                ++i;
            } else if (i + 1 < n && src[i] == '/' && src[i + 1] == '/') {
                i += 2;
                while (i < n && src[i] != '\n') ++i;
            } else if (i + 1 < n && src[i] == '/' && src[i + 1] == '*') {
                i += 2;
                while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) ++i;
                if (i + 1 < n) i += 2;
                else i = n;
            } else {
                break;
            }
        }
    };
    skip_ws_and_comments();
    if (i + 6 > n || src.substr(i, 6) != "module") return {};
    i += 6;
    if (i < n && (std::isalnum(static_cast<unsigned char>(src[i])) || src[i] == '_')) return {};
    skip_ws_and_comments();
    std::string name;
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        if (std::isalnum(c) || c == '_' || c == '.') {
            name.push_back(src[i++]);
        } else {
            break;
        }
    }
    return name;
}

std::string package_tree_digest(const std::string& pkg_name, const std::string& resolved_entry_path, const std::string& lock_dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path entry_canon = fs::weakly_canonical(fs::path(resolved_entry_path), ec);
    if (ec || entry_canon.empty()) return {};
    const fs::path entry_dir = entry_canon.parent_path();
    const fs::path base_dir = fs::weakly_canonical(fs::path(lock_dir), ec);
    if (ec || entry_dir.empty() || entry_dir == base_dir) return {};

    const std::string sub_prefix = pkg_name + ".";
    std::vector<std::pair<std::string, std::string>> files;
    std::size_t submodule_count = 0;
    for (auto it = fs::recursive_directory_iterator(entry_dir, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (it->is_symlink(ec)) {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            ec.clear();
            continue;
        }
        if (it->is_directory(ec) && it->path().filename() == ".git") {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec) && it->path().extension() == ".sal") {
            const fs::path canon = fs::weakly_canonical(it->path(), ec);
            if (!ec) {
                const auto bytes = cli::read_file(canon.string());
                if (bytes) {
                    const bool is_entry = (canon == entry_canon);
                    const std::string mod = is_entry ? std::string{} : declared_module_name(*bytes);
                    const bool is_sub = !is_entry && mod.starts_with(sub_prefix);
                    if (is_entry || is_sub) {
                        const fs::path rel = fs::relative(canon, entry_dir, ec);
                        if (!ec) {
                            files.emplace_back(rel.generic_string(), replay::source_digest(*bytes));
                            if (is_sub) ++submodule_count;
                        }
                    }
                }
            }
        }
        ec.clear();
    }
    if (submodule_count == 0) return {};
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string manifest;
    for (const auto& [rel, dig] : files) {
        manifest.append(rel);
        manifest.push_back('\0');
        manifest.append(dig);
        manifest.push_back('\n');
    }
    return replay::source_digest(manifest);
}

std::string package_signature(std::string_view key, std::string_view name, std::string_view digest) {
    std::string msg;
    msg.reserve(name.size() + digest.size() + 1);
    msg.append(name);
    msg.push_back(':');
    msg.append(digest);
    return blake2b_keyed_hex(key, msg);
}

std::string package_entry_signature(std::string_view key, const LockedPackage& pkg) {
    std::string msg = "salus-lock-v2";
    auto append_field = [&](std::string_view f) {
        msg.push_back('\0');
        msg.append(f);
    };
    append_field(pkg.name);
    append_field(pkg.path);
    append_field(pkg.digest);
    if (!pkg.tree_digest.empty()) {
        append_field("tree");
        append_field(pkg.tree_digest);
    }
    append_field(pkg.git_url);
    append_field(pkg.git_rev);
    std::string caps;
    for (const auto& c : pkg.capabilities) {
        if (!caps.empty()) caps.push_back(',');
        caps.append(c);
    }
    append_field(caps);
    std::string granted;
    for (const auto& g : pkg.granted) {
        if (!granted.empty()) granted.push_back(',');
        granted.append(g);
    }
    append_field(granted);
    return blake2b_keyed_hex(key, msg);
}

namespace {

bool is_valid_package_name(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    if (name == "salus" || name.starts_with("salus.")) return false;
    if (name == "." || name == ".." || name.find("..") != std::string_view::npos) return false;
    const unsigned char first = static_cast<unsigned char>(name.front());
    if (!std::isalnum(first)) return false;
    for (const char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (!std::isalnum(u) && c != '_' && c != '-' && c != '.') return false;
    }
    return true;
}

bool is_valid_git_rev(std::string_view rev) {
    if (rev.size() != 40) return false;
    for (const char c : rev) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

bool is_valid_git_url(std::string_view url) {
    if (url.empty() || url.front() == '-') return false;
    for (const char c : url) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x21 || u == 0x7F) return false;
    }
    return true;
}

} // namespace

std::vector<LockedPackage> verify_lockfile(const std::string& lock_path, std::string_view signing_key,
                                           bool verify_digests) {
    if (signing_key == "salus-default-lock-key") {
        if (const char* env_key = std::getenv("SALUS_LOCK_KEY"); env_key && *env_key) {
            signing_key = env_key;
        } else if (const char* strict = std::getenv("SALUS_LOCK_STRICT"); strict && std::string_view(strict) == "1") {
            throw LoadError{lock_path, {{}, "E_PROJECT", "SALUS_LOCK_STRICT=1 refuses the default lock signing key; set SALUS_LOCK_KEY or pass --key"}, 1};
        }
    }
    const auto text = cli::read_file(lock_path);
    if (!text) throw LoadError{lock_path, {{}, "E_PROJECT_IO", "cannot read lockfile '" + lock_path + "'"}, 2};

    std::error_code ec;
    const std::filesystem::path base = std::filesystem::absolute(lock_path, ec).parent_path();
    if (ec) throw LoadError{lock_path, {{}, "E_PROJECT_IO", "cannot resolve lockfile directory"}, 2};

    std::vector<LockedPackage> packages;
    std::optional<LockedPackage> current;
    std::istringstream in(*text);
    std::string raw_line;
    int line_no = 0;

    auto flush_current = [&] {
        if (!current) return;
        if (current->name.empty())
            throw LoadError{lock_path, {{current->line, 1}, "E_PROJECT", "salus.lock package entry is missing 'name'"}, 1};
        if (!is_valid_package_name(current->name))
            throw LoadError{lock_path, {{current->line, 1}, "E_PROJECT", "invalid package name '" + current->name + "' in salus.lock"}, 1};
        if (current->path.empty())
            throw LoadError{lock_path, {{current->line, 1}, "E_PROJECT", "package '" + current->name + "' is missing 'path'"}, 1};
        if (!current->git_rev.empty() && !is_valid_git_rev(current->git_rev))
            throw LoadError{lock_path, {{current->line, 1}, "E_PROJECT", "package '" + current->name + "' has invalid git_rev"}, 1};
        if (!current->git_url.empty() && !is_valid_git_url(current->git_url))
            throw LoadError{lock_path, {{current->line, 1}, "E_PROJECT", "package '" + current->name + "' has invalid git_url"}, 1};
        if (!replay::is_digest(current->digest))
            throw LoadError{lock_path, {{current->line, 1}, "E_PROJECT", "package '" + current->name + "' has invalid digest"}, 1};
        if (!current->tree_digest.empty() && !replay::is_digest(current->tree_digest))
            throw LoadError{lock_path, {{current->line, 1}, "E_PROJECT", "package '" + current->name + "' has invalid tree_digest"}, 1};
        current->resolved_path = anchored(base, current->path);
        packages.push_back(std::move(*current));
        current.reset();
    };

    while (std::getline(in, raw_line)) {
        ++line_no;
        const std::string line = trim(raw_line);
        if (line.empty() || line.front() == '#') continue;
        if (line == "[package]") {
            flush_current();
            current.emplace();
            current->line = line_no;
            continue;
        }
        if (!current)
            throw LoadError{lock_path, {{line_no, 1}, "E_PROJECT", "expected '[package]' header in salus.lock"}, 1};
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            throw LoadError{lock_path, {{line_no, 1}, "E_PROJECT", "expected 'key = \"value\"' in salus.lock"}, 1};
        const std::string key = trim(line.substr(0, eq));
        const std::string val = unquote(line.substr(eq + 1), lock_path, line_no);
        if (key == "name") current->name = val;
        else if (key == "path") current->path = val;
        else if (key == "digest") current->digest = val;
        else if (key == "tree_digest") current->tree_digest = val;
        else if (key == "signature") current->signature = val;
        else if (key == "git_url") current->git_url = val;
        else if (key == "git_rev") current->git_rev = val;
        else if (key == "capabilities") current->capabilities = split_csv(val);
        else if (key == "granted") current->granted = split_csv(val);
        else throw LoadError{lock_path, {{line_no, 1}, "E_PROJECT", "unknown key '" + key + "' in salus.lock"}, 1};
    }
    flush_current();

    std::set<std::string> seen;
    for (const auto& pkg : packages) {
        if (!seen.insert(pkg.name).second)
            throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT", "duplicate package '" + pkg.name + "' in salus.lock"}, 1};

        if (!verify_digests) continue;
        const auto bytes = cli::read_file(pkg.resolved_path);
        if (!bytes)
            throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT", "cannot read locked dependency '" + pkg.name + "' at '" + pkg.resolved_path + "'"}, 1};
        const std::string actual = replay::source_digest(*bytes);
        if (actual != pkg.digest)
            throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT",
                "digest mismatch for dependency '" + pkg.name + "': expected " + pkg.digest + ", got " + actual}, 1};

        if (!pkg.tree_digest.empty()) {
            const std::string actual_tree = package_tree_digest(pkg.name, pkg.resolved_path, base.string());
            if (actual_tree != pkg.tree_digest)
                throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT",
                    "tree digest mismatch for dependency '" + pkg.name + "': expected " + pkg.tree_digest + ", got " + actual_tree}, 1};
        }

        for (const auto& cap : pkg.capabilities) {
            if (!pkg.granted.contains(cap))
                throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT",
                    "missing permission '" + cap + "' for dependency '" + pkg.name + "'; grant it in salus.lock"}, 1};
        }

        const std::string expected_sig = package_entry_signature(signing_key, pkg);
        if (pkg.signature.empty() || !ct_equal_str(pkg.signature, expected_sig))
            throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT",
                "signature verification failed for dependency '" + pkg.name + "'"}, 1};
    }

    std::ranges::sort(packages, {}, &LockedPackage::name);
    return packages;
}

std::vector<LockedKcenonRepo> read_kcenon_lock(const std::string& lock_path) {
    const auto text = cli::read_file(lock_path);
    if (!text) throw LoadError{lock_path, {{}, "E_PROJECT_IO", "cannot read kcenon lockfile '" + lock_path + "'"}, 2};

    auto is_hex40 = [](std::string_view s) {
        if (s.size() != 40) return false;
        for (char c : s) {
            const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            if (!hex) return false;
        }
        return true;
    };

    auto extract_quoted = [&](std::string_view s, std::size_t& pos) -> std::optional<std::string> {
        const auto start = s.find('"', pos);
        if (start == std::string_view::npos) return std::nullopt;
        std::string out;
        for (std::size_t i = start + 1; i < s.size(); ++i) {
            if (s[i] == '\\' && i + 1 < s.size()) {
                out.push_back(s[++i]);
            } else if (s[i] == '"') {
                pos = i + 1;
                return out;
            } else {
                out.push_back(s[i]);
            }
        }
        return std::nullopt;
    };

    if (text->find("\"salus.kcenon.lock.v1\"") == std::string::npos) {
        throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "unsupported kcenon lockfile schema"}, 1};
    }

    const auto repos_key = text->find("\"repositories\"");
    if (repos_key == std::string::npos) {
        throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "kcenon lockfile is missing 'repositories'"}, 1};
    }
    const auto repos_open = text->find('{', repos_key);
    if (repos_open == std::string::npos) {
        throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "invalid 'repositories' object in kcenon lockfile"}, 1};
    }

    std::vector<LockedKcenonRepo> repos;
    std::size_t pos = repos_open + 1;
    const std::string_view view(*text);
    while (pos < view.size()) {
        while (pos < view.size() && (view[pos] == ' ' || view[pos] == '\t' || view[pos] == '\r' ||
                                     view[pos] == '\n' || view[pos] == ',')) {
            ++pos;
        }
        if (pos >= view.size() || view[pos] == '}') break;
        const auto name = extract_quoted(view, pos);
        if (!name) break;
        const auto obj_open = view.find('{', pos);
        if (obj_open == std::string_view::npos) break;
        const auto obj_close = view.find('}', obj_open + 1);
        if (obj_close == std::string_view::npos) {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "unterminated entry for '" + *name + "' in kcenon lockfile"}, 1};
        }
        const std::string_view body = view.substr(obj_open + 1, obj_close - obj_open - 1);
        LockedKcenonRepo entry;
        entry.name = *name;
        std::size_t bpos = 0;
        while (bpos < body.size()) {
            const auto k = extract_quoted(body, bpos);
            if (!k) break;
            const auto colon = body.find(':', bpos);
            if (colon == std::string_view::npos) break;
            bpos = colon + 1;
            const auto v = extract_quoted(body, bpos);
            if (!v) break;
            if (*k == "repo") entry.repo = *v;
            else if (*k == "ref") entry.ref = *v;
            else if (*k == "commit_sha") entry.commit_sha = *v;
        }
        if (!is_hex40(entry.commit_sha)) {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                "invalid commit_sha for kcenon repo '" + entry.name + "'"}, 1};
        }
        repos.push_back(std::move(entry));
        pos = obj_close + 1;
    }
    std::ranges::sort(repos, {}, &LockedKcenonRepo::name);
    return repos;
}

} // namespace salus::project
