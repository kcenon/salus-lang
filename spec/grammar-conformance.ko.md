# 핵심 문법 조항과 시험 인덱스

> **언어**: [English](grammar-conformance.md) | **한국어**

P0의 [설계 EBNF](grammar.ebnf) 일곱 절에 안정적인 조항 ID를 배정한다. 번호는 파일의 제목 절을 가리키고 파일을 다시 편집해도 바꾸지 않는다. 설계 파서는 이 EBNF의 결과를 대조한다. 시제품에서 확인한 경로는 별도로 읽으며, 장기에 배정된 문법의 타입 검사나 제품 동작까지 주장하지 않는다. 2026-11-24 동결 기준에서 EBNF를 마지막으로 바꾼 판은 `c860935`, SHA-256은 `3fbc764818efc1565ea0d56faa47d8fbf6abbee2eac445d6bf662c72df56dd37`이다. P0의 위해 검토 뒤 위 파일을 같은 SHA로 동결했다. [문법 동결 판정](../docs/prereg/p0-completion.md) [P0 단계](../docs/08-roadmap.ko.md#84-p0-상세-책을-따라-하는-첫-단계)

| 조항 ID | EBNF의 범위 | 적합성 대조와 범위 |
| --- | --- | --- |
| GRAM-01 | §1 파일과 모듈 | [설계 검사](../tests/doc/test_design_syntax.py)의 전체 파일·가져오기, [프런트엔드](../tests/unit/frontend.cpp)의 strict/복구 및 모듈·가져오기 CST 범위. |
| GRAM-02 | §2 항목 | [설계 검사](../tests/doc/test_design_syntax.py)의 혼합 선언과 생략 규칙, [정상 조합](../tests/fuzz/valid_programs.hpp)의 함수·레코드·열거형 및 [프로젝트 예제](../examples/traceability.sal)의 어트리뷰트. |
| GRAM-03 | §3 제네릭 | [프런트엔드](../tests/unit/frontend.cpp)의 꺾쇠와 비교 연산, 닫는 각괄호와 대입의 경계. 시제품의 지원 타입 형태를 확인한다. |
| GRAM-04 | §4 타입 | [설계 검사](../tests/doc/test_design_syntax.py)의 단위·첨자 어휘 문맥, [프런트엔드](../tests/unit/frontend.cpp)의 고정 배열과 원문 단위 보존. |
| GRAM-05 | §5 문장 | 문서의 문장 감싸기·말미 반환과 [정상 조합](../tests/fuzz/valid_programs.hpp)의 바인딩·블록·범위 반복. |
| GRAM-06 | §6 식 | [설계 검사](../tests/doc/test_design_syntax.py)의 호출·match 구분, [프런트엔드](../tests/unit/frontend.cpp)의 식 우선순위, [정상 조합](../tests/fuzz/valid_programs.hpp)의 산술·첨자·필드·패턴과 보간. |
| GRAM-07 | §7 어휘 | [프런트엔드 골든](../tests/prototype/test_frontend_golden.py)의 렉서 경계·진단 위치와 [CST 시험](../tests/unit/frontend.cpp)의 BOM·CRLF·중첩 주석·문자열 철자. |

문서에서 선언한 의미와 위해 통제의 추적 ID는 기존 [보장 대장](claims.md), [진단 대장](diagnostics.md), [P0 위해 대장](p0-hazards.md)을 쓴다. 파싱 검사와 타입·런타임 통제의 검증은 이 ID와 실제 시험 범위에 따라 각각 확인한다.
