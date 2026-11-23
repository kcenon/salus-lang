#pragma once

// 각 문맥 지시문은 최대 한 번 나타난다.
//   ('entry' | 'checks' | 'requirements') quoted-path ';'

#include "syntax.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace salus::project {

// entry는 필수다. checks를 생략하면 같은 소스를 검사하며 requirements의 유무는 외부 목록 대조 단계를 결정한다.
struct Manifest {
    std::string entry;
    std::string checks;
    std::optional<std::string> requirements;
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

} // namespace salus::project
