# DICOM Metadata De-Identification & Part 10 Ingest Verifier (`dicom_deid`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module example project that, before exporting DICOM images to a research PACS or medical AI training pipeline, isolates and pseudonymizes patient identifiers (`PatientName`, `PatientID`) with the Salus `Phi` type according to the DICOM PS3.15 Basic Application Level Confidentiality Profile, and validates SOP Class, Transfer Syntax, UID syntax, and the DICOM Part 10 binary preamble (`128B 0x00 + "DICM"`).

## Salus Language Features Demonstrated

- **DICOM UID & standard class validation (`text::contains_only`, `text::byte_len`, `enum`)**: Checks DICOM UID maximum length (64 bytes) and allowed characters (`0-9`, `.`), and classifies CT/MR Image Storage SOP Classes and Explicit/Implicit VR Little Endian Transfer Syntaxes.
- **Non-leaking PHI de-identification (`Phi<str>`, `trace::audit`)**: Wraps raw `PatientName` and `PatientID` in `Phi` to prevent accidental leakage to stdout, audit logs, or de-identified headers at compile time, while applying deterministic research pseudonym IDs (`SUBJ-...`) and date shifting.
- **DICOM Part 10 binary preamble (`Bytes`, `bytes::new/push/get/len/drop`)**: Builds and validates the 128-byte `0x00` preamble and 4-byte `"DICM"` magic signature (`0x44 0x49 0x43 0x4D`) in a linearly owned `Bytes` buffer.
- **Regulatory traceability (`#[req]`, `#[risk_control]`, `#[verifies]`)**: Cross-checks 4 requirements and risk controls—covering de-identification omission prevention, non-standard SOP rejection, and Part 10 integrity validation—across all three execution engines.

## File Layout

| File | Role |
| --- | --- |
| `dicom_deid.salproj` | Project entry point, check directories, and requirements list |
| `dicom_deid.requirements.txt` | 4 requirement IDs (`REQ-DEID-UID`, `REQ-DEID-PROFILE`, `REQ-DEID-DICM`, `REQ-DEID-AUDIT`) |
| `deid/uid.sal` | DICOM UID syntax check and SOP Class / Transfer Syntax allowlist classification |
| `deid/profile.sal` | `Phi`-based PS3.15 de-identification profile (pseudonymized ID, date shift, de-identified metadata generation) |
| `deid/part10.sal` | DICOM Part 10 `128B + "DICM"` preamble builder/validator and `trace::audit` ingest recording |
| `main.sal` | CT/MR de-identification pipeline, non-standard UID/SOP rejection, Part 10 validation, and `#[verifies]` tests |
| `deid_cli.sal` | Real Part 10 `.dcm` CLI using `salus.dicom::open_part10` -> `deidentify()` -> `write()` with fail-closed validation |

## Run and Verify

```sh
# 1. Run the program (AST / MIR / LLVM native)
compiler/prototype/build/salus run examples/dicom_deid/main.sal
compiler/prototype/build/salus run --engine mir examples/dicom_deid/main.sal

# 2. Cross-check unit tests across all three engines
compiler/prototype/build/salus test --engines=both examples/dicom_deid

# 3. Verify project structure and requirement traceability
compiler/prototype/build/salus verify examples/dicom_deid/dicom_deid.salproj
```
