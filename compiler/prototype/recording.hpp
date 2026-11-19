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

// A v1 recording describes one ordinary interpreter execution.
struct Recording {
    std::string source_path;
    Fingerprint identity;
    bool child_first = false;
    bool newest_first = false;
    bool mir = false;
    std::uint32_t input_size = 0;
    std::optional<std::string> embedded_input;
    std::vector<coop::TapeEvent> events;
    // Empty for a successful run; otherwise the line and byte column of E_RUNTIME.
    struct Failure {
        std::uint32_t line, column;
        bool operator==(const Failure&) const = default;
    };
    std::vector<ReloadPoint> reloads;
    bool interrupted = false;
    bool replayable() const { return reloads.empty() && !interrupted; }
    std::optional<Failure> failure;
    std::optional<std::int32_t> result; // Empty for unit and panics.
};

class RecordError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

constexpr std::size_t max_record_input = 16 * 1024 * 1024;
constexpr std::size_t max_record_file = 40 * 1024 * 1024;

// Capture bytes actually consumed by getline, without waiting for EOF on a terminal.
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
