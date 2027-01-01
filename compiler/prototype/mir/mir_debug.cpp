// MIR 인터프리터 위에서 동작하는 소스 디버거 세션이다.
//
// 두 프런트엔드는 디버그 로워링된 모듈에서 동일한 인터프리터 훅(mir::Debugger)을
// 관찰한다. 터미널 프런트엔드는 어디서 멈출지(중단점과 단계 실행)를 스스로
// 결정하고, 에디터 브리지는 모든 사이트를 보고하며 그 결정을
// 에디터에 맡긴다.
//
// macOS와 Linux용 비공개 계약인 에디터 브리지이다. 디스크립터 3은
// ASCII 줄바꿈으로 끝나는 명령을 전달하고, 디스크립터 4는 한 줄에 하나씩 플러시된 JSON 객체를 전달한다.
//   {"event":"ready","lines":[...],"breakpointRules":true,"panicBreakpoints":true}는 `go`를 기다린다
//   {"event":"site","task":T,"frame":F,"depth":D,"line":L,"column":C}는 기다린다
//   {"event":"stack","frames":[...]}는 `stack`에 응답하고 일시 정지 상태를 유지한다
//   {"event":"taskEnd","task":T}는 기다리지 않는다
//   `bp ID LINE<TAB>hHIT<TAB>cEXPR`은 규칙을 검사하고 `bound`로 응답한다.
//   `delbp ID`는 규칙을 제거한다. 사이트에서 `match`는 일치하는 id와 오류 id를 반환한다.
//   `panic on`은 사이트 좌표, 고정된 kind, 되감기 플래그를 담은 패닉 이벤트를
//   구독한다. 패닉은 정리 작업이 실행되기 전에 stack/go를 받는다.
//   `watch CELL`은 해당 AtomicI32의 커밋된 변경을 구독한다. 각 이벤트는 기록자가
//   정확히 저장 명령어에서 정지된 상태로 stack/go를 받는다.
// 에디터 열은 컴파일된 소스 스냅숏 안의 1부터 시작하는 UTF-16 오프셋이다. 인터프리터는 세션이 보기 전에
// 모든 종류의 문자열을 마스킹한다. 프로그램 I/O는 디스크립터 0-2를 유지하며,
// 채널이 닫히면 프로세스가 아니라 세션이 끝난다.
//
// 로컬 모듈을 연결한 프로그램(소스 목록 판 1)은 위 계약을 그대로 두고 선택적으로 넓힌다. 단일 소스 프로그램의
// 이벤트와 명령은 한 바이트도 바뀌지 않는다.
//   ready에 "linkedSources":N을 붙인다. lines는 여전히 시작 소스(0번)의 줄이다.
//   클라이언트가 `sources 1`을 보내야 목록 판을 쓴다. 응답으로 파일마다 하나씩, 연결 순서(0번이 시작 소스)로
//     {"event":"source","id":K,"path":P,"module":M,"hash":SHA256,"size":BYTES,"lines":[...]}를 보낸다.
//     경로가 유효한 UTF-8이 아니면 P는 바이트의 16진 표기이고 "pathEncoding":"hex"가 붙는다.
//   `text K`는 로더가 읽은 K번 원문을 {"event":"text","id":K,"offset":O,"data":BASE64}로 나눠 보낸다.
//     디스크를 다시 읽지 않으며 목록에 있는 번호만 받는다. 임의 경로를 읽는 명령은 없다.
//   승인한 뒤에는 site, panic, data와 stack의 모든 프레임에 "source":K가 붙고, 열은 그 파일의 원문으로 센다.
//   `bp ID K:LINE<TAB>hHIT<TAB>cEXPR`은 K번 파일의 줄에 규칙을 건다. `bp ID LINE...`은 이전과 같이 0번이다.
//   승인 없이 go를 받으면 이전 클라이언트이므로 프로그램을 시작하기 전에 E_MODULE_UNSUPPORTED로 끝낸다.
//   가져온 파일이 시작 소스의 줄로 잘못 표시되는 일을 막는다. 연결한 세션의 hotReload는 늘 false다(이전 클라이언트는
//   true인 연결 ready를 형식 밖으로 본다).
// 연결한 프로그램의 핫 리로드(리비전별 소스 표 판 1)도 선택적이다. 일반 세션(기록·재생·스케줄 경로 고정이 아님)의 연결
// ready에만 "linkedReload":1을 붙인다(기록하는 세션은 아래의 recordReload). 클라이언트가 `sources 1` 뒤에 `revisions 1`을 보내야 쓰며, 보내지 않은 클라이언트의
// reload는 "linked"이고 이벤트·위치·원문은 이전 그대로다(새 판 이벤트를 받지 않는다). 승인한 뒤에는
//   `reload DIGEST`의 DIGEST는 현재 판의 파일 목록 경로마다 디스크 바이트를 읽어 "salus-linked-sources-v1\n" 뒤에 파일
//     순서대로 `길이:바이트`(읽지 못한 파일은 `!`)를 이어 붙인 SHA-256이다. 모두 읽었으면 modules::digest다. 처리계가
//     읽은 후보의 값과 다르면 stale이다. 빈 DIGEST는 대조하지 않는다.
//   applied인 reloaded에 "sources":[{"id":K,"hash":H,"size":N,"lines":[...]},...]가 붙는다. 그 판의 파일별 바이트 해시·
//     크기·실행 가능한 줄이며, 경로·논리 이름·번호는 판 1과 같다(바뀌면 "modules"로 거부한다).
//   compile인 reloaded는 "source":K와 그 파일의 새 바이트로 센 UTF-16 "column"을 쓴다. code만 보내고 메시지는 보내지 않는다.
//   다른 거부 사유: "interface"(파일별 선언), "modules"(파일 묶음·import 바인딩), "async", "stale", "unreadable".
//   `text K`는 늘 판 1(처리계가 처음 읽은 바이트)이다. 새 판의 바이트는 클라이언트가 DIGEST로 확인한 그 바이트다.
// 저장한 v2 기록의 읽기 전용 재생(replay --debug [--editor])도 같은 판과 명령을 쓴다. 그때 reload는 "replay-linked"이고,
// 정상 반환 뒤의 기록 대조(settle)가 통과해야 터미널이 [program finished]를 쓴다.
// 여러 판 기록의 재생(replay --sources-from DIR --debug --editor)은 연결 ready에 "replayReload":1을 붙인다. `sources 1`
// 뒤에 `revisions 1`을 보낸 클라이언트에게만 기록한 판을 알린다. 시작하는 go에서 두 단계를 차례로 본다. 소스 목록을
// 승인하지 않았으면 다른 연결 세션과 같이 E_MODULE_UNSUPPORTED(종료 코드 1)가 먼저이고, 소스 목록만 승인하고 판을
// 협상하지 않았으면 프로그램 출력·태스크 시작 전에 판 거부로 끝낸다(종료 코드 2. 외부 입력은 ready 전에 이미 읽었다). 소스 목록보다 먼저 온 `revisions 1`은 무시한다.
// 이전 판의 원문으로 새 판의 위치를 보이는 일을 막는다. 협상한 뒤에는 기록하는 세션의 판
// 게시와 같은 applied인 reloaded(판별 소스 표, revision, hash, lines)에 "recorded"를 더해 사용자가 요청하지 않은 기록한
// 판의 적용임을 알린다. 값은 그 판을 적용한 정지의 {"task":T,"source":K,"line":L,"column":C}(열은 그 프레임의 판 원문으로
// 센다)이고, 첫 go 전에 적용한 판은 {}이다. "recorded"를 빼면 기록 세션의 이벤트와 바이트가 같다. 터미널 재생과 같이
// 사용자가 그 정지를 본 뒤(그 정지의 go 뒤) 적용하고, 첫 go 전의 판은 시작하는 go 뒤·프로그램 효과 전에 적용한다.
// 판마다 이 이벤트를 쓴 뒤 다음 go까지 명령을 받으므로 클라이언트는 다음 판을 설치하기 전에 그 판 기준으로 중단점을
// 다시 건다(새 판의 규칙 표는 비어 있다). 그동안의 stack은 빈 목록이다. 정지 이벤트(site·panic·data)를 보내지 않은
// 정지(구독하지 않은 패닉과 데이터 변경)도 순번에 들어가므로 그 정지의 판도 같은 방식으로 알린다. 프레임과 위치의
// "revision"은 그 프레임이 시작한 판이고, 클라이언트는 판별 소스 표의 해시로 그 판의 원문을 고른다(디스크 바이트가
// 그 해시와 같으면 원래 경로, 아니면 원문 저장소의 그 해시). 처리계는 판 2 이후의 원문을 보내지 않는다.
// 끝난 자리를 담은 중단 기록의 재생(replay R [--sources-from DIR] --debug --editor)은 연결 ready에 "replayEnd":1을 붙인다.
// `sources 1` 뒤에 `ends 1`을 보낸 클라이언트에게만 끝난 정지를 기존 site·panic·data 이벤트에 "recordingEnd":"stop"(입력을
// 기다리던 자리는 읽기 위치의 site에 "input")을 붙여 구독과 상관없이 알리고, 첫 go 전의 끝은 {"event":"recordingEnd","at":"start"}
// 뒤에 끝낸다. 그 정지의 판은 이 이벤트보다 먼저 알린다. 끝난 정지의 go는 협상과 상관없이 끝난 자리의 한 줄(표준 오류)과
// 종료 코드 0으로 세션을 끝내므로, 협상하지 않은 이전 클라이언트도 기록에 없는 실행을 보이지 않는다. 끝난 자리에 이른 뒤
// (그 정지의 이벤트를 받은 뒤)에 보낸 `ends 1`은 무시하므로, 늦게 협상한 클라이언트도 그 정지의 go 한 번으로 끝난다.
// 끝난 자리에서 이어 가기도 선택적이다. `ends 1` 뒤에, 끝난 자리에 이르기 전에 `resumes 1`을 보낸 클라이언트에만 끝난 자리
// 이벤트(정지의 "recordingEnd", 시작 전의 recordingEnd 이벤트)에 "resumable":true를 붙이고, 시작 전의 끝에서도 명령을 받는다.
// 그 자리의 `resume`에는 {"event":"resumed"}로 답하고 go까지 명령을 더 받으며, 그 go부터 프로그램이 기록에 없는 실제 실행을
// 한다(스케줄 테이프를 떼고 입력은 --input의 소비한 뒤 부분, 그 밖에는 EOF). 그 밖의 자리, 협상하지 않은 클라이언트,
// 두 번째 `resume`은 무시한다. ready의 바이트는 바뀌지 않으므로 협상하지 않은 클라이언트에게 세션은 이전과 같다.
// 실제 실행으로 이어 갈 때 리로드도 쓰려면 `resumes 1` 뒤에 `resumeload 1`을 보낸다. 가능하면 resume 응답에 "hotReload":true가 붙는다.
// 기록하는 세션(debug --record --editor)도 명령과 이벤트가 같다. 승인한 목록을 모두 보낸 때가 세션의 성립이며, 그 전에
// 채널이 닫히거나 승인 없이 go가 오면 기록하지 않는다. 성립한 뒤 go 전후에 채널이 닫히면 중단한 세션으로 기록한다.
// 기록하는 연결 세션의 ready에는 linkedReload 대신 "recordReload":1을 붙인다. 직전 판 클라이언트는 이 필드를 모르므로
// 판을 협상하지 않고, 그 reload는 이전처럼 "linked"이며 교체 지점을 남기지 않는다. `sources 1` 뒤에 `revisions 1`을 보낸
// 클라이언트에는 일반 세션과 같은 판 명령·이벤트로 본문을 적용하고, 적용한 판마다 교체 지점을 v2 기록에 남긴다.
// 단일 소스 프로그램(소스 목록이 없는 세션)의 재생도 같은 필드로 판과 끝난 자리를 협상한다. 소스 목록이 없으므로
// `sources 1` 없이 `revisions 1`(ready의 replayReload)과 `ends 1`(ready의 replayEnd)을 받는다. 기록한 판의 알림은 단일 소스
// 핫 리로드의 applied인 reloaded(revision, hash, lines, 판별 소스 표 없음)에 "recorded"(그 정지의 {"task":T,"line":L,
// "column":C}, 첫 go 전이면 {})를 더한 것이고, hash가 그 판의 원래 바이트 SHA-256이다. 판을 협상하지 않은 클라이언트의
// 시작하는 go는 연결한 프로그램과 같이 프로그램 출력·태스크 시작 전에(외부 입력은 ready 전에 읽었다) 재생 실패(종료 코드 2)로 끝나고, 끝난 정지의 go는 협상과
// 상관없이 끝난 자리의 한 줄과 종료 코드 0이다. 이 필드는 그 재생에만 붙으므로 그 밖의 단일 소스 세션의 바이트는 그대로다.
// 기록하는 편집기 세션(단일 소스 v1 포함)은 프로그램이 표준 입력을 기다리는 동안에도 명령 채널을 지켜본다. 그때 온 명령은
// 다음 정지에서 처리하고, 채널의 EOF는 중지로 보아 그 입력을 더 읽지 않고 세션을 끝낸다. 표준 입력만의 EOF는 프로그램
// 입력의 EOF다. 기록하지 않는 세션과 재생은 이전처럼 정지 지점에서만 명령 채널을 읽는다.

