# DICOM Modality Worklist (MWL) Acceptance Example

> **Language**: **English** | [한국어](README.ko.md)

Issue `#97` (`v1.1` candidate) evaluation project for DICOM Modality Worklist
(`SOP Class 1.2.840.10008.5.1.4.31`).

## Modules

- `mwl/worklist.sal`: Scheduled Procedure Step (`(0040,0100)`) matching keys
  (`Modality`, `ScheduledStationAETitle`, `SPS Start Date` range,
  `AccessionNumber`, `PatientID`, `PatientName` prefix), Korean charset policy
  (`ISO_IR 192`, `ISO 2022 IR 149`), and unbounded wildcard/empty-query guards.
- `mwl/reconcile.sal`: Patient reconciliation against RIS worklist entries
  (exact match, homonym DOB/ID mismatch rejection, missing accession quarantine,
  duplicate order quarantine, modality mismatch rejection, `Phi<str>` boundary).
- `mwl/wire.sal`: Pure-Salus PS3.8/PS3.7/PS3.5 MWL wire stack handling
  Association negotiation (`1.2.840.10008.5.1.4.31`), `C-FIND-RQ`/`C-FIND-RSP`
  command/dataset codecs, definite- and undefined-length `(0040,0100)`
  sequences across Explicit/Implicit VR Little Endian, and `ISO_IR 192` /
  `ISO 2022 IR 149` Korean codecs (`REQ-MWL-WIRE`).
- `main.sal`: Deterministic harness exercising 6 query cases and 6 patient
  reconciliation cases identically across AST, MIR, and LLVM native engines.
- `mwl_scp.sal`: Loopback MWL SCP (`ready <port>`) serving multi-query C-FIND
  associations with fail-closed `0xA900`/`0xC001` status enforcement.
- `mwl_scu.sal`: Loopback MWL SCU sending keyword-filtered `C-FIND-RQ` queries
  in `explicit`, `implicit`, or `both` transfer-syntax modes.

## Commands

```sh
compiler/prototype/build/salus run examples/dicom_mwl/main.sal
compiler/prototype/build/salus verify examples/dicom_mwl/dicom_mwl.salproj
compiler/prototype/build/salus run --engine mir examples/dicom_mwl/mwl_scp.sal
python3 -IB tests/dicom/test_mwl_acceptance.py compiler/prototype/build/salus -v
```
