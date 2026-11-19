#include "replay_fingerprint.hpp"
#include "third_party/picosha2.h"

#include <algorithm>

namespace salus::replay {
namespace {

// PicoSHA2 buffers the whole range of each process() call. Feed it bounded chunks.
void update(picosha2::hash256_one_by_one& hash, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto chunk = bytes.substr(0, 16384);
        hash.process(chunk.begin(), chunk.end());
        bytes.remove_prefix(chunk.size());
    }
}

bool digest_text(std::string_view text) {
    return text.size() == 64 && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

} // namespace

std::string source_digest(std::string_view bytes) {
    picosha2::hash256_one_by_one hash;
    update(hash, bytes);
    hash.finish();
    return picosha2::get_hash_hex_string(hash);
}

std::string input_digest(std::string_view source_hash, std::string_view bytes) {
    picosha2::hash256_one_by_one hash;
    update(hash, "salus-replay-input-v1\n");
    update(hash, source_hash); // Always 64 lowercase ASCII hex digits.
    update(hash, bytes);
    hash.finish();
    return picosha2::get_hash_hex_string(hash);
}

std::string Fingerprint::encode() const { return "v1." + source + "." + input; }

std::optional<Fingerprint> Fingerprint::parse(std::string_view text) {
    if (text.size() != 132 || !text.starts_with("v1.") || text[67] != '.') return std::nullopt;
    const auto s = text.substr(3, 64), i = text.substr(68);
    if (!digest_text(s) || !digest_text(i)) return std::nullopt;
    return Fingerprint{std::string(s), std::string(i)};
}

} // namespace salus::replay
