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
// 연결한 프로그램의 판은 파일마다 그 판의 바이트 해시·크기와 실행 가능한 줄을 함께 갖는다(편집기의 판별 소스 표).
struct CodeRevision {
    CodeRevision(const Module& code, std::unique_ptr<Module> owned, unsigned id, const Program& program,
                 const std::vector<std::string_view>& texts, std::string hash);

    std::unique_ptr<Module> owned; // 첫 리비전은 드라이버의 모듈을 빌린다.
    const Module& code;
    unsigned id;
    // (정의한 파일 번호, 함수 이름) → 인덱스다. 가져온 두 모듈이 같은 이름의 함수를 정의할 수 있다.
    std::map<std::pair<std::uint32_t, std::string>, Index> functions;
    // 비동기 함수도 (정의한 파일 번호, 이름)으로 식별한다. 다른 모듈의 같은 이름은 다른 함수다.
    std::set<std::pair<std::uint32_t, std::string>> asynchronous;
    std::string hash; // 단일 소스는 그 바이트의 해시, 연결한 프로그램은 modules::digest다.
    std::vector<std::string> digests; // 리로드로 게시한 판의 파일 번호별 원래 바이트 SHA-256이다(판 1은 비어 있다).
    std::vector<std::size_t> sizes;   // 같은 판의 파일 번호별 바이트 수다.
    std::vector<editor::EditorColumns> columns;
    BreakpointRules rules;

    int column(Position pos) const { return columns.at(pos.file < columns.size() ? pos.file : 0).get(pos); }
};

struct ReloadResult {
    std::string status; // 고정 프로토콜 코드이며, 소스 텍스트가 아니다.
    Position error{};   // compile의 위치다. file은 현재 판의 소스 번호다.
    std::string diagnostic;
    int column = 0;     // 연결한 프로그램의 compile 열이며, 그 파일의 새 바이트로 센 UTF-16 열이다.
};

// 디버그 세션의 종류다. 리로드를 받을지와 거부 사유를 정한다.
//   Live      일반 salus debug [--schedule ORDER] [--input FILE]
//   Recording 기록하는 디버그 세션(debug --record). 리로드하고 교체 지점을 기록한다(단일 소스 v1, 연결한 프로그램 v2).
//   Playback  저장한 기록의 디버거 재생(replay --debug)
//   Pinned    스케줄 경로를 고정한 세션(debug --schedule-path). 증인을 바꾸지 않도록 고정한다.
enum class SessionKind { Live, Recording, Playback, Pinned };

// 협조적 디버거 안전 지점만 새 리비전을 게시할 수 있다. 프레임과
// 소유 집합체는 모든 MIR 인덱스에 대해 원래 모듈의 해석을 유지한다.
// 단일 소스는 이전 판과 같다. Live·Recording에서 리로드하고, Playback·Pinned는 "replay"다.
// 로컬 모듈을 연결한 프로그램(files가 둘 이상)은 Live·Recording에서 리로드한다. 후보는 처음 고른 시작 소스와 모듈
// 뿌리에서, 현재 판의 파일 목록 경로를 한 번씩 읽은 바이트이며, 일반 로더(modules::link)가 그 바이트만으로 다시 연결하고
// 일반 검사·디버그 로워링을 거친다. 파일 수·번호·경로·논리 이름이나 직접 import 바인딩이 바뀌면 "modules"(재시작),
// 파일별 선언·내장 import 머리가 바뀌면 "interface"다(파일마다 기존 단일 소스 비교를 쓴다). 그 밖의 거부는
// Playback "replay-linked", Pinned "replay", 판을 협상하지 않은 편집기 "linked"다.
// 기록하는 세션은 적용한 리로드마다 교체 지점(정지 지점의 태스크·프레임 리비전·파일·행·열)과 게시한 판의 결합
// 식별값·파일별 해시를 log에 더한다. 어느 실패도 현재 판·중단점·원문과 log를 바꾸지 않는다.
class LiveCode {
public:
    LiveCode(const Module& initial, const Program& program, const std::vector<modules::File>& files, SessionKind kind,
             std::vector<ReloadPoint>* log);
    CodeRevision& current() const { return *current_; }
    std::shared_ptr<const CodeRevision> image() const { return current_; }
    std::shared_ptr<const CodeRevision> revision(unsigned id) const { return versions_.at(id).lock(); }
    bool linked() const { return linked_; }
    // ready의 hotReload(단일 소스 판)다. 연결한 프로그램은 이전 클라이언트를 위해 늘 false다.
    bool hot_reload() const { return !linked_ && (kind_ == SessionKind::Live || kind_ == SessionKind::Recording); }
    // 연결한 프로그램에서 리비전별 소스 표와 리로드를 협상할 수 있는지다(일반 세션 ready의 linkedReload).
    bool offers_linked_reload() const { return linked_ && kind_ == SessionKind::Live; }
    // 기록하는 연결 세션도 같은 소스 표로 리로드를 협상할 수 있다(ready의 recordReload). 직전 판 클라이언트는 이 세션의
    // linkedReload를 본 적이 없으므로 다른 필드로 알린다. 그 클라이언트는 협상하지 않고 이전처럼 거부한다.
    bool offers_recorded_reload() const { return linked_ && kind_ == SessionKind::Recording; }
    // 새 거부 사유를 이해하는 상대다. 터미널은 늘 부르고, 편집기는 판을 제안한 세션(위의 두 판정)에서 클라이언트가
    // 승인한 뒤에만 부른다. 부르지 않은 편집기 세션의 reload는 직전 판의 바이트("linked", 재생은 "replay-linked")다.
    void accept_linked_reload() { negotiated_ = linked_; }

    std::shared_ptr<int> retain_async(std::uint32_t file, const std::string& name);
    ReloadResult reload(std::string_view expected_hash, const DebugSite* site);
private:
    ReloadResult reload_linked(std::string_view expected_hash, const DebugSite* site);
    ReloadResult publish(std::unique_ptr<Module> module, const Program& program,
                         const std::vector<std::string_view>& texts, std::string hash,
                         const std::set<std::pair<std::uint32_t, std::string>>& changed_async, const DebugSite* site);

    std::string path_;
    std::filesystem::path root_;
    std::vector<std::pair<std::string, std::string>> sources_; // 파일 번호별 (경로, 논리 모듈 이름)
    Program declarations_;       // 단일 소스는 원문을 다시 파싱한 선언, 연결한 프로그램은 로더가 연결한 프로그램이다.
    std::vector<Program> parts_; // 연결한 프로그램의 파일별 선언이다(모듈 머리와 그 파일이 정의한 선언).
    const std::vector<modules::File>* first_ = nullptr; // 판 1의 원문이다. 세션보다 오래 사는 드라이버의 바이트다.
    std::shared_ptr<CodeRevision> current_;
    std::map<unsigned, std::weak_ptr<CodeRevision>> versions_;
    std::map<std::pair<std::uint32_t, std::string>, std::weak_ptr<int>> active_;
    SessionKind kind_;
    bool linked_;
    bool negotiated_ = false;
    std::vector<ReloadPoint>* log_;
};

const char* reload_message(std::string_view status);

} // namespace salus::mir
