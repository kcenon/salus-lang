#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace salus::replay {

// The first digest identifies the source. The second binds the input to that source.
struct Fingerprint {
    std::string source;
    std::string input;
    std::string encode() const;
    static std::optional<Fingerprint> parse(std::string_view text);
};

std::string source_digest(std::string_view bytes);
std::string input_digest(std::string_view source_hash, std::string_view bytes);

} // namespace salus::replay
