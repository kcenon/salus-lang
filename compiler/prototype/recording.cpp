#include "recording.hpp"

#include "modules.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <set>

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

// 모듈 이름 하나의 상한이다. 로더가 만드는 경로도 이 길이를 넘으면 열 수 없다.
constexpr std::size_t max_module_name = 4096;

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

// 연결 목록의 논리 이름은 로더가 import에서 만드는 형식뿐이다. 점으로 나눈 ASCII 식별자이며 내장 라이브러리
// 이름(std.·med.)은 파일에서 읽지 않으므로 들어올 수 없다. 경로 구분자·'..'·NUL은 식별자 문자가 아니다.
bool module_identity(std::string_view name) {
    if (name.empty() || name.size() > max_module_name || is_library_import(name)) return false;
    bool start = true;
    for (const char c : name) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (c == '.') {
            if (start) return false;
            start = true;
        } else if (letter || (!start && c >= '0' && c <= '9')) start = false;
        else return false;
    }
    return !start;
}

// v2의 연결 목록이 로더가 만들 수 있는 모양인지 본다. 0번은 이름 없는 시작 소스, 나머지는 서로 다른 모듈이다.
void check_sources(const std::vector<Recording::Source>& sources) {
    if (sources.size() < 2 || sources.size() > modules::max_files || !sources.front().module.empty()) invalid();
    std::set<std::string_view> seen;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        if (!is_digest(sources[i].digest) ||
            (i && (!module_identity(sources[i].module) || !seen.insert(sources[i].module).second))) invalid();
    }
}

// v2 교체 지점 하나의 바이트 수다. v1의 (태스크 8, 리비전 4, 행 4, 열 4) 사이에 파일 번호 4를 두고, 뒤에 게시한 판의
// 결합 식별값과 파일별 해시(16진 64자리씩)를 붙인다. 순번 표지(128)가 있으면 열 뒤, 해시 앞에 실행 순번 8바이트가 온다.
std::size_t linked_marker_size(std::size_t files, bool sequenced) { return 24 + (sequenced ? 8 : 0) + 64 * (files + 1); }

// v1 교체 지점 하나의 바이트 수다. 이전 판은 (태스크 8, 리비전 4, 행 4, 열 4)다. 순번 표지(128)가 있으면 열 뒤에 실행 순번
// 8바이트와 게시한 판의 원래 바이트 SHA-256(16진 64자리)이 온다. 파일이 하나이므로 결합 식별값은 그 해시와 같다(modules::digest).
std::size_t single_marker_size(bool sequenced) { return sequenced ? 92 : 20; }

// 기록한 프로그램의 파일 수다. v1은 시작 소스 하나다.
std::size_t file_count(const Recording& r) { return r.sources.empty() ? 1 : r.sources.size(); }

