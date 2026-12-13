# Clinical Pharmacokinetics & Biomarker Library Package (`clinical_math_lib`)

> **Language**: **English** | [한국어](README.ko.md)

An example project demonstrating reusable **library-only modules (`--library`)** without `main()` alongside a **native interactive REPL (`salus repl --engine native`)** workflow.

## Project Form

- **Form**: Library package + native REPL workflow
- **Highlights**:
  - Each `pk/*.sal` module is independently checked without `main()` via `salus check --library`.
  - Because the module graph is pure scalar code, it can be compiled and invoked immediately on macOS/Linux with `salus repl --engine native`, and function bodies can be hot-reloaded after edits via `:reload`.
  - All public functions carry `pre(...)` / `post(r: ...)` contracts and IEC 62304 traceability tags.

## Project Files

- `clinical_math_lib.salproj` — Project definition and requirements linkage
- `clinical_math_lib.requirements.txt` — Requirements list (`REQ-PK-001`–`003`)
- `pk/bsa.sal` — Newton's method square root, Mosteller body surface area (BSA), and Devine ideal body weight (IBW)
- `pk/clearance.sal` — Cockcroft-Gault creatinine clearance (CrCl) and renal function tier classification
- `pk/dosing.sal` — Vancomycin loading dose cap (3000 mg) and renal-tier maintenance infusion rate (mg/h)
- `demo.sal` — REPL/verification entry point and 3 unit tests

## Run and Verify

```sh
# 1. 라이브러리 모듈 독립 정적 검사
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/bsa.sal
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/clearance.sal
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/dosing.sal

# 2. REPL에서 라이브러리 모듈 직접 불러와 대화형 계산
printf 'mosteller_bsa(160.0, 90.0)\ndevine_ibw_kg(177.8, 0)\n:quit\n' \
  | compiler/prototype/build/salus repl examples/clinical_math_lib/pk/bsa.sal
printf 'cockcroft_gault_ml_min(68.0, 72.0, 1.0, 0)\nrenal_tier(20.0)\n:quit\n' \
  | compiler/prototype/build/salus repl examples/clinical_math_lib/pk/clearance.sal

# 3. 전체 프로젝트 검증 (추적 + AST/MIR/네이티브 테스트 대조)
compiler/prototype/build/salus verify examples/clinical_math_lib/clinical_math_lib.salproj
```
