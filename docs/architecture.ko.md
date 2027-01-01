# Salus 시스템 아키텍처 가이드

> **언어**: [English](architecture.md) | **한국어**

이 문서는 **Salus**의 전체 시스템 아키텍처를 통합적으로 설명합니다. 언어 프론트엔드, 3-엔진 실행 구조, 컴파일 타임 의료 안전장치, 24개 표준 라이브러리 모듈, 이중 네이티브 런타임 백엔드, 그리고 상시 검증 게이트가 하나의 일관된 구조로 어떻게 맞물리는지 한눈에 파악할 수 있습니다.

---

## 1. End-to-End 시스템 스택

Salus는 **4개의 수평 아키텍처 계층**과 언어 의미론·3-엔진 결과 일치·규제 추적성·메모리/동시성 새니타이저를 포괄하는 수직 **상시 검증 레일(Continuous Verification Rail)**로 구성됩니다.

![Salus End-to-End 시스템 스택](images/diagrams/system-overview-layers.ko.svg)

설계 원칙이 충돌할 때 Salus는 [01. 컨셉](01-concept.ko.md)에 정의된 엄격한 우선순위를 따릅니다:

```text
안전(환자 위해 방지) > 실행 결과 일치(엔진 간 동일성) > 명시성 > 성능 > 간결함
```

이 우선순위에 따라 `--release` 바이너리에서도 정수 오버플로 검사를 유지하고, `dev::` 디버그 API는 릴리스에서만 조용히 지우는 대신 모든 빌드 모드에서 제품 모듈의 사용을 금지하며, 서로 다른 배율의 단위 간 암묵적 자동 환산을 허용하지 않습니다.

---

## 2. 컴파일러 파이프라인과 3-엔진 실행 구조

스크립팅·디버깅·배포용 컴파일러·런타임을 따로 두는 대신, Salus는 외부 의존성 없는 **C++20 단일 정적 프론트엔드**(`compiler/prototype/`)를 통과한 결과를 세 가지 실행 엔진에서 공유합니다:

![Salus 언어 및 툴체인 아키텍처](images/diagrams/salus-architecture.ko.svg)

| 계층 / 엔진 | 주요 구현 파일 | 핵심 역할 | 설계 특성 |
|---|---|---|---|
| **정적 프론트엔드** | `parse.cpp`, `units.cpp`, `ownership.cpp` | 무손실 CST, NLL borrow, UCUM, `Lps`/`Ras`, `Phi<T>` | 외부 C++ 라이브러리 없이 동작하며, 정적 검사 실패 시 어떤 엔진도 실행 불가 |
| **AST 인터프리터** | `engine.cpp` | 빠른 편집-실행 루프, `#[test]`, 대화형 REPL | 프로토타입 문법 100%를 지원하는 참조 오라클(reference oracle) 역할 |
| **MIR VM** | `mir_lower.cpp`, `mir_vm.cpp` | DAP 소스 디버거, 라이브 핫 리로드, `--explore-schedules`, `.salrec` 리플레이 | 가상 시계 결정론과 XChaCha20 암호화 실행 기록 파일로 동작 |
| **LLVM 네이티브 AOT** | `mir_llvm.cpp`, `native_build.cpp` | `salus build`로 독립 ELF / Mach-O 실행 파일 생성 | 결정론적 IEEE-754(FMA 병합 금지), `--release` 보안 강화(hardening), 우선순위 워커 풀 |

![이중 실행 파이프라인 및 교차 검증](images/diagrams/dual-execution-pipeline.ko.svg)

디버그 빌드와 릴리스 빌드의 의미 괴리를 막기 위해, 네이티브 `--release` 바이너리는 IR 생성 단계에서 언어 차원의 디버그/트레이스 훅을 아예 생성하지 않으면서도 산술·경계·계약·패닉 동작은 동일하게 유지합니다. `salus test --engines=both`로 3-엔진 바이트 단위 일치를 검증하며, 네이티브 `--record` 실행을 MIR `salus replay --debug`로 재현할 수 있습니다([04. 이중 실행](04-dual-execution.ko.md)).

---

## 3. 심층 방어(Defense-in-Depth) 의료 안전 아키텍처

Salus는 임상 도메인 불변식을 타입 시스템에 직접 내장하고, 이를 균일한 런타임 가드, Supervisor 기반 장애 격리, 언어 외부의 독립 하드웨어 안전 계층과 결합합니다:

![Salus 안전성 모델 5중 방어 계층](images/diagrams/safety-defense-layers.ko.svg)

