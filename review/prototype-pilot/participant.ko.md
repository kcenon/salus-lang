# 참가자용 안내

> **언어**: [English](participant.md) | **한국어**

목표는 주어진 함수가 요구 동작을 수행하도록 고치는 것이다. 공개 예제의 입력값은 다른 값으로 바뀔 수 있다. 편집기 하나와 이 안내, 각 언어의 실제 진단을 사용한다. 과제당 15분이며, 중간에 포기할 수 있다.

진행자가 표시한 `task.sal` 또는 `task.rs`를 편집한다. 함수 이름·매개변수·반환 타입을 유지한다. 반복 검사는 공개 입력만 실행한다. 제출은 한 번이며 진행자가 다음 과제를 연다.

| 동작 | Salus | Rust |
|---|---|---|
| 타입과 값 | `f64[mg]`, `5[mg]`, `f64[s]`, `3[s]` | `Mass::new::<milligram>(5.0)`, `Time::new::<second>(3.0)` |
| 수량 연산 | 같은 단위의 두 수량에 `+`, `-`를 쓴다 | 차원이 같은 두 수량에 `+`, `-`를 쓴다 |
| 좌표와 거리 | `Point3<Lps>`, `Point3<Ras>`, `p.distance(q)` | `Point3<Lps>`, `Point3<Ras>`, `p.distance(&q)` |
| 좌표계 바꾸기 | `Affine::<출발,도착>::flip_xy() * p` | `p.to_lps()`, `p.to_ras()` |
| 문자열과 기록 | `str`, `f"status {text}"`, `log::info(text)` | `&str`, `format!("status {}", text)`, `log_info(text)` |
| 보호된 식별자 | `Phi<str>`, `id.clone()` | `PatientId`, `id.clone()` |

진행자가 알려 준 작업 경로와 가명을 사용한다. 다음 예시는 저장소 루트에서 작업 경로 `/tmp/practice`와 가명 `P01`을 쓰는 경우다.

```sh
python3 review/prototype-pilot/pilot.py check /tmp/practice P01
python3 review/prototype-pilot/pilot.py submit /tmp/practice P01
```

터미널을 닫았다가 같은 과제로 돌아올 때는 진행자에게 받은 경로·가명으로 `start`를 다시 실행한다. 이전 편집 파일과 진행 중인 타이머를 이어서 사용한다.
