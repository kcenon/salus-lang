#pragma once

#include "syntax.hpp"

#include <memory>

namespace salus {

enum class ReplBackend { Mir, Ast };

// 검사된 모듈, 그 모듈의 살아 있는 바인딩, 그리고 명령 콘솔과 독립된 프로그램 입력 스트림이다.
// close()는 남은 Salus 소멸자를 실행하며 진단을 낼 수 있다.
// 셀 사이의 바인딩과 소유권을 세션이 유지한다. 타입만 조회할 때는 식을 실행해 값을 소비하지 않아야 한다.
class ReplSession {
public:
    ReplSession(Program module, std::istream& input, std::ostream& output, std::ostream& audit,
                ReplBackend backend = ReplBackend::Mir);
    ~ReplSession();
    std::string submit(std::string_view cell, bool type_only);
    std::string ownership(std::string_view name) const;
    void set_trace(bool enabled);
    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

int run_repl(int argc, char** argv, std::istream& commands, std::ostream& output,
             std::ostream& diagnostics, bool interactive);

} // namespace salus
