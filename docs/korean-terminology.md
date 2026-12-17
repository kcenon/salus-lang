# Korean Technical Terminology Glossary & Translation Guide

> **Language**: **English** | [한국어](korean-terminology.ko.md)

This document describes the terminology conventions and automated safeguard used to keep Salus Korean documentation (`*.ko.md`) and Korean SVG architecture diagrams (`docs/images/diagrams/*.ko.svg`) natural, consistent, and free of literal word-for-word translations.

## Overview and Policy

1. **Formal Polite Register**: Active Korean documentation uses consistent polite formal endings (`~합니다` / `~입니다`), while SVG labels and table entries remain concise noun phrases.
2. **Context-Appropriate Phrasing**: Everyday words that distort software or clinical meaning (for example literal translations of `borrow`, `lowering`, `supervisor`, `ledger`, `qualification kit`, or `corpus`) are replaced with standard domain phrasing.
3. **Retaining Established English Terms**: Core technical terms without an established Korean standard (`borrow`, `lowering`, `shim`, `Supervisor`, `Claim Ledger`, `Phantom`, `Zero-Cost`, `flat C ABI`, `unwinding`, `writer`) remain in English, optionally paired with a brief Korean gloss on first mention.
4. **Diagram Readability**: Korean SVG diagrams keep short technical English terms inside compact nodes and badges to avoid awkward wrapping or clipping.

## Single Source of Truth & Enforcement

- **Rule Registry**: [Korean Terminology Specification](../spec/korean-terminology.json) (`KT-01`–`KT-33` enforced as errors; `KT-34`–`KT-40` tracked as advisory items).
- **Korean Reference Guide**: [Korean Technical Terminology Guide](korean-terminology.ko.md) (synchronized 1:1 on `KT-*` IDs with the JSON registry).
- **Automated Checker**: `tools/doccheck/terminology.py` (standalone CLI and integrated directly into `tools/doccheck/check.py`).
- **Pre-commit & CI**: Enabled via `.pre-commit-config.yaml` (`korean-terminology`), `tools/verify.py`, `.github/workflows/ci-matrix.yml`, `.github/workflows/prototype-lint.yml`, and `.github/workflows/design-docs.yml`.

## Running Checks Locally

```sh
python3 -IB tools/doccheck/terminology.py
python3 -IB tools/doccheck/terminology.py --advisory
python3 -B tools/doccheck/check.py --syntax
```

- Fenced code blocks, inline code spans, Markdown link targets (`](url#anchor)`), HTML/XML comments, and English files are excluded automatically.
- Frozen preregistration/archive records listed under `scope.exclude_files` and `scope.exclude_prefixes` in [spec/korean-terminology.json](../spec/korean-terminology.json) are skipped.
- When a legacy Korean heading anchor cannot be renamed without breaking frozen cross-references, place `<!-- terminology-allow: KT-NN (reason) -->` on the line directly above it.

## Selected Canonical Rules (`KT-01`–`KT-33` Summary)

For the full 40-rule table (`KT-01`–`KT-40`) with usage notes, see [docs/korean-terminology.ko.md](korean-terminology.ko.md#2-용어-표준-표) and [spec/korean-terminology.json](../spec/korean-terminology.json).

| Category | English Term | Preferred Korean Usage |
|---|---|---|
| Compiler / IR | Lowering / Monomorphization / Zero-Cost | `lowering` (`MIR lowering`), `monomorphization`, `Zero-Cost` |
| Memory / Types | Borrow / NLL / Phantom / Nominal / Destructor | `borrow` / `borrow checker`, `NLL`, `Phantom`, `nominal 타입`, `소멸자` |
| Concurrency / ABI | Owned Future / Supervisor / Unwinding / Shim / Flat C ABI | `owned Future`, `Supervisor`, `unwinding`, `shim`, `flat C ABI` |
| Verification / Tooling | Claim Ledger / Verification Gate / Corpus / Fingerprint | `Claim Ledger`, `검증 게이트`, `테스트 세트(corpus)`, `해시(fingerprint)` |
| Medical / Regulation | Qualification Kit / Reconciliation / Check Digit | `적격성 검증 키트`, `조정(reconciliation)`, `체크 디지트(check digit)` |

## Related Documentation

- [Korean Technical Terminology Guide](korean-terminology.ko.md)
- [Glossary (Domain Terms)](guide/glossary.md)
- [Doccheck Usage Guide](../tools/doccheck/README.md)