1. **차원·임상 안전 타입 (1계층 — 런타임 비용 0)**:
   - **UCUM 물리 단위** (`f64[mg]`, `f64[mL/h]`): 차원 불일치나 암묵적 배율 환산(`mg` ↔ `g`) 시 `E_UNIT` 컴파일 오류가 발생하며 모호한 `cc` 표기를 거부합니다 (`CL-03`, `CL-17`).
   - **환자 좌표계** (`Point3<Lps>` vs `Point3<Ras>`): DICOM LPS와 NIfTI/3D RAS 혼용을 `E_SPACE`로 차단하며 `Affine::<Ras, Lps>` 명시 변환만 허용합니다 (`CL-11`).
   - **PHI 격리 (`Phi<T>`) 및 고정 비밀값 (`Secret<T>`)**: 평문 로그/네트워크 출력(sink)을 `E_PHI`로 차단하고 순수 변환(`Phi::map`)만 허용하며, 명시적 `reveal(reason)` 호출 시 공백이 아닌 사유와 감사 로그 기록을 강제합니다(`CL-04`, `CL-10` — 프로토타입 한계는 [safety-manual.ko.md](safety-manual.ko.md) 참조). 힙 고정 이동 전용 `Secret<T>` 소멸 시 0으로 덮어쓰기(zeroization)와 상수 시간 비교는 범위 명시 `시험함` 상태입니다(`CL-43`).
   - **Nominal 범위 및 코드 체계**: `HeartRate`, `loinc!`, `snomed!`, `kcd!`가 값 범위와 코드 체계 구분을 정적으로 강제합니다 (`CL-12`).
2. **단일 소유권, NLL borrow 및 결정론적 소멸 (1–4계층)**:
   - NLL(Non-Lexical Lifetimes) 기반 `&T`/`&mut T`와 개별 필드 borrow 분할(disjoint field borrow) 검사로 데이터 경쟁과 dangling 참조를 컴파일 타임에 제거합니다 (`CL-05`, `CL-07`).
   - 정상 종료나 태스크 패닉 시 Supervisor에게 먼저 알린 뒤 역순 소멸자(`~T()`)가 실행됩니다(`CL-34`, `CL-76`; `Secret<T>` `-O3` 소멸·스택 unwinding 0으로 덮어쓰기(zeroization)는 `CL-43` 범위 명시 `시험함`).

![PHI 정보 흐름 및 소유권 소멸 생명주기](images/diagrams/phi-ownership-flow.ko.svg)

---

## 4. 표준 라이브러리 계층과 flat C ABI 브리지

