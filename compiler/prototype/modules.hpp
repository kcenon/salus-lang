#pragma once

// 시작 소스에서 로컬 import를 따라가 연결 프로그램 하나를 만든다.
//
//   import a.b.c;   →   모듈 뿌리/a/b/c.sal   (그 파일은 `module a.b.c;`를 선언해야 한다)
//
// 모듈 뿌리는 시작 소스가 있는 디렉터리 하나다. .salproj에서는 entry 소스의 디렉터리다.
// std·med로 시작하는 import는 파일에서 찾지 않는다. med.geometry는 처리계에 포함한 표준 선언을 연결한다.
// 같은 이름의 모듈은 한 번만 읽고(다이아몬드 import), 순환은 순환을 닫는 import에서 보고한다.

#include "syntax.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace salus::modules {

// 파일 번호는 Position::file에 들어간다. 깊은 import 사슬이 재귀 한도를 넘지 않도록 연결할 소스 수도 제한한다.
constexpr std::size_t max_files = 1024;

struct File {
    std::string path;   // 진단에 쓰는 경로다.
    std::string text;
    std::string module; // 가져온 모듈의 논리 이름(dose.rate)이다. 시작 소스(0번)에서는 비어 있다.
};

// entry는 0번 소스를 파싱한 프로그램이며, files[0]은 호출자가 시작 소스로 채워 둔다.
// 가져온 모듈을 읽을 때마다 files에 먼저 추가하므로, 실패해도 진단의 file 번호를 경로로 바꿀 수 있다.
// root가 없으면(디렉터리 없는 이름으로 받은 표준 입력) 로컬 import를 E_MODULE_UNSUPPORTED로 거부한다.
void link(Program& entry, const std::optional<std::filesystem::path>& root, std::vector<File>& files);

// 문서 전용 타입 검사에서 라이브러리 import에 명시적으로 제공하는 소스다.
struct DocPrelude {
    std::string module;
    std::string path;
};
void link_doc(Program& entry, const std::optional<std::filesystem::path>& root, std::vector<File>& files,
              const std::optional<DocPrelude>& prelude, const DocModules& modules, bool doc_omissions);

// 가져온 모듈의 원문을 경로로 얻는다. 없으면 nullopt(E_MODULE_NOT_FOUND)다. 위 link는 디스크에서 읽는다.
// 핫 리로드는 이미 읽어 둔 후보 바이트만 내주는 함수를 넘겨, 디스크를 두 번 읽지 않고 같은 로더로 연결한다.
using Reader = std::function<std::optional<std::string>(const std::string& path)>;
// 후보 경로가 존재하는지 확인하고, 필요할 때만 현재 소스 집합에서 그 선언을 미리 읽는다.
// 접근할 수 없는 기존 경로와 없는 경로는 다르게 처리한다.
struct Probe {
    bool present = false;
    std::optional<std::string> text{};
};
using Prober = std::function<Probe(const std::string& module, const std::string& path, bool declarations)>;
void link(Program& entry, const std::optional<std::filesystem::path>& root, std::vector<File>& files,
          const Reader& read, const Prober& probe = {});

// 파일에서 읽은 text를 시작 소스로 파싱하고 연결한다. root를 생략하면 path가 있는 디렉터리가 모듈 뿌리다.
// test·trace가 디렉터리의 각 소스를 독립 프로그램으로 다룰 때 쓴다. files는 위 link와 같이 채운다.
Program load(const std::string& path, std::string text, const std::optional<std::string>& root,
             std::vector<File>& files);

// 시작 소스의 첫 로컬 import 위치다. 로컬 모듈을 아직 지원하지 않는 명령은 이 위치에서 거부한다.
std::optional<Position> first_local_import(const Program& program);
bool imports_standard_geometry(const Program& program);
// 파일 시스템에서 import를 읽지 않는 문맥에서 내장 선언을 연결한다.
void link_standard(Program& program);

// 연결한 모든 소스의 내용을 식별한다. 소스가 하나면 replay::source_digest와 같다.
std::string digest(const std::vector<File>& files);

// 비공개 import는 그것을 선언한 소스에서 찾는다.
const LinkedExport* selected_member(const std::vector<LinkedModule>& graph, std::uint32_t file,
                                    const std::string& name);

// 이미 연결한 모듈에서 이름을 지정해 재수출한 항목이 있으면 그 원래 멤버를 찾는다.
// 원래 선언과 공개 범위는 호출자가 계속 검사한다.
std::pair<std::uint32_t, std::string> member_origin(const std::vector<LinkedModule>& graph, std::uint32_t module,
                                                   const std::string& name, LinkedExport::Kind kind);

// 진단의 file 번호에 해당하는 경로다. 번호가 범위를 벗어나면 fallback을 쓴다.
const std::string& path_of(const std::vector<File>& files, const Diagnostic& d, const std::string& fallback);

// Resolve the canonical path of the running salus executable using OS-native APIs with argv[0]/PATH fallback.
std::filesystem::path resolve_self_executable(const std::filesystem::path& compiler_binary);

// Resolve the invoked path of the salus command (via argv[0]/PATH) without following a final symlink.
std::filesystem::path resolve_invoked_executable(const std::filesystem::path& compiler_binary);

// 컴파일러 실행 파일 경로를 등록해 작업 디렉터리와 무관하게 stdlib/salus/*.sal을 찾게 한다.
void set_compiler_path(const std::filesystem::path& compiler_binary);

// Discover stdlib module files and list available `salus.*` module stems.
std::optional<std::filesystem::path> find_stdlib_file(
    const std::string& name, const std::optional<std::filesystem::path>& root = std::nullopt);
std::vector<std::string> list_stdlib_modules(
    const std::optional<std::filesystem::path>& root = std::nullopt);

} // namespace salus::modules
