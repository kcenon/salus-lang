#include "project.hpp"

#include "cli_file.hpp"
#include "live_io.hpp"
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

std::string anchored_lock_path(const std::filesystem::path& base, const std::string& text,
                               const std::string& lock_path, int line) {
    if (text.empty() || text.find('\0') != std::string::npos)
        throw LoadError{lock_path, {{line, 1}, "E_PROJECT", "invalid package path in salus.lock"}, 1};
    const std::filesystem::path p(text);
    if (p.is_absolute())
        throw LoadError{lock_path, {{line, 1}, "E_PROJECT", "absolute package path '" + text + "' is not allowed in salus.lock"}, 1};
    std::error_code ec;
    const auto joined = (base / p).lexically_normal();
    if (std::filesystem::is_symlink(joined, ec) && !ec)
        throw LoadError{lock_path, {{line, 1}, "E_PROJECT", "symlink package path '" + text + "' is not allowed in salus.lock"}, 1};
    return joined.string();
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
    if (manifest.report) manifest.report = anchored(base, *manifest.report);
    for (const auto& [rel, expected_sha] : manifest.pinned_data) {
        const std::string resolved = anchored_lock_path(base, rel, path, 1);
        const auto bytes = cli::read_file(resolved);
        if (!bytes) {
            throw LoadError{path, {{1, 1}, "E_PROJECT",
                "cannot read pinned data file '" + rel + "' declared in manifest [CL-40]"}, 1};
        }
        const std::string actual = replay::source_digest(*bytes);
        if (actual != expected_sha) {
            throw LoadError{path, {{1, 1}, "E_PROJECT",
                "pinned data digest mismatch for '" + rel + "': expected " + expected_sha + ", got " + actual + " [CL-40]"}, 1};
        }
        manifest.pinned_data_contents.emplace(rel, *bytes);
    }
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
    return {};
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

std::string package_tree_digest(const std::string& pkg_name, const std::string& resolved_entry_path, const std::string& lock_dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path entry_canon = fs::weakly_canonical(fs::path(resolved_entry_path), ec);
    if (ec || entry_canon.empty()) return {};
    const fs::path entry_dir = entry_canon.parent_path();
    const fs::path base_dir = fs::weakly_canonical(fs::path(lock_dir), ec);
    if (ec || entry_dir.empty() || entry_dir == base_dir) return {};

    // Use the real Salus parser to read each file's declared module name so no
    // lexer/parser differential (UTF-8 BOM, nested block comments, spaced dotted
    // names) can hide a submodule from tree_digest verification.
    const std::string sub_prefix = pkg_name + ".";
    std::vector<std::pair<std::string, std::string>> files;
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
        if (it->is_regular_file(ec)) {
            const fs::path canon = fs::weakly_canonical(it->path(), ec);
            if (!ec) {
                const bool is_entry = (canon == entry_canon);
                if (!is_entry) {
                    if (canon.extension() == ".sal") {
                        const auto bytes = cli::read_file(canon.string());
                        if (bytes) {
                            std::string mod;
                            try {
                                mod = salus::parse(*bytes).module_name;
                            } catch (const salus::Diagnostic&) {
                                mod.clear();
                            }
                            if (mod.starts_with(sub_prefix)) {
                                const fs::path rel = fs::relative(canon, entry_dir, ec);
                                if (!ec) {
                                    files.emplace_back(rel.generic_string(), replay::source_digest(*bytes));
                                }
                            }
                        }
                    } else if (canon.filename() == "salus.lock") {
                        if (const auto bytes = cli::read_file(canon.string())) {
                            const fs::path rel = fs::relative(canon, entry_dir, ec);
                            if (!ec) {
                                files.emplace_back(rel.generic_string(), replay::source_digest(*bytes));
                            }
                        }
                    }
                } else {
                    const auto bytes = cli::read_file(canon.string());
                    if (bytes) {
                        const fs::path rel = fs::relative(canon, entry_dir, ec);
                        if (!ec) files.emplace_back(rel.generic_string(), replay::source_digest(*bytes));
                    }
                }
            }
        }
        ec.clear();
    }
    if (files.empty()) return {};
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
    if (!pkg.pinned_data.empty()) {
        std::string data_spec;
        for (const auto& [rel, dig] : pkg.pinned_data) {
            if (!data_spec.empty()) data_spec.push_back(',');
            data_spec.append(rel);
            data_spec.push_back(':');
            data_spec.append(dig);
        }
        append_field("data");
        append_field(data_spec);
    }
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
    if (url.starts_with("ext::") || url.starts_with("fd::") || url.starts_with("git::")) return false;
    if (url.starts_with("https://") || url.starts_with("ssh://")) return true;
    if (url.starts_with("file://")) {
        const char* strict = std::getenv("SALUS_LOCK_STRICT");
        return !(strict && std::string_view(strict) == "1");
    }
    return false;
}

} // namespace

