# Core Grammar Clauses and Test Index

> **Language**: **English** | [한국어](grammar-conformance.ko.md)

Stable clause IDs are assigned to the seven sections of the P0 [design EBNF](grammar.ebnf). The numbers refer to the section headings in that file and remain fixed even if the file is edited. The design parser checks its results against this EBNF. Paths verified in the prototype are read separately and do not claim type checking or product behavior for grammar assigned to the long-term roadmap. At the 2026-11-24 freeze baseline, the last revision that modified the EBNF is `c860935`, with SHA-256 `3fbc764818efc1565ea0d56faa47d8fbf6abbee2eac445d6bf662c72df56dd37`. Following the P0 hazard review, the file was frozen at that same SHA. [Grammar Freeze Decision](../docs/prereg/p0-completion.md) [P0 Phase](../docs/08-roadmap.md#84-p0-details-the-first-step-following-the-book)

| Clause ID | EBNF Scope | Conformance Verification and Scope |
| --- | --- | --- |
| GRAM-01 | §1 Files and Modules | Whole files and imports in [design checks](../tests/doc/test_design_syntax.py); strict/recovery parsing and module/import CST coverage in [frontend tests](../tests/unit/frontend.cpp). |
| GRAM-02 | §2 Items | Mixed declarations and elision rules in [design checks](../tests/doc/test_design_syntax.py); functions, records, and enums in [valid combinations](../tests/fuzz/valid_programs.hpp); attributes in [project example](../examples/traceability.sal). |
| GRAM-03 | §3 Generics | Angle brackets vs. comparison operators and closing angle brackets vs. assignment boundaries in [frontend tests](../tests/unit/frontend.cpp). Verifies the type forms supported by the prototype. |
| GRAM-04 | §4 Types | Unit and subscript lexical contexts in [design checks](../tests/doc/test_design_syntax.py); fixed-size arrays and verbatim unit preservation in [frontend tests](../tests/unit/frontend.cpp). |
| GRAM-05 | §5 Statements | Document statement wrapping and trailing returns; bindings, blocks, and range loops in [valid combinations](../tests/fuzz/valid_programs.hpp). |
| GRAM-06 | §6 Expressions | Call vs. `match` disambiguation in [design checks](../tests/doc/test_design_syntax.py); expression precedence in [frontend tests](../tests/unit/frontend.cpp); arithmetic, indexing, field access, patterns, and string interpolation in [valid combinations](../tests/fuzz/valid_programs.hpp). |
| GRAM-07 | §7 Lexical | Lexer boundaries and diagnostic locations in [frontend golden tests](../tests/prototype/test_frontend_golden.py); BOM, CRLF, nested comments, and string literals in [CST tests](../tests/unit/frontend.cpp). |

Tracking IDs for semantics and hazard controls declared in the documentation use the existing [Claim Registry](claims.md), [Diagnostics Registry](diagnostics.md), and [P0 Hazard Analysis](p0-hazards.md). Verification of parse checks and type/runtime controls is confirmed separately according to these IDs and their actual test scope.