#include "mir_breakpoints.hpp"
#include "mir_precision.hpp"
#include "mir_reload.hpp"
#include "editor_text.hpp"
#include "modules.hpp"
#include "replay_fingerprint.hpp"
#include "trace_hit.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace salus::mir {
namespace {

constexpr int command_fd = 3;
constexpr int event_fd = 4;
constexpr std::size_t command_limit = 4096;
// 프로그램이 입력을 기다리는 동안 미리 받아 둘 명령 바이트의 상한이다. 상한에서도 명령 채널은 계속 지켜보며, 그 뒤에
// 더 온 명령은 순서대로 보관할 수 없으므로 세션을 중단으로 끝낸다(EOF면 일반 중지다). 보관량은 상한 + 한 번의 읽기다.
constexpr std::size_t pending_limit = 1 << 20;

// 클라이언트가 세션을 끝내면 실행 중인 프로그램을 되감는다. 이것은
// Diagnostic이 아니므로 정리 작업을 포함해 더 이상의 Salus 코드는 실행되지 않는다.
struct SessionEnded {};

int positive_int(std::string_view text) {
    if (text.empty()) return 0;
    int value = 0;
    const char* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end && value > 0 ? value : 0;
}

// 0부터 세는 소스 번호다. 숫자가 아니거나 범위를 벗어나면 nullopt다.
std::optional<std::uint32_t> source_index(std::string_view text, std::size_t count) {
    std::uint32_t value = 0;
    const char* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != end || value >= count) return std::nullopt;
    return value;
}

std::string base64(std::string_view bytes) {
    static constexpr char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t group = 0;
        for (std::size_t j = 0; j < 3; ++j)
            group = group << 8 | (j < n ? static_cast<unsigned char>(bytes[i + j]) : 0u);
        for (std::size_t j = 0; j < 4; ++j) out += j <= n ? digits[group >> (18 - 6 * j) & 63] : '=';
    }
    return out;
}

// 원문 청크 하나의 바이트 수다. base64로 4096자이므로 명령 한도와 비슷한 길이의 이벤트 줄이 된다.
constexpr std::size_t text_chunk = 3072;

const char* rule_message(std::string_view problem) {
    if (problem == "line") return "line has no executable statement";
    if (problem == "hit") return "hit count must be N, >=N or %N with a positive 32-bit integer";
    if (problem == "limit") return "breakpoint condition or hit count is too long";
    if (problem == "syntax") return "invalid Salus condition syntax";
    if (problem == "scope") return "a condition name is outside the scope of this line";
    if (problem == "scalar") return "only bool, i32 and f64 locals can be used in a condition";
    if (problem == "unit") return "incompatible units in breakpoint condition";
    if (problem == "type") return "condition must be a well-typed bool expression";
    return "condition allows only scalar literals and locals, arithmetic, comparisons, boolean operators, "
           "numeric casts, and pure scalar match or if let expressions";
}

using editor::json_string;


// 두 프런트엔드의 공유 상태이다. 훅은 한 번에 하나의 협력적 태스크에서
// 도착하지만, 뮤텍스가 여전히 작업자 스레드 사이에서 순서를 정한다.
class Session : public Debugger {
public:
    Session(LiveCode& code, const std::vector<modules::File>& files, std::ostream& out)
        : out_(out), files_(files) { live = &code; }

    // 프로그램이 시작되기 전에 실행되며, 세션이 이미 끝났으면 false이다.
    virtual bool launch() = 0;
    virtual void finished() {}
    virtual void ended() {}
    virtual void attach_precision(vm_detail::PrecisionTimeline* timeline) { (void)timeline; }
    virtual void prepare_rewind() {
        const std::lock_guard lock(mutex_);
        tasks_ = 0;
    }

    std::uint64_t task_started() override {
        const std::lock_guard lock(mutex_);
        return ++tasks_;
    }

    // 여러 판 기록의 재생이 기록한 판 revision을 정지 at(첫 go 전이면 nullptr)에서 적용했다. 터미널만 알린다.
    virtual void replayed(unsigned revision, const DebugSite* at) { (void)revision; (void)at; }
    // 재생이 기록과 갈라진 사유다. 비어 있지 않으면 세션 종료(SessionEnded)가 불일치로 끝난다.
    const std::string& diverged() const { return diverged_; }

    // 중단 기록의 끝난 자리(mir.hpp의 Ending)다. 기록하는 세션은 끝난 자리를 남기고, 재생은 그 자리에서 끝낸다.
    // 끝난 자리를 다루는 세션(기록하는 세션과 중단 기록의 재생)만 VM에 읽기 훅(reading)을 요청한다.
    void attach(Ending* ending) {
        ending_ = ending;
        watch_reading(ending != nullptr);
    }

    // VM이 표준 입력을 읽는 동안의 위치와 스택이다(mir.hpp의 Debugger::reading). 입력을 기다리던 자리를 기록·재생한다.
    void reading(const DebugSite* at, const DebugStack* stack) override {
        const std::lock_guard lock(mutex_);
        reading_at_ = at;
        reading_stack_ = stack;
    }

    // 재생 입력이 기록한 앞부분을 다 읽은 뒤 한 바이트를 더 요구했다(mir.hpp의 ReplayInput). 입력을 기다리던 자리에서
    // 끝난 기록의 순번에 이르렀으면 그 읽기를 대조한 뒤 끝을 알리고 세션을 끝낸다. 그 전에는 기록 세션과 같은 EOF이므로
    // 돌아온다(그 순번을 지난 정지는 이미 불일치로 끝났다). 그 자리에서 이어 갔으면 돌아오고, 그 읽기는 기록이 소비한 뒤의
    // 바이트를 받는다. 이어 간 뒤의 EOF에서는 끝난 자리를 보지 않는다(expected가 비어 있다).
    void exhausted() {
        const std::lock_guard lock(mutex_);
        if (ended_) throw SessionEnded{};
        const auto* end = expected();
        if (!end || end->kind != SessionEnd::Kind::Input || stops() < end->sequence) return;
        if (!reading_at_ || !reading_stack_) diverge(elsewhere);
        const auto& at = *reading_at_;
        if (SessionEnd{SessionEnd::Kind::Input, at.sequence, at.task, at.revision, at.pos, end->events} != *end)
            diverge(elsewhere);
        // 이 읽기가 지금 처리하는 자리다. 이어 간 뒤 이 자리에서 세션이 끝나면(명령 입력의 EOF, q, 채널의 EOF) 같은 입력 대기를
        // 끝난 자리로 남긴다. 이어 가지 않으면 note_end가 아무것도 하지 않는다.
        last_ = SessionEnd{SessionEnd::Kind::Input, at.sequence, at.task, at.revision, at.pos, 0};
        arrive();
        conclude_input(at, *reading_stack_);
    }

    // 첫 go 전에 끝난 중단 기록의 재생이다(디버거 없는 재생과 편집기). 시작 전의 판을 적용한 뒤, 프로그램을 시작하지 않고
    // 끝을 알리고 세션을 끝낸다. 터미널은 배너 뒤의 첫 프롬프트에서 알린다(launch).
    virtual void conclude_start() {
        const std::lock_guard lock(mutex_);
        arrive();
        settled();
        ending_->message = reached(nullptr, SessionEnd::Kind::Start);
        end();
    }

protected:
    using Kind = SessionEnd::Kind;

    // 끝난 자리를 알리는 문구다. 재생의 진행 거부·편집기의 go와 디버거 없는 재생이 쓴다.
    static constexpr const char* elsewhere =
        "replay reached the end of the interrupted recording at a different place than the recording";

    // 콜백마다 잠금 아래 맨 앞에서 부른다. 이 정지를 기록 세션이 끝날 자리의 후보로 기억하고, 세션이 이미 끝났으면(다른
    // 태스크에서, 또는 이벤트 채널이 닫힌 뒤) 이 정지를 끝난 자리로 남기고 끝낸다.
    void enter(const DebugSite& at, Kind kind) {
        last_ = SessionEnd{kind, at.sequence, at.task, at.revision, at.pos, 0};
        if (ended_) {
            note_end(last_);
            throw SessionEnded{};
        }
    }

    // 기록하는 세션이 처음 끝난 자리를 남긴다(그때까지 관찰한 스케줄 사건 수와 함께). 재생에서는 아무것도 하지 않는다.
    // 끝난 자리에서 이어 간 재생은 그 뒤에 처음 끝난 자리를 같은 규칙으로 남긴다(이어 간 세션의 새 기록이 쓴다).
    void note_end(SessionEnd point) {
        if (!ending_ || expected() || ending_->observed) return;
        if (ending_->events) point.events = static_cast<std::uint32_t>(ending_->events());
        ending_->observed = point;
    }

    // 기록하는 세션이 프로그램의 입력 읽기 중에 끝났다(편집기 명령 채널의 EOF 등). 그 읽기 명령을 끝난 자리로 남긴다.
    void note_reading() {
        if (!reading_at_) return;
        const auto& at = *reading_at_;
        note_end({Kind::Input, at.sequence, at.task, at.revision, at.pos, 0});
    }

    // 재생할 중단 기록의 끝난 자리다. 이어 간 뒤에는 없다(그 뒤의 정지와 읽기는 기록하지 않는 debug와 같다).
    const SessionEnd* expected() const { return ending_ && !ending_->resumed ? ending_->expected : nullptr; }

    // 중단 기록을 재생하는 디버거 세션이다(이어 간 뒤에도 참이다). 이 세션에서만 resume을 받는다.
    bool interrupted_replay() const { return ending_ && ending_->expected && ending_->resume; }

    // 끝난 자리(잠금 아래, 그 자리의 대조와 판 적용을 마친 뒤)에서 사용자가 요청해 실제 실행으로 이어 간다. 끝난 자리까지 기록한
    // 판을 모두 적용했는지 다시 본 뒤, 부른 쪽이 테이프를 떼고 입력을 바꾼다(Ending::resume). 그 뒤로는 끝난 자리를 대조하지 않는다.
    bool resume_replay(bool allow_reload) {
        settled();
        const bool reload = live->resume_live(allow_reload);
        ending_->resume();
        ending_->resumed = true;
        return reload;
    }