std::vector<LockedPackage> verify_lockfile(const std::string& lock_path, std::string_view signing_key,
                                           bool verify_digests) {
    if (signing_key.empty()) {
        if (const char* env_key = std::getenv("SALUS_LOCK_KEY"); env_key && *env_key) {
            signing_key = env_key;
        } else {
            throw LoadError{lock_path,
                            {{}, "E_PROJECT", "lockfile signing key is required; set SALUS_LOCK_KEY or pass --key"},
                            1};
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
        current->resolved_path = anchored_lock_path(base, current->path, lock_path, current->line);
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
        else if (key == "data") {
            for (const auto& item : split_csv(val)) {
                const auto colon = item.rfind(':');
                if (colon == std::string::npos)
                    throw LoadError{lock_path, {{line_no, 1}, "E_PROJECT", "invalid data pin '" + item + "' in salus.lock [CL-40]"}, 1};
                const std::string rel = trim(item.substr(0, colon));
                const std::string dig = trim(item.substr(colon + 1));
                if (rel.empty() || rel.find("://") != std::string::npos || rel.find("..") != std::string::npos ||
                    !replay::is_digest(dig)) {
                    throw LoadError{lock_path, {{line_no, 1}, "E_PROJECT", "invalid data pin '" + item + "' in salus.lock [CL-40]"}, 1};
                }
                current->pinned_data[rel] = dig;
            }
        }
        else throw LoadError{lock_path, {{line_no, 1}, "E_PROJECT", "unknown key '" + key + "' in salus.lock"}, 1};
    }
    flush_current();

    std::set<std::string> seen;
    for (const auto& pkg : packages) {
        if (!seen.insert(pkg.name).second)
            throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT", "duplicate package '" + pkg.name + "' in salus.lock"}, 1};

        for (const auto& cap : pkg.capabilities) {
            if (!pkg.granted.contains(cap))
                throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT",
                    "missing permission '" + cap + "' for dependency '" + pkg.name + "'; grant it in salus.lock"}, 1};
        }

        const std::string expected_sig = package_entry_signature(signing_key, pkg);
        if (pkg.signature.empty() || !ct_equal_str(pkg.signature, expected_sig))
            throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT",
                "signature verification failed for dependency '" + pkg.name + "'"}, 1};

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
        for (const auto& [rel, expected_dig] : pkg.pinned_data) {
            const std::string data_resolved = anchored_lock_path(base, rel, lock_path, pkg.line);
            const auto dbytes = cli::read_file(data_resolved);
            if (!dbytes)
                throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT", "cannot read pinned data '" + rel + "' for dependency '" + pkg.name + "' [CL-40]"}, 1};
            const std::string dactual = replay::source_digest(*dbytes);
            if (dactual != expected_dig)
                throw LoadError{lock_path, {{pkg.line, 1}, "E_PROJECT",
                    "pinned data digest mismatch for '" + rel + "' in dependency '" + pkg.name + "' [CL-40]"}, 1};
        }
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

    const auto schema = live_io::json_get_string(*text, "schema");
    if (!schema || *schema != "salus.kcenon.lock.v1") {
        throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "unsupported kcenon lockfile schema"}, 1};
    }

    const auto names = live_io::json_object_keys(*text, "repositories");
    if (!names) {
        throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "kcenon lockfile is missing 'repositories'"}, 1};
    }
    if (names->empty()) {
        throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "kcenon lockfile 'repositories' must not be empty"}, 1};
    }

    std::vector<LockedKcenonRepo> repos;
    repos.reserve(names->size());
    for (const auto& name : *names) {
        if (!is_valid_package_name(name)) {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "invalid kcenon repo name '" + name + "'"}, 1};
        }
        const std::string prefix = "repositories." + name + ".";
        LockedKcenonRepo entry;
        entry.name = name;
        if (const auto s = live_io::json_get_string(*text, prefix + "commit_sha")) entry.commit_sha = *s;
        if (!is_hex40(entry.commit_sha)) {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                "invalid commit_sha for kcenon repo '" + entry.name + "'"}, 1};
        }
        if (const auto s = live_io::json_get_string(*text, prefix + "repo")) entry.repo = *s;
        if (entry.repo.empty() || !entry.repo.starts_with("https://")) {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                "invalid repo URL for kcenon repo '" + entry.name + "'"}, 1};
        }
        if (const auto s = live_io::json_get_string(*text, prefix + "ref")) entry.ref = *s;
        if (entry.ref != "main") {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                "kcenon repo '" + entry.name + "' must track 'main', got '" + entry.ref + "'"}, 1};
        }
        if (const auto s = live_io::json_get_string(*text, prefix + "tree_sha")) {
            if (!is_hex40(*s)) {
                throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                    "invalid tree_sha for kcenon repo '" + entry.name + "'"}, 1};
            }
            entry.tree_sha = *s;
        }
        if (const auto s = live_io::json_get_string(*text, prefix + "tree_sha256")) {
            if (!replay::is_digest(*s)) {
                throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                    "invalid tree_sha256 for kcenon repo '" + entry.name + "'"}, 1};
            }
            entry.tree_sha256 = *s;
        }
        if (const auto s = live_io::json_get_string(*text, prefix + "license")) {
            entry.license = *s;
        }
        repos.push_back(std::move(entry));
    }
    std::ranges::sort(repos, {}, &LockedKcenonRepo::name);
    return repos;
}

