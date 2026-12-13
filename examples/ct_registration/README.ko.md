# CT/MRI 3D 좌표 정합 및 슬라이스 기하 검증기 (`ct_registration`)

> **언어**: [English](README.md) | **한국어**

DICOM(LPS) 영상 좌표와 신경외과·뷰어(RAS) 좌표 사이의 정합 오차(Registration Error)를 검증하고, 슬라이스 두께·간격·촬영 범위를 단위 안전하게 점검하는 다중 모듈 Salus 예제 프로젝트다.

## 다루는 Salus 기능

- **좌표계 타입 안전성(`Lps` / `Ras`)**: `Point3::<Lps>::new(...)`와 `Point3::<Ras>::new(...)`를 별도 타입으로 유지하고, `Affine::<Ras, Lps>::flip_xy() * ras`로 명시 변환한 뒤에만 거리를 잰다. 변환을 빠뜨리면 컴파일 시점에 `E_SPACE`가 발생한다.
- **물리 길이 단위(`mm`, `cm`, `m`)**: 슬라이스 두께와 촬영 범위를 `f64[mm]`와 `f64[cm]`로 표현하고, `as f64[cm]`으로 명시 환산한다.
- **사용자 정의 오류 타입과 `?` 전파**: `GeometryError` 열거형을 선언하고 `Result<f64[mm], GeometryError>`를 `?`로 전파한다.
- **값 있는 `break`를 쓰는 `loop`**: 랜드마크 오차 배열에서 허용 오차를 처음 넘는 지점을 `loop` 식으로 탐색한다.
- **계약(`pre`/`post`)과 요구사항 추적성**: `#[req]`, `#[risk_control]`, `#[verifies]`를 `salus verify`로 세 실행기에서 검증한다.

## 파일 구성

- `ct_registration.salproj`: 프로젝트 진입점, 검사 범위, 요구사항 파일
- `ct_registration.requirements.txt`: 요구사항 ID 4건
- `geo/space.sal`: RAS→LPS 변환 및 3D 정합 오차(`f64[mm]`) 계산
- `geo/slice.sal`: `GeometryError` 열거형, 슬라이스 스팬(`mm`→`cm`) 계산, `?` 오류 전파
- `geo/qc.sal`: `QcVerdict` 열거형, `loop` 기반 첫 이탈 랜드마크 탐색, 전수 `match` 포맷터
- `main.sal`: 실행 진입점과 세 실행기 대조용 `#[test]` 4건

## 실행과 검증

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/ct_registration/main.sal
"$salus" run --engine mir examples/ct_registration/main.sal
"$salus" verify examples/ct_registration/ct_registration.salproj
```