    // 재생할 중단 기록의 끝난 정지인지 본다(콜백마다 잠금 아래, enter 뒤). 그 순번의 정지가 종류·태스크·프레임 리비전·
    // 파일·행·열까지 같으면 true다. 다르거나, 입력을 기다리던 자리에서 끝난 기록의 순번을 지나면 갈라진 것이다.
    bool final_stop(const DebugSite& at, Kind kind) {
        const auto* end = expected();
        if (!end || end->kind == Kind::Start) return false;
        if (end->kind == Kind::Input) {
            if (at.sequence > end->sequence) diverge("replay ran past the end of the interrupted recording");
            return false;
        }
        if (at.sequence < end->sequence) return false;
        if (SessionEnd{kind, at.sequence, at.task, at.revision, at.pos, end->events} != *end) diverge(elsewhere);
        return true;
    }

    // 끝난 자리에 이르렀다. 그때까지 소비한 입력과 스케줄 사건을 대조한다(Ending::reach). 다르면 갈라진 것이다.
    void arrive() {
        try {
            if (ending_->reach) ending_->reach();
        } catch (const std::exception& error) {
            diverge(error.what());
        }
        ending_->reached = true;
    }

    // 끝난 자리의 정지에서 적용한 판까지 적용한 뒤에 부른다. 기록한 판은 모두 끝난 자리 이전의 것이다.
    void settled() {
        if (live->replaying() && !live->replayed())
            diverge("replay ended before reaching the stop of every recorded revision");
    }

    // 표준 오류에 쓸 끝난 자리의 한 줄이다(salus: 접두사 없음). 위치는 그 파일의 진단 경로와 행·열이다. 경로의 줄 끝 문자는
    // 공백으로 바꾼다.
    std::string reached(const DebugSite* at, Kind kind) const {
        std::string text = "reached the end of the interrupted recording: ";
        if (kind == Kind::Start || !at) return text + "the session ended before the program started";
        // 한 줄을 지키도록 경로의 LF·CR은 공백으로 바꾼다(cli_file.hpp의 diagnostic_line이 메시지에 하는 것과 같다).
        auto path = path_of(at->pos.file);
        for (char& c : path) if (c == '\n' || c == '\r') c = ' ';
        const auto where = path + ':' + std::to_string(at->pos.line) + ':' + std::to_string(at->pos.column) +
                           " (task " + std::to_string(at->task) + ")";
        if (kind == Kind::Input) return text + "the program was waiting for input at " + where;
        if (kind == Kind::Panic) return text + "the session stopped at the panic at " + where;
        if (kind == Kind::Data) return text + "the session stopped at a data change at " + where;
        return text + "the session stopped at " + where;
    }

    [[noreturn]] void diverge(std::string reason) {
        diverged_ = std::move(reason);
        end();
    }

    // 입력을 기다리던 자리에서 끝난 기록의 재생이 그 읽기에 이르렀다(잠금 아래, 대조를 마친 뒤). 프런트엔드가 알리고
    // 세션을 끝낸다. 사용자가 그 자리에서 이어 갔을 때만 돌아온다(resume_replay).
    virtual void conclude_input(const DebugSite& at, const DebugStack& stack) = 0;

    // 정지마다 부른다(잠금 아래). 이 정지의 순번에 기록한 판이 있으면 위치를 대조하고 적용한다. 갈라지면 사유를 남기고
    // 세션을 끝낸다. 그 뒤의 콜백(다른 태스크의 정리 포함)도 ended_로 곧바로 끝나므로 Salus 코드를 더 실행하지 않는다.
    void advance(const DebugSite& at) {
        if (!live->replaying()) return;
        try {
            // 판 하나를 설치할 때마다 알린다. 다음 판을 설치하기 전이므로 중단점 진단은 그 판 기준이다.
            live->replay_due(&at, [&](unsigned revision) { replayed(revision, &at); });
        } catch (const ReplayDiverged& error) {
            diverged_ = error.what();
            end();
        }
    }

    [[noreturn]] void end() {
        note_end(last_);
        ended_ = true;
        throw SessionEnded{};
    }

    BreakpointRules& rules() { return live->current().rules; }
    bool linked() const { return files_.size() > 1; }

    // 시작 소스의 함수는 이전처럼 이름만 쓰고, 가져온 모듈의 함수는 `ward.left::twice`처럼 논리 모듈 이름을 붙인다.
    // 가져온 두 모듈이 같은 이름의 함수를 정의해도 스택에서 구별된다.
    std::string label(const DebugFrame& frame) const {
        if (frame.owner == 0 || frame.owner >= files_.size() || files_[frame.owner].module.empty()) return frame.name;
        return files_[frame.owner].module + "::" + frame.name;
    }

    const std::string& path_of(std::uint32_t file) const { return files_.at(file < files_.size() ? file : 0).path; }

    std::ostream& out_;
    const std::vector<modules::File>& files_;
    std::mutex mutex_;
    std::uint64_t tasks_ = 0;
    bool ended_ = false;
    bool break_panics_ = false;
    std::string diverged_;
    Ending* ending_ = nullptr;
    SessionEnd last_{};                    // 지금 처리하는 정지다(enter).
    const DebugSite* reading_at_ = nullptr; // 프로그램이 입력을 읽는 동안의 위치와 스택이다(reading).
    const DebugStack* reading_stack_ = nullptr;
};

// 디버거 없는 여러 판 기록의 재생(replay --sources-from, --debug 없음)이다. 멈추지 않고 아무것도 쓰지 않으며, 정지마다
// 순번만 보고 기록한 판을 적용한다. 프로그램 출력·감사·결과는 디버거 없이 실행한 것과 같다.
// 중단 기록의 재생(--debug 없음)도 이 세션이다. 끝난 자리에 이르면 그 정지의 판까지 적용한 뒤 아무것도 쓰지 않고 끝내며,
// 부른 쪽이 남은 사건을 대조한 뒤 끝난 자리의 한 줄(Ending::message)을 표준 오류에 쓴다.
class Silent final : public Session {
public:
    using Session::Session;
    bool launch() override { return true; }
    void task_finished(std::uint64_t) noexcept override {}
    void site(const DebugSite& at, const DebugStack&, const DebugEvaluate&) override { stop(at, Kind::Site); }
    void panic(const DebugSite& at, const char*, bool, const DebugStack&) override { stop(at, Kind::Panic); }
    void data_change(const DebugSite& at, std::int32_t, std::int32_t, std::int32_t, const DebugStack&) override {
        stop(at, Kind::Data);
    }
private:
    void stop(const DebugSite& at, Kind kind) {
        const std::lock_guard lock(mutex_);
        enter(at, kind);
        const bool last = final_stop(at, kind);
        if (last) arrive();
        advance(at);
        if (last) close(at, kind);
    }
    [[noreturn]] void close(const DebugSite& at, Kind kind) {
        settled();
        ending_->message = reached(&at, kind);
        end();
    }
    [[noreturn]] void conclude_input(const DebugSite& at, const DebugStack&) override { close(at, Kind::Input); }
};

// -- 에디터 브리지 ------------------------------------------------------------

#if !defined(_WIN32)
class EditorBridge final : public Session {
public:
    EditorBridge(LiveCode& code, const std::vector<modules::File>& files, Position refused_at, std::ostream& out,
                 const std::function<void()>& establish, bool authenticated_sources)
        : Session(code, files, out), refused_at_(refused_at), establish_(establish),
          authenticated_sources_(authenticated_sources) {
#ifdef F_SETNOSIGPIPE
        (void)fcntl(event_fd, F_SETNOSIGPIPE, 1);
#endif
    }

    bool launch() override {
        std::string event = R"({"event":"ready","breakpointRules":true,"panicBreakpoints":true,"dataBreakpoints":true,"hotReload":)";
        event += live->hot_reload() ? "true" : "false";
        event += revision_fields();
        if (linked()) event += ",\"linkedSources\":" + std::to_string(files_.size());
        if (live->offers_linked_reload()) event += ",\"linkedReload\":1";
        if (live->offers_recorded_reload()) event += ",\"recordReload\":1";
        if (live->offers_replayed_reload()) event += ",\"replayReload\":1";
        if (authenticated_sources_) event += ",\"authenticatedSources\":1";
        if (offers_end()) event += ",\"replayEnd\":1";
        event += '}';
        const std::lock_guard lock(mutex_);
        if (emit(event) && serve(nullptr, nullptr, nullptr)) return true;
        ended_ = true;
        return false;
    }

    // 여러 판 기록의 재생은 클라이언트가 정지를 처리한 뒤(go) 그 정지의 순번에 기록한 판을 적용한다(advance). 정지
    // 이벤트를 보내지 않은 정지도 같다.
    // 중단 기록을 재생하면 끝난 정지(final_stop)에서 프로그램을 더 실행하지 않는다. 끝난 자리를 협상한 클라이언트(ends 1)에는
    // 그 정지의 판을 알린 뒤(advance) 구독과 상관없이 같은 정지 이벤트에 "recordingEnd":"stop"을 붙여 보내고 명령을 받는다.
    // 협상하지 않은 클라이언트에는 이전과 같은 이벤트·판을 보낸다. 어느 쪽이든 그 정지의 go는 끝난 자리의 한 줄과 종료 코드
    // 0으로 세션을 끝내고(close_stop), 명령 채널의 EOF는 이전처럼 대조 없이 0이다.
    void site(const DebugSite& at, const DebugStack& stack, const DebugEvaluate& evaluate) override {
        const std::lock_guard lock(mutex_);
        enter(at, Kind::Site);
        const bool last = final_stop(at, Kind::Site);
        if (last) arrive();
        // 끝난 자리 이벤트는 그 정지의 판을 적용한 뒤에 다시 만든다(판이 바뀌면 위치에 revision이 붙는다).
        const auto event = [&] {
            return R"({"event":"site")" + coordinates(at) + ",\"lineEntry\":" + (at.line_entry ? "true" : "false");
        };
        if ((!last || !ends_) && (!emit(event() + '}') || !serve(&stack, &at, &evaluate))) end();
        advance(at);
        if (last) close_stop(at, Kind::Site, event, &stack, &evaluate);
    }

    void panic(const DebugSite& at, const char* kind, bool unwinding, const DebugStack& stack) override {
        const std::lock_guard lock(mutex_);
        enter(at, Kind::Panic);
        const bool last = final_stop(at, Kind::Panic);
        if (last) arrive();
        const auto event = [&] {
            std::string text = R"({"event":"panic")" + coordinates(at) + ",\"kind\":";
            json_string(text, kind);
            return text + (unwinding ? ",\"unwinding\":true" : ",\"unwinding\":false");
        };
        if (break_panics_ && (!last || !ends_) && (!emit(event() + '}') || !serve(&stack, &at, nullptr))) end();
        advance(at);
        if (last) close_stop(at, Kind::Panic, event, &stack, nullptr);
    }

    void data_change(const DebugSite& at, std::int32_t cell, std::int32_t previous,
                     std::int32_t value, const DebugStack& stack) override {
        const std::lock_guard lock(mutex_);
        enter(at, Kind::Data);
        const bool last = final_stop(at, Kind::Data);
        if (last) arrive();
        const auto event = [&] {
            return R"({"event":"data")" + coordinates(at) + ",\"cell\":" + std::to_string(cell) +
                   ",\"previous\":" + std::to_string(previous) + ",\"value\":" + std::to_string(value);
        };
        if (observed_cells_.contains(cell) && (!last || !ends_)) {
            out_.flush();
            if (!emit(event() + '}') || !serve(&stack, &at, nullptr)) end();
        }
        advance(at);
        if (last) close_stop(at, Kind::Data, event, &stack, nullptr);
    }