std::vector<LockedTransitiveSoup> read_kcenon_transitive_soup(const std::string& lock_path) {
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

    const auto names = live_io::json_object_keys(*text, "transitive_soup");
    if (!names) return {};

    std::vector<LockedTransitiveSoup> items;
    items.reserve(names->size());
    for (const auto& name : *names) {
        if (!is_valid_package_name(name)) {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT", "invalid transitive SOUP name '" + name + "'"}, 1};
        }
        const std::string prefix = "transitive_soup." + name + ".";
        LockedTransitiveSoup entry;
        entry.name = name;
        if (const auto s = live_io::json_get_string(*text, prefix + "version")) entry.version = *s;
        if (const auto s = live_io::json_get_string(*text, prefix + "ref")) entry.ref = *s;
        if (const auto s = live_io::json_get_string(*text, prefix + "license")) entry.license = *s;
        if (const auto s = live_io::json_get_string(*text, prefix + "commit_sha")) entry.commit_sha = *s;
        if (!is_hex40(entry.commit_sha)) {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                "invalid commit_sha for transitive SOUP '" + entry.name + "'"}, 1};
        }
        if (const auto s = live_io::json_get_string(*text, prefix + "repo")) entry.repo = *s;
        if (entry.repo.empty() || !entry.repo.starts_with("https://")) {
            throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                "invalid repo URL for transitive SOUP '" + entry.name + "'"}, 1};
        }
        if (const auto s = live_io::json_get_string(*text, prefix + "tree_sha")) {
            if (!is_hex40(*s)) {
                throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                    "invalid tree_sha for transitive SOUP '" + entry.name + "'"}, 1};
            }
            entry.tree_sha = *s;
        }
        if (const auto s = live_io::json_get_string(*text, prefix + "tree_sha256")) {
            if (!replay::is_digest(*s)) {
                throw LoadError{lock_path, {{1, 1}, "E_PROJECT",
                    "invalid tree_sha256 for transitive SOUP '" + entry.name + "'"}, 1};
            }
            entry.tree_sha256 = *s;
        }
        items.push_back(std::move(entry));
    }
    std::ranges::sort(items, {}, &LockedTransitiveSoup::name);
    return items;
}

} // namespace salus::project
