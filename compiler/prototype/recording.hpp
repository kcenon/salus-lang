#pragma once

#include "replay_fingerprint.hpp"
#include "schedule_tape.hpp"
#include "syntax.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <vector>

namespace salus::replay {

// 기록은 일반적인 인터프리터 실행 하나를 기술한다.
// 재생에 필요한 스케줄과 소스·입력 지문을 보관한다. 실행 도중 편집하거나 중단한 기록은 완주한 실행과 구분한다.
//
// v1(SALREC01)은 소스 하나의 실행이다. v2(SALREC02)는 로컬 모듈을 연결한 프로그램의 실행(run --record, 또는
// 고정 스냅숏의 MIR 디버그 세션 debug --record)이며, 로더가 읽은 파일의 목록(sources)을 더한다. sources가 비어
// 있으면 v1이다. 어느 쪽도 소스 원문은 담지 않는다. v2에는 핫 리로드 지점이 없고, 중단(interrupted)은 끝나기 전에
// 멈춘 MIR 디버그 세션뿐이며 그때는 결과(result·failure)가 없다. 이전 판의 v2 판독기는 이 중단 기록을 거부한다.
struct Recording {
    // 연결한 프로그램을 이루는 파일 하나다. 로더의 파일 번호(Position::file) 순서로 저장한다.
    // module은 모듈 뿌리에 대한 논리 이름(`import dose.rate;`의 dose.rate)이고 시작 소스(0번)에서는 비어 있다.
    // 절대 경로를 쓰지 않으므로 같은 트리를 옮기거나 시작 소스의 이름을 바꿔도 같은 프로그램으로 인식한다.
    struct Source {
        std::string module;
        std::string digest; // 읽은 원래 바이트의 source_digest(소문자 16진 64자리)다.
        bool operator==(const Source&) const = default;
    };
    std::string source_path; // 기본으로 다시 읽을 시작 소스의 절대 경로다.
    Fingerprint identity;    // source는 modules::digest(연결한 모든 파일)다. 파일이 하나면 source_digest와 같다.
    std::vector<Source> sources;
    unsigned version() const { return sources.empty() ? 1 : 2; }
    // 재생할 시작 소스의 해시다. 연결한 프로그램에서는 identity.source가 모든 파일을 묶은 값이다.
    const std::string& entry_digest() const { return sources.empty() ? identity.source : sources.front().digest; }
    bool child_first = false;
    bool newest_first = false;
    bool mir = false;
    std::uint32_t input_size = 0;
    std::optional<std::string> embedded_input;
    std::vector<coop::TapeEvent> events;
    // 실행이 성공하면 비어 있고, 그렇지 않으면 E_RUNTIME의 파일 번호, 줄과 바이트 열이다.
    // v1에서 file은 항상 0이다. v2는 같은 행·열에서 실패한 서로 다른 모듈을 file로 구별한다.
    struct Failure {
        std::uint32_t file, line, column;
        bool operator==(const Failure&) const = default;
    };
    std::vector<ReloadPoint> reloads;
    bool interrupted = false;
    bool replayable() const { return reloads.empty() && !interrupted; }
    std::optional<Failure> failure;
    std::optional<std::int32_t> result; // unit과 패닉에서는 비어 있다.
};

class RecordError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

constexpr std::size_t max_record_input = 16 * 1024 * 1024;
constexpr std::size_t max_record_file = 40 * 1024 * 1024;

// 터미널에서 EOF를 기다리지 않고 getline이 실제로 소비한 바이트를 캡처한다.
// 프로그램이 읽는 입력 스트림을 감싸 소비한 바이트를 수집한다. 미리 입력 전체를 읽으면 대화형 실행의 대기 동작이 바뀐다.
class CaptureInput : public std::streambuf {
public:
    explicit CaptureInput(std::streambuf* source) : source_(source) {}
    const std::string& bytes() const;
private:
    int_type underflow() override;
    int_type uflow() override;
    std::streambuf* source_;
    std::string bytes_;
    bool overflow_ = false;
};

// recording.version()에 맞는 평문 페이로드다. v1 기록은 이전 판과 같은 바이트를 만든다.
std::string encode_recording(const Recording& recording);
// version은 파일 머리(SALREC01 또는 SALREC02)가 정한다. 페이로드가 다른 판의 형식이면 거부한다.
Recording decode_recording(std::string_view payload, unsigned version = 1);
// 새 기록의 목적지가 아직 없고(심볼릭 링크도 아님) 그 디렉터리에 쓸 수 있는지만 본다. 키는 만들지 않는다.
void prepare_destination(const std::filesystem::path& destination);
// prepare_destination에 더해 사용자의 기록 키를 준비한다(없으면 만든다). 프로그램 효과보다 먼저 부른다.
void prepare_recording(const std::filesystem::path& destination);
void save_recording(const std::filesystem::path& destination, const Recording& recording);
Recording load_recording(const std::filesystem::path& path);

} // namespace salus::replay
