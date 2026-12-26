# Salus TUI 아키텍처 및 `term::*` API 명세 (ADR-011)

> **언어**: [English](tui-architecture.md) | **한국어**

> GUI 기반([08 §8.14](08-roadmap.ko.md#814-gui-지원-계획))에 착수하기 전에, v1 조정 CLI(`med.ops`)와 장기 GUI 사이의 가교로 **결정론적 UI 모델(Display List)**과 **Zero-SOUP 터미널 런타임(`term::*`)**을 정의합니다.

## 1. 목적과 설계 범위

[08 §8.14](08-roadmap.ko.md#814-gui-지원-계획)은 v1 제품 화면을 Salus 외부에서 만들되, Salus가 직접 제공하는 운영자 인터페이스(`med.ops` 조정 CLI)에는 IEC 62304·IEC 62366-1과 PHI 표시 정책을 적용하도록 정합니다. 한편 장기 GUI 기반은 SOUP 규모, IME·접근성·HiDPI, 그리고 결정론적 표시 목록(Display List)과 입력 이벤트 스트림의 기록·재생을 요구합니다.

TUI(Terminal User Interface)는 이 둘 사이의 최소 선행 단계입니다.

1. **Zero-SOUP**: `ncurses` 같은 외부 터미널 라이브러리 없이 POSIX OS 기본 API(`termios`·`poll`·`ioctl(TIOCGWINSZ)`)와 ANSI/VT100 이스케이프만으로 구성합니다([ADR-013](adr/adr-013-posix-v1-platform-policy.ko.md) 기준 POSIX 전용이며 네이티브 Windows 타깃은 범위 밖입니다).
2. **결정론적 3-엔진 검증**: UI 상태 전이와 프레임 렌더링(`State -> Bytes`)을 순수 Salus 모듈로 분리해 AST·MIR·LLVM 네이티브에서 바이트 단위 실행 결과 일치를 `salus verify`로 검증합니다.
3. **선형 소유 기반 안전 복구**: 터미널 핸들(`Terminal`)을 `TcpListener`·`TcpStream`·`Bytes`와 동일한 선형 리소스로 다루어, 패닉이나 스택 unwinding 시에도 raw mode 해제·대체 화면 복귀·커서 복원을 보장합니다.
4. **의료 UI 안전 규칙의 선행 실증**: `Phi<T>` 표시 경계, 좌우 식별자 대조, 확인 단계, 유휴 세션 잠금, 한글 표시 폭 계산을 GUI보다 먼저 검증합니다.

## 2. 2계층 아키텍처

Salus TUI는 **결정론적 UI 모델 계층**과 **얇은 터미널 백엔드 계층**을 엄격히 분리합니다.

![2계층 TUI 아키텍처 및 터미널 안전 규약](images/diagrams/tui-two-layer.ko.svg)

| 계층 | 담당 역할 및 상태 | 검증 방식 |
|---|---|---|
| **계층 1 (Tier 0): 결정론적 UI 모델·프레임 버퍼** | 순수 Salus(`AppState + UiEvent -> AppState`), `render_frame`, `Phi<T>` 마스킹, 한글 폭 계산, `[CRIT]`/`[WARN]` 텍스트 배지 | `salus verify` 기반 AST·MIR·네이티브 바이트 단위 3-엔진 결과 일치 검증 |
| **계층 2 (Tier 1): 런타임 `term::*` 드라이버** | `Terminal` 선형 RAII 리소스, 대체 화면(`\x1b[?1049h`), raw `termios`, `poll` 논블로킹 이벤트(`0`/`1099`/`2000`) | 정적 검사·린트 + 가상 PTY(`pty.openpty`) 통합 및 패닉 시 `restore()` 검증 |

이 분리 구조에 따라 각 계층을 다음과 같이 검증합니다:

- **모델 계층**은 `salus verify`와 `tests/prototype/test_examples.py`의 3-엔진 결과 일치 검증 대상입니다.
- **터미널 백엔드 진입점**은 `examples/dicom/`·`examples/mllp_bridge/`의 실소켓 진입점과 마찬가지로 `network` 역할(정적 검사·포매팅 자동 검증, 실제 TTY 실행은 전용 smoke test)로 관리합니다.

## 3. 단계적 구성: Tier 0 vs Tier 1

### 3.1 Tier 0 — 현재 컴파일러로 즉시 실행 가능한 라인 기반(line-driven) TUI

현재 프로토타입 컴파일러에서도 `bytes::push(buf, 27)`과 `bytes::to_text(buf)`로 ANSI/VT100 이스케이프(`ESC[...`) 문자열을 생성해 `io::println`으로 출력할 수 있으며, `io::read_line()`으로 명령 줄을 입력받을 수 있습니다.

- **가능한 범위**: 결정론적 2D 프레임/행 버퍼 생성, ANSI SGR 색상·강조, `med.ops` 좌우 식별자 대조 화면, 중환자실 다중 베드 대시보드, 4패널 영상 뷰어 상태 모델(LPS 크로스헤어·Window/Level·환자 맥락 마스킹).
- **제약**: Enter 없는 즉시 단일 키 입력, 실시간 창 크기 조회(`TIOCGWINSZ`), 개행 없는 부분 갱신에는 Tier 1이 필요합니다.

### 3.2 Tier 1 — `salus::live_io` 최소 확장(`term::*`) 기반 인터랙티브 TUI

`compiler/prototype/runtime/live_io.hpp`의 `salus::live_io::Op`와 `Kind`에 `Terminal` 선형 리소스 1종과 7개 내장 연산을 추가합니다. `live_io` 계층을 공유하므로 AST(`typeck/engine.cpp`), MIR(`mir/mir_vm.cpp`), LLVM 네이티브(`codegen/mir_llvm.cpp` + `runtime/native_live_io.cpp`) 세 실행 엔진에 일관된 ABI로 연결됩니다.

## 4. `term::*` 내장 API 명세

### 4.1 타입 및 선형 소유 규칙

- **`Terminal`**: `TcpListener`·`TcpStream`·`Bytes`와 동일한 이동 전용(move-only) 선형 소유 opaque 리소스 타입(`live_io::Kind::Terminal`)입니다.
- 함수에 전달할 때는 `&mut Terminal` borrow를 사용하며, 선형 `Terminal` 값이 스코프를 벗어나면 RAII(`LiveDrop` / `~TerminalResource()`)로 자동 해제됩니다.
- 사용 중 패닉·조기 반환·unwinding이 발생하더라도 C++ 소멸자(`~TerminalResource()`)가 커서·주 화면·저장된 `termios`를 원상 복구합니다.

### 4.2 연산 목록

| 함수 시그니처 | `live_io::Op` | 블로킹 여부 | 동작 및 반환값 |
|---|---|---|---|
| `term::is_tty() -> i32` | `TermIsTty` | 아니오 | `stdin`과 `stdout`이 모두 대화형 TTY이면 `1`, 파이프/리다이렉션이면 `0`. |
| `term::open() -> Terminal` | `TermOpen` | 아니오 | 현재 `termios`를 저장한 뒤 raw mode 진입, 대체 화면(`\x1b[?1049h`) 활성화, 커서 숨김(`\x1b[?25l`), `SIGWINCH` self-pipe 생성 및 단일 활성 `Terminal` 세션 가드 적용. TTY가 아니거나 이미 활성 세션이 있으면 런타임 오류. |
| `term::cols(t: &mut Terminal) -> i32` | `TermCols` | 아니오 | 현재 터미널 가로 칸 수(`1..=1000`, 기본값 `80`). `salus.tui::Buffer`는 셀 버퍼 크기를 `1..=240`으로 별도 클램핑합니다. |
| `term::rows(t: &mut Terminal) -> i32` | `TermRows` | 아니오 | 현재 터미널 세로 줄 수(`1..=500`, 기본값 `24`). `salus.tui::Buffer`는 셀 버퍼 크기를 `1..=120`으로 별도 클램핑합니다. |
| `term::write(t: &mut Terminal, buf: &mut Bytes) -> i32` | `TermWrite` | 예 (`may_block`) | `buf`의 바이트를 `stdout`에 개행 없이 기록하고 즉시 `flush`. 기록한 바이트 수 반환, 실패 시 음수 오류 코드. |
| `term::read_event(t: &mut Terminal, timeout_ms: i32) -> i32` | `TermReadEvent` | 예 (`may_block`) | 최대 `timeout_ms` 밀리초 동안 `poll`로 입력·리사이즈를 대기하고 정규화된 이벤트 코드(`i32`)를 반환. |
| `term::close(t: Terminal) -> void` | `TermClose` | 아니오 | 선형 `Terminal` 소유권을 소비해 명시적으로 종료하고 커서·주 화면·저장된 `termios`를 즉시 복구합니다. |

명시적 종료(`term::close`) 외에 스코프 종료·조기 반환·unwinding 시에도 결정론적 RAII 해제(`LiveDrop` / `~TerminalResource()`)가 동작해 커서(`\x1b[?25h`), 주 화면(`\x1b[?1049l`), 저장된 `termios`를 자동 복구합니다.

### 4.3 `term::read_event` 정규화 이벤트 코드

단일 `i32` 반환값으로 플랫폼별 이스케이프 시퀀스 차이를 흡수해 UI 모델 계층의 `match` 분기를 단순하고 결정론적으로 유지합니다.

| 코드 범위 / 값 | 의미 | 비고 |
|---|---|---|
| `-1` | EOF 또는 치명적 읽기 오류 | 루프 종료 신호 |
| `0` | 타임아웃 (`timeout_ms` 경과) | 주기적 갱신·유휴 타이머 점검에 사용 |
| `32..=126` | 출력 가능 ASCII 문자 | 예: `113` = `'q'`, `106` = `'j'`, `107` = `'k'` |
| `1001` | Enter (`\r` / `\n`) | 확인·선택 |
| `1002` | Escape (`0x1B` 단독) | 취소·이전 화면 |
| `1003` | Tab (`0x09`) | 패널/필드 포커스 이동 |
| `1004` | Backspace (`0x7F` / `0x08`) | 이전 입력 삭제 |
| `1005` | Delete (`ESC[3~`) | 다음 입력 삭제 키 |
| `1010` / `1011` / `1012` / `1013` | 방향키 Up / Down / Left / Right | `ESC[A`~`ESC[D` 및 `ESCOA`~`ESCOD` 디코딩 |
| `1020` / `1021` | PageUp / PageDown | `ESC[5~`, `ESC[6~` |
| `1022` / `1023` | Home / End | `ESC[H`, `ESCOH`, `ESC[1~`, `ESC[7~` / `ESC[F`, `ESCOF`, `ESC[4~`, `ESC[8~` |
| `1099` | Ctrl-C (`0x03`) | 안전한 정상 종료 요청 |
| `2000` | 터미널 창 크기 변경 (`SIGWINCH`) | self-pipe 알림으로 `poll` 대기를 즉시 깨우며, 이후 `term::cols`/`term::rows` 재조회 |
| `16777216 + cp` | 출력 가능한 UTF-8 유니코드 스칼라 (`cp >= 0xA0`, 서로게이트 제외) | 비-ASCII 코드 포인트(예: 키릴 문자 `U+044B == 1099`)와 특수 키 코드 충돌 방지 |

미지원 CSI(`ESC[...]`), SS3(`ESCO...`), OSC/DCS 시퀀스는 후속 바이트가 `stdin`에 남거나 오탐 `Esc`(`1002`)를 유발하지 않도록 끝까지 비운(drain) 뒤 `0`을 반환합니다.

### 4.4 터미널 원복 및 크래시 안전 규약

1. **대체 화면 강제**: `term::open()`은 항상 대체 화면(`\x1b[?1049h`)으로 진입해 종료 시 본래 셸 화면을 보존하고 메인 스크롤백 오염을 최소화합니다.
2. **이중 원복 경로**: 정상 종료(`term::close`)와 예외·패닉 unwinding(`~TerminalResource`) 모두 동일한 idempotent `restore()` 경로를 탑니다.
3. **시그널 안전성**: `SIGINT`·`SIGTERM` 수신 시 비동기 시그널 안전한 플래그를 세워 `read_event`가 즉시 `1099`(종료 요청)를 반환하게 하거나, 비정상 종료 직전 저장해 둔 `termios`를 복구합니다.
4. **기록·재생 호환성**: 초기 단계에서는 기존 `live_io` 바이너리 I/O와 동일하게 `--record`/`--replay`에서 `term::*` 직접 호출을 거부하되(`salus_live_task_options`), 추후 `.salrec`의 외부 입력 이벤트 스트림 자리([04 §4.4](04-dual-execution.ko.md#445-기록과-재생))에 `read_event` 시퀀스를 연결해 UI 결정론적 재생으로 확장합니다.

## 5. 의료 안전·PHI·사용적합성 경계

[08 §8.14](08-roadmap.ko.md#814-gui-지원-계획)의 `med.ops` 조정 CLI 규칙을 TUI 설계에 그대로 적용합니다.

1. **PHI 표시 경계**: 화면 렌더링 함수는 평문이 아닌 `Phi<T>`(또는 명시적 비식별화/마스킹을 거친 요약 타입)를 입력으로 받으며, 감사 로그(`trace::audit`)와 상태 표시줄에는 대리 키(Accession/Study 대리 ID)만 기록합니다.
2. **유휴 세션 잠금**: `term::read_event`의 타임아웃(`0`) 틱을 누적해 유휴 시간이 임계값을 넘으면 즉시 화면 전체를 지우고(`\x1b[2J\x1b[H`) 잠금 배너만 표시합니다.
3. **고위험 작업(hazardous task) 확인**: 오더 배정·해제·정정처럼 임상 영향이 큰 조작은 좌우 식별자를 나란히 표시하고 명시적 확인 단계를 거치며, 와일드카드 일괄 해제를 금지합니다.
4. **UTF-8 및 한글 표시 폭**: `text::byte_len()`은 UTF-8 바이트 수(한글 1글자 = 3바이트)이므로, 테두리·열 정렬에는 ASCII(1칸)와 CJK(2칸)를 구분하는 별도 표시 폭 계산 함수를 UI 유틸리티 모듈에 둡니다.
5. **색상 단독 의존 금지**: 경보 심각도(CRITICAL/WARN/NORMAL)는 ANSI 색상뿐 아니라 `[CRIT]`·`[WARN]`·`[OK]` 텍스트 배지를 항상 함께 출력합니다.

## 6. 단계별 구현 로드맵

| 단계 | 작업 내용 | 검증 기준 |
|---|---|---|
| **Phase 1 (Tier 0)** | 컴파일러 변경 없이 순수 Salus + ANSI 프레임 버퍼 기반 TUI 예제 3종 작성 (`med_ops_tui`, `icu_dashboard_tui`, `viewer_state_tui`) | `salus verify`, `test_examples.py` 3-엔진 일치, `doccheck --syntax` |
| **Phase 2 (Tier 1 런타임)** | `compiler/prototype/runtime/live_io.{hpp,cpp}`, `typeck/engine.cpp`, `mir/mir_vm.cpp`, `codegen/mir_llvm.cpp`, `runtime/native_live_io.cpp`에 `term::*` 7개 연산과 `Terminal` 선형 리소스 추가 | AST/MIR/네이티브 단위·계약 테스트, 패닉 시 터미널 원복 검증 |
| **Phase 3 (인터랙티브 TUI)** | `term::*` 기반 풀스크린 인터랙티브 TUI 샘플(`med_ops_tui` 확장, 실시간 모니터링 대시보드) 및 TTY smoke test 추가 | `salus verify` + 가상 PTY(`pty.openpty`) 통합 테스트 |

## 7. 풀스크린 고정 레이아웃 TUI 실행 화면

`term::open()`(대체 화면 + raw mode)과 [`salus.tui`](../stdlib/salus/tui.sal) 이중 버퍼 셀 차이(cell-diff) 렌더러(`tui::Screen` / `tui::present`)를 사용해 실제 가상 터미널(PTY)에서 단일 키 입력마다 제자리 갱신한 풀스크린 TUI 실행 화면입니다.

### 7.1 `med.ops` 격리 영상·경보 조정 TUI ([examples/med_ops_tui](../examples/med_ops_tui/README.md))

![med_ops_tui 풀스크린 TUI 실행 화면](images/tui/med_ops_tui.svg)

### 7.2 중환자실 다중 베드 바이탈 모니터 TUI ([examples/icu_dashboard_tui](../examples/icu_dashboard_tui/README.md))

![icu_dashboard_tui 풀스크린 TUI 실행 화면](images/tui/icu_dashboard_tui.svg)

### 7.3 4패널 영상 뷰어 결정론적 상태 모델 TUI ([examples/viewer_state_tui](../examples/viewer_state_tui/README.md))

![viewer_state_tui 풀스크린 TUI 실행 화면](images/tui/viewer_state_tui.svg)

### 7.4 하이브리드 CLI + TUI 배포 예제 ([examples/hybrid_tui](../examples/hybrid_tui/README.ko.md))

![hybrid_tui 풀스크린 TUI 실행 화면](images/tui/hybrid_tui.svg)

## 8. 순수 Salus TUI 표준 라이브러리 (`stdlib/salus/tui.sal`) 및 하이브리드 CLI/TUI 패턴

[`salus.tui`](../stdlib/salus/tui.sal)는 외부 터미널 라이브러리나 C/C++ shim·FFI 추가 없이 내장 `term::*` 프리미티브 위에 100% 순수 Salus로 구현한 TUI 프레임워크이며, 3개 실행 엔진(AST·MIR·LLVM 네이티브)에서 동일하게 검증됩니다:

![salus.tui 터미널 기능 탐지, TrueColor 위젯 및 좁은 화면 ASCII 대체 화면](images/tui/salus_tui_capabilities.svg)

| 기능 영역 | `salus.tui` 순수 Salus API | 보장 내용 |
|---|---|---|
| **하이브리드 CLI/TUI 모드 분기** | `UiMode`, `select_mode`, `resolve_mode(has_cli_override)` | 위치 인자, `--no-tui`/`--cli`, 또는 파이프/CI 비-TTY 환경에서는 단발성 스크립트 CLI로 실행하고, 대화형 TTY에서만 풀스크린 TUI로 전환합니다. |
| **터미널 기능 탐지(Capability Probing)** | `TerminalCaps`, `caps_default`, `caps_from_env`, `detect_caps`, `border_for_caps` | `NO_COLOR`, `TERM`, `COLORTERM`, `TERM_PROGRAM`, `TMUX`, `SSH_TTY`를 보수적으로 판별해 `dumb`/`vt100`에서 `BorderStyle::Ascii`로 강등하고 `TMUX` 내부에서는 직접 동기 출력·하이퍼링크를 비활성화합니다. |
| **4단계 색상 다운샘플링 및 SGR 스타일** | `color_rgb`, `color_256`, `rgb_to_256`, `rgb_to_ansi16`, `downsample_color`, `Style`(`italic`, `strikethrough`), `sgr_for_style` | TrueColor·256색을 `TrueColor`/`256`/`16`/`Mono`로 다운샘플링하며, `NO_COLOR` 또는 `Mono` 환경에서는 색상 SGR 이스케이프를 전혀 방출하지 않습니다. |
| **이중 버퍼 셀 차이 화면 및 동기 출력** | `Buffer`, `Screen`, `screen_new_with_caps`, `render_full_ansi_caps`, `render_diff_ansi_caps`, `screen_commit`, `present`, `sync_begin`/`sync_end` | `screen_commit`에서 차이 비교·전송·`front` 버퍼 갱신을 단일 패스로 수행하고, 지원 터미널에서는 비어 있지 않은 프레임을 `DECSET 2026`(`\x1b[?2026h`..`\x1b[?2026l`)으로 감싸며 이스케이프 시퀀스마다 `Bytes` 할당 없이 변경된 셀만 전송합니다. |
| **타입 안전 이벤트·제목·하이퍼링크** | `Event`, `EventKind`, `event_kind`, `poll_event`, `set_title`, `format_hyperlink`, `is_quit`, `is_cancel` | ASCII/UTF-8 `Char(cp)`·방향키·`Delete`·`Home`/`End`·PageUp/Down·Ctrl-C·`SIGWINCH`를 `&Event` borrow로 분류하고, `OSC 0` 제목 및 `OSC 8` 하이퍼링크 URL에서 제어 문자를 제거하며 미지원 환경에서는 일반 텍스트로 강등합니다. |
| **UTF-8·한글 표시 폭 처리** | `decode_utf8_scalar`, `codepoint_width`, `display_width`, `truncate_width`, `utf8_char_width`, `buffer_draw_text` | RFC 3629 UTF-8 스칼라 디코딩과 East Asian Width·결합 문자 테이블(결합 분음 부호·ZWJ·이형 선택자 `0`, ASCII·박스 선 문자·블록 기호·반각 가타카나·`U+FFFD` `1`, 한글·CJK·와이드 이모지 `2`)을 사용합니다. `buffer_draw_text`는 비제어 결합 부호·NFD 한글 자모(`U+1160..U+11FF`)·이형 선택자를 직전 셀(마지막 열 직후 포함, 셀당 `<= 32`바이트)에 결합하고 C0/C1·양방향 제어 문자(`U+200B..U+200F`, `U+202A..U+202E`, `U+2060..U+206F`, `U+FEFF`)를 제거해 덮어쓰기 시 전각 셀 불변식을 유지합니다. |
| **반응형 레이아웃 및 위젯** | `LayoutBreakpoint`, `split_chrome`, `split_responsive`, `centered_rect`, `BorderStyle::Ascii`, `draw_box`, `ListState`/`draw_picker`, `TextInputState`, `FocusRing`, `KeyHint`/`draw_keymap_bar`, `draw_status_bar`, `draw_gauge`, `draw_sparkline`, `draw_paragraph`, `draw_tabs`, `draw_table`, `draw_dialog`, `draw_scrollbar` | 좁은 터미널(`SIGWINCH`)에서 좌우 분할을 상하 스택으로 자동 전환하고, 단축키 안내와 제어 문자 필터링을 제공하며, 유니코드 미지원 시 ASCII 게이지·스파크라인·스크롤바·테두리로 대체합니다. |
| **헤드리스 3-엔진 UI 테스트** | `TestInput`, `push_*`, `test_next_event`, `screen_plain_text`, `screen_contains` | 실제 TTY 없이도 탐색·`Tab` 포커스 전환·텍스트 입력·리사이즈·기능 강등·취소 흐름을 AST·MIR·LLVM 네이티브에서 결정론적으로 검증합니다. |

> **적용 범위 경계 (순수 Salus 표준 라이브러리)**: 입력 디코딩은 런타임 `term::read_event`가 반환하는 정규화된 키 및 `SIGWINCH` 정수 이벤트에 한정됩니다. 마우스 추적(`SGR 1006`), 브래킷 붙여넣기(`DECSET 2004`), Kitty 키보드 프로토콜, 터미널 이미지 프로토콜(`Sixel`/Kitty 그래픽)은 향후 런타임 `term::*` 확장 대상이며 현재 순수 Salus 표준 라이브러리 범위에는 포함되지 않습니다.

하이브리드 CLI+TUI 표준 예제는 [examples/hybrid_tui](../examples/hybrid_tui/README.ko.md)에서, 3-엔진 표준 라이브러리 테스트는 [tests/prototype/test_stdlib_tui.py](../tests/prototype/test_stdlib_tui.py)에서, 텍스트 결합 및 임상 표준 라이브러리 범위 경계는 [임상 표준 라이브러리 경계 명세](../spec/clinical-stdlib-boundaries.ko.md)에서 확인할 수 있습니다.