// v2 교체 지점 목록이 기록하는 디버그 세션이 만들 수 있는 모양인지 본다. 교체 지점 i는 판 i + 2를 게시한 리로드다.
// 정지 지점이 없는 리로드(태스크 0)는 첫 `go` 전에만 있으므로 목록의 앞부분에만 오고, 파일·행·열이 0이며 프레임 리비전은
// 교체 직전의 현재 판 i + 1이다(mir_reload.cpp의 publish). 그 뒤의 교체 지점은 실행 중의 정지 지점이다. 행·열이 1 이상이고,
// 모든 프레임은 실행을 시작한 판(앞부분의 개수 + 1) 이후에 만들어지므로 프레임 리비전은 그 판 이상 i + 1 이하다.
// 판의 파일 수는 판 1과 같고(파일 묶음이 바뀌는 리로드는 거부한다), 결합 식별값과 파일별 해시는 바로 앞 판(i = 0이면
// 판 1의 identity.source와 sources)과 달라야 한다. 같은 바이트의 reload는 판을 만들지 않기 때문이다(unchanged).
// 앞 판으로 되돌린 편집처럼 더 이전 판과 같은 바이트는 새 판이다.
// 순번 표지가 있으면 정지 지점 없는 리로드의 순번은 0, 정지 지점의 순번은 1 이상이고 목록 순서로 줄지 않는다. 정지 지점의
// 같은 순번은 같은 정지이므로 앞 교체 지점과 태스크·프레임 리비전·파일·행·열이 같아야 한다(한 정지에서 연속 적용한 리로드).
// 순번 0(첫 `go` 전)의 연속 교체 지점은 위의 규칙대로 프레임 리비전이 판마다 하나씩 오르므로 이 검사를 하지 않는다.
// 순번을 담은 v1 기록도 같은 규칙으로 본다. 판 1의 해시는 identity.source(시작 소스의 source_digest)이고 파일 번호는 늘 0이다.
void check_revisions(const Recording& r) {
    std::vector<std::string_view> previous;
    for (const auto& source : r.sources) previous.push_back(source.digest);
    if (r.sources.empty()) previous.push_back(r.identity.source);
    const std::size_t files = file_count(r);
    std::string_view identity = r.identity.source;
    std::size_t started = 0; // 첫 `go` 전에 적용한 리로드 수다.
    for (std::size_t i = 0; i < r.reloads.size(); ++i) {
        const auto& m = r.reloads[i];
        const auto& at = m.position;
        if (!m.task) {
            if (started != i || m.revision != i + 1 || at.file || at.line || at.column) invalid();
            ++started;
        } else if (m.revision <= started || m.revision > i + 1 || at.line <= 0 || at.column <= 0 ||
                   at.file >= files) invalid();
        if (r.sequenced) {
            const auto* before = i ? &r.reloads[i - 1] : nullptr;
            if ((m.task == 0) != (m.sequence == 0) || (before && m.sequence < before->sequence) ||
                (m.task && before && m.sequence == before->sequence &&
                 (m.task != before->task || m.revision != before->revision || m.position != before->position)))
                invalid();
        }
        if (m.digests.size() != files || !is_digest(m.identity) || m.identity == identity ||
            (r.sources.empty() && m.identity != m.digests.front()) ||
            !std::ranges::all_of(m.digests, [](const std::string& digest) { return is_digest(digest); }) ||
            std::ranges::equal(m.digests, previous)) invalid();
        previous.assign(m.digests.begin(), m.digests.end());
        identity = m.identity;
    }
}

// 중단 기록의 끝난 자리(recording.hpp의 Recording::end)가 기록하는 세션이 만들 수 있는 모양인지 본다. 결과 없는 MIR 중단
// 기록(연결한 프로그램 v2와 단일 소스 v1)에만 온다. 첫 go 전(Start)은 나머지 필드가 0이고 프로그램을 시작하지 않았으므로 사건·입력이 없고 교체 지점은
// 모두 첫 go 전의 것이다. 그 밖에는 순번·태스크·프레임 리비전·행·열이 1 이상이고(행·열은 진단 위치 int의 범위), 파일 번호가
// 연결 목록 안이며, 끝난 때까지 관찰한 사건 수는 기록한 사건 수 이하다. 교체 지점은 모두 끝난 자리 이전(순번 이하)이고,
// 교체 지점이 있으면 순번 표지가 있다. 프레임은 실행을 시작한 판(첫 go 전의 교체 지점 수 + 1) 이후에 만들어졌다. 정지에서
// 끝났으면 그 정지에서 적용한 리로드는 사용자가 그 정지를 본 뒤의 일이므로 프레임 리비전은 그 정지 전에 적용한 판 이하이고,
// 그 리로드의 교체 지점은 끝난 자리와 같은 태스크·프레임 리비전·파일·행·열이다. 입력을 기다리다 끝났으면 읽기는 정지 뒤에
// 있으므로 그 정지까지 적용한 모든 판 이하다.
void check_end(const Recording& r) {
    if (!r.end) return;
    using Kind = SessionEnd::Kind;
    const auto& e = *r.end;
    if (!r.interrupted || !r.mir || r.failure || r.result || r.main_result || (!r.reloads.empty() && !r.sequenced) ||
        static_cast<unsigned>(e.kind) > static_cast<unsigned>(Kind::Input)) invalid();
    const auto started = static_cast<std::size_t>(
        std::ranges::count_if(r.reloads, [](const ReloadPoint& m) { return m.task == 0; }));
    if (e.kind == Kind::Start) {
        if (e != SessionEnd{} || !r.events.empty() || r.input_size || started != r.reloads.size()) invalid();
        return;
    }
    const auto& at = e.position;
    if (!e.sequence || !e.task || !e.revision || at.line <= 0 || at.column <= 0 || at.file >= file_count(r) ||
        e.events > r.events.size() || (!r.reloads.empty() && r.reloads.back().sequence > e.sequence)) invalid();
    std::size_t before = 0; // 끝난 정지 전에 적용한 리로드 수다.
    for (const auto& m : r.reloads) {
        if (m.sequence < e.sequence) ++before;
        else if (e.kind != Kind::Input && (m.task != e.task || m.revision != e.revision || m.position != at)) invalid();
    }
    const std::size_t limit = 1 + (e.kind == Kind::Input ? r.reloads.size() : before);
    if (e.revision <= started || e.revision > limit) invalid();
}