`stdlib/salus/`의 24개 표준 모듈은 3계층으로 분리되어, **16개 3-엔진 모듈**(순수 Salus 9종 + 내장 런타임·`LiveIo` 7종: `cli`, `crypto`, `env`, `fs`, `json`, `net`, `tui`)은 AST·MIR·네이티브 전반에서 동일하게 동작하며 **8개 네이티브 FFI 모듈**(`audit`, `db`, `dicom`, `framing`, `http`, `log`, `pool`, `tls`)은 예외를 전파하지 않는 `extern "C"` 경계(`runtime/abi/salus_rt_*.h`)로 `salus build` 시 링크되고 AST/MIR 인터프리터 호출 시 `E_RUNTIME`으로 fail-closed 차단됩니다([표준 라이브러리 호환성 매트릭스](guide/stdlib.ko.md#실행-엔진-호환성-매트릭스-3-엔진-16종-vs-네이티브-ffi-8종)):

![Salus 표준 라이브러리 3계층 아키텍처 (24개 모듈)](images/diagrams/stdlib-module-architecture.ko.svg)

9개의 C ABI 헤더 아래에는 `.sal` 코드를 바꾸지 않고 선택할 수 있는 두 가지 ABI 호환 백엔드가 배치됩니다:

![런타임 브리지 아키텍처: 독립 C99 shim vs 선택형 kcenon C++20/C++23 어댑터](images/diagrams/runtime-abi-layers.ko.svg)

- **기본 독립 C99 shim (`libsalus_rt.a` + `*_shim.c`)**: `libsalus_rt.a`(C++20 런타임 코어 `.cpp` 23개 + `monocypher.c`)와 OpenSSL `3.0+` TLS/HTTPS·SQLite3 WAL·DICOM Part 10 / PS3.15 비식별화·분리 감사/로그를 외부 C++ 의존성 없이 제공하는 `stdlib/salus/*_shim.c` 5종 기반 기본 백엔드입니다. 오프라인 빌드 및 결정론적 리플레이에 적합합니다.
- **선택형 `kcenon` C++20/C++23 어댑터 (`--backend kcenon`)**: 동일한 C ABI 뒤에서 `common_system`, `thread_system`, `container_system`, `database_system`, `network_system`, `logger_system`, `monitoring_system`, `pacs_system`, `pacs_bridge` 9개 저장소(전역 C++20 + `pacs_bridge` C++23, `network` 활성 시 OpenSSL `>= 3.5`)를 정적 링크하는 선택형 어댑터입니다. `salus build`가 Python 호출 없이 C++20으로 직접 아카이브를 해석합니다([kcenon 런타임 ABI](runtime/kcenon-runtime-abi.ko.md)).

---

## 5. 저장소 디렉터리 구조와 4계층 언어 경계

Salus 저장소는 컴파일러·런타임 코어를 Python 의존성에서 완전히 독립시키는 **4계층 언어 격리 경계**를 유지합니다:

![저장소 4계층 언어 및 툴체인 격리 경계](images/diagrams/repo-language-boundary.ko.svg)

| 디렉터리 | 계층 | 사용 언어 / 스택 | 핵심 역할 |
|---|---|---|---|
| `compiler/prototype/` | Layer 1 (코어) | C++20 + C99 (Monocypher/PicoSHA2) | 외부 의존성 없는 파서, 정적 검사기, AST/MIR 엔진, LLVM 생성기, LSP, DAP |
| `runtime/` | Layer 1 (코어) | C ABI + 선택형 C++20/C++23 | 9종 `salus_rt_*.h` 계약 및 `kcenon` 생태계 어댑터 |
| `stdlib/salus/` | Layer 1 (코어) | Salus + C99 shim | 24개 표준/의료 프로토타입 모듈과 독립 C99 shim 5종 구현 |
| `tests/ui/declarative/`, `tests/run/declarative/` | Layer 2 (언어 시험) | `.sal` + 네이티브 러너 | Python 없이 `salus test`로 검증하는 선언적 진단·3-엔진 픽스처 |
| `examples/` | 예제 및 TUI | `.sal` / `.salproj` | 단일 파일 실습, 11종 의료 도메인 프로젝트, 6종 패턴 예제, 4종 TUI·하이브리드 CLI/TUI |
| `editors/vscode/` | Layer 4 (IDE) | CommonJS JS (`.cjs`) / Node.js 22+ | VS Code 및 Antigravity 확장(구문, LSP, DAP, Test Explorer, 아이콘) |
| `tools/`, `tests/`, `review/` | Layer 3/4 (QA·오라클) | Python 3 (stdlib) + Rust | `doccheck`, `verify.py`, 경계 감시(`check_boundary.py`), Rust M2 오라클 |
| `spec/`, `docs/` | 명세 및 문서 | Markdown + EBNF + SVG | 핵심 문법, Claim Ledger, 진단·위해 목록, 안내서, 사전 등록 근거 |

CI는 `tools/check_boundary.py`로 `compiler/`·`runtime/`·`stdlib/` 내부의 Python 호출 0건을 강제하며, `.gitattributes`를 통해 테스트·리뷰 폴더가 저장소 주 언어 통계를 왜곡하지 않도록 분리합니다([Python 사용 범위](python-dependencies.ko.md)).

---

## 6. 개발 생명주기, 동시성 및 규제 추적 도구

VS Code 편집 단계부터 스케줄 탐색 및 IEC 62304 적격성 평가 전(Pre-qualification) 패키지 생성까지 모든 도구는 동일한 정적 검증 기반 위에서 동작합니다:

![개발 및 검증 워크플로 생명주기](images/diagrams/dev-workflow-lifecycle.ko.svg)

- **구조적 동시성과 결정론적 가상 시간**: `task::scope`는 자식 태스크가 부모 스코프를 벗어나 생존하는 것을 차단합니다. 협력적 `s.spawn` 태스크는 부모 스레드에서 지역 borrow를 안전하게 유지하며, `s.spawn_parallel`은 소유 인자를 넘긴 순수 CPU 작업을 우선순위 네이티브 워커 풀로 오프로드합니다([동시성 가이드](guide/concurrency.ko.md)). 비결정적 interleaving은 `--explore-schedules`로 탐색해 재현 가능한 `schedulePath` 식별자(fingerprint)로 고정할 수 있습니다.
- **IEC 62304 추적성과 릴리스 증거 산출물**: 소스 코드의 `#[req(...)]`, `#[risk_control(...)]`, `#[verifies(...)]` 어트리뷰트는 `salus trace`, `salus verify`, CycloneDX SBOM, 빌드 출처 증명(`salus sbom`, `salus evidence`)으로 이어지며 실행 가능한 [적격성 검증 키트](safety-manual.ko.md)로 검증됩니다.

![IEC 62304 추적성 및 릴리스 증거 파이프라인](images/diagrams/regulatory-traceability.ko.svg)

## 더 읽을거리

- **문서 안내 및 입문**: [문서 허브](README.ko.md) · [사용자 안내서](guide/README.ko.md)
- **런타임 및 TUI 심층 가이드**: [kcenon 런타임 ABI](runtime/kcenon-runtime-abi.ko.md) · [TUI 아키텍처 (`ADR-011`)](tui-architecture.ko.md) · [안전 매뉴얼](safety-manual.ko.md)
- **거버넌스 및 현황**: [현재 상태](guide/status.ko.md) · [구현 로드맵](08-roadmap.ko.md) · [아키텍처 결정 기록](adr/README.ko.md)
