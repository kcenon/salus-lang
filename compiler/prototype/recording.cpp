#include "recording.hpp"

#include <bit>
#include <limits>

namespace salus::replay {

CaptureInput::int_type CaptureInput::underflow() { return source_->sgetc(); }

CaptureInput::int_type CaptureInput::uflow() {
    const auto c = source_->sbumpc();
    if (!traits_type::eq_int_type(c, traits_type::eof())) {
        if (bytes_.size() < max_record_input) bytes_.push_back(traits_type::to_char_type(c));
        else overflow_ = true;
    }
    return c;
}

const std::string& CaptureInput::bytes() const {
    if (overflow_) throw RecordError("recorded input exceeds the 16 MiB limit");
    return bytes_;
}

namespace {

[[noreturn]] void invalid() { throw RecordError("invalid or unsupported recording"); }

void number(std::string& out, std::uint64_t value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
        out.push_back(static_cast<char>(value & 255));
        value >>= 8;
    }
}

void field(std::string& out, std::string_view text) {
    number(out, text.size());
    out.append(text);
}

struct Reader {
    std::string_view rest;

    std::string_view take(std::size_t n) {
        if (n > rest.size()) invalid();
        const auto bytes = rest.substr(0, n);
        rest.remove_prefix(n);
        return bytes;
    }
    std::uint64_t number(unsigned n = 4) {
        const auto bytes = take(n);
        std::uint64_t value = 0;
        for (unsigned i = 0; i < n; ++i)
            value |= std::uint64_t(static_cast<unsigned char>(bytes[i])) << (i * 8);
        return value;
    }
    std::string field(std::size_t limit) {
        const auto length = number();
        if (length > limit) invalid();
        return std::string(take(length));
    }
};

} // namespace

std::string encode_recording(const Recording& r) {
    if (r.source_path.empty() || r.source_path.size() > 65535 || r.input_size > max_record_input ||
        r.events.size() > coop::ScheduleTape::kMaxEvents) invalid();
    std::string out;
    field(out, r.source_path);
    field(out, r.identity.encode());
    const unsigned flags = r.child_first | (r.newest_first << 1) | (r.mir << 2) |
                           (r.embedded_input.has_value() << 3);
    number(out, flags, 1);
    number(out, r.input_size);
    if (r.embedded_input) out.append(*r.embedded_input);
    number(out, r.failure ? 2 : r.result ? 1 : 0, 1);
    if (r.failure) {
        number(out, r.failure->line);
        number(out, r.failure->column);
    } else if (r.result) number(out, std::bit_cast<std::uint32_t>(*r.result));
    number(out, r.events.size());
    for (const auto& e : r.events) {
        number(out, e.kind == coop::TapeEvent::Kind::Clock ? 1 : 0, 1);
        number(out, e.value, 8);
        number(out, e.width, 8);
    }
    number(out, 0); // Reserved count for future external input events.
    return out;
}

Recording decode_recording(std::string_view payload) {
    Reader in{payload};
    Recording r;
    r.source_path = in.field(65535);
    if (r.source_path.empty() || r.source_path.find('\0') != std::string::npos) invalid();
    auto identity = Fingerprint::parse(in.field(132));
    if (!identity) invalid();
    r.identity = std::move(*identity);
    const auto flags = in.number(1);
    if (flags > 15 || (flags & 3) == 3) invalid();
    r.child_first = flags & 1;
    r.newest_first = flags & 2;
    r.mir = flags & 4;
    r.input_size = static_cast<std::uint32_t>(in.number());
    if (r.input_size > max_record_input) invalid();
    if (flags & 8) r.embedded_input = std::string(in.take(r.input_size));
    const auto outcome = in.number(1);
    if (outcome == 1) r.result = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(in.number()));
    else if (outcome == 2) {
        r.failure = Recording::Failure{static_cast<std::uint32_t>(in.number()), static_cast<std::uint32_t>(in.number())};
        if (!r.failure->line || !r.failure->column) invalid();
    } else if (outcome != 0) invalid();
    const auto count = in.number();
    if (count > coop::ScheduleTape::kMaxEvents || count > in.rest.size() / 17) invalid();
    r.events.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        using Kind = coop::TapeEvent::Kind;
        const auto kind = in.number(1), value = in.number(8), width = in.number(8);
        if (kind > 1 || (kind == 0 && width < 2) ||
            (kind == 1 && (width || value > std::numeric_limits<std::int32_t>::max()))) invalid();
        r.events.push_back({kind == 1 ? Kind::Clock : Kind::Dispatch, value, width});
    }
    if (in.number() != 0 || !in.rest.empty()) invalid();
    return r;
}

} // namespace salus::replay