    // 첫 go 전에 끝난 기록이다. 시작하는 go와 시작 전의 판 뒤에, 협상한 클라이언트에는 {"event":"recordingEnd","at":"start"}를
    // 보내고 프로그램을 시작하지 않은 채 세션을 끝낸다(명령을 더 받지 않는다).
    // 이어 가기까지 협상한 클라이언트(resumes 1)에는 같은 이벤트에 "resumable":true를 붙여 보내고 명령을 받는다. 그 자리에서
    // resume을 받은 뒤의 go는 프로그램을 처음부터 실제로 실행하고(돌아온다), resume 없는 go는 이전과 같이 끝난 자리의 한 줄과
    // 종료 코드 0이며, 명령 채널의 EOF는 아무것도 쓰지 않고 끝낸다.
    void conclude_start() override {
        const std::lock_guard lock(mutex_);
        arrive();
        settled();
        if (ends_ && resumes_) {
            if (!emit(R"({"event":"recordingEnd","at":"start","resumable":true})") || !serve_end(nullptr, nullptr, nullptr))
                end();
            if (ending_->resumed) return;
        } else if (ends_) {
            emit(R"({"event":"recordingEnd","at":"start"})");
        }
        ending_->message = reached(nullptr, Kind::Start);
        end();
    }

    // 기록한 판 하나를 적용했다(정지 at, 첫 go 전이면 nullptr). 판별 소스 표를 실은 reloaded로 알리고 다음 go까지 명령을
    // 받는다. 정지에서는 잠금 아래, 첫 go 전에는 프로그램을 시작하기 전(다른 스레드 없음)에 부른다.
    void replayed(unsigned, const DebugSite* at) override {
        std::string event = R"({"event":"reloaded","status":"applied","recorded":{)";
        if (at) {
            event += "\"task\":" + std::to_string(at->task) + source_field(at->pos) + ",\"line\":" +
                     std::to_string(at->pos.line) + ",\"column\":" +
                     std::to_string(live->revision(at->revision)->column(at->pos));
        }
        // 단일 소스의 판은 판별 소스 표 없이 판의 해시(revision_fields의 hash)로 알린다(단일 소스 핫 리로드와 같은 모양).
        if (!emit(event + '}' + (linked() ? revision_sources() : std::string{}) + revision_fields() + '}') ||
            !serve(nullptr, nullptr, nullptr)) end();
    }

    // 기록하는 세션의 프로그램이 표준 입력을 기다리는 동안 명령 채널도 지켜본다(EditorInput::await). 두 디스크립터는
    // 잠금 없이 기다린다. 명령 채널이 읽을 수 있으면 잠금을 잡고(정지 지점의 serve와 같은 잠금) 다시 확인한 뒤 한 번만
    // 읽으므로 막히지 않는다. 받은 명령은 다음 정지에서 그 순서대로 처리하도록 쌓아 두고, 채널의 EOF를 보면 입력을 더
    // 읽지 않고 중단으로 끝낸다. 매번 명령 채널을 먼저 보므로 이미 닫힌 채널은 그 뒤에 온 입력보다 앞선다. 쌓인 명령이
    // 상한(pending_limit)에 이른 뒤 명령이 더 오거나, 두 디스크립터를 기다릴 수 없으면 감시 없이 읽지 않고 그 이유를 표준
    // 오류에 한 줄 쓴 뒤 같은 중단으로 끝낸다.
    void await_input() {
        for (;;) {
            {
                const std::lock_guard lock(mutex_);
                if (ended_ || eof_) {
                    ended_ = true;
                    note_reading(); // 이미 정지에서 끝났으면 그 자리가 남아 있다.
                    throw SessionEnded{};
                }
            }
            pollfd fds[2] = {{command_fd, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
            if (::poll(fds, 2, -1) < 0) {
                if (errno == EINTR) continue;
                const std::lock_guard lock(mutex_);
                stop_waiting("cannot wait for both program input and editor commands");
            }
            if (fds[0].revents) {
                const std::lock_guard lock(mutex_);
                pollfd again{command_fd, POLLIN, 0};
                if (!eof_ && ::poll(&again, 1, 0) > 0) {
                    const bool full = buffer_.size() >= pending_limit;
                    fill();
                    if (full && !eof_)
                        stop_waiting("the editor sent more than 1 MiB of commands while the program waited for input");
                }
                continue;
            }
            if (fds[1].revents) return;
        }
    }

    void task_finished(std::uint64_t task) noexcept override {
        try {
            const std::lock_guard lock(mutex_);
            if (!ended_) emit(R"({"event":"taskEnd","task":)" + std::to_string(task) + '}');
        } catch (...) {
            // 태스크 종료가 해당 태스크의 되감기를 방해해서는 안 된다.
        }
    }

private:
    // 끝난 자리를 담은 중단 기록의 재생만 끝난 자리를 협상할 수 있다(ready의 replayEnd, 단일 소스 포함).
    bool offers_end() const { return expected() != nullptr; }

    // 판과 끝난 자리의 협상은 연결한 프로그램이면 소스 목록 판 1을 승인한 뒤에, 단일 소스이면 그 목록 없이 받는다.
    bool listed() const { return sources_ || !linked(); }

    // 끝난 정지에서 그 정지의 판까지 적용했다. 협상한 클라이언트에는 끝난 자리임을 표시한 정지 이벤트(event가 지금 판 기준으로
    // 만든다. 닫는 '}' 없음)를
    // 보내고 명령을 받는다. go를 받으면(협상하지 않은 클라이언트는 이미 그 정지의 이벤트에 go를 보냈다) 끝난 자리의 한 줄을
    // 남기고 끝내며, 명령 채널의 EOF는 이전처럼 아무것도 쓰지 않고 끝낸다.
    // 이어 가기까지 협상한 클라이언트(resumes 1)에는 그 이벤트에 "resumable":true가 붙는다. 그 정지에서 resume을 받았으면 go에서
    // 돌아와 프로그램을 실제로 실행한다.
    void close_stop(const DebugSite& at, Kind kind, const std::function<std::string()>& event,
                    const DebugStack* stack, const DebugEvaluate* evaluate) {
        settled();
        out_.flush();
        if (ends_ && (!emit(event() + R"(,"recordingEnd":"stop")" + resumable() + '}') || !serve_end(stack, &at, evaluate)))
            end();
        if (ending_->resumed) return;
        ending_->message = reached(&at, kind);
        end();
    }

    // 입력을 기다리던 자리에서 끝난 기록이다. 협상한 클라이언트에는 그 읽기 위치의 site 이벤트에 "recordingEnd":"input"을
    // 붙여 보내고 명령을 받는다(stack은 읽기 중의 스택이고 match에는 답하지 않는다). 협상하지 않은 클라이언트에는 보내지 않는다.
    // 그 자리에서 이어 갔으면 돌아오고, 그 읽기가 기록이 소비한 뒤의 바이트를 받는다.
    void conclude_input(const DebugSite& at, const DebugStack& stack) override {
        settled();
        if (ends_ && (!emit(R"({"event":"site")" + coordinates(at) + R"(,"lineEntry":false,"recordingEnd":"input")" +
                            resumable() + '}') ||
                      !serve_end(&stack, &at, nullptr))) end();
        if (ending_->resumed) return;
        ending_->message = reached(&at, Kind::Input);
        end();
    }

    // 이어 가기를 협상한 클라이언트에게만 끝난 자리 이벤트에 붙는다. 이 판은 모든 종류의 끝난 자리에서 이어 갈 수 있다.
    std::string resumable() const { return resumes_ ? R"(,"resumable":true)" : ""; }

    // 끝난 자리에서 go까지 명령을 받는다. 그동안만 resume을 받는다(serve).
    bool serve_end(const DebugStack* stack, const DebugSite* at, const DebugEvaluate* evaluate) {
        at_end_ = true;
        const bool served = serve(stack, at, evaluate);
        at_end_ = false;
        return served;
    }

    std::string revision_fields() const {
        const auto& image = live->current();
        return ",\"revision\":" + std::to_string(image.id) + ",\"hash\":\"" + image.hash +
               "\",\"lines\":" + ids(image.rules.lines());
    }

    // 새로 게시한 판의 파일별 바이트 해시·크기·실행 가능한 줄이다(리비전별 소스 표 판 1).
    std::string revision_sources() const {
        const auto& image = live->current();
        std::string table = ",\"sources\":[";
        for (std::uint32_t id = 0; id < files_.size(); ++id) {
            if (id) table += ',';
            table += "{\"id\":" + std::to_string(id) + ",\"hash\":\"" + image.digests.at(id) + "\",\"size\":" +
                     std::to_string(image.sizes.at(id)) + ",\"lines\":" + ids(image.rules.lines(id)) + '}';
        }
        return table + ']';
    }

    // 목록 판을 승인한 클라이언트에만 위치의 파일 번호를 보낸다.
    std::string source_field(Position pos) const {
        return sources_ ? ",\"source\":" + std::to_string(pos.file) : std::string{};
    }

    std::string coordinates(const DebugSite& at) const {
        return ",\"task\":" + std::to_string(at.task) + ",\"frame\":" + std::to_string(at.frame) +
               ",\"depth\":" + std::to_string(at.depth) + source_field(at.pos) +
               ",\"line\":" + std::to_string(at.pos.line) +
               ",\"column\":" + std::to_string(live->revision(at.revision)->column(at.pos)) +
               (live->current().id == 1 ? "" : ",\"revision\":" + std::to_string(at.revision));
    }

    // 로더가 연결한 파일 하나의 표시 정보다. 원문은 `text K`로 따로 요청한다.
    std::string source_event(std::uint32_t id) {
        const auto& file = files_[id];
        std::string event = R"({"event":"source","id":)" + std::to_string(id) + ",\"path\":";
        if (json_path(event, file.path)) event += ",\"pathEncoding\":\"hex\"";
        event += ",\"module\":";
        json_string(event, file.module);
        event += ",\"hash\":\"" + replay::source_digest(file.text) + "\",\"size\":" +
                 std::to_string(file.text.size()) + ",\"lines\":" + ids(rules().lines(id)) + '}';
        return escape_unicode_line_breaks(event);
    }

    // 원문을 바꾸지 않고 base64 청크로 보낸다. 빈 파일도 offset 0의 빈 청크 하나를 받는다.
    bool send_text(std::uint32_t id) {
        const std::string_view text = files_[id].text;
        std::size_t offset = 0;
        do {
            const auto piece = text.substr(offset, text_chunk);
            if (!emit(R"({"event":"text","id":)" + std::to_string(id) + ",\"offset\":" + std::to_string(offset) +
                      ",\"data\":\"" + base64(piece) + "\"}")) return false;
            offset += piece.size();
        } while (offset < text.size());
        return true;
    }

    // bp ID LINE<TAB>hHIT<TAB>cCONDITION. 접두사 덕분에 빈 필드도 모호하지 않다.
    // 프로토콜 형식 오류와 명령 자체의 중단점 설정 실패를 구분한다. 후자는 bound 응답에 담아 편집기가 해당 중단점에 표시한다.
    bool bind(std::string_view fields) {
        const auto space = fields.find(' ');
        const auto first = fields.find('\t');
        const auto second = first == fields.npos ? fields.npos : fields.find('\t', first + 1);
        if (space >= first || second == fields.npos) return false;
        const int id = positive_int(fields.substr(0, space));
        auto where = fields.substr(space + 1, first - space - 1);
        std::optional<std::uint32_t> file = 0;
        if (const auto colon = where.find(':'); colon != where.npos) {
            file = sources_ ? source_index(where.substr(0, colon), files_.size()) : std::nullopt;
            where.remove_prefix(colon + 1);
        }
        const int line = positive_int(where);
        const auto hit = fields.substr(first + 1, second - first - 1);
        const auto condition = fields.substr(second + 1);
        if (!id || !file || !line || !hit.starts_with('h') || !condition.starts_with('c')) return false;
        const auto problem = rules().set(id, *file, line, condition.substr(1), hit.substr(1));
        std::string event = R"({"event":"bound","id":)" + std::to_string(id) + ",\"problem\":";
        json_string(event, problem);
        return emit(event + '}');
    }

    static std::string ids(const std::vector<int>& values) {
        std::string array = "[";
        for (int id : values) {
            if (array.size() > 1) array += ',';
            array += std::to_string(id);
        }
        return array + ']';
    }

    // `go`까지 명령에 응답하며, 명령 채널이 닫히면 false이다.
    bool serve(const DebugStack* stack, const DebugSite* at, const DebugEvaluate* evaluate) {
        std::optional<BreakpointMatches> matches;
        for (;;) {
            const std::optional<std::string> command = read_command();
            if (!command) return false;
            if (*command == "go") {
                // 이전 클라이언트는 가져온 파일의 위치를 시작 소스의 줄로 보여 줄 것이므로 프로그램 효과 전에 멈춘다.
                if (linked() && !sources_) {
                    ended_ = true;
                    throw Diagnostic{refused_at_, "E_MODULE_UNSUPPORTED",
                                     "this editor debugger cannot show the files of a program that imports local "
                                     "modules; update the Salus extension, or run salus debug in a terminal"};
                }
                // 여러 판 기록의 재생에서 판을 협상하지 않은 클라이언트는 기록한 판을 받지 못하므로 판 1의 원문으로 이후
                // 판의 위치를 보일 것이다. 프로그램 출력·태스크 시작 전에 재생 실패(종료 코드 2)로 끝낸다(외부 입력은 ready 전에
                // 이미 읽었다).
                if (live->offers_replayed_reload() && !revisions_) {
                    ended_ = true;
                    throw ReplayDiverged("this editor debugger cannot show the recorded revisions of this replay; update "
                                         "the Salus extension, or run salus replay --sources-from DIR --debug in a terminal");
                }
                return true;
            }
            if (*command == "sources 1" && linked() && !sources_) {
                sources_ = true;
                for (std::uint32_t id = 0; id < files_.size(); ++id)
                    if (!emit(source_event(id))) return false;
                // 목록을 모두 전한 뒤에야 이 클라이언트와의 세션이 성립한다(기록하는 세션은 여기서 키를 준비한다).
                if (establish_) establish_();
            }
            // 연결한 프로그램의 리비전별 소스 표를 승인한다. 소스 목록 판 1을 먼저 승인해야 한다.
            if (*command == "revisions 1" && listed() && (live->offers_linked_reload() || live->offers_recorded_reload() ||
                                                          live->offers_replayed_reload())) {
                live->accept_linked_reload();
                revisions_ = true;
            }
            // 중단 기록의 끝난 자리를 승인한다. 판과 같이 소스 목록 판 1을 먼저 승인해야 한다. 끝난 자리에 이른 뒤(그 정지의
            // 이벤트를 받은 뒤)의 승인은 무시한다. 그 정지는 이미 협상하지 않은 클라이언트의 정지로 보냈으므로 그 go로 끝난다.
            if (*command == "ends 1" && listed() && offers_end() && !ending_->reached) ends_ = true;
            // 끝난 자리에서 이어 가기를 승인한다. ends 1 뒤에, 끝난 자리에 이르기 전에 보내야 한다(늦은 승인은 무시한다). 승인한
            // 클라이언트의 끝난 자리 이벤트에만 "resumable":true가 붙으므로 이 명령을 모르는 처리계와 구별할 수 있다.
            if (*command == "resumes 1" && ends_ && !ending_->reached && ending_->resume) resumes_ = true;
            if (*command == "resumeload 1" && resumes_ && !ending_->reached) resume_reload_ = true;
            // 끝난 자리에서 실제 실행으로 이어 간다. {"event":"resumed"}로 답하고 go까지 명령을 더 받는다(그 go가 프로그램을
            // 계속한다). 승인하지 않았거나 끝난 자리가 아니거나 이미 이어 갔으면 이전처럼 무시한다.
            if (*command == "resume" && resumes_ && at_end_ && !ending_->resumed) {
                const bool reload = resume_replay(resume_reload_);
                if (reload) live->accept_linked_reload();
                if (!emit(reload ? R"({"event":"resumed","hotReload":true})" : R"({"event":"resumed"})"))
                    return false;
            }
            if (command->starts_with("text ") && sources_) {
                const auto id = source_index(std::string_view(*command).substr(5), files_.size());
                if (!id || !send_text(*id)) return false;
            }
            if (command->starts_with("reload ")) {
                const auto result = live->reload(std::string_view(*command).substr(7), at);
                std::string event = R"({"event":"reloaded","status":")" + result.status + '"';
                if (result.status == "compile" && linked()) {
                    event += source_field(result.error) + ",\"line\":" + std::to_string(result.error.line) +
                             ",\"column\":" + std::to_string(result.column) + ",\"code\":\"" + result.diagnostic + '"';
                } else if (result.status == "compile") {
                    event += ",\"line\":" + std::to_string(result.error.line) + ",\"column\":" +
                             std::to_string(result.error.column) + ",\"code\":\"" + result.diagnostic + '"';
                }
                if (result.status == "applied" && linked()) event += revision_sources();
                if (!emit(event + revision_fields() + '}')) return false;
            }
            if (*command == "panic on") break_panics_ = true;
            if (*command == "panic off") break_panics_ = false;
            if (command->starts_with("watch ")) {
                if (const int cell = positive_int(std::string_view(*command).substr(6))) observed_cells_.insert(cell);
            }
            if (command->starts_with("bp ") && !bind(std::string_view(*command).substr(3))) return false;
            if (command->starts_with("delbp ")) rules().erase(positive_int(std::string_view(*command).substr(6)));
            if (*command == "match" && at && evaluate) {
                if (!matches) matches = rules().match(*at, *evaluate);
                if (!emit(R"({"event":"matches","ids":)" + ids(matches->hits) + ",\"errors\":" + ids(matches->errors) + '}')) return false;
            }
            if (*command == "stack" && !emit(stack_event(stack ? (*stack)() : std::vector<DebugFrame>{}))) {
                return false;
            }
            // 그 밖의 줄은 계약에 속하지 않으므로 무시한다.
        }
    }

    static void append_local_json(std::string& event, const DebugLocal& local) {
        event += "{\"name\":";
        json_string(event, local.name);
        event += ",\"type\":";
        json_string(event, local.type);
        event += ",\"value\":";
        json_string(event, local.value);
        if (local.atomic) event += ",\"atomic\":" + std::to_string(local.atomic);
        if (!local.children.empty()) {
            event += ",\"children\":[";
            for (std::size_t k = 0; k < local.children.size(); ++k) {
                if (k > 0) event += ',';
                append_local_json(event, local.children[k]);
            }
            event += ']';
        }
        event += '}';
    }

    std::string stack_event(const std::vector<DebugFrame>& frames) const {
        std::string event = R"({"event":"stack","frames":[)";
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const DebugFrame& frame = frames[i];
            if (i > 0) event += ',';
            event += "{\"id\":" + std::to_string(frame.id) + ",\"name\":";
            json_string(event, label(frame));
            event += source_field(frame.pos) + ",\"line\":" + std::to_string(frame.pos.line) +
                     ",\"column\":" + std::to_string(live->revision(frame.revision)->column(frame.pos)) +
                     (live->current().id == 1 ? "" : ",\"revision\":" + std::to_string(frame.revision)) + ",\"locals\":[";
            for (std::size_t j = 0; j < frame.locals.size(); ++j) {
                if (j > 0) event += ',';
                append_local_json(event, frame.locals[j]);
            }
            event += "]}";
        }
        event += "]}";
        return event;
    }

