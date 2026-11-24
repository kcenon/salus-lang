#pragma once

#include "recording.hpp"
#include "schedule_tape.hpp"
#include "syntax.hpp"

#include <cstdint>
#include <fstream>
#include <istream>
#include <mutex>
#include <string_view>

namespace salus::native {

// 빌드한 실행 파일이 `--record FILE.salrec`으로 남기는 실제 실행 하나다. 인터프리터를 부르지 않는다.
// 빌드 틀(replay::NativeTemplate)의 경로·지문·파일 목록에, 이 실행이 실제로 소비한 입력, 스케줄러가 고른
// 배정과 가상 시계, 결과(반환값 또는 패닉의 파일 번호·행·열)를 더해 salus run --record와 같은 형식으로 게시한다.
// 목적지 검사와 키 준비는 생성자에서 끝나므로 프로그램의 효과보다 먼저다. 한 프로세스에 한 세션만 활성이다.
class RecordSession {
public:
    // sources는 생성된 모듈의 경로 상수 표(0번이 시작 소스)다. 패닉이 넘긴 경로 포인터를 파일 번호로 바꾼다.
    // input_file이 없으면 표준 입력을 감싼다. 실패하면 RecordError다(아무것도 쓰지 않았다).
    RecordSession(std::string_view template_bytes, const char* destination, bool embed, const char* input_file,
                  const char* const* sources, std::int32_t count, bool child_first, bool newest_first);
    ~RecordSession();
    RecordSession(const RecordSession&) = delete;
    RecordSession& operator=(const RecordSession&) = delete;

    // 프로그램이 읽는 스트림이다. 실제로 소비한 바이트만 기록하며 EOF를 미리 기다리지 않는다.
    std::istream& input() { return observed_; }
    std::streambuf* buffer() { return &capture_; }
    coop::ScheduleTape& tape() { return tape_; }

    // 게시한다. 실패하면 이유를 표준 오류에 쓰고 false다(호출자는 종료 코드 2로 끝낸다).
    // 실행 파일의 한계(원래 판과 다른 결과)로 멈춘 실행은 게시하지 않고 true이며, note()가 그 이유를 쓴다.
    bool result(std::int32_t value);
    bool panic(Position pos);                        // 파일 번호가 있는 진단 위치다.
    bool panic(const char* source, std::int32_t line, std::int32_t col); // 생성 코드가 넘긴 경로 상수다.
    // 원래 진단을 쓴 뒤 부른다. 게시하지 않은 실행이면 그 이유를 한 줄로 알린다.
    void note();
    // 기록할 수 없는 실행 파일의 실패다(호스트 스레드·자원). 게시하지 않고 note()가 알린다.
    void discard() { std::lock_guard lock(mutex_); done_ = discarded_ = true; }

private:
    bool publish(std::optional<replay::Recording::Failure> failure, std::optional<std::int32_t> value);
    std::uint32_t file_of(const char* source) const;

    replay::NativeTemplate template_;
    std::string destination_;
    bool embed_;
    const char* const* sources_;
    std::int32_t count_;
    std::ifstream file_;
    replay::CaptureInput capture_;
    std::istream observed_;
    coop::ScheduleTape tape_;
    std::mutex mutex_;
    bool done_ = false, discarded_ = false;
    bool cpu_pool_ = false; // 게시하지 않은 까닭이 CPU 워커 풀의 한계다(--job-workers 0의 실행은 그 한계가 없다).
};

// 활성 세션이다. 없으면 null이다. 이중 패닉과 salus_fail처럼 곧바로 종료하는 경로가 쓴다.
RecordSession* active_record();

// 곧바로 종료하는 패닉 경로가 원래 진단을 쓰기 전에 부른다. 세션이 없으면 아무것도 하지 않는다.
// 게시에 실패하면 이유를 쓰고 종료 코드 2로 끝낸다.
void record_terminal_panic(const char* source, std::int32_t line, std::int32_t col);
// 원래 진단을 쓴 뒤 부른다. 게시하지 않은 이유가 있으면 쓴다.
void record_terminal_note();

} // namespace salus::native
