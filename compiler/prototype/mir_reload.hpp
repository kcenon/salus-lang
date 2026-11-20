#pragma once

#include "editor_text.hpp"
#include "mir_breakpoints.hpp"

#include <map>
#include <memory>
#include <set>

namespace salus::mir {

// 실행 중인 프레임이 참조하는 MIR, 원문 위치와 중단점 규칙을 같은 판에 보관한다. 본문을 다시 읽어도 이전 프레임의 인덱스는 유효해야 한다.
struct CodeRevision {
    CodeRevision(const Module& code, std::unique_ptr<Module> owned, unsigned id,
                 const Program& program, std::string_view source);

    std::unique_ptr<Module> owned; // 첫 리비전은 드라이버의 모듈을 빌린다.
    const Module& code;
    unsigned id;
    std::map<std::string, Index> functions;
    std::set<std::string> asynchronous;
    std::string hash;
    editor::EditorColumns columns;
    BreakpointRules rules;
};

struct ReloadResult {
    std::string status; // 고정 프로토콜 코드이며, 소스 텍스트가 아니다.
    Position error{};
    std::string diagnostic;
};

// 협조적 디버거 안전 지점만 새 리비전을 게시할 수 있다. 프레임과
// 소유 집합체는 모든 MIR 인덱스에 대해 원래 모듈의 해석을 유지한다.
class LiveCode {
public:
    LiveCode(const Module& initial, const std::string& path, std::string_view source, bool locked,
             std::vector<ReloadPoint>* log);
    CodeRevision& current() const { return *current_; }
    std::shared_ptr<const CodeRevision> image() const { return current_; }
    std::shared_ptr<const CodeRevision> revision(unsigned id) const { return versions_.at(id).lock(); }
    bool locked() const { return locked_; }

    std::shared_ptr<int> retain_async(const std::string& name);
    ReloadResult reload(std::string_view expected_hash, const DebugSite* site);
private:
    std::string path_;
    Program declarations_;
    std::shared_ptr<CodeRevision> current_;
    std::map<unsigned, std::weak_ptr<CodeRevision>> versions_;
    std::map<std::string, std::weak_ptr<int>> active_;
    bool locked_;
    std::vector<ReloadPoint>* log_;
};

const char* reload_message(std::string_view status);

} // namespace salus::mir