// 경계는 중간 EOF를 본 바이트 위치와 그때까지의 읽기 횟수를 함께 고정한다.
// 마지막 EOF는 일반 입력 끝으로 재현하므로 내용 끝의 경계를 따로 기록하지 않는다.
static void check_input_boundaries(const Recording& r) {
    if (r.input_boundaries.empty()) return;
    if (!r.mir || r.input_boundaries.size() > max_input_boundaries) invalid();
    std::uint64_t reads = 0;
    std::uint32_t offset = 0;
    for (const auto& boundary : r.input_boundaries) {
        if (boundary.offset >= r.input_size || (reads && boundary.offset <= offset) ||
            boundary.reads <= reads || boundary.reads == std::numeric_limits<std::uint64_t>::max()) invalid();
        reads = boundary.reads;
        offset = boundary.offset;
    }
}

// 기록을 다시 읽을 때 스케줄 사건과 입력·편집 상태를 복구할 수 있도록 실행 정보에 경계를 붙여 직렬화한다.
// v2는 경로·지문 뒤에 연결 목록을, 실패 위치 앞에 파일 번호를, 교체 지점마다 파일 번호와 판의 해시를 더한다.
// 그 밖의 필드와 순서는 v1과 같다. 교체 지점이 없는 v2는 이 판 이전과 같은 바이트다.
std::string encode_recording(const Recording& r) {
    const bool linked = r.version() == 2;
    if (r.source_path.empty() || r.source_path.size() > 65535 || r.source_path.find('\0') != std::string::npos ||
        r.input_size > max_record_input || r.events.size() > coop::ScheduleTape::kMaxEvents) invalid();
    // 연결한 프로그램의 리로드 지점과 중단은 MIR 디버그 세션에만 있고, 중단한 세션에는 결과가 없다.
    // 다른 파일의 실패 위치와 교체 지점의 판 해시는 v1에 없다.
    // 순번 표지는 리로드를 적용한 MIR 디버그 세션의 기록에만 쓴다(연결한 프로그램 v2와 단일 소스 v1).
    if (r.sequenced && (r.reloads.empty() || !r.mir)) invalid();
    if (r.main_result && (r.failure || r.result || r.interrupted)) invalid();
    if (linked) {
        check_sources(r.sources);
        if ((!r.reloads.empty() && !r.mir) || (r.interrupted && (!r.mir || r.failure || r.result)) ||
            (r.failure && r.failure->file >= r.sources.size())) invalid();
        check_revisions(r);
        check_end(r);
    } else {
        // v1의 교체 지점은 파일 번호가 0이다. 순번 표지가 있으면 게시한 판의 해시 하나를 담고(결합 식별값은 그 해시와 같다),
        // 없으면 이전 판과 같이 해시를 담지 않는다. 끝난 자리와 판의 해시·순번은 인코더와 같은 규칙으로 본다.
        if ((r.failure && r.failure->file != 0) ||
            std::ranges::any_of(r.reloads, [&](const ReloadPoint& m) {
                return m.position.file ||
                       (r.sequenced ? m.digests.size() != 1 : !m.identity.empty() || !m.digests.empty());
            })) invalid();
        if (r.sequenced) check_revisions(r);
        check_end(r);
        // 단일 소스의 순번 표지와 끝난 자리는 같은 판에 도입했으므로, 순번을 담은 v1 중단 기록은 늘 끝난 자리를 담는다.
        if (r.sequenced && r.interrupted && !r.end) invalid();
    }
    // 네이티브 실행 파일은 MIR 인터프리터가 아니며 본문을 교체하거나 도중에 멈춘 세션을 남기지 않는다.
    if (r.native && (r.mir || !r.reloads.empty() || r.interrupted)) invalid();
    check_input_boundaries(r);
    std::string out;
    field(out, r.source_path);
    field(out, r.identity.encode());
    if (linked) {
        number(out, r.sources.size());
        for (const auto& source : r.sources) {
            field(out, source.module);
            out.append(source.digest);
        }
    }
    const unsigned flags = r.child_first | (r.newest_first << 1) | (r.mir << 2) |
                           (r.embedded_input.has_value() << 3) | ((!r.reloads.empty()) << 4) | (r.interrupted << 5) |
                           (r.native << 6) | (r.sequenced << 7);
    number(out, flags, 1);
    number(out, r.input_size);
    if (r.embedded_input) out.append(*r.embedded_input);
    // 끝난 자리를 담은 중단 기록(v2)의 결과 바이트는 3이다. 종류(1)·순번(8)·태스크(8)·프레임 리비전(4)·파일 번호(4)·행(4)·열(4)·
    // 끝난 때까지 관찰한 사건 수(4)가 뒤따른다.
    number(out, r.end ? 3 : r.failure ? 2 : r.result ? 1 : r.main_result ? (*r.main_result ? 4 : 5) : 0, 1);
    if (r.end) {
        const auto& e = *r.end;
        number(out, static_cast<unsigned>(e.kind), 1);
        number(out, e.sequence, 8);
        number(out, e.task, 8);
        number(out, e.revision);
        number(out, e.position.file);
        number(out, static_cast<std::uint32_t>(e.position.line));
        number(out, static_cast<std::uint32_t>(e.position.column));
        number(out, e.events);
    } else if (r.failure) {
        if (linked) number(out, r.failure->file);
        number(out, r.failure->line);
        number(out, r.failure->column);
    } else if (r.result) number(out, std::bit_cast<std::uint32_t>(*r.result));
    number(out, r.events.size());
    for (const auto& e : r.events) {
        number(out, e.kind == coop::TapeEvent::Kind::Clock ? 1 : 0, 1);
        number(out, e.value, 8);
        number(out, e.width, 8);
    }
    if (!r.reloads.empty()) {
        const std::size_t size = linked ? linked_marker_size(r.sources.size(), r.sequenced) : single_marker_size(r.sequenced);
        if (out.size() >= max_record_file || r.reloads.size() > (max_record_file - out.size()) / size) invalid();
        number(out, r.reloads.size());
        for (const auto& m : r.reloads) {
            number(out, m.task, 8);
            number(out, m.revision);
            if (linked) number(out, m.position.file);
            number(out, m.position.line);
            number(out, m.position.column);
            if (r.sequenced) number(out, m.sequence, 8);
            if (linked) {
                out.append(m.identity);
                for (const auto& digest : m.digests) out.append(digest);
            } else if (r.sequenced) out.append(m.digests.front());
        }
    }
    // v1·v2 끝의 예약 개수를 쓴다. 이전 판독기는 0이 아니면 거부한다.
    number(out, r.input_boundaries.size());
    for (const auto& boundary : r.input_boundaries) {
        number(out, boundary.offset);
        number(out, boundary.reads, 8);
    }
    if (r.source_store_id) {
        if (r.source_store_id->size() != source_store_id_size || !r.mir || r.native) invalid();
        out += "SALST001";
        out += *r.source_store_id;
    }
    return out;
}

