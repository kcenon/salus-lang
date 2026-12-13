# Salus TUI 아키텍처 및 `term::*` API 명세 (ADR-011)

> **언어**: [English](tui-architecture.md) | **한국어**

> GUI 기반([08 §8.14](08-roadmap.ko.md#814-gui-지원-계획))에 착수하기 전에, v1 조정 CLI(`med.ops`)와 장기 GUI 사이의 교량으로 **결정적 UI 모델(Display List)**과 **Zero-SOUP 터미널 런타임(`term::*`)**을 정의한다.

## 1. 목적과 설계 범위

[08 §8.14](08-roadmap.ko.md#814-gui-지원-계획)는 v1 제품 화면을 Salus 밖에서 만들되, Salus가 직접 제공하는 운영자 인터페이스(`med.ops` 조정 CLI)에는 IEC 62304·IEC 62366-1과 PHI 표시 정책을 적용하도록 정한다. 한편 장기 GUI 기반은 SOUP 규모, IME·접근성·HiDPI, 그리고 결정적 표시 목록(Display List)과 입력 이벤트 스트림의 기록·재생을 요구한다.

TUI(Terminal User Interface)는 이 둘 사이의 최소 선행 단계다.

1. **Zero-SOUP**: `ncurses` 같은 외부 터미널 라이브러리 없이 OS 기본 API(POSIX `termios`·`poll`·`ioctl(TIOCGWINSZ)`, Windows Console API)와 ANSI/VT100 이스케이프만으로 구성한다.
2. **결정적 3엔진 검증**: UI 상태 전이와 프레임 렌더링(`State -> Bytes`)을 순수 Salus 모듈로 분리해 AST·MIR·LLVM 네이티브에서 바이트 단위 동등성을 `salus verify`로 검증한다.
3. **선형 소유 기반 안전 복구**: 터미널 핸들(`Terminal`)을 `TcpListener`·`TcpStream`·`Bytes`와 동일한 선형 리소스로 다루어, 패닉이나 언와인드 시에도 raw mode 해제·대체 화면 복귀·커서 복원을 보장한다.
4. **의료 UI 안전 규칙의 선행 실증**: `Phi<T>` 표시 경계, 좌우 식별자 대조, 확인 단계, 유휴 세션 잠금, 한글 표시 폭 계산을 GUI보다 먼저 검증한다.

## 2. 2계층 아키텍처

Salus TUI는 **결정적 UI 모델 계층**과 **얇은 터미널 백엔드 계층**을 엄격히 분리한다.

```text
+-------------------------------------------------------------------+
| 1. 결정적 UI 모델 계층 (Pure Salus — AST / MIR / Native 3엔진 검증) |
|    - AppState + UiEvent -> AppState   (순수 상태 전이)             |
|    - render_frame(&AppState, cols, rows, &mut Bytes)              |
|    - Phi<T> 마스킹/표시 정책, 경보 우선순위, 유휴 잠금 판정         |
+-------------------------------+-----------------------------------+
                                | 정규화된 UiEvent (i32) / 프레임 Bytes
+-------------------------------v-----------------------------------+
| 2. 얇은 터미널 백엔드 계층 (salus::live_io — term::* / 실 TTY 실행) |
|    - Terminal 선형 리소스 (RAII raw mode + 대체 화면 + 커서 복원)   |
|    - term::read_event (poll 기반 타임아웃 키/리사이즈 수신)         |
|    - term::write (개행 없는 ANSI 프레임 버퍼 출력 및 flush)         |
+-------------------------------------------------------------------+
```

이 분리 구조에 따라:

- **모델 계층**은 `salus verify`와 `tests/prototype/test_examples.py`의 3엔진 동등성 검증 대상이다.
- **터미널 백엔드 진입점**은 `examples/dicom/`·`examples/mllp_bridge/`의 실소켓 진입점과 마찬가지로 `network` 역할(정적 검사·서식 자동 검증, 실 TTY 실행은 전용 스모크 시험)로 관리한다.

## 3. 단계적 구성: Tier 0 vs Tier 1

### 3.1 Tier 0 — 현재 컴파일러로 즉시 실행 가능한 라인-드리븐 TUI

현재 시제품 컴파일러에서도 `bytes::push(buf, 27)`과 `bytes::to_text(buf)`로 ANSI/VT100 이스케이프(`ESC[...`) 문자열을 생성해 `io::println`으로 출력할 수 있으며, `io::read_line()`으로 명령 줄을 입력받을 수 있다.

- **가능한 범위**: 결정적 2D 프레임/행 버퍼 생성, ANSI SGR 색상·강조, `med.ops` 좌우 식별자 대조 화면, 중환자실 다중 베드 대시보드, 4패널 영상 뷰어 상태 모델(LPS 크로스헤어·Window/Level·환자 맥락 가림).
- **제약**: Enter 없는 즉시 단일 키 입력, 실시간 창 크기 조회(`TIOCGWINSZ`), 개행 없는 부분 갱신은 Tier 1이 필요하다.

### 3.2 Tier 1 — `salus::live_io` 최소 확장(`term::*`) 기반 인터랙티브 TUI

`compiler/prototype/live_io.hpp`의 `salus::live_io::Op`와 `Kind`에 `Terminal` 선형 리소스 1종과 7개 내장 연산을 추가한다. `live_io` 계층을 공유하므로 AST(`engine.cpp`), MIR(`mir_vm.cpp`), LLVM 네이티브(`mir_llvm.cpp` + `native_live_io.cpp`) 세 실행기에 일관된 ABI로 연결된다.

## 4. `term::*` 내장 API 명세

### 4.1 타입 및 선형 소유 규칙

- **`Terminal`**: `TcpListener`·`TcpStream`·`Bytes`와 동일한 선형 소유(move-only) 불투명 리소스 타입(`live_io::Kind::Terminal`).
- 함수에 빌려줄 때는 `&mut Terminal`을 사용하며, 종료 시 `term::close(term)`으로 소비한다.
- 명시적 `term::close` 호출 전에 패닉·조기 반환·언와인드가 발생하더라도 C++ 소멸자(`~TerminalResource()`)가 원상 복구를 수행한다.

### 4.2 연산 목록

| 함수 시그니처 | `live_io::Op` | 블로킹 여부 | 동작 및 반환값 |
|---|---|---|---|
| `term::is_tty() -> i32` | `TermIsTty` | 아니오 | `stdin`과 `stdout`이 모두 대화형 TTY이면 `1`, 파이프/리다이렉션이면 `0`. |
| `term::open() -> Terminal` | `TermOpen` | 아니오 | 현재 `termios`를 저장한 뒤 raw mode 진입, 대체 화면(`\x1b[?1049h`) 활성화, 커서 숨김(`\x1b[?25l`), `SIGWINCH` 플래그 등록. TTY가 아니면 런타임 오류. |
| `term::close(t: Terminal)` | `TermClose` | 아니오 | 커서 복원(`\x1b[?25h`), 주 화면 복귀(`\x1b[?1049l`), 저장된 `termios` 복원 후 리소스 해제. |
| `term::cols(t: &mut Terminal) -> i32` | `TermCols` | 아니오 | 현재 터미널 가로 칸 수(`1..=1000`). 조회 실패 시 기본값 `80`. |
| `term::rows(t: &mut Terminal) -> i32` | `TermRows` | 아니오 | 현재 터미널 세로 줄 수(`1..=500`). 조회 실패 시 기본값 `24`. |
| `term::write(t: &mut Terminal, buf: &mut Bytes) -> i32` | `TermWrite` | 예 (`may_block`) | `buf`의 바이트를 `stdout`에 개행 없이 기록하고 즉시 `flush`. 기록한 바이트 수 반환, 실패 시 음수 오류 코드. |
| `term::read_event(t: &mut Terminal, timeout_ms: i32) -> i32` | `TermReadEvent` | 예 (`may_block`) | 최대 `timeout_ms` 밀리초 동안 `poll`로 입력·리사이즈를 대기하고 정규화된 이벤트 코드(`i32`)를 반환. |

### 4.3 `term::read_event` 정규화 이벤트 코드

단일 `i32` 반환값으로 플랫폼별 이스케이프 시퀀스 차이를 흡수해 UI 모델 계층의 `match` 분기를 단순하고 결정적으로 유지한다.

| 코드 범위 / 값 | 의미 | 비고 |
|---|---|---|
| `-1` | EOF 또는 치명적 읽기 오류 | 루프 종료 신호 |
| `0` | 타임아웃 (`timeout_ms` 경과) | 주기적 갱신·유휴 타이머 점검에 사용 |
| `32..=126` | 출력 가능 ASCII 문자 | 예: `113` = `'q'`, `106` = `'j'`, `107` = `'k'` |
| `1001` | Enter (`\r` / `\n`) | 확인·선택 |
| `1002` | Escape (`0x1B` 단독) | 취소·이전 화면 |
| `1003` | Tab (`0x09`) | 패널/필드 포커스 이동 |
| `1004` | Backspace (`0x7F` / `0x08`) | 입력 삭제 |
| `1010` / `1011` / `1012` / `1013` | 방향키 Up / Down / Left / Right | `ESC[A`~`ESC[D` 디코딩 |
| `1020` / `1021` | PageUp / PageDown | `ESC[5~`, `ESC[6~` |
| `1099` | Ctrl-C (`0x03`) | 안전한 정상 종료 요청 |
| `2000` | 터미널 창 크기 변경 (`SIGWINCH`) | 이후 `term::cols`/`term::rows` 재조회 |

### 4.4 터미널 원복 및 크래시 안전 규약

1. **대체 화면 강제**: `term::open()`은 항상 대체 화면(`\x1b[?1049h`)으로 진입해 종료 시 본래 셸 화면을 보존하고 메인 스크롤백 오염을 최소화한다.
2. **이중 원복 경로**: 정상 종료(`term::close`)와 예외·패닉 언와인드(`~TerminalResource`) 모두 동일한 idempotent `restore()` 경로를 탄다.
3. **시그널 안전성**: `SIGINT`·`SIGTERM` 수신 시 비동기 시그널 안전한 플래그를 세워 `read_event`가 즉시 `1099`(종료 요청)를 반환하게 하거나, 비정상 종료 직전 저장해 둔 `termios`를 복구한다.
4. **기록·재생 호환성**: 초기 단계에서는 기존 `live_io` 바이너리 I/O와 동일하게 `--record`/`--replay`에서 `term::*` 직접 호출을 거부하되(`salus_live_task_options`), 추후 `.salrec`의 외부 입력 이벤트 스트림 자리([04 §4.4](04-dual-execution.ko.md#445-기록과-재생))에 `read_event` 시퀀스를 연결해 UI 결정적 재생으로 확장한다.

## 5. 의료 안전·PHI·사용적합성 경계

[08 §8.14](08-roadmap.ko.md#814-gui-지원-계획)의 `med.ops` 조정 CLI 규칙을 TUI 설계에 그대로 적용한다.

1. **PHI 표시 경계**: 화면 렌더링 함수는 평문이 아닌 `Phi<T>`(또는 명시적 비식별화/마스킹을 거친 요약 타입)를 입력으로 받으며, 감사 로그(`trace::audit`)와 상태 표시줄에는 대리 키(Accession/Study 대리 ID)만 기록한다.
2. **유휴 세션 잠금**: `term::read_event`의 타임아웃(`0`) 틱을 누적해 유휴 시간이 임계값을 넘으면 즉시 화면 전체를 지우고(`\x1b[2J\x1b[H`) 잠금 배너만 표시한다.
3. **위해 과업 확인**: 오더 배정·해제·정정처럼 임상 영향이 큰 조작은 좌우 식별자를 나란히 표시하고 명시적 확인 단계를 거치며, 와일드카드 일괄 해제를 금지한다.
4. **UTF-8 및 한글 표시 폭**: `text::byte_len()`은 UTF-8 바이트 수(한글 1글자 = 3바이트)이므로, 테두리·열 정렬에는 ASCII(1칸)와 CJK(2칸)를 구분하는 별도 표시 폭 계산 함수를 UI 유틸리티 모듈에 둔다.
5. **색상 단독 의존 금지**: 경보 심각도(CRITICAL/WARN/NORMAL)는 ANSI 색상뿐 아니라 `[CRIT]`·`[WARN]`·`[OK]` 텍스트 표지를 항상 함께 출력한다.

## 6. 단계별 구현 로드맵

| 단계 | 작업 내용 | 검증 기준 |
|---|---|---|
| **Phase 1 (Tier 0)** | 컴파일러 변경 없이 순수 Salus + ANSI 프레임 버퍼 기반 TUI 예제 3종 작성 (`med_ops_tui`, `icu_dashboard_tui`, `viewer_state_tui`) | `salus verify`, `test_examples.py` 3엔진 동등성, `doccheck --syntax` |
| **Phase 2 (Tier 1 런타임)** | `compiler/prototype/live_io.{hpp,cpp}`, `engine.cpp`, `mir_vm.cpp`, `mir_llvm.cpp`, `native_live_io.cpp`에 `term::*` 7개 연산과 `Terminal` 선형 리소스 추가 | AST/MIR/네이티브 단위·계약 테스트, 패닉 시 터미널 원복 검증 |
| **Phase 3 (인터랙티브 TUI)** | `term::*` 기반 풀스크린 인터랙티브 TUI 샘플(`med_ops_tui` 확장, 실시간 모니터링 대시보드) 및 TTY 스모크 테스트 추가 | `salus verify` + 가상 PTY(`pty.openpty`) 통합 테스트 |

## 7. 풀스크린 고정 레이아웃 TUI 실행 화면

`term::open()`(대체 화면 + raw mode)과 `term::write()`(`\x1b[H` 제자리 재그리기)를 사용해 실제 가상 터미널(`80x24` PTY)에서 단일 키 입력으로 제자리 갱신한 풀스크린 TUI 실행 화면이다.

### 7.1 `med.ops` 격리 영상·경보 조정 TUI ([examples/med_ops_tui](../examples/med_ops_tui/README.md))

![med_ops_tui 풀스크린 TUI 실행 화면](images/tui/med_ops_tui.svg)

### 7.2 중환자실 다중 베드 바이탈 모니터 TUI ([examples/icu_dashboard_tui](../examples/icu_dashboard_tui/README.md))

![icu_dashboard_tui 풀스크린 TUI 실행 화면](images/tui/icu_dashboard_tui.svg)

### 7.3 4패널 영상 뷰어 결정적 상태 모델 TUI ([examples/viewer_state_tui](../examples/viewer_state_tui/README.md))

![viewer_state_tui 풀스크린 TUI 실행 화면](images/tui/viewer_state_tui.svg)