    // 종결자와 앞뒤 공백을 제외한 명령 한 줄이다.
    std::optional<std::string> read_command() {
        for (;;) {
            const std::size_t newline = buffer_.find('\n');
            if (newline != std::string::npos || (eof_ && !buffer_.empty())) {
                if (std::min(newline, buffer_.size()) > command_limit) return std::nullopt;
                std::string line = buffer_.substr(0, newline);
                buffer_.erase(0, newline == std::string::npos ? buffer_.size() : newline + 1);
                const std::size_t first = line.find_first_not_of(" \t\r");
                if (first == std::string::npos) return std::string{};
                return line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
            }
            if (eof_) return std::nullopt;
            if (buffer_.size() > command_limit) return std::nullopt;
            fill();
        }
    }

    // 입력 대기를 계속할 수 없을 때 이유를 알리고 세션을 끝낸다(잠금을 잡고 부른다). 기록은 중단 기록으로 게시된다.
    [[noreturn]] void stop_waiting(const char* reason) {
        std::cerr << "salus: the debug session ended: " << reason << '\n' << std::flush;
        ended_ = true;
        note_reading();
        throw SessionEnded{};
    }

    // 명령 채널에서 한 번 읽어 쌓는다. EOF나 복구할 수 없는 오류이면 eof_를 세운다.
    void fill() {
        char chunk[512];
        const ssize_t n = ::read(command_fd, chunk, sizeof chunk);
        if (n > 0) buffer_.append(chunk, static_cast<std::size_t>(n));
        else if (n == 0 || errno != EINTR) eof_ = true;
    }

    // 이벤트 한 줄을 쓴다. 채널이 닫혀 있으면 SIGPIPE를 발생시키는 대신
    // 쓰기가 실패한다. 쓰기 동안 이 스레드에서 시그널을 차단하고,
    // 그로 인해 보류된 시그널은 소비한다.
    bool emit(std::string event) {
        if (ended_) return false;
        event += '\n';
        sigset_t pipe_signal, previous;
        sigemptyset(&pipe_signal);
        sigaddset(&pipe_signal, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &pipe_signal, &previous);
        std::string_view rest = event;
        int error = 0;
        while (!rest.empty()) {
            const ssize_t n = ::write(event_fd, rest.data(), rest.size());
            if (n > 0) {
                rest.remove_prefix(static_cast<std::size_t>(n));
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else {
                error = n < 0 ? errno : EIO;
                break;
            }
        }
        if (error == EPIPE) {
            sigset_t pending;
            int taken = 0;
            if (sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1) sigwait(&pipe_signal, &taken);
        }
        pthread_sigmask(SIG_SETMASK, &previous, nullptr);
        if (error != 0) ended_ = true;
        return error == 0;
    }

    std::string buffer_;
    bool eof_ = false;
    std::set<std::int32_t> observed_cells_;
    Position refused_at_;  // 이전 클라이언트를 거부할 때 보고할 시작 소스의 첫 로컬 import다.
    bool sources_ = false; // 클라이언트가 소스 목록 판 1을 승인했다.
    bool revisions_ = false; // 클라이언트가 리비전별 소스 표 판 1을 승인했다(revisions 1).
    bool ends_ = false;      // 클라이언트가 중단 기록의 끝난 자리를 승인했다(ends 1).
    bool resumes_ = false;   // 클라이언트가 끝난 자리에서 이어 가기를 승인했다(resumes 1).
    bool resume_reload_ = false;
    bool at_end_ = false;    // 끝난 자리에서 명령을 받고 있다(serve_end).
    std::function<void()> establish_; // 승인한 목록을 모두 보낸 뒤 한 번 부른다(mir.hpp의 debug).
    bool authenticated_sources_;
};
#endif

// -- 터미널 프런트엔드 ----------------------------------------------------------

constexpr std::string_view help_commands =
    "commands:\n"
    "  c, continue   run until a breakpoint or the end of the program\n"
    "  s, step       step in: stop at the next statement of this task\n"
    "  n, next       step over: stop at the next statement of this frame or a caller\n"
    "  o, out        step out: stop at the next statement of a caller\n"
    "  b LINE [hit N|>=N|%N] [if EXPR]   break on matching visits in any task; b lists them\n"
    "  b FILE_ID:LINE [hit ...] [if ...] break on a line of a linked source; LINE alone is the entry source\n"
    "  d LINE, d FILE_ID:LINE            delete the breakpoint on that line\n"
    "  sources       list the linked source files and their FILE_IDs (0 is the entry source)\n"
    "  panic [on|off]  show or change whether to stop before a runtime panic unwinds\n"
    "  watch [NAME]  watch a visible AtomicI32 for value changes, or list watches\n"
    "  unwatch ID    remove a data breakpoint by its listed cell ID\n"
    "  reload        check and apply saved function bodies of the entry and its linked modules as one revision;\n"
    "                existing calls finish in their revision\n"
    "  bt            show the call stack of the stopped task\n"
    "  locals        show the visible locals of the current frame\n";

constexpr std::string_view help_footer =
    "  q, quit       stop the program and end the session\n"
    "  h, help       show this help\n"
    "program output stays on standard output; strings are shown as <masked> unless --show-strings is passed\n";

class Terminal final : public Session {
public:
    Terminal(LiveCode& code, const std::vector<modules::File>& files, std::ostream& out,
             std::istream& in, std::ostream& ui)
        : Session(code, files, out), in_(in), ui_(ui) {
        code.accept_linked_reload(); // 터미널은 판 번호를 스스로 표시하므로 협상이 필요 없다.
    }

