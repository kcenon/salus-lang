# G3b CT HU Oracle and Minimum Comparison Suite Proposal

> **Language**: **English** | [한국어](g3b-ct-hu.ko.md)

Adopted a minimum of **42 synthetic inputs per approved target with 0 mismatches on each of the two execution paths**, along with the sub-composition, scope, and numerical policy below. [2026-11-24 G0 Delegated Determination](g0-review.md) To catch common-mode errors in medical calculations, each implementation's output is compared directly against pre-determined expected values. Target programs, test data, and adapters are frozen prior to formal P3b execution. The 398-case G2 unit conversion suite is a separate criterion. [G3b Gate](../08-roadmap.md#833-gates) · [G2 Adopted Criteria](m1-unit-oracle.md#g2-minimum-cases-and-adoption-criteria)

## DICOM Basis and Input Boundaries

- **HU determination.** Per DICOM 2026e PS3.3 C.8.2.1 Table C.8-3 (verified 2026-11-24), linear conversion for classic CT is `m × SV + b`. When the first value of Image Type is `ORIGINAL`, the third value is other than `LOCALIZER`, and Multi-energy CT Acquisition is absent or `NO`, the output unit is HU. Rescale Type is required if the output is other than HU or Multi-energy Acquisition is `YES`. Other CT types may specify HU explicitly, and Enhanced CT uses per-frame attributes and Pixel Value Transformation. This proposal is scoped to single-frame classic CT with `ORIGINAL`/`AXIAL` and Multi-energy absent/`NO`, allowing omitted Rescale Type and explicit `HU` under those conditions. No HU value is emitted when units contradict these conditions. [PS3.3 A.3](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_A.3.html) · [C.8.2](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.2.html) · [C.8.15.3.10](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.15.3.10.html)
- **Stored cells.** Samples per Pixel is 1, Photometric Interpretation is MONOCHROME1/2, Bits Allocated is 16, Bits Stored is 12–16, and High Bit is `Bits Stored − 1`. Uses uncompressed 2-byte cells in Implicit/Explicit VR Little Endian, discarding unused high bits. When Pixel Representation is 0, read unsigned; when 1, read High Bit as the two's-complement sign bit. [PS3.3 C.8.2.1.1.2–.6](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.2.html#sect_C.8.2.1.1) · [PS3.5 §8.1.1](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_8.html#sect_8.1.1) · [PS3.5 Annex A](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_A.html)
- **Padding and DS.** Pixel Padding Value and optional Range Limit are interpreted in stored-value space prior to rescaling. Ranges are inclusive at both ends, verifying ordering constraints for MONOCHROME2 and MONOCHROME1 respectively. This proposal flags padded pixels separately and emits no HU value for them. DS strings for both rescale parameters are at most 16 bytes and permit leading/trailing ASCII spaces, sign, decimal point, and exponent notation. [PS3.3 C.7.5.1.1.2](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.7.5.html#sect_C.7.5.1.1.2) · [PS3.5 §6.2 Table 6.2-1](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_6.2.html)

The oracle accepts extracted metadata, pixel count, and synthetic cell bytes. DICOM file/VR parsing, full IOD validation (such as Image Type Value 2), resolution/frame selection, decompression, separate Modality LUT or Real World Value Mapping, window width/level, and rendering are outside this comparison scope. In DICOM, `AXIAL` is a cross-sectional image value that also encompasses coronal, sagittal, and oblique planes. Enhanced CT, multi-energy, and localizer inputs verify out-of-scope rejection as representative cases. Non-HU image handling is defined separately per IOD/mapping.

## Minimum Composition and Pass Criteria

| Category | Minimum | Fixed Expected Values |
| --- | ---: | --- |
| Stored cell | 10 | 12–16 bits × signed/unsigned. Cell interpretation covering 0, positive values, sign boundaries/maxima, and unused high bits |
| Linear rescale | 6 | Intercept −1024, explicit HU, fractional/exponential terms, negative slope, separate rounding, nonzero coefficients below min-normal, and zero-normalization result bits |
| Padding | 3 | Single value and inclusive ranges for MONOCHROME2/1; no HU for padded pixels, HU for adjacent non-padded pixels |
| Invalid input | 17 | Rejection classification for storage format/length, missing/malformed/out-of-range coefficients, invalid padding, unit contradictions, and arithmetic overflow |
| Outside scope | 6 | No HU from this path for Enhanced CT, compressed/Big Endian, localizer, or derived/multi-energy CT even with explicit HU |

The numerical policy converts DS coefficients to binary64 round-to-nearest-even and rounds multiplication and addition separately. The oracle treats mathematical zero in DS as positive zero. Zero slope, nonzero coefficients that underflow to zero in binary64, and non-finite coefficients or results are rejected. Absolute DS exponents up to 400 are accepted in the Python oracle to bound rational arithmetic size. This numerical policy is a project policy set independently of DICOM. On rejection, no previously processed partial pixels are emitted. [Salus Numerical Determinism Design](../02-syntax.md#23-bindings-and-primitive-types)

Case counts are tracked by unique input ID; pixel counts, reruns, and dual-engine observations do not inflate counts. Once product paths for MIR and generated native are ready, compare all 42 cases on both paths for each approved target. Valid cases must match stored value, padding flag, and all binary64 HU bits. Outside-scope and invalid cases must be rejected with the agreed status/reason without emitting fallback values or partial HU. Any omitted test or unobservable case leaves determination incomplete. `kcenon` finalizes formal targets, adapters, status/reason mappings, raw bit extraction, and observation log retention.

## Executed Rehearsal and Live Targets

Run from the repository root with Python 3.9+. [Fixed Inputs and Expected Responses](../../review/m1-hu/corpus.json) · [Oracle](../../review/m1-hu/oracle.py)

```sh
python3 -IB review/m1-hu/oracle.py
shasum -a 256 review/m1-hu/corpus.json
```

All 42 cases matched expected values on macOS arm64 Python 3.9.6. The synthetic corpus SHA-256 is `dce6cc1b46db01d769b7491b906fa701750d048bf7a7cbbe3f5cd82307a86820`. Expected stored values were derived by hand from each cell pattern; exact values came from integer/rational math, and bit boundaries from independent arithmetic. For example, SV 3 with slope 0.1 and intercept −0.3 has exact decimal value 0; rounding `3 × binary64(0.1)` yields `0x1.3333333333334p-2`, and adding `binary64(-0.3)` yields `2^-54`, whereas fused multiply-add with the same binary64 coefficients yields `2^-55`.

Copied the same corpus and code to a temporary directory and mutated one behavior at a time: changing `(modulus >> 1)` to `(1 << 15)` so sign is always read from bit 15 broke 4 signed 12–15-bit cases and 1 signed padding case (37/42, exit 1). Replacing `product + intercept` with `float(Fraction.from_float(slope) * stored + Fraction.from_float(intercept))` while keeping the non-finite rejection path broke `binary64-two-rounds` (41/42, exit 1).

Current C-STORE tests cross-check pixel metadata and stored bytes of received DICOM files, and the viewer example shows the planned `measure::sample` interface. [C-STORE Storage Tests](../../tests/dicom/test_store.py) · [Viewer Example](../../examples/viewer_4panel.sal) · [v1 Target](../08-roadmap.md#812-scope-of-v1)

## 2026-12-10 Linux x86-64 Dual-Path (MIR & Native) Comparison Results (Issue #25)

On the GitHub Actions `ubuntu-latest` Linux x86-64 runner (`.github/workflows/linux-x86-64-g3b.yml`, run `48532459621`, `x86_64`, Linux `7.0.0-1020-azure`, `16366636 KiB` RAM, `Ubuntu clang version 21.1.8`, `Python 3.14.4`), ran `review/m1-hu/compare_engines.py` over all 42 synthetic corpus cases (`corpus.json` SHA-256 `dce6cc1b46db01d769b7491b906fa701750d048bf7a7cbbe3f5cd82307a86820`) on both **Salus MIR** (`salus run --engine mir`) and **Salus Native** (`salus build` ELF), comparing stored values, padding flags, binary64 raw bits (`value.hex()`), and rejection classifications (17 `invalid`, 6 `outside-scope`) against the independent oracle.

| Path | Execution Target | Total | Matched | Mismatched | Rejected (`invalid`+`outside-scope`) |
|---|---|---:|---:|---:|---:|
| Independent Oracle | `review/m1-hu/oracle.py` | 42 | 42 | 0 | 23 |
| Path 1 (Salus MIR) | `salus run --engine mir` (`review/m1-hu/compare_engines.py`) | 42 | 42 | 0 | 23 |
| Path 2 (Salus Native) | `salus build` Linux x86-64 ELF (`review/m1-hu/compare_engines.py`) | 42 | 42 | 0 | 23 |

- **Raw evidence**: [env.txt](../../review/m1-hu/evidence/5fd1439-linux-x86-64/env.txt) · [hu-oracle-42.txt](../../review/m1-hu/evidence/5fd1439-linux-x86-64/hu-oracle-42.txt) · [hu-two-paths-42.json](../../review/m1-hu/evidence/5fd1439-linux-x86-64/hu-two-paths-42.json)
- **Contract test**: `python3 -IB tests/m1/test_hu_two_paths.py -v` (permanently wired into `tools/verify.py` `m1-hu-two-paths` stage and `.github/workflows/linux-x86-64-g3b.yml`)
