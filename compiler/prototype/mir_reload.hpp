#pragma once

#include "editor_text.hpp"
#include "mir_breakpoints.hpp"
#include "modules.hpp"

#include <map>
#include <memory>
#include <set>

namespace salus::mir {

// 실행 중인 프레임이 참조하는 MIR, 원문 위치와 중단점 규칙을 같은 판에 보관한다. 본문을 다시 읽어도 이전 프레임의 인덱스는 유효해야 한다.
// texts는 Position::file 번호 순서의 원문이다(0번이 시작 소스). 편집기 열은 위치가 속한 파일의 원문으로 센다.
struct CodeRevision {
    CodeRevision(const Module& code, std::unique_ptr<Module> owned, unsigned id, const Program& program,
                 const std::vector<std::string_view>& texts, std::string hash);

    std::unique_ptr<Module> owned; // 첫 리비전은 드라이버의 모듈을 빌린다.
    const Module& code;
    unsigned id;
    // (정의한 파일 번호, 함수 이름) → 인덱스다. 가져온 두 모듈이 같은 이름의 함수를 정의할 수 있다.
    std::map<std::pair<std::uint32_t, std::string>, Index> functions;
    std::set<std::string> asynchronous;
    std::string hash; // 단일 소스는 그 바이트의 해시, 연결한 프로그램은 modules::digest다.
    std::vector<editor::EditorColumns> columns;
    BreakpointRules rules;

    int column(Position pos) const { return columns.at(pos.file < columns.size() ? pos.file : 0).get(pos); }
};

struct ReloadResult {
    std::string status; // 고정 프로토콜 코드이며, 소스 텍스트가 아니다.
    Position error{};
    std::string diagnostic;
};

// 협조적 디버거 안전 지점만 새 리비전을 게시할 수 있다. 프레임과
// 소유 집합체는 모든 MIR 인덱스에 대해 원래 모듈의 해석을 유지한다.
// 로컬 모듈을 연결한 프로그램(files가 둘 이상)은 저장해 둔 파일 묶음 그대로 디버깅하며 본문 교체를 받지 않는다.
// 그때 reload는 "linked"(저장한 기록의 재생이면 "replay-linked")를 돌려주고, 선언 표는 다시 파싱하지 않고 로더가
// 이미 연결·검사한 프로그램을 쓴다. 단일 소스의 재생과 스케줄 경로 고정은 이전처럼 "replay"다.
class LiveCode {
public:
    LiveCode(const Module& initial, const Program& program, const std::vector<modules::File>& files, bool locked,
             std::vector<ReloadPoint>* log, bool recording = false);
    CodeRevision& current() const { return *current_; }
    std::shared_ptr<const CodeRevision> image() const { return current_; }
    std::shared_ptr<const CodeRevision> revision(unsigned id) const { return versions_.at(id).lock(); }
    bool locked() const { return locked_ || linked_; }
    bool linked() const { return linked_; }

    std::shared_ptr<int> retain_async(const std::string& name);
    ReloadResult reload(std::string_view expected_hash, const DebugSite* site);
private:
    std::string path_;
    Program declarations_;
    std::shared_ptr<CodeRevision> current_;
    std::map<unsigned, std::weak_ptr<CodeRevision>> versions_;
    std::map<std::string, std::weak_ptr<int>> active_;
    bool locked_;
    bool linked_;
    bool recording_; // 저장한 실행 기록을 재생한다.
    std::vector<ReloadPoint>* log_;
};

const char* reload_message(std::string_view status);

} // namespace salus::mir