    bool launch() override {
        const std::lock_guard lock(mutex_);
        std::size_t lines = 0;
        for (std::uint32_t file = 0; file < files_.size(); ++file) lines += rules().lines(file).size();
        ui_ << "Salus debugger: " << files_.front().path << ", " << lines
            << (lines == 1 ? " executable line" : " executable lines");
        if (linked()) ui_ << " in " << files_.size() << " linked source files (type 'sources')";
        ui_ << ". Type 'help' for commands; 'c' starts the program.\n";
        // 첫 go 전에 끝난 중단 기록의 재생은 시작 전의 판을 적용한 이 프롬프트가 끝난 자리다. 프로그램을 시작하지 않는다.
        const auto* end = expected();
        bool final = end && end->kind == Kind::Start;
        if (final) {
            arrive();
            say("[end of recording] the session ended before the program started");
        }
        for (;;) {
            const auto input = prompt();
            if (!input) break;
            const auto [command, argument] = split(*input);
            if (command.empty()) continue;
            if (resume_command(command, final)) continue;
            if (final && proceeds(command)) {
                say(past_end);
                continue;
            }
            if (timeline_ && timeline_->at_frozen_boundary() && proceeds(command)) {
                say("[rewind boundary] halted at end of recorded range (step " +
                    std::to_string(timeline_->current_step()) + "/" +
                    std::to_string(*timeline_->frozen_boundary()) + "); no live external effects emitted");
                continue;
            }
            if (precision_command(command, argument)) continue;
            if (command == "c" || command == "continue") return true;
            if (command == "s" || command == "step" || command == "n" || command == "next") {
                mode_ = Mode::Step; // 프로그램의 첫 문장이다.
                return true;
            }
            if (breakpoint_command(command, argument) || general_command(command)) continue;
            if (command == "q" || command == "quit") break;
            if (command == "o" || command == "out" || command == "bt" || command == "backtrace" ||
                command == "locals") {
                say("the program is not running");
            } else if (command == "back" || command == "sb" || command == "step-back" ||
                       command == "rewind" || command == "timeline") {
                say(timeline_ ? "the program is not running" : "time-travel debugging requires --precise");
            } else {
                say("unknown command; type 'help'");
            }
        }
        ended_ = true;
        started_ = false;
        return false;
    }

    void finished() override { say("[program finished]"); }
    void ended() override { say(started_ ? "[session ended; program stopped]" : "[session ended]"); }
    void attach_precision(vm_detail::PrecisionTimeline* timeline) override { timeline_ = timeline; }
    void prepare_rewind() override {
        const std::lock_guard lock(mutex_);
        tasks_ = 0;
        alive_ = false;
        callers_.clear();
        mode_ = Mode::Run;
    }

    void task_finished(std::uint64_t task) noexcept override {
        try {
            const std::lock_guard lock(mutex_);
            if (task == task_) alive_ = false;
            if (timeline_ && timeline_->fast_forwarding()) return;
            if (!ended_ && task > 1) say("[task " + std::to_string(task) + " finished]");
        } catch (...) {
            // 태스크 종료가 해당 태스크의 되감기를 방해해서는 안 된다.
        }
    }

    // 중단 기록을 재생하면 끝난 정지(final_stop)에서 중단점 설정과 상관없이 그 정지의 판까지 적용한 뒤 끝난 자리로 멈춘다.
    void site(const DebugSite& at, const DebugStack& stack, const DebugEvaluate& evaluate) override {
        const std::lock_guard lock(mutex_);
        enter(at, Kind::Site);
        if (timeline_) {
            const std::uint64_t step = timeline_->advance_step();
            if (timeline_->fast_forwarding()) {
                if (timeline_->reached_fast_forward_target()) {
                    timeline_->finish_fast_forward();
                    inspect(at, stack, "[rewind step " + std::to_string(step) + "/" +
                                           std::to_string(*timeline_->frozen_boundary()) + "]");
                }
                advance(at);
                return;
            }
            if (timeline_->at_frozen_boundary()) {
                inspect(at, stack, "[rewind boundary]");
                advance(at);
                return;
            }
        }
        // 끝난 정지도 일반 정지와 같이 판을 적용하기 전에 중단점 방문을 센다(적중 횟수·조건 오류 표지). 기록에 없는 실행이
        // 아니므로 이어 가지 않으면 보이지 않고, 조건 오류의 알림은 이어 갈 때 쓴다(resume_command).
        const auto matches = at.revision == live->current().id ? rules().match(at, evaluate) : BreakpointMatches{};
        if (final_stop(at, Kind::Site)) {
            deferred_ = matches.errors;
            return close(at, stack, "");
        }
        for (int id : matches.errors) say("condition error " + place(id) + "; skipped this visit");
        const bool breakpoint = !matches.hits.empty();
        // 여러 판 기록의 재생은 사용자가 이 정지를 본 뒤(프로그램이 계속하기 직전에) 기록한 판을 적용한다.
        if (breakpoint || stepped(at)) inspect(at, stack, breakpoint ? "[breakpoint]" : "[step]");
        advance(at);
    }

    void panic(const DebugSite& at, const char* kind, bool unwinding, const DebugStack& stack) override {
        const std::lock_guard lock(mutex_);
        enter(at, Kind::Panic);
        const std::string reason = std::string(unwinding ? "[panic during unwind]" : "[panic]") + " [E_RUNTIME] " + kind;
        if (timeline_) {
            const std::uint64_t step = timeline_->advance_step();
            if (timeline_->fast_forwarding()) {
                if (timeline_->reached_fast_forward_target()) {
                    timeline_->finish_fast_forward();
                    inspect(at, stack, "[rewind step " + std::to_string(step) + "/" +
                                           std::to_string(*timeline_->frozen_boundary()) + "] " + reason);
                }
                advance(at);
                return;
            }
            if (timeline_->at_frozen_boundary() && break_panics_) {
                inspect(at, stack, "[rewind boundary] " + reason);
                advance(at);
                return;
            }
        }
        if (final_stop(at, Kind::Panic)) return close(at, stack, reason);
        if (break_panics_) inspect(at, stack, reason);
        advance(at);
    }

    void data_change(const DebugSite& at, std::int32_t cell, std::int32_t previous,
                     std::int32_t value, const DebugStack& stack) override {
        const std::lock_guard lock(mutex_);
        enter(at, Kind::Data);
        if (final_stop(at, Kind::Data))
            return close(at, stack, "[data change] (#" + std::to_string(cell) + ") " + std::to_string(previous) + " -> " +
                                        std::to_string(value));
        const auto watch = watches_.find(cell);
        if (watch != watches_.end()) {
            inspect(at, stack, "[data breakpoint] " + watch->second + " (#" + std::to_string(cell) + ") " +
                    std::to_string(previous) + " -> " + std::to_string(value));
        }
        advance(at);
    }

    // 기록한 리로드를 그 순번에서 적용한 것을 한 줄로 알리고, 사용자의 중단점을 새 판에 다시 건다(reload와 같다).
    void replayed(unsigned revision, const DebugSite* at) override {
        rebind();
        // 끝난 자리 진단과 같이 한 줄을 지키도록 경로의 LF·CR은 공백으로 바꾼다.
        auto where = at ? location(at->pos) : std::string{};
        for (char& c : where) if (c == '\n' || c == '\r') c = ' ';
        say("[recorded reload] revision " + std::to_string(revision) + " applied " +
            (at ? "at " + where + " (task " + std::to_string(at->task) + ")" : "before the program started"));
    }

private:
    enum class Mode { Run, Step, Over, Out };
    using Line = std::pair<std::uint32_t, int>; // (파일 번호, 줄)

    static constexpr const char* past_end =
        "the interrupted recording ends here; c, s, n and o would run the program past it (resume runs it on for real; "
        "q ends the replay)";
    static constexpr const char* resumed_line =
        "[resumed] past the end of the recording the program runs for real: nothing from here on is replayed or checked "
        "against the recording";

    // resume은 중단 기록을 재생하는 세션에서만 명령이다(그 밖에는 이전처럼 알 수 없는 명령이다). 끝난 자리(final)에서만
    // 실제 실행으로 이어 가고 그 뒤의 c·s·n·o를 받는다. 그 밖의 자리에서는 이유를 한 줄로 알린다.
    bool resume_command(const std::string& command, bool& final) {
        if (command != "resume" || !interrupted_replay()) return false;
        if (ending_->resumed) {
            say("the replay already runs past the end of the recording");
        } else if (!final) {
            say("resume works only at the end of the interrupted recording");
        } else {
            resume_replay(true);
            final = false;
            say(resumed_line);
            // 끝난 정지에서 센 방문의 조건 오류다. 일반 debug는 그 정지를 보이기 전에 알린다.
            for (int id : deferred_) say("condition error " + place(id) + "; skipped this visit");
            deferred_.clear();
        }
        return true;
    }

    static bool proceeds(const std::string& command) {
        return command == "c" || command == "continue" || command == "s" || command == "step" || command == "n" ||
               command == "next" || command == "o" || command == "out";
    }

    // 끝난 정지다(잠금 아래, final_stop 뒤). 소비한 입력·사건을 대조하고 그 정지에서 기록한 판까지 적용해 알린 뒤(기록
    // 세션의 사용자가 마지막에 본 판), [end of recording]으로 멈춘다. 스택·지역·감시는 보이고 진행 명령은 거부한다.
    // resume으로 이어 간 뒤의 진행 명령에서만 돌아온다(그 정지는 이미 보였으므로 부른 쪽은 그 정지를 다시 다루지 않는다).
    void close(const DebugSite& at, const DebugStack& stack, const std::string& reason) {
        arrive();
        advance(at);
        settled();
        inspect(at, stack, reason, true);
        if (!ending_->resumed) end(); // inspect는 이어 가지 않은 끝난 자리에서 돌아오지 않는다.
    }

    void conclude_input(const DebugSite& at, const DebugStack& stack) override {
        settled();
        inspect(at, stack, "[waiting for input]", true);
        if (!ending_->resumed) end();
    }

