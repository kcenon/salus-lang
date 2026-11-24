// Salus 인터프리터 핫 리로드: 실행 중인 프로그램과 새 프로그램의 선언 호환성 비교.
#pragma once

#include <set>
#include <string>
#include <vector>

#include "syntax.hpp"
#include "modules.hpp"

namespace salus::mir {

// 핫 리로드 비교 결과.
// compatible이 false이면 changed_async는 항상 비어 있다(전부 아니면 전무).
// 본문 변경과 호출 규약·타입 배치의 변경을 구별한다. 실행 중인 코드와 호환되는지를 판단할 때 쓰는 비교 결과다.
struct ReloadChanges {
    bool compatible;
    std::set<std::string> changed_async; // 본문 또는 매개변수 이름이 바뀐 async 함수 이름.
};

// running과 fresh의 선언을 이름 기준으로 비교한다.
// 함수/구조체 선언 순서와 모든 소스 위치(Position)는 결과에 영향을 주지 않는다.
// 실행 중인 모듈은 이미 검사되었고, 후보 모듈의 타입 검사는 게시 전에 끝낸다.
[[nodiscard]] ReloadChanges compare_reload(const salus::Program& running, const salus::Program& fresh);

// Reload checks use the loader's per-file declarations and resolved module graph for both MIR and native code.
std::vector<Program> split_reload_interfaces(const std::vector<modules::File>& files);
bool same_reload_graph(const std::vector<LinkedModule>& a, const std::vector<LinkedModule>& b);

// 소스 정의를 위치와 표기상의 부수 요소와 무관하게 비교한다.
bool same_function_definition(const Function& a, const Function& b);
bool same_module_layout(const Program& a, const Program& b);

} // namespace salus::mir
