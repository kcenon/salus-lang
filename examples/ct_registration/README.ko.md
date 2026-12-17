# CT/MRI 3D 좌표 정합 및 슬라이스 기하 검증기 (`ct_registration`)

> **언어**: [English](README.md) | **한국어**

DICOM(LPS) 영상 좌표와 신경외과·뷰어(RAS) 좌표 사이의 정합 오차(registration error)를 검증하고, 슬라이스 두께·간격·촬영 범위를 단위 안전하게 점검하는 다중 모듈 Salus 예제 프로젝트입니다.

## 다루는 Salus 기능

- **좌표계 타입 안전성(`Lps` / `Ras`)**: `Point3::<Lps>::new(...)`와 `Point3::<Ras>::new(...)`를 서로 다른 타입으로 구분해 유지하며, `Affine::<Ras, Lps>::flip_xy() * ras`로 명시적 변환을 수행한 뒤에만 거리를 계산합니다. 변환을 누락하면 컴파일 타임에 `E_SPACE` 오류가 발생합니다.
- **물리 길이 단위(`mm`, `cm`, `m`)**: 슬라이스 두께와 촬영 범위를 `f64[mm]`와 `f64[cm]`로 표현하고, `as f64[cm]`으로 명시적으로 환산합니다.
- **사용자 정의 오류 타입과 `?` 전파**: `GeometryError` 열거형을 정의하고 `Result<f64[mm], GeometryError>`를 `?`로 전파합니다.
- **값을 반환하는 `break`를 사용한 `loop`**: 랜드마크 오차 배열에서 허용 오차를 처음 초과하는 지점을 `loop` 표현식으로 탐색합니다.
- **계약(`pre`/`post`)과 요구사항 추적성**: `#[req]`, `#[risk_control]`, `#[verifies]`를 `salus verify`로 3개 실행 엔진에서 검증합니다.

## 파일 구성

- `ct_registration.salproj`: 프로젝트 진입점, 검사 범위, 요구사항 파일
- `ct_registration.requirements.txt`: 요구사항 ID 4건
- `geo/space.sal`: RAS→LPS 변환 및 3D 정합 오차(`f64[mm]`) 계산
- `geo/slice.sal`: `GeometryError` 열거형, 슬라이스 스팬(`mm`→`cm`) 계산, `?` 오류 전파
- `geo/qc.sal`: `QcVerdict` 열거형, `loop` 기반 첫 이탈 랜드마크 탐색, exhaustive `match` 포맷터
- `main.sal`: 실행 진입점과 3개 실행 엔진 대조용 `#[test]` 4건

## 실행과 검증

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/ct_registration/main.sal
"$salus" run --engine mir examples/ct_registration/main.sal
"$salus" verify examples/ct_registration/ct_registration.salproj
```
