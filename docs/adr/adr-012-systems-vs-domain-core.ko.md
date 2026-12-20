# ADR-012: C-ABI 코어 임베딩을 지원하는 안전 우선 의료 시스템 언어 채택

> **언어**: [English](adr-012-systems-vs-domain-core.md) | **한국어**

- **상태**: 채택됨 (작성자 결정; 시제품 범위 — 단독 메인테이너 `kcenon`, `clinical_regulatory_ready: false`, `v1_release_ready: false`)
- **일자**: 2026-12-19
- **추적 이슈**: [#479](https://github.com/kcenon/salus-lang/issues/479) · [#487](https://github.com/kcenon/salus-lang/issues/487)

## 배경

보수적 사전 알파 재평가(`#479`, `#487`)는 Salus `0.1.6`에서 고처리량 네이티브 시스템 실행과 저비용 임상 코어 임베딩을 모두 가로막는 구조적 병목을 드러냈습니다.

1. **전반적 집합체 힙 박싱**: `mir_llvm.cpp`는 모든 `struct`, `enum`, `Option<T>`, `Result<T, E>`, 튜플, `Vec<T>`, `Arc<T>`, 고정 길이 복사 배열 `[T; N]`을 `salus_owned_new`(`24 B` `Cell`, `32 B` `Member`, 값당 힙 할당 2회)로 힙에 올리고 필드/인덱스 접근마다 외부 C ABI 호출(`@salus_owned_cell`, `@salus_array_at`)을 생성했습니다. `Arc<T>`는 별도 할당 2회와 이중 원자적 참조 카운팅(`std::shared_ptr<ArcStorage<Object*>>` 래퍼 `Object`)을 수행했고, `salus_owned_drop`과 `salus_array_release`는 선형 재귀 호출로 깊은 체인에서 스택 오버플로 위험이 있었습니다.
2. **태스크당 OS 스레드 비동기**: 네이티브 `async`는 `epoll`/`kqueue` 리액터 없이 조건 변수 락스텝으로 동기화되는 태스크당 1개 OS `std::thread`를 생성했습니다(`#488`).
3. **런타임 문서 정확성 및 릴리스 최적화**: `libsalus_rt.a`는 C++20 런타임 코어 소스 21개와 Monocypher C99로 빌드되는 반면(`stdlib/salus/*_shim.c`의 외부 I/O·프로토콜 shim 5종은 C99), `CLAUDE.md`와 일부 다이어그램이 `libsalus_rt.a`를 순수 C99로 잘못 표기했습니다. 디버그와 `--release`가 모두 `-O2`를 썼고 C99 shim·런타임 아카이브에 `-Wframe-larger-than` 가드레일이 없었습니다.
4. **거버넌스 및 인력 여건**: 단독 메인테이너(`bus factor = 1`), 독립 외부 인적 검토자 0명, `[CL-*]` 원장 78건 중 57건이 `설계만`인 상황에서 v1 로드맵은 지속 가능한 범위에 맞추어야 합니다.

## 검토한 선택지

### 선택지 A: 안전 우선 의료 시스템 프로그래밍 언어
비재귀 집합체의 LLVM SSA/스택 값 언박싱, `#[repr(C)]` 제로 카피 C FFI, 침투형 단일 원자 `Arc<T>`, 반복적(iterative) drop 작업 목록, `kcenon::thread_system` + 스택리스 MIR 코루틴 `poll()` / `LocalSet` 실행기 및 `epoll`/`kqueue`(`#488`), 임상 표준 라이브러리 깊이 강화(`#489`), `--release` `-O3` 최적화에 투자합니다.

- **장점**: 단일 3-엔진 구조(`AST` / `MIR` / `LLVM`)를 유지하고 독립 네이티브 의료 서비스(MLLP 브리지, DICOM TLS 게이트웨이, HL7->FHIR 라우터)를 직접 실행하며, C 수준의 메모리 배치와 힙 할당 없는 핫 루프를 달성합니다.
- **단점**: 외부 인적 검토와 베어메탈 적격성 검증 이전에 범위를 엄격히 통제하지 않으면 단독 메인테이너 역량을 초과할 수 있습니다.

### 선택지 B: 안전 검증 의료 도메인 코어 / DSL 전용
Salus의 역할을 Rust 또는 C++ 호스트 애플리케이션에서 FFI로 호출하는 안전 검증 임상 계산/규칙 커널(UCUM 단위, `Lps`/`Ras` 좌표 변환, `Phi<T>` 데이터 흐름, DICOM/HL7 검증기) 컴파일로만 한정합니다.

- **장점**: 호스트가 I/O를 담당하면 런타임 표면적을 줄일 수 있습니다.
- **단점**: 이미 구현된 구조적 동시성, 결정적 MIR 재생, `kcenon` 실링크 어댑터, 독립 실행형 게이트웨이·TUI 예제를 사장시키며, 호스트 경계에서 힙 박싱 없이 커널을 임베딩하기 위해서도 결국 값 언박싱과 `#[repr(C)]` FFI가 필요합니다.

## 결정

**선택지 A(안전 우선 의료 시스템 프로그래밍 언어)를 채택하되, C-ABI 코어 임베딩을 1급 부분집합으로 지원**합니다.

1. **언박싱 값 표현 및 제로 카피 C FFI(`#487`)**: 비재귀 `struct`, `enum`, `Option<T>`, `Result<T, E>`, 튜플, 고정 배열 `[T; N]`을 LLVM SSA/스택 집합체로 하향하고, `&T` / `&mut T` 포인터 전달이 가능한 `#[repr(C)]`를 도입합니다. `Arc<T>`는 단일 원자 참조 카운트(`shared_refs`)로 통합하고 `salus_owned_drop`·`salus_array_release`를 반복형 작업 목록으로 전환하며 C99 shim·`libsalus_rt.a`·컴파일러에 `-Wframe-larger-than` 가드레일을 적용합니다.
2. **릴리스 최적화 방침(`-O3` 적용, ThinLTO 유예)**: `salus build --release`의 LLVM IR 컴파일·링크·독립 C99 shim을 `-O2`에서 `-O3`으로 상향하되 `CL-06`(정수 오버플로 검사)과 `CL-73`(패닉 경계 효과 순서 보존)을 검증으로 유지합니다. ThinLTO(`-flto=thin`)는 Ubuntu 24.04에서 Clang 18 + `libstdc++-13`의 C++23 `std::expected` 미지원으로 `pacs_bridge`가 호스트 `g++` 빌드를 유지하고 있는 여건을 고려해, Linux·macOS 공통 `clang++`+`lld` 툴체인과 `matches_host_release` 재현성이 정합될 때까지 알파 이후로 유예합니다.
3. **구조적 네이티브 비동기 및 O(1) 컬렉션(`#488`)**: 태스크당 스레드 락스텝을 MIR 스택리스 코루틴 상태 머신 + `LocalSet` / `kcenon::thread_system` 실행기와 `epoll`/`kqueue`, `Mutex<T>`, O(1) 해시 맵/집합으로 대체합니다.
4. **C-ABI 코어 임베딩 지원**: 언박싱 값 + `#[repr(C)]` + flat C ABI 헤더(`runtime/abi/salus_rt_*.h`) 조합으로 Python이나 박싱 래퍼 없이 C·C++·Rust 호스트에 안전 검증 커널을 직접 임베딩할 수 있습니다(`salus bindgen`).
5. **보수적 범위 경계**: `#83`(정밀 메모리 모델), `#84`(베어메탈 Class C 무할당 실행), `#86`(Cortex-R/M 타깃), C++ 헤더 직접 상호운용, 3D 볼륨 렌더링은 v1 이후 과제로 유지하여 `bus factor = 1` 조건에서 v0.x 알파 안정화를 완수합니다.

## 결과

- **Wave 4A (`#487`)**: ADR-012 수립, `libsalus_rt.a` C++20/C99 문서 정정, 반복형 drop 작업 목록, 침투형 `Arc<T>`, `-Wframe-larger-than`, `#[repr(C)]`, LLVM 값 언박싱, `--release` `-O3`, `CL-17`/`CL-06`/`CL-73` IR·최적화 검증 테스트를 반영합니다.
- **Wave 4B (`#488`)**: 언박싱 집합체와 반복형 drop 위에 스택리스 MIR 코루틴, `typed_thread_pool_t`, `Mutex<T>`를 구축합니다.
- **Wave 5A (`#489`) · Wave 5B (`#490`)**: 임상 프로토콜 깊이와 POSIX 크로스 플랫폼 CI(`x86_64-linux-gnu`, `aarch64-linux-gnu`, `arm64-darwin`)를 정렬해 `v0.2.0-alpha.1`을 준비하되, 독립 외부 인적 검토(`#32`) 전까지 `clinical_regulatory_ready: false` 상태를 유지합니다.
