# 3D 볼륨 구성 및 계측 수용 평가 예제

> **언어**: [English](README.md) | **한국어**

3D 임상 볼륨 구성, 슬라이스 기하 위해 요인 검사, 명시적 `Point3<Lps>`/`Point3<Ras>` 좌표 변환, 3D 거리·부피 계측(수용 허용 오차 `<= 0.1 mm`)을 평가하는 이슈 `#80`(`v1.2` 후보) 프로젝트입니다.

## 모듈

- `vol/geometry.sal`: 단조 IPP 정렬(`REQ-VOL-IPP-ORDER`), 균일 슬라이스 간격(`RC-VOL-SPACING`), 갠트리 틸트 게이트(`RC-VOL-GANTRY-TILT`), 명시적 `Affine::<Lps, Ras>::flip_xy()`(`RC-VOL-FRAME-EXPLICIT`), `f64[mm]` 단위 3D 유클리드 거리, `f64[mL]` 단위 병변 복셀 부피를 계산합니다.
- `main.sal`: AST, MIR, LLVM 네이티브 3개 실행 엔진에서 6개 시나리오를 동일하게 검증하는 결정적 테스트 하네스입니다.

## 실행 명령

```sh
compiler/prototype/build/salus run examples/volume_3d_measure/main.sal
compiler/prototype/build/salus verify examples/volume_3d_measure/volume_3d_measure.salproj
python3 -IB tests/prototype/test_volume_3d_acceptance.py
```
