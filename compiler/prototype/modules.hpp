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

// Explicit source for a library import during documentation-only type checking.
struct DocPrelude {
    std::string module;
    std::string path;
};
void link_doc(Program& entry, const std::optional<std::filesystem::path>& root, std::vector<File>& files,
              const DocPrelude& prelude);

// 가져온 모듈의 원문을 경로로 얻는다. 없으면 nullopt(E_MODULE_NOT_FOUND)다. 위 link는 디스크에서 읽는다.
// 핫 리로드는 이미 읽어 둔 후보 바이트만 내주는 함수를 넘겨, 디스크를 두 번 읽지 않고 같은 로더로 연결한다.
using Reader = std::function<std::optional<std::string>(const std::string& path)>;
void link(Program& entry, const std::optional<std::filesystem::path>& root, std::vector<File>& files,
          const Reader& read);

// 파일에서 읽은 text를 시작 소스로 파싱하고 연결한다. root를 생략하면 path가 있는 디렉터리가 모듈 뿌리다.
// test·trace가 디렉터리의 각 소스를 독립 프로그램으로 다룰 때 쓴다. files는 위 link와 같이 채운다.
Program load(const std::string& path, std::string text, const std::optional<std::string>& root,
             std::vector<File>& files);

// 시작 소스의 첫 로컬 import 위치다. 로컬 모듈을 아직 지원하지 않는 명령은 이 위치에서 거부한다.
std::optional<Position> first_local_import(const Program& program);
bool imports_standard_geometry(const Program& program);
// Link built-in declarations in a context that already disallows filesystem imports.
void link_standard(Program& program);

// 연결한 모든 소스의 내용을 식별한다. 소스가 하나면 replay::source_digest와 같다.
std::string digest(const std::vector<File>& files);

// Find a private import in the source that declared it.
const LinkedExport* selected_member(const std::vector<LinkedModule>& graph, std::uint32_t file,
                                    const std::string& name);

// Resolve a member of an already-linked module through its named re-export, if present.
// The caller still checks the originating declaration and its visibility.
std::pair<std::uint32_t, std::string> member_origin(const std::vector<LinkedModule>& graph, std::uint32_t module,
                                                   const std::string& name, LinkedExport::Kind kind);

// 진단의 file 번호에 해당하는 경로다. 번호가 범위를 벗어나면 fallback을 쓴다.
const std::string& path_of(const std::vector<File>& files, const Diagnostic& d, const std::string& fallback);

} // namespace salus::modules
