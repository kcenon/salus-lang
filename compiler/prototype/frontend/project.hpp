#pragma once

// 각 문맥 지시문은 최대 한 번 나타난다.
//   ('entry' | 'checks' | 'requirements') quoted-path ';'

#include "syntax.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace salus::project {

// entry는 필수다. checks를 생략하면 같은 소스를 검사하며 requirements의 유무는 외부 목록 대조 단계를 결정한다.
struct Manifest {
    std::string entry;
    std::string checks;
    std::optional<std::string> requirements;
    std::optional<std::string> runtime_backend;
    std::optional<std::string> kcenon_adapters;
    std::optional<std::string> report;
    std::optional<std::string> report_format;
    std::map<std::string, std::string> pinned_data;
    std::map<std::string, std::string> pinned_data_contents;
};

struct LockedPackage {
    std::string name;
    std::string path;
    std::string resolved_path;
    std::string digest;
    std::string tree_digest;
    std::string signature;
    std::string git_url;
    std::string git_rev;
    std::set<std::string> capabilities;
    std::set<std::string> granted;
    std::map<std::string, std::string> pinned_data;
    int line = 1;
};

struct LoadError {
    std::string file;
    Diagnostic diagnostic;
    int status;
};

// 경로를 해석하지 않고 편집기 버퍼를 파싱한다.
Manifest parse(std::string_view source);

// 상대 경로를 매니페스트의 디렉터리에 고정한다. 실패하면 LoadError를 던진다.
Manifest load(const std::string& path);
// 동기 파일 열기 대신 호출자가 이미 읽어 둔 매니페스트 원문을 해석한다.
Manifest load(const std::string& path, std::string_view source);

bool is_manifest(const std::string& path);

// 프로젝트의 모든 소스(entry와 checks)가 로컬 import를 찾는 디렉터리다. entry 소스가 있는 디렉터리다.
std::string module_root(const Manifest& manifest);

struct LockedKcenonRepo {
    std::string name;
    std::string repo;
    std::string ref;
    std::string commit_sha;
    std::string tree_sha;
    std::string tree_sha256;
    std::string license;
};

struct LockedTransitiveSoup {
    std::string name;
    std::string version;
    std::string repo;
    std::string ref;
    std::string commit_sha;
    std::string tree_sha;
    std::string tree_sha256;
    std::string license;
};

// salus.lock의 해시·서명·권한(unsafe, ffi 등)을 검증하고 결정적 순서의 패키지 목록을 반환한다.
std::string default_lock_key();
std::string package_tree_digest(const std::string& pkg_name, const std::string& resolved_entry_path, const std::string& lock_dir);
std::string package_signature(std::string_view key, std::string_view name, std::string_view digest);
std::string package_entry_signature(std::string_view key, const LockedPackage& pkg);
std::vector<LockedPackage> verify_lockfile(const std::string& lock_path,
                                           std::string_view signing_key = {},
                                           bool verify_digests = true);
std::vector<LockedKcenonRepo> read_kcenon_lock(const std::string& lock_path);
std::vector<LockedTransitiveSoup> read_kcenon_transitive_soup(const std::string& lock_path);

} // namespace salus::project