// 필드의 길이와 수치를 검사하면서 순서대로 읽는다. 잘린 자료를 완전한 재생 기록으로 받아들이지 않도록 한다.
// 개수는 남은 바이트로 만들 수 있는 최대치와 먼저 비교한 뒤에 메모리를 예약한다.
Recording decode_recording(std::string_view payload, unsigned version) {
    if (version != 1 && version != 2) invalid();
    const bool linked = version == 2;
    Reader in{payload};
    Recording r;
    r.source_path = in.field(65535);
    if (r.source_path.empty() || r.source_path.find('\0') != std::string::npos) invalid();
    auto identity = Fingerprint::parse(in.field(132));
    if (!identity) invalid();
    r.identity = std::move(*identity);
    if (linked) {
        // 항목 하나는 적어도 이름 길이 4바이트와 해시 64바이트다.
        const auto count = in.number();
        if (count < 2 || count > modules::max_files || count > in.rest.size() / 68) invalid();
        r.sources.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto module = in.field(max_module_name);
            r.sources.push_back({std::move(module), std::string(in.take(64))});
        }
        check_sources(r.sources);
    }
    const auto flags = in.number(1);
    // v2의 리로드 표지(16)와 중단 표지(32)는 MIR 기록(4)에만 받는다. 이 판 이전의 v2 판독기는 리로드 표지를 받지 않으므로
    // 여러 판 기록을 다른 종류로 오인하지 않고 거부한다. v1의 조합은 이전 판과 같다.
    // 네이티브 표지(64)는 MIR·리로드·중단 표지와 함께 오지 않는다. 순번 표지(128)는 리로드 표지가 있는 v2 MIR 기록에만
    // 온다. 이 판 이전의 판독기는 128 이상을 모르는 표지로 거부하므로 순번을 담은 여러 판 기록을 열지 않는다.
    // 단일 소스(v1)의 순번 표지도 리로드 표지가 있는 MIR 기록에만 온다. 직전 판까지의 판독기는 v1의 128을 거부한다.
    if ((flags & 3) == 3 || (linked && (flags & (16 | 32)) && !(flags & 4)) ||
        ((flags & 64) && (flags & (4 | 16 | 32))) || ((flags & 128) && (!(flags & 16) || !(flags & 4))))
        invalid();
    r.sequenced = flags & 128;
    r.native = flags & 64;
    r.interrupted = flags & 32;
    r.child_first = flags & 1;
    r.newest_first = flags & 2;
    r.mir = flags & 4;
    r.input_size = static_cast<std::uint32_t>(in.number());
    if (r.input_size > max_record_input) invalid();
    if (flags & 8) r.embedded_input = std::string(in.take(r.input_size));
    const auto outcome = in.number(1);
    // 끝나기 전에 멈춘 v2 세션은 결과를 관찰하지 않았다. 결과가 붙은 중단 기록은 만들어지지 않는다. 이 판 이후의 중단
    // 기록은 결과 대신 끝난 자리(3)를 담는다. 그 전 판의 판독기는 0이 아닌 값을 거부하므로 새 중단 기록을 열지 않는다.
    // 단일 소스(v1)의 중단 기록도 이 판부터 끝난 자리를 담는다. 직전 판까지의 판독기는 v1의 결과 3을 거부한다.
    if (linked && r.interrupted && outcome != 0 && outcome != 3) invalid();
    if (outcome == 3) {
        if (!r.interrupted) invalid();
        SessionEnd e;
        e.kind = static_cast<SessionEnd::Kind>(in.number(1));
        e.sequence = in.number(8);
        e.task = in.number(8);
        e.revision = static_cast<std::uint32_t>(in.number());
        const auto file = in.number(), line = in.number(), column = in.number();
        if (line > std::numeric_limits<int>::max() || column > std::numeric_limits<int>::max()) invalid();
        e.position = {static_cast<int>(line), static_cast<int>(column), static_cast<std::uint32_t>(file)};
        e.events = static_cast<std::uint32_t>(in.number());
        r.end = e; // 교체 지점까지 읽은 뒤 인코더와 같은 규칙으로 본다(check_end).
    } else if (outcome == 1) r.result = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(in.number()));
    else if (outcome == 2) {
        const auto file = linked ? in.number() : 0;
        const auto line = in.number(), column = in.number();
        // v1은 이전 판과 같이 0이 아닌 행·열만 요구한다. v2는 진단 위치(int)로 나타낼 수 있는 값과 실제 파일 번호를 요구한다.
        if (!line || !column || (linked && (file >= r.sources.size() || line > std::numeric_limits<int>::max() ||
                                             column > std::numeric_limits<int>::max()))) invalid();
        r.failure = Recording::Failure{static_cast<std::uint32_t>(file), static_cast<std::uint32_t>(line),
                                       static_cast<std::uint32_t>(column)};
    } else if (outcome == 4 || outcome == 5) {
        if (r.interrupted) invalid();
        r.main_result = outcome == 4;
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
    if (flags & 16) {
        const auto markers = in.number();
        const std::size_t size = linked ? linked_marker_size(r.sources.size(), r.sequenced) : single_marker_size(r.sequenced);
        if (!markers || markers > in.rest.size() / size) invalid();
        r.reloads.reserve(markers);
        for (std::size_t i = 0; i < markers; ++i) {
            const auto task = in.number(8), rev = in.number();
            const auto file = linked ? in.number() : 0;
            const auto line = in.number(), col = in.number();
            const auto sequence = r.sequenced ? in.number(8) : 0;
            if (!rev || rev > i + 1 || (task ? !line || !col : line || col) ||
                line > std::numeric_limits<int>::max() || col > std::numeric_limits<int>::max()) invalid();
            ReloadPoint point{task, static_cast<unsigned>(rev),
                              {static_cast<int>(line), static_cast<int>(col), static_cast<std::uint32_t>(file)}};
            point.sequence = sequence;
            if (linked) {
                point.identity = std::string(in.take(64));
                for (std::size_t k = 0; k < r.sources.size(); ++k) point.digests.emplace_back(in.take(64));
            } else if (r.sequenced) {
                // 단일 소스의 판 해시 하나다. 결합 식별값도 같은 값이다(modules::digest).
                point.identity = std::string(in.take(64));
                point.digests.push_back(point.identity);
            }
            r.reloads.push_back(std::move(point));
        }
        // 파일 번호, 정지 지점 없는 리로드의 위치·리비전과 순서, 판의 해시 형식과 앞 판과의 차이, 순번은 인코더와 같은 규칙으로 본다.
        if (linked || r.sequenced) check_revisions(r);
    }
    check_end(r);
    // 순번을 담은 v1 중단 기록은 늘 끝난 자리를 담는다(인코더와 같다). v2의 순번 있는 중단 기록은 끝난 자리 이전 판(3363f6b·
    // 8efb95b)이 끝난 자리 없이 썼으므로 받는다.
    if (!linked && r.sequenced && r.interrupted && !r.end) invalid();
    const auto boundaries = in.number();
    if (boundaries > max_input_boundaries || boundaries > in.rest.size() / 12) invalid();
    r.input_boundaries.reserve(boundaries);
    for (std::size_t i = 0; i < boundaries; ++i)
        r.input_boundaries.push_back({static_cast<std::uint32_t>(in.number()), in.number(8)});
    if (!in.rest.empty()) {
        if (in.rest.size() != 8 + source_store_id_size || in.take(8) != "SALST001" || !r.mir || r.native)
            invalid();
        r.source_store_id = std::string(in.take(source_store_id_size));
    }
    check_input_boundaries(r);
    return r;
}