    // final이면 재생한 중단 기록의 끝난 자리다. 사유 앞에 [end of recording]을 붙이고, 진행 명령(c·s·n·o)은 기록에 없는
    // 실행이므로 거부하며 q와 명령 입력의 EOF로만 끝난다. resume을 받으면 그 뒤로는 일반 정지와 같이 진행 명령을 받는다.
    void inspect(const DebugSite& at, const DebugStack& stack, const std::string& reason, bool final = false) {
        mode_ = Mode::Run;
        std::vector<DebugFrame> frames = stack();
        out_.flush();
        const std::string head = !final ? reason : reason.empty() ? "[end of recording]" : "[end of recording] " + reason;
        ui_ << head << ' ' << (frames.empty() ? "?" : label(frames.front()))
            << " at " << location(at.pos) << " (task " << at.task << ", frame " << at.frame << ")\n";
        for (;;) {
            const auto input = prompt();
            if (!input) end();
            const auto [command, argument] = split(*input);
            if (command.empty()) continue;
            if (resume_command(command, final)) continue;
            if (final && proceeds(command)) {
                say(past_end);
                continue;
            }
            if (timeline_ && timeline_->at_frozen_boundary() && proceeds(command)) {
                say("[rewind boundary] halted at end of recorded range (step " +
                    std::to_string(timeline_->current_step()) + "/" +
                    std::to_string(*timeline_->frozen_boundary()) + "); no live external effects emitted");
                continue;
            }
            if (precision_command(command, argument)) continue;
            Mode mode = Mode::Run;
            if (command == "c" || command == "continue") {
                mode = Mode::Run;
            } else if (command == "s" || command == "step") {
                mode = Mode::Step;
            } else if (command == "n" || command == "next") {
                mode = Mode::Over;
            } else if (command == "o" || command == "out") {
                mode = Mode::Out;
            } else if (command == "q" || command == "quit") {
                end();
            } else {
                if (command == "bt" || command == "backtrace") {
                    backtrace(frames);
                } else if (command == "locals") {
                    locals(frames);
                } else if (!breakpoint_command(command, argument, frames.empty() ? nullptr : &frames.front()) &&
                           !general_command(command, &at)) {
                    say("unknown command; type 'help'");
                }
                continue;
            }
            // 단계 실행은 정지된 태스크가 살아 있는 동안 그 태스크를 따라가며,
            // 프레임과 그 호출자들을 고유 id로 기억한다.
            mode_ = mode;
            task_ = at.task;
            alive_ = true;
            callers_.clear();
            for (auto frame = frames.rbegin(); frame != frames.rend(); ++frame) callers_.push_back(frame->id);
            return;
        }
    }

    // step in은 태스크의 다음 사이트에서 멈춘다. step over는 같은 프레임이나
    // 반환되어 돌아가는 호출자에서 멈추며, 피호출자, 재귀 호출, 이후의 형제 호출에서는
    // 결코 멈추지 않는다. step out은 호출자에서만 멈춘다. 프레임은 id로 구별하므로 다른 파일의 호출도 같다.
    bool stepped(const DebugSite& at) const {
        if (mode_ == Mode::Run) return false;
        if (!alive_) return true; // 선택된 태스크가 없거나 이미 끝났으면 아무 태스크나 해당한다.
        if (at.task != task_) return false;
        if (mode_ == Mode::Step || callers_.empty()) return true;
        const std::size_t limit = mode_ == Mode::Over ? callers_.size() : callers_.size() - 1;
        return at.depth >= 1 && at.depth <= limit && callers_[at.depth - 1] == at.frame;
    }

    // 명령 줄의 첫 단어와 공백을 다듬은 나머지 부분이다.
    static std::pair<std::string, std::string> split(std::string_view line) {
        constexpr std::string_view blanks = " \t\r";
        const auto trim = [&](std::string_view text) {
            const std::size_t first = text.find_first_not_of(blanks);
            if (first == std::string_view::npos) return std::string_view{};
            return text.substr(first, text.find_last_not_of(blanks) - first + 1);
        };
        line = trim(line);
        const std::size_t gap = std::min(line.find_first_of(blanks), line.size());
        return {std::string(line.substr(0, gap)), std::string(trim(line.substr(gap)))};
    }

    // 프로그램 출력을 먼저 비운 뒤 프롬프트를 띄운다. 입력이 EOF이면 nullopt를 돌려준다.
    std::optional<std::string> prompt() {
        out_.flush();
        ui_ << "(salus) " << std::flush;
        std::string line;
        if (!std::getline(in_, line)) {
            ui_ << '\n';
            return std::nullopt;
        }
        return line;
    }

    void say(const std::string& message) { ui_ << message << '\n' << std::flush; }

    // 위치가 속한 파일의 진단 경로로 쓴다. 단일 소스에서는 이전과 같이 시작 소스의 경로다.
    std::string location(Position pos) const {
        return path_of(pos.file) + ':' + std::to_string(pos.line) + ':' + std::to_string(pos.column);
    }

    // 중단점 자리의 표시다. 단일 소스는 이전 문구(line N)를, 연결한 프로그램은 파일 경로와 줄을 쓴다.
    std::string spot(Line at) const {
        if (!linked()) return "line " + std::to_string(at.second);
        return path_of(at.first) + ':' + std::to_string(at.second);
    }

    std::string place(int id) const {
        for (const auto& [at, rule] : breakpoints_)
            if (rule.id == id) return linked() ? "at " + spot(at) : "on " + spot(at);
        return "on a deleted breakpoint";
    }

    // 새 판의 규칙 표에 사용자의 중단점을 다시 건다. 실행할 수 없는 줄이 된 중단점은 알린다.
    void rebind() {
        for (const auto& [at, rule] : breakpoints_) {
            const auto problem = rules().set(rule.id, at.first, at.second, rule.condition, rule.hit);
            if (!problem.empty()) say("breakpoint on " + spot(at) + ": " + rule_message(problem));
        }
    }

    bool general_command(const std::string& command, const DebugSite* site = nullptr) {
        if (command == "reload") {
            const auto result = live->reload({}, site);
            std::string message = reload_message(result.status);
            if (result.status == "compile")
                message += " [" + result.diagnostic + "] at " + location(result.error);
            if (result.status == "applied") {
                rebind();
                message += " (revision " + std::to_string(live->current().id) + ")";
            }
            say(message);
            return true;
        }
        if (command == "sources") {
            for (std::uint32_t file = 0; file < files_.size(); ++file) {
                const auto& source = files_[file];
                say(std::to_string(file) + ' ' + source.path +
                    (file == 0 ? " (entry)" : " (module " + source.module + ")"));
            }
            return true;
        }
        if (command != "h" && command != "help") return false;
        ui_ << help_commands;
        if (interrupted_replay() && !ending_->resumed)
            ui_ << "  resume        switch to live execution at the end of the interrupted recording\n";
        if (timeline_) {
            ui_ << "  back [N]      step backward N recorded statements (aliases: sb, step-back)\n"
                << "  rewind STEP   rewind execution to an earlier recorded step without re-emitting external effects\n"
                << "  timeline      show current precision step, recorded range, and mode\n";
        }
        ui_ << help_footer << std::flush;
        return true;
    }

    bool precision_command(const std::string& command, const std::string& argument) {
        if (command == "timeline") {
            if (!timeline_) {
                say("time-travel debugging requires --precise");
                return true;
            }
            say("[precision] step " + std::to_string(timeline_->current_step()) + "/" +
                std::to_string(timeline_->max_recorded_step()) +
                (timeline_->rewound_mode() ? " (rewound)" : " (live)"));
            return true;
        }
        if (command == "back" || command == "sb" || command == "step-back") {
            if (!timeline_) {
                say("time-travel debugging requires --precise");
                return true;
            }
            int steps = 1;
            if (!argument.empty()) {
                steps = positive_int(argument);
                if (!steps) {
                    say("expected back [STEPS]");
                    return true;
                }
            }
            const std::uint64_t cur = timeline_->current_step();
            if (cur <= 1) {
                say("[precision] already at the first recorded step (step 1)");
                return true;
            }
            const std::uint64_t target = cur > static_cast<std::uint64_t>(steps)
                ? cur - static_cast<std::uint64_t>(steps)
                : 1;
            if (target < timeline_->irreversible_barrier()) {
                say("[precision] cannot rewind past irreversible native I/O at step " +
                    std::to_string(timeline_->irreversible_barrier()));
                return true;
            }
            throw vm_detail::RewindRequested{target};
        }
        if (command == "rewind") {
            if (!timeline_) {
                say("time-travel debugging requires --precise");
                return true;
            }
            const int target = positive_int(argument);
            if (!target) {
                say("expected rewind STEP");
                return true;
            }
            const std::uint64_t cur = timeline_->current_step();
            if (cur <= 1 || static_cast<std::uint64_t>(target) >= cur) {
                say("[precision] rewind target must be between 1 and " +
                    std::to_string(cur > 1 ? cur - 1 : 1));
                return true;
            }
            if (static_cast<std::uint64_t>(target) < timeline_->irreversible_barrier()) {
                say("[precision] cannot rewind past irreversible native I/O at step " +
                    std::to_string(timeline_->irreversible_barrier()));
                return true;
            }
            throw vm_detail::RewindRequested{static_cast<std::uint64_t>(target)};
        }
        return false;
    }

    // LINE 또는 FILE_ID:LINE이다. LINE만 쓰면 이전처럼 시작 소스(0번)의 줄이다.
    std::optional<Line> target(std::string_view text, const std::string& command) {
        std::uint32_t file = 0;
        if (const auto colon = text.find(':'); colon != text.npos) {
            const auto index = source_index(text.substr(0, colon), files_.size());
            if (!index) {
                say("unknown source ID '" + std::string(text.substr(0, colon)) + "'; type 'sources' to list them");
                return std::nullopt;
            }
            file = *index;
            text.remove_prefix(colon + 1);
        }
        const int line = positive_int(text);
        if (!line) {
            say("expected a line number: " + command + " LINE or " + command + " FILE_ID:LINE");
            return std::nullopt;
        }
        return Line{file, line};
    }

    bool breakpoint_command(const std::string& command, const std::string& argument, const DebugFrame* frame = nullptr) {
        if (command == "watch") {
            if (argument.empty()) {
                if (watches_.empty()) say("no data breakpoints");
                for (const auto& [cell, name] : watches_) say(std::to_string(cell) + " " + name);
            } else {
                if (frame) for (const auto& local : frame->locals) {
                    if (local.name == argument && local.atomic) {
                        watches_.try_emplace(local.atomic, local.name);
                        say("watching " + argument + " (#" + std::to_string(local.atomic) + ")");
                        return true;
                    }
                }
                say("watch needs a visible AtomicI32 in the stopped frame");
            }
            return true;
        }
        if (command == "unwatch") {
            say(watches_.erase(positive_int(argument)) ? "deleted data breakpoint" : "unknown data breakpoint ID");
            return true;
        }
        if (command == "panic") {
            if (argument == "on" || argument == "off") break_panics_ = argument == "on";
            else if (!argument.empty()) { say("expected panic [on|off]"); return true; }
            say(break_panics_ ? "panic breakpoints on" : "panic breakpoints off");
            return true;
        }
        const bool add = command == "b" || command == "break";
        if (!add && command != "d" && command != "delete") return false;
        if (add && argument.empty()) {
            if (breakpoints_.empty()) {
                say("no breakpoints");
                return true;
            }
            std::string list = linked() ? "breakpoints at" : "breakpoints on line";
            if (!linked()) list += breakpoints_.size() == 1 ? "" : "s";
            bool first = true;
            for (const auto& [at, spec] : breakpoints_) {
                list += linked() ? (first ? " " : ", ") + spot(at) : " " + std::to_string(at.second);
                list += spec.description();
                first = false;
            }
            say(list);
            return true;
        }
        const auto [number, options] = split(argument);
        if (!add && !options.empty()) {
            say("expected a line number: " + command + " LINE or " + command + " FILE_ID:LINE");
            return true;
        }
        const auto at = target(number, command);
        if (!at) return true;
        if (!add) {
            const auto found = breakpoints_.find(*at);
            if (found == breakpoints_.end()) {
                say("no breakpoint " + std::string(linked() ? "at " : "on ") + spot(*at));
            } else {
                rules().erase(found->second.id);
                breakpoints_.erase(found);
                say("deleted the breakpoint " + std::string(linked() ? "at " : "on ") + spot(*at));
            }
            return true;
        }
        auto [word, rest] = split(options);
        std::string hit, condition;
        if (word == "hit") {
            auto [value, tail] = split(rest);
            if (value == ">=" || value == "==" || value == "%") {
                auto [digits, following] = split(tail);
                value += digits;
                tail = std::move(following);
            }
            if (value.empty()) { say(rule_message("hit")); return true; }
            hit = std::move(value);
            std::tie(word, rest) = split(tail);
        }
        if (word == "if" && !rest.empty()) condition = rest;
        else if (!word.empty()) { say("expected b [FILE_ID:]LINE [hit N|>=N|%N] [if EXPR]"); return true; }
        // 규칙 번호는 자리마다 처음 정할 때 받고, 같은 자리를 다시 설정해도 유지한다. 단일 소스는 이전처럼 줄 번호다.
        const auto existing = breakpoints_.find(*at);
        const int id = existing != breakpoints_.end() ? existing->second.id : linked() ? ++next_id_ : at->second;
        const auto problem = rules().set(id, at->first, at->second, condition, hit);
        if (problem == "line") {
            say(linked() ? spot(*at) + " has no executable statement"
                         : "line " + std::to_string(at->second) + " has no executable statement");
        } else if (!problem.empty()) {
            say(rule_message(problem));
        } else {
            breakpoints_[*at] = {id, std::move(condition), std::move(hit)};
            const auto& spec = breakpoints_.at(*at);
            say("breakpoint " + std::string(linked() ? "at " : "on ") + spot(*at) + spec.description());
        }
        return true;
    }

