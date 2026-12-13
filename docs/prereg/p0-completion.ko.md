# P0 완료 판정

> **언어**: [English](p0-completion.md) | **한국어**

2026-11-24에 `kcenon`이 자동 판정과 승인을 위임했다. 검토 기준은 로컬 `main`의 `89a893adcba73d61f5b98b226f2ee39f409d800e`다. 별도 Sol 사전 검토에서 문서·AST 실행·위해 ID 연결과 동결 해시를 대조했다. 완료 판단은 이 승인 기록에 남기고, 실행 도구의 사람 검토 필드는 실제 상태대로 둔다. [G0 선행 판정](g0-review.md) · [단계와 관문](../08-roadmap.ko.md#831-트랙-l의-단계)

## P0 판정 순서

1. **프로젝트 위해 1차 검토.** §8.6의 언어·라이브러리 위해 범위와 HZ-P0-01~23의 오용, 위해, 통제, 연결 근거를 다시 대조했다. 23/23 연결을 확인했다. 기본 검수가 실행 관측을 기록한 통제는 7개이며 설계 또는 계획 시험 상태는 16개다. 연결된 위해 예제 6개는 설계 문법을 통과했다. 단계에 배정한 미래 구현·검증은 해당 상태로 유지한다. 문법 결정에 새로 확인된 치명·높음의 차단 사항 0건, 면제 0건이다. 이 1차 검토는 위임받은 자동 프로젝트 검토다. 제품에서의 통제 충분성·적용 판단 및 사람 검토는 이 기록의 적용 범위 밖이다. [P0 위해 대장](../../spec/p0-hazards.md) · [과거 발견의 사전 재대조](../09-conservative-review.ko.md#918-g0-기준판의-발견-재대조2026-11-24)
2. **설계 문법 동결.** 위해 1차 검토 결과를 반영해 기준판의 `spec/grammar.ebnf`를 P0 기준으로 동결한다. 문법 파일의 마지막 변경은 `c860935fd1e387b97eee744b8759c0f2161a55ba`이고 SHA-256은 `3fbc764818efc1565ea0d56faa47d8fbf6abbee2eac445d6bf662c72df56dd37`다. 생성 BNF는 이 EBNF를 읽는다. 후속 문법 변경은 근거와 기대 차이를 기록하고 해당 절 및 문서 검사를 다시 실행해 새 판을 남긴다. [문법 원본](../../spec/grammar.ebnf) · [일곱 조항의 시험 인덱스](../../spec/grammar-conformance.md) · [설계 결정과 이상 기록](../adr/README.md)
3. **P0 완료 승인.** 설계 파서는 README·문서의 Salus 블록 47개와 독립 예제 51개를 모두 받아들였다. fragment는 블록 47개 중 0개로 상한 20% 이내다. 문서 회귀 35/35와 시제품 기본 검수 42/42가 통과했다. 기본 검수의 AST 실행은 `fib(10) = 55`, `fib(46) = 1836311903`을 출력하고 구조체·`match`의 큐 상태를 `empty`, `paused`, `ready` 순으로 관찰했다. 프런트엔드의 CST와 정상 조합 72건 및 설계 문법 생성기 경로를 대조했다. 이 작업에 대해 위임된 자동 판정으로 P0를 완료 승인한다. [P0 완료 기준](../08-roadmap.ko.md#831-트랙-l의-단계) · [AST 실행 예제](../../examples/fibonacci.sal) · [프런트엔드 회귀](../../tests/unit/frontend.cpp)

이상 목록의 ANO-001·002는 수정과 연결 시험을 확인했다. ANO-003의 Linux QEMU ACK 기한 초과와 ANO-004의 계측 환경 부족은 각각 G3 및 G2 검증에 남긴다. 관련 후속 판정을 통과로 계상하지 않았다. 현재 단계의 문법·실행·추적 범위에서 미해결 치명·높음은 각각 0건이며 면제하지 않았다. [이상 목록](../anomalies.md)

P1a 착수의 §8.5 선행 작업과 최소 진단 세트 동결은 후속 판정에 기록했다. [P1a 착수 판정](p1a-entry.md)

## 재현

```sh
python3 -B tools/doccheck/check.py --syntax --json
python3 -IB -m unittest discover -s tests/doc -p 'test_*.py'
python3 -IB tools/verify.py --json
python3 -IB tests/unit/test_frontend.py "$PWD/compiler/prototype/build/salus"
shasum -a 256 spec/grammar.ebnf
```
