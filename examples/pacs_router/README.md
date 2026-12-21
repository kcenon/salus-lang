# PACS Integration Workflow Orchestrator (`pacs_router`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module Salus example project for hospital radiology workflows that reconciles DICOM studies acquired by modalities (CT/MR) against Modality Worklist (MWL) orders and routes, retries, and concurrently fans them out to the primary PACS (`PACS_MAIN`), emergency stroke AI (`AI_STROKE`), and long-term VNA archive (`VNA_ARCHIVE`) according to AE Title policies.

## Salus Language Features Demonstrated

- **DICOM AE Title Validation (`text::byte_len`, `text::contains_only`)**: Enforces DICOM PS3.5 AE VR rules (1–16 bytes, uppercase letters, digits, `_`, `-` allowed; spaces and backslashes rejected) statically and dynamically, and selects routing destinations by modality and urgency (`STAT`/`ROUTINE`).
- **MWL (Modality Worklist) Matching & `Phi` Isolation**: Verifies that the scheduled modality matches the acquired modality without exposing the patient identifier (`Phi<str>`), blocking transmission with `WorklistError::ModalityMismatch` on mismatch.
- **Resilient C-STORE Forwarding (`task::supervise`, `AtomicI32`, RAII `~AssociationLease`)**: Automatically recovers (`RECOVERED`) from transient PACS association rejections within the restart budget, safely escalates (`DEAD_LETTER`) sustained failures once the budget is exceeded, and releases the association lease via the destructor (`~AssociationLease`) even on abort.
- **Concurrent Multi-Destination Fan-Out (`task::scope`, `spawn`, `channel::bounded`, `task::timeout_at`, `time::now`)**: Dispatches emergency stroke CT studies concurrently to `AI_STROKE` and `PACS_MAIN`, canceling slow archival destinations that exceed the deadline budget (`timeout_at`) to prevent emergency reading delays (SLA breaches).
- **ATNA-Style Audit Logging & Traceability (`trace::audit`, `#[req]`, `#[risk_control]`, `#[verifies]`)**: Records every routing, retry, and escalation event to the audit stream without PHI.

## Files

| File | Role |
| --- | --- |
| `pacs_router.salproj` | Project entry point, inspection directories, and requirement list definition |
| `pacs_router.requirements.txt` | 4 requirement IDs (`REQ-PACS-AET`, `REQ-PACS-WORKLIST`, `REQ-PACS-RETRY`, `REQ-PACS-FANOUT`) |
| `pacs/aet.sal` | DICOM AE Title validation and modality/urgency-based routing policy |
| `pacs/worklist.sal` | `Phi`-isolated MWL order matching, mismatch rejection, and `RoutingJob` creation |
| `pacs/forwarder.sal` | `task::supervise` C-STORE retry/escalation, RAII association lease, and `task::scope` multi-destination fan-out |
| `main.sal` | AE Title, MWL, transient recovery, failure escalation, and fan-out scenarios plus `#[verifies]` unit tests |

## Running and Verification

```sh
# 1. Run the program (AST / MIR / LLVM native)
compiler/prototype/build/salus run examples/pacs_router/main.sal
compiler/prototype/build/salus run --engine mir examples/pacs_router/main.sal

# 2. Cross-check unit tests across all three engines
compiler/prototype/build/salus test --engines=both examples/pacs_router

# 3. Verify project structure and requirement traceability
compiler/prototype/build/salus verify examples/pacs_router/pacs_router.salproj
```