    void backtrace(const std::vector<DebugFrame>& frames) {
        for (std::size_t i = 0; i < frames.size(); ++i) {
            ui_ << '#' << i << ' ' << label(frames[i]) << " at " << location(frames[i].pos) << " (frame "
                << frames[i].id << (frames[i].revision == live->current().id ? "" : ", revision " + std::to_string(frames[i].revision)) << ")\n";
        }
        ui_ << std::flush;
    }

    void locals(const std::vector<DebugFrame>& frames) {
        if (frames.empty() || frames.front().locals.empty()) {
            say("no locals in scope");
            return;
        }
        for (const DebugLocal& local : frames.front().locals) {
            ui_ << "  " << local.name << ": " << local.type << " = " << local.value << '\n';
        }
        ui_ << std::flush;
    }

    std::istream& in_;
    std::ostream& ui_;
    struct TerminalRule {
        int id = 0;
        std::string condition, hit;
        std::string description() const {
            std::string text;
            if (!hit.empty()) text = " [hit " + hit + "]";
            if (!condition.empty()) text += " [conditional]";
            return text;
        }
    };
    std::map<Line, TerminalRule> breakpoints_;
    int next_id_ = 0;                     // 연결한 프로그램의 규칙 번호이다. 파일마다 줄 번호가 겹친다.
    std::map<std::int32_t, std::string> watches_;
    bool started_ = true;
    Mode mode_ = Mode::Run;
    std::uint64_t task_ = 0;              // 현재 단계에서 선택된 태스크이다.
    std::vector<std::uint64_t> callers_;  // 깊이 1부터 단계 실행 중인 프레임까지의 프레임 id이다.
    bool alive_ = false;                  // 선택된 태스크가 아직 끝나지 않았다.
    std::vector<int> deferred_;           // 끝난 정지의 방문에서 계산하지 못한 조건의 규칙 번호다(이어 갈 때 알린다).
    vm_detail::PrecisionTimeline* timeline_ = nullptr;
};

} // namespace

EditorInput::int_type EditorInput::underflow() {
    if (gptr() < egptr()) return traits_type::to_int_type(*gptr());
#if defined(_WIN32)
    return traits_type::eof();
#else
    if (await) await();
    ssize_t n;
    do n = ::read(STDIN_FILENO, buffer_, sizeof buffer_); while (n < 0 && errno == EINTR);
    if (n <= 0) return traits_type::eof();
    setg(buffer_, buffer_, buffer_ + n);
    return traits_type::to_int_type(*gptr());
#endif
}

// exhausted가 돌아오면 원천을 다시 읽는다. 그 사이에 이어 갔으면(resume) 기록이 소비한 뒤의 바이트이고, 아니면 앞부분의 EOF다.
ReplayInput::int_type ReplayInput::underflow() {
    auto c = source_->sgetc();
    if (traits_type::eq_int_type(c, traits_type::eof()) && exhausted) {
        exhausted();
        c = source_->sgetc();
    }
    if (traits_type::eq_int_type(c, traits_type::eof())) drained_ = true;
    return c;
}

ReplayInput::int_type ReplayInput::uflow() {
    auto c = source_->sbumpc();
    if (traits_type::eq_int_type(c, traits_type::eof()) && exhausted) {
        exhausted();
        c = source_->sbumpc();
    }
    if (traits_type::eq_int_type(c, traits_type::eof())) drained_ = true;
    return c;
}

bool editor_channels_open() {
#if defined(_WIN32)
    return false;
#else
    const int commands = fcntl(command_fd, F_GETFL);
    const int events = fcntl(event_fd, F_GETFL);
    return commands != -1 && events != -1 && (commands & O_ACCMODE) != O_WRONLY &&
           (events & O_ACCMODE) != O_RDONLY;
#endif
}

// 터미널과 편집기 모드는 같은 MIR 디버거를 서로 다른 입출력 경로로 구동한다. 프로그램 출력과 편집기 제어 메시지를 분리한다.
// 스케줄 경로를 따르는 실행과 재생은 고정한 소스로 디버깅한다(본문 교체 없음). 일반 세션과 기록하는 세션은 본문을
// 교체하며, 기록하는 세션은 적용한 판마다 교체 지점을 reloads에 남긴다.
bool debug(const Module& module, const Program& program, const std::vector<modules::File>& files, bool editor,
           std::ostream& out, std::ostream& audit, std::ostream* hits, const RunOptions& options, EntryOutcome* result,
           bool playback, std::vector<ReloadPoint>* reloads, const std::function<void()>& settle,
           const std::function<void()>& establish, EditorInput* input, Revisions* revisions, Ending* ending) {
    if (ending && ending->expected && !playback) throw std::logic_error("mir::debug: a recorded end replays only in playback");
    // 읽기 전용 Playback으로 시작한 세션도 실제 실행으로 이어 갈 때 새 리로드 로그를 쓸 수 있다.
    const SessionKind kind = playback ? SessionKind::Playback : options.choices ? SessionKind::Pinned
                           : reloads ? SessionKind::Recording : SessionKind::Live;
    LiveCode code(module, program, files, kind, reloads);
    // 여러 판 기록의 재생은 배너·프로그램 효과 전에 기록한 판을 모두 준비하고(실패하면 ReplayDiverged), 그 뒤에 외부 입력을
    // 읽는다(Revisions::ready).
    if (revisions) {
        if (revisions->points && !playback) throw std::logic_error("mir::debug: recorded revisions replay only in playback");
        code.keep = revisions->keep;
        if (revisions->points) code.schedule(*revisions->points, std::move(revisions->texts));
        if (revisions->ready) revisions->ready();
    }
    std::unique_ptr<Session> session;
    if (revisions && revisions->silent) {
        session = std::make_unique<Silent>(code, files, out);
    } else if (editor) {
#if defined(_WIN32)
        throw std::logic_error("the editor debug bridge requires macOS or Linux");
#else
        const auto import = files.size() > 1 ? modules::first_local_import(program) : std::nullopt;
        auto bridge = std::make_unique<EditorBridge>(code, files, import.value_or(Position{}), out, establish,
                                                     revisions && revisions->authenticated_sources);
        if (input) input->await = [raw = bridge.get()] { raw->await_input(); };
        session = std::move(bridge);
#endif
    } else {
        session = std::make_unique<Terminal>(code, files, out, std::cin, std::cerr);
    }
    session->attach(ending);
    // 입력을 기다리던 자리에서 끝난 중단 기록의 재생은 기록한 입력을 다 읽은 뒤의 읽기에서 끝낸다(Session::exhausted).
    if (ending && ending->input) ending->input->exhausted = [raw = session.get()] { raw->exhausted(); };
    // 세션보다 먼저 사라져 입력 버퍼가 끝난 세션을 가리키지 않게 한다.
    struct Detach {
        EditorInput* input;
        ReplayInput* replay;
        ~Detach() {
            if (input) input->await = {};
            if (replay) replay->exhausted = {};
        }
    } detach{editor ? input : nullptr, ending ? ending->input : nullptr};
    // 첫 go 전에 적용한 기록의 판은 프로그램이 처음부터 그 판으로 실행하도록 적용한다. 터미널은 배너 전에 적용한다.
    // 편집기는 소스 목록(판 1)을 받은 클라이언트가 시작하는 go를 보낸 뒤, 프로그램 효과 전에 판마다 알리고 명령을 받는다.
    const auto start = [&] { code.replay_due(nullptr, [&](unsigned revision) { session->replayed(revision, nullptr); }); };
    if (code.replaying() && !editor) start();
    if (options.debug_show_strings) {
        audit << "audit:debug.show_strings reason="
              << (options.debug_show_strings_reason.empty() ? "unspecified" : options.debug_show_strings_reason)
              << '\n';
        audit.flush();
    }
    std::shared_ptr<vm_detail::PrecisionTimeline> timeline;
    RunOptions run_options = options;
    if (options.precise && !playback && !revisions && !editor) {
        timeline = std::make_shared<vm_detail::PrecisionTimeline>();
        run_options.precise_timeline = timeline;
        session->attach_precision(timeline.get());
    }
    // 첫 go 전에 끝난 중단 기록의 터미널 재생은 배너 뒤의 프롬프트에서 끝난 자리를 대조하므로 거기서 갈라질 수 있다.
    bool launched = false;
    try {
        launched = session->launch();
    } catch (const SessionEnded&) {
        launched = false;
    }
    if (!launched) {
        if (!session->diverged().empty()) throw ReplayDiverged(session->diverged());
        // 기록하는 세션이 첫 go 전에 끝났다(성립했는지는 부른 쪽이 본다). 시작 전의 끝에서 이어 간 터미널 재생이 프로그램을
        // 시작하기 전에 끝난 것도 같다.
        if (ending && (!ending->expected || ending->resumed) && !ending->observed) ending->observed = SessionEnd{};
        session->ended();
        return false;
    }
    // 자연히 끝난 재생(정상 반환이나 패닉)은 기록한 판을 모두 적용했어야 한다. 순번에 이르기 전에 끝나면 불일치다.
    // 중단 기록의 재생은 끝난 자리에서 세션을 끝내므로, 프로그램이 끝났다면 그 자리에 이르지 못한 것이다.
    // 끝난 자리에서 이어 간 재생(Ending::resumed)은 기록하지 않는 debug와 같이 끝나므로 기록과 대조하지 않는다.
    const auto complete = [&] {
        if (ending && ending->resumed) return;
        if (ending && ending->expected)
            throw ReplayDiverged("replay ended before reaching the end of the interrupted recording");
        if (code.replaying() && !code.replayed())
            throw ReplayDiverged("replay ended before reaching the stop of every recorded revision");
    };
    try {
        if (code.replaying() && editor) start();
        // 터미널이 첫 프롬프트에서 이어 갔으면(resume) 프로그램을 처음부터 실제로 실행한다.
        if (ending && ending->expected && !ending->resumed && ending->expected->kind == SessionEnd::Kind::Start)
            session->conclude_start();
        for (;;) {
            if (timeline && !options.tape && !options.choices) {
                run_options.tape = timeline->active_tape();
            }
            try {
                const auto value = run(module, out, audit, hits, run_options, session.get());
                if (result) *result = value;
                break;
            } catch (const vm_detail::RewindRequested& req) {
                if (!timeline) throw;
                timeline->begin_rewind(req.target_step);
                session->prepare_rewind();
            }
        }
    } catch (const SessionEnded&) {
        out.flush();
        if (!session->diverged().empty()) throw ReplayDiverged(session->diverged());
        session->ended();
        return false;
    } catch (const Diagnostic&) {
        complete();
        throw;
    }
    // 재생의 대조가 실패하면 예외가 그대로 나가므로 완료를 알리지 않는다.
    complete();
    if (settle && !(ending && ending->resumed)) settle();
    session->finished();
    return true;
}

} // namespace salus::mir
