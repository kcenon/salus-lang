# 이진 생체신호 패킷 인코더·디코더 (`telemetry_frame`)

> **언어**: [English](README.md) | **한국어**

병상 생체신호 센서(ECG/SpO2)의 이진 텔레메트리 프레임을 Salus의 선형 소유 `Bytes` 버퍼로 직렬화·역직렬화하고, 매직 헤더·체크섬 손상 탐지 및 4-샘플 고정 배열 파형 통계를 수행하는 다중 모듈 예제 프로젝트입니다.

## 프레임 포맷 (총 11바이트)

| 오프셋 | 크기 | 필드 | 설명 |
| --- | --- | --- | --- |
| `0..2` | 2B | `MAGIC` | `0x53`, `0x4C` (`"SL"`, Salus Telemetry) |
| `2` | 1B | `version` | 프로토콜 버전 (`1`) |
| `3..5` | 2B | `sensor_id` | 빅엔디언 부호 없는 16비트 센서 ID (`0..65535`) |
| `5..7` | 2B | `seq` | 빅엔디언 16비트 패킷 순번 (`0..65535`) |
| `7..9` | 2B | `sample_mv` | 빅엔디언 16비트 심전도 전위(mV×10, `0..5000`) |
| `9` | 1B | `spo2_pct` | 산소포화도(`0..100`) |
| `10` | 1B | `checksum` | 앞 10바이트 합계의 하위 8비트 (`sum mod 256`) |

## 시연하는 Salus 언어 기능

- **소유권 기반 바이트 버퍼 (`Bytes`, `bytes::new`, `bytes::push`, `bytes::get`, `bytes::len`, `bytes::drop`)**: 버퍼의 생성·가변 borrow(`&mut Bytes`)·명시적 해제를 컴파일 타임 소유권 검사로 안전하게 다룹니다.
- **오류 값 모델링 (`Result<SensorFrame, FrameError>`)**: 길이 부족(`TooShort`), 매직 헤더 불일치(`BadMagic`), 버전 불일치(`UnsupportedVersion`), 체크섬 불일치(`BadChecksum`)를 열거형으로 명확히 구분합니다.
- **고정 크기 배열 (`[i32; 4]`)**: 4개 파형 샘플의 최소·최대·진폭(peak-to-peak)·평균과 센서 포화(saturation) 여부를 계산합니다.
- **계약 & 규제 추적성 (`pre`/`post`, `#[req]`, `#[risk_control]`, `#[verifies]`)**: 패킷 인코딩·디코딩·체크섬·파형 분석 요구사항 4건과 위험 통제를 검증합니다.

## 파일 구성

| 파일 | 역할 |
| --- | --- |
| `telemetry_frame.salproj` | 프로젝트 진입점, 검사 디렉터리, 요구사항 목록 정의 |
| `telemetry_frame.requirements.txt` | 요구사항 ID 4건 (`REQ-TF-ENCODE`, `REQ-TF-DECODE`, `REQ-TF-CHECKSUM`, `REQ-TF-WAVEFORM`) |
| `wire/codec.sal` | 빅엔디언 16비트 읽기/쓰기 및 8비트 가산 체크섬 계산 |
| `wire/packet.sal` | `SensorFrame`, `FrameError`, `encode_frame`, `decode_frame`, 손상 주입 테스트 헬퍼 |
| `wire/waveform.sal` | `[i32; 4]` 파형 창 진폭·평균·센서 포화(saturation) 판정 |
| `main.sal` | 정상 왕복·체크섬 손상 거부·파형 통계 실행 및 `#[verifies]` 단위 테스트 |

## 실행과 검증

```sh
# 1. 프로그램 실행 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus run examples/telemetry_frame/main.sal
compiler/prototype/build/salus run --engine mir examples/telemetry_frame/main.sal

# 2. 세 실행기에서 단위 테스트 대조
compiler/prototype/build/salus test --engines=both examples/telemetry_frame

# 3. 프로젝트 구조 및 요구사항 추적성 검증
compiler/prototype/build/salus verify examples/telemetry_frame/telemetry_frame.salproj
```