namespace {
constexpr std::string_view native_template_header = "SALNAT01";
[[noreturn]] void invalid_template() { throw RecordError("invalid native recording template"); }
} // namespace

// 빌드 틀은 기록과 같은 직렬화(encode_recording)를 쓴다. 실행할 때 같은 판독기로 검사하므로 두 형식이 어긋나지 않는다.
std::string encode_native_template(const Recording& r, EntryKind entry_kind) {
    if (!r.native || r.input_size || r.embedded_input || !r.events.empty() || r.failure || r.result || r.main_result)
        invalid_template();
    std::string out(native_template_header);
    out.push_back(static_cast<char>(r.version()));
    out.push_back(static_cast<char>(entry_kind));
    return out + encode_recording(r);
}

NativeTemplate decode_native_template(std::string_view bytes) {
    if (bytes.size() < native_template_header.size() + 2 || !bytes.starts_with(native_template_header))
        invalid_template();
    const auto version = static_cast<unsigned char>(bytes[native_template_header.size()]);
    const auto kind = static_cast<unsigned char>(bytes[native_template_header.size() + 1]);
    if ((version != 1 && version != 2) || kind > static_cast<unsigned>(EntryKind::Checked)) invalid_template();
    NativeTemplate t;
    try {
        t.recording = decode_recording(bytes.substr(native_template_header.size() + 2), version);
    } catch (const RecordError&) {
        invalid_template();
    }
    const auto& r = t.recording;
    if (!r.native || r.input_size || r.embedded_input || !r.events.empty() || r.failure || r.result || r.main_result)
        invalid_template();
    t.entry_kind = static_cast<EntryKind>(kind);
    return t;
}


std::optional<std::vector<std::string>> needed_sources(const Recording& r) {
    // 판 1은 시작 소스(v1은 identity.source, v2는 sources[0])와 가져온 모듈이다. 판 2 이후는 교체 지점의 파일별 해시다.
    std::vector<std::string> needed{r.entry_digest()};
    for (const auto& source : r.sources) needed.push_back(source.digest);
    for (const auto& point : r.reloads) {
        if (point.digests.empty()) return std::nullopt;
        needed.insert(needed.end(), point.digests.begin(), point.digests.end());
    }
    std::ranges::sort(needed);
    needed.erase(std::unique(needed.begin(), needed.end()), needed.end());
    return needed;
}

} // namespace salus::replay
