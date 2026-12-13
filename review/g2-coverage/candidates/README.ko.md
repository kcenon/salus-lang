# G2 후보 · i32 최솟값의 단항 부호 반전

> **언어**: [English](README.md) | **한국어**

기술 사전 검토 1건이다. 현재 계획의 16개 사례·24개 지점에 포함하지 않았다. [동결 절차](../../../docs/prereg/g2-coverage.ko.md#정식-시험으로-옮기는-조건)에서 등록 여부와 하한을 결정한다.

## 입력, 스케줄과 기대값

[Salus 소스](unary-min-negation.sal)에서 `main`이 `i32`의 최솟값인 −2³¹을 `negate`에 전달한다. 매개변수에 적용하는 11행 18열의 `-`가 대상 `Unary`다. 수학적 결과 2³¹은 `i32` 최댓값 2³¹−1보다 크므로, 결과를 바인딩하거나 반환하기 전에 넘침으로 중단해야 한다. 스케줄은 `serial`이다. 태스크·시계·외부 입력 없이 호출·패닉·정리가 같은 실행 흐름에 있다.

정리 순서는 패닉을 맞은 `negate`의 `inner`를 해제한 뒤 호출자 `main`의 `outer`를 해제하는 순서다. 모두 같은 감사 스트림에서 정확히 한 번 관측한다. `before-negation`은 남으며 `after-negation`과 `after-call`은 실행되지 않는다. 두 엔진의 표준 출력은 비고 종료 상태는 1이다. 말단 진단은 11:18의 `E_RUNTIME`과 ``i32 overflow in `-` ``이다.

| 관측 | 위치와 범위 |
|---|---|
| `panic.integer-overflow` | `negate`의 `-value` 11:18에서 한 번 적중한다. VM은 단항 i32 계산의 실패를 이 ID로 기록하고, LLVM 생성기는 입력이 `INT32_MIN`인지 검사하는 단항 가드의 실패에 찍는다. 등록 사례 `overflow-add`는 같은 ID를 이항 `+`의 다른 위치에서 적중한다. [VM](../../../compiler/prototype/mir_vm.cpp) · [LLVM 생성기](../../../compiler/prototype/mir_llvm.cpp) |
| `mir.drop.unwind` 및 정리 감사 | 생성 위치 9:17에서 `drop-inner`, 이어 17:17에서 `drop-outer`가 각각 한 번이다. 정리 중 소멸자의 정상 반환은 관측될 수 있다. `negate`와 `main`의 정상 결과는 나오지 않는다. |

기존 [두 엔진 산술 경계 시험](../../../tests/g2/test_engines.py)과 [정수 패리티 표](../../../tests/g2/test_engine_parity.py)는 부호 반전의 오류 위치와 진단을 확인한다. 이 후보는 해당 단항 검사 적중과 호출 경계를 넘는 두 소멸 효과를 하나의 기대 순서로 대조한다. 기존 측정기는 이항 사례의 위치와 진단으로 이 ID를 판정한다. 후보를 등록한다면 단항 위치와 진단에 대응할 수 있도록 판정 규칙을 대조해야 한다. [현재 측정 규칙](../measure.py) · [기존 계획](../plan.json)

## 재현

저장소 루트에서 실행한다. 각 실행의 감사·적중·진단이 모두 같은 표준 오류 스트림에 있으므로 그 순서를 직접 대조한다. 예상하지 않은 감사, 초과 적중, 정상 결과도 실패로 처리한다.

```sh
make -C compiler/prototype
python3 -IB - <<'PY'
from pathlib import Path
import subprocess
import tempfile

salus = Path('compiler/prototype/build/salus').resolve()
source = Path('review/g2-coverage/candidates/unary-min-negation.sal').resolve()
flags = ['--trace-mir', '--trace-result']
expected = [
    'hit mir.bind 17:5',
    'hit mir.call 18:18',
    'hit mir.bind 9:5',
    'audit:before-negation',
    'hit panic.integer-overflow 11:18',
    'hit mir.drop.unwind 9:17',
    'audit:drop-inner',
    'hit mir.return 5:16',
    'hit mir.drop.unwind 17:17',
    'audit:drop-outer',
    'hit mir.return 5:16',
    f'{source}:11:18: [E_RUNTIME] i32 overflow in `-`',
]

subprocess.run([salus, 'check', source], check=True)
with tempfile.TemporaryDirectory() as directory:
    native = Path(directory) / 'unary-min-negation'
    subprocess.run([salus, 'build', '-o', native, *flags, source], check=True)
    for engine, command in (
        ('MIR', [salus, 'run', '--engine', 'mir', *flags, source]),
        ('native', [native]),
    ):
        result = subprocess.run(command, capture_output=True, text=True)
        observed = (result.returncode, result.stdout, result.stderr.splitlines())
        assert observed == (1, '', expected), (engine, observed)
        print(f'{engine}: 11:18 unary overflow and ordered unwind match')
PY
```

`3af9f8e`의 처리계로 macOS arm64에서 일반 빌드와 Apple Clang 21.0.0을 사용해 두 엔진에서 대조했다. 소스의 SHA-256은 `5459399a9dfbc1fbcf331c32c4dd45edbcc9c9f57d9fa9b62e165cbc5e966869`이다. 관측은 추적을 켠 일반 빌드의 이 단일 실행을 덮는다.
