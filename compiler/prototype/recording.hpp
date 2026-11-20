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

// v1 기록은 일반적인 인터프리터 실행 하나를 기술한다.
// 재생에 필요한 스케줄과 소스·입력 지문을 보관한다. 실행 도중 편집하거나 중단한 기록은 완주한 실행과 구분한다.
struct Recording {
    std::string source_path;
    Fingerprint identity;
    bool child_first = false;
    bool newest_first = false;
    bool mir = false;
    std::uint32_t input_size = 0;
    std::optional<std::string> embedded_input;
    std::vector<coop::TapeEvent> events;
    // 실행이 성공하면 비어 있고, 그렇지 않으면 E_RUNTIME의 줄과 바이트 열이다.
    struct Failure {
        std::uint32_t line, column;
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

std::string encode_recording(const Recording& recording);
Recording decode_recording(std::string_view payload);
void prepare_recording(const std::filesystem::path& destination);
void save_recording(const std::filesystem::path& destination, const Recording& recording);
Recording load_recording(const std::filesystem::path& path);

} // namespace salus::replay
