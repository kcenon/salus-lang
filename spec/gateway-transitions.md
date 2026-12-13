# Imaging Gateway Transition Table

> **Language**: **English** | [한국어](gateway-transitions.ko.md)

> Expands the contract of [05](../docs/05-network-hl7.md) 5.8 into a state × event matrix. G3b ③, ⑧, and ⑪ tests, equivalence comparisons with M4 ([08](../docs/08-roadmap.md) 8.6), and the small model of the transition table (08 8.6) use this table as their baseline. Any discrepancy between 05 5.8 and this table is a defect; until resolved, follow the more conservative (holding) behavior.
>
> - First edition: 2026-11-17 ([09](../docs/09-conservative-review.md) §9.14). On the same day, §9.15 incorporated archive content conflicts and re-decision of human-assigned links; §9.16 incorporated unknown archived content (Unarchivable) and registration with 0 or multiple orders; §9.17 incorporated query classification, discarding Withdrawn jobs that retain originals, and patient versions. Findings were not closed in this initial edition. The current closure procedure follows [08 8.3.3](../docs/08-roadmap.md#833-gates).
> - State names follow the table in 05 5.8. "Initiation" is the commit of the pre-initiation check transaction (pre-archive check or pre-registration check).

## 1. Events

| ID | Event | Description |
|---|---|---|
| E1 | Worker processing | Decision in Pending Receipt, pre-archive check in Linked, pre-registration check in Pending Registration, request dispatch in in-flight states |
| E2 | Result: Success | Confirmed that the effect was applied |
| E3 | Result: Failure | Confirmed that the effect was not applied. Includes not sending because the initiation deadline expired and version conflicts. An archive content conflict in the main archive is also a branch of failure and follows ⑯ |
| E4 | Result: Uncertain | Unknown whether the effect was applied |
| E5 | Version bump | The order version or patient version depended upon by the decision increments (decision version in 05 5.8). Order version is bumped by ORC-1 change/cancel/discontinue, A40 for that patient, and A08 changing matching fields. Patient version is bumped by A40 (patient whose surviving patient changes) and A08 changing matching fields. A release decision (no order) depends only on the patient version |
| E6 | Worker startup | Process startup, supervisor task restart |
| E7 | Audit recovery | Pending audit records have been merged into the audit log |
| E8 | Human decision | Assignment/release, opening a study-level correction, correction decision (reassign, change target, withdraw, retain), discard (including explicit discard of Unarchivable jobs and Withdrawn jobs that retain originals), dead-letter queue reprocessing, institutional PACS confirmation |
| E9 | Retry limit exceeded | Retries after E3/E4 exceeded the limit |
| E10 | Correction task closed | All closure conditions in 05 5.8 have been satisfied |

## 2. Job State × Event

`·` means the state remains unchanged, and `×` means the event does not occur in that state. Circled numbers refer to the notes below the table.

| State | E1 Worker processing | E2 Success | E3 Failure | E4 Uncertain | E5 Version bump | E6 Worker startup | E7 Audit recovery | E8 Human decision | E9 Limit exceeded | E10 Task closed |
|---|---|---|---|---|---|---|---|---|---|---|
| Pending Receipt | Decide ① | × | × | × | · | · | · | Correction decision ⑪ | × | · |
| Quarantined | × | × | × | × | Pending Receipt ② | · | · | Assign/Release → Linked ③, Open correction, Correction decision ⑪, Discard → Done | × | Pending Receipt ④ |
| Pending Audit | × | × | × | × | · | · | Pending Receipt | Emergency-path assign/release → Linked ③, Emergency correction decision ⑪ | × | · |
| Linked | Pre-archive check ⑤ | × | × | × | Pending Receipt | · | · | Correction decision ⑪ | × | · |
| Archiving | Request ⑥ | Pending Registration ⑦ | Linked ⑦; if archive content conflict, ⑯ | Linked ⑦⑧ | Flag ⑨ | Linked ⑦⑧ | · | × | Dead-Letter Queue ⑭ | · |
| Pending Registration | Pre-registration check ⑩ | × | × | × | Pending Receipt | · | · | Correction decision ⑪ | × | · |
| Sending | Request ⑥ | Registered; if withdrawal decision, Withdrawn (jobs only carrying withdrawal end as Discarded) ⑦ | Pending Registration ⑦; if permanent error, Dead-Letter Queue ⑭ | Pending Registration ⑦⑧ | Flag ⑨ | Pending Registration ⑦⑧ | · | × | Dead-Letter Queue ⑭ | · |
| Registered | × | × | × | × | Pending Receipt | · | · | Correction decision ⑪ | × | · |
| Needs Correction | × | × | × | × | · ⑫ | · | · | Correction decision ⑪ | × | × ⑮ |
| Withdrawn | × | × | × | × | · | · | · | Only jobs retaining originals: Discard → Done (deletes original then) ⑰ | × | · |
| Dead-Letter Queue | × | × | × | × | · ⑬ | · | · | Reprocess ⑬, Correction decision ⑪, Discard → Done | × | · |
| Unarchivable | × | × | × | × | · | · | · | Discard → Done (deletes original then) | × | · |

1. **①** The evaluation order is in Section 4. On match, record the decision audit and transition to Linked. If the audit cannot be recorded, transition to Pending Audit. Jobs that do not match or are caught by the study-level comparison go to Quarantined if they have no initiation marker, or to Needs Correction if they do. Needs Correction opens a correction task for that study.
2. **②** Applies only to Quarantined jobs waiting on that order or that patient (A40). If caught again on re-decision, the job is quarantined again.
3. **③** Record the decision audit (or pending decision reference on the emergency path) and run the study-level comparison (Section 4). A job cannot be assigned to a link different from the study's link; that must go through a study-level correction. If the assigned patient differs from the header, coerce attributes on archive.
4. **④** Applies only to Quarantined jobs whose reason is study-under-correction or study-conflict.
5. **⑤** If the version differs, transition to Pending Receipt. If caught by the study-level comparison, transition to Quarantined or Needs Correction. Jobs following a correction decision skip step 2 of the comparison. On pass, transition to Archiving, record the initiation audit and initiation marker, and add the outbound content to the study reflection record without removing or altering existing possible states. For a job already confirmed to have an archived copy of this original in the main archive (archive-complete marker, or hash matched an attempt from this original on archive content conflict/query), do not add content—only verify presence and that the hash matches the record. Jobs that collided with unknown archived content (confirmed via archive content conflict or query, ⑯) are not initiated and are held; if a job following a correction decision is held for this reason, that decision loses effect. The initiation deadline is also set here.
6. **⑥** Check the initiation deadline immediately before sending. If expired, do not send; the outcome is E3. For FHIR requests, record the attempt and conditional version in the study reflection record immediately before sending. On a version conflict, the client does not rewrite and terminates with E3.
7. **⑦** If the re-decide flag is set, transition to Pending Receipt regardless of outcome. The result API updates state only if the job version from initiation is unchanged. On archive success, set the archive-complete marker and create the outbox entry; delete the original only after that transaction commits. On registration success, record the registered version.
8. **⑧** Result audit is recorded as Uncertain. The study reflection record retains "may have been applied" (Section 3). Do not delete the original.
9. **⑨** Set the re-decide flag. Do not abort an already-initiated request.
10. **⑩** Check steps 1–3 of the Section 4 comparison. Wait as-is if any of the following holds:
    - Another job has a decision in progress.
    - A batch is currently Sending.
    - A correction task is open and this job does not follow that task's correction decision (such jobs are included in the next correction decision).

    Jobs with a stale version transition to Pending Receipt. Jobs caught by step 2 or 3 transition to Needs Correction and open a correction task. On pass, transition to Sending, record the initiation audit, and add the outbound link to the study reflection record.
11. **⑪** Study-level correction decision. The decision record contains the study's jobs and each job's version, and must include all Needs Correction jobs. Do not execute if either of the following holds:
    - Any job in the study is Archiving or Sending.
    - Any job version in the decision record differs from the current version.

    The outcome depends on the decision kind:
    - Reassign / Change target / Retain: transition to Linked with the new decision ID and current version. Retain re-links using the current link. The human-chosen patient stays on the job and is used instead of the header in subsequent re-decisions.
    - Withdraw: transition to Pending Registration with a withdrawal decision. If the FHIR record contains "none", conditionally create an `entered-in-error` resource to claim the slot. Jobs that left nothing externally (main archive record is confirmed "none", archiving did not complete, and the study's FHIR record is also confirmed "none") finish without entering Pending Registration; record those instances as discarded in the withdrawal decision and delete their originals. If the FHIR record is not confirmed "none", even jobs with nothing in the main archive are bundled into the withdrawal batch to Pending Registration to carry the FHIR withdrawal, and finish as Discarded when withdrawal succeeds.
    - Discard: the job finishes. Do not delete the study reflection record.
    - Jobs that collided with unknown archived content transition to Unarchivable regardless of decision kind. If a withdrawal decision bundles such a job to carry the FHIR withdrawal, it ends as Withdrawn; in either case, do not delete the original until explicit human discard (⑰). Hand the object off to the institutional PACS procedure.

    Jobs absent from the decision record (bound to the task after the decision was made) stay as-is and are re-decided at E10. During an audit outage, the emergency path may make this decision with a pending decision reference (if enabled by the product).
12. **⑫** The changed order or patient is displayed on the correction item.
13. **⑬** Version bumps do not touch the Dead-Letter Queue. The reprocessing transaction checks the version: if unchanged, it returns the job to the state prior to the stalled step (Linked or Pending Registration); if changed, it returns the job to Pending Receipt.
14. **⑭** If the re-decide flag is set, route to Pending Receipt instead of the Dead-Letter Queue.
15. **⑮** Because Needs Correction jobs must be included in the correction decision, they have already transitioned to another state by the time the task closes.
16. **⑯** Archive content conflict: the same instance already exists in the main archive with different content, so the write was not performed. Handle as follows:
    - Confirm the record as the existing content. If the existing content's hash matches an attempt derived from this original, the job becomes confirmed to have an archived copy of this original. Otherwise, it is unknown archived content: the job is never archived under any decision, and until handled by a human, the study-level comparison treats it as a link different from every decision.
    - If the re-decide flag is set, transition to Pending Receipt.
    - Otherwise, transition to Needs Correction and open a correction task. If the job was following a correction decision, that decision loses effect and the task waits for a human again while displaying the confirmed record.
    - Do not delete the original.
    - If a query (Section 3) confirms unknown content, the classification is identical: the job becomes one that collided with unknown archived content. Because a query is not in-flight, it is held at the next pre-archive check (⑤), and the subsequent human decision ends it as Unarchivable (⑪). A job carrying a withdrawal completes the withdrawal, ends as Withdrawn, and keeps the original (⑰).
17. **⑰** Withdrawn retaining original: a job that a withdrawal decision did not end as Discarded. Jobs whose main archive record was not confirmed "none" when withdrawal succeeded belong here (may have been applied, content from this original, or unknown content). Even if a later query confirms "none", the job remains Withdrawn. The original is deleted only by explicit human discard. Discard deletes only the original; it does not alter the study reflection record or the closure condition of a correction task (confirming the main archive record).

If a version changes (E5) after a correction decision executes and before its effects finish, that correction decision loses effect—even when a job following that decision is in the Dead-Letter Queue. Jobs following that decision are re-decided per the table above, and the correction task waits for a human decision again.

## 3. Study Reflection Record Transitions

The study reflection record holds the set of possible states (none, reflected under some link, withdrawn) based on writes sent by the gateway and confirmed results. For the main archive, possible states are distinguished by content (hash) rather than link, recording the link for each content, because the same instance can have different content under different decisions (attribute coercion). A link is an order (a human-assigned order bundle for group assignment, or no order for release) plus the surviving patient; decision ID is not part of the link. A single possible state is confirmed; two or more is "may have been applied". The FHIR slot also records sent attempts and their conditional versions.

When "none" is possible in the main archive record, another system may first write a different object with the same UID into that empty slot. Before the gateway checks, an external object may exist even if the record shows only "none". Once an archive content conflict response or query observes the object, confirm the record with its actual hash. If that hash matches none of this original's archive attempts, classify it as "unknown archived content" per ⑯ and preserve the original (P-7).

| Event | FHIR (one per study) | Main Archive (one per instance) |
|---|---|---|
| Initiation (pre-archive check) | · | Add outbound content; keep existing possible states. For jobs confirmed present (existence check only), · |
| Initiation (pre-registration check) | Add outbound link or withdrawal | · |
| Immediately before request | Record attempt and conditional version | · |
| Success | Keep only what was sent; remove that attempt and any attempts whose conditional version precedes the version of the succeeded write | Keep only the sent content |
| Failure | Revert to pre-initiation state and remove only that attempt's record | Revert to pre-initiation state |
| Archive content conflict | · | Keep only the existing content (confirmed); if its hash is not from an attempt of this original, record as unknown content |
| Uncertain, in-flight recovery | · | · |
| Query | Keep only current content and attempts whose conditional version equals the current version; remove attempts with earlier conditional versions | If present, keep only the existing content (if not an attempt of this original, unknown content, classified per ⑯). If absent, keep only "none" only when no late-arriving write is possible (for remote archives, ·) |
| Correction conditional write success | Same as Success | Not corrected (v1) |
| Institutional PACS confirmation (human) | · | Keep only the confirmed result; "none" only under the same condition as Query |
| Correction task closed | · | Mark confirmed instances whose link differs from the correction decision as accepted |

A task closes only when neither the FHIR slot nor any main archive slot of that decision has "may have been applied" (05 5.8). The links used in comparison (Section 4) are all links present in possible states. Accepted instances are treated as having the correction decision's link. If FHIR contains "withdrawn", it differs from every automatic decision.

## 4. Worker Decision Order

**Decision (Pending Receipt)**

Jobs with a human-chosen link (order bundle and patient) ignore the header matching keys. Check the following instead of steps 1–6, then proceed to steps 7–8:

- Any order in the bundle cannot be found (cancelled/discontinued) → Quarantined (unknown order)
- Any order in the bundle has a patient that does not resolve to the same surviving patient as the human-chosen patient → Quarantined (patient mismatch)
- Release (no order) links to the surviving patient of the human-chosen patient

All other jobs are evaluated in the following order:

1. Matching key format is invalid → Quarantined (invalid matching key)
2. Two or more accession numbers → Quarantined (multiple orders)
3. No accession number → Quarantined (missing accession number)
4. Order not found (cancelled/discontinued, expired on fresh match) → Quarantined (unknown order)
5. No patient identifier → Quarantined (missing patient identifier)
6. Following A40 merge records still does not reach the same surviving patient → Quarantined (patient mismatch)
7. Caught by study-level comparison (below) → Quarantined (study under correction, study conflict)
8. Record decision audit → Linked. If audit cannot be recorded → Pending Audit

In steps 1–7, any job with an initiation marker goes to Needs Correction instead of Quarantined.

**Study-Level Comparison** (common to Decision, Pre-archive check, and Pre-registration check)

1. When a correction task is open:
   - Jobs following that task's correction decision skip step 2. In Pre-registration check, they undergo only the wait and version checks of step 3.
   - Other jobs are held in Decision and Pre-archive check (study under correction), and wait in Pre-registration check.
2. Every link in the study reflection record (Section 3) and every decision of other decided jobs (Linked, Archiving, Pending Registration, Sending, Registered) must match this decision's link. Unknown archived content differs from every decision until handled by a human. Any mismatch is a study conflict.
3. Checked only in Pre-registration check: wait if any job has a decision in progress (Pending Receipt, Linked, Archiving) or if a batch is Sending. Return jobs with a stale version to Pending Receipt. If decisions still diverge, escalate decided jobs to Needs Correction.

## 5. Pinned Counterexamples and Expected Outcomes

| ID | Source | Sequence | Expected Outcome | Test |
|---|---|---|---|---|
| R-01 | External review pass 2 Y1 (09 §9.14) | Register study S to P1 → change order's patient to P2 → existing job enters Needs Correction and correction task opens → P2 image for the same S arrives | New image is Quarantined (study under correction) and bound to the task. FHIR target stays P1 and the new image does not enter the main archive. If the new image is decided before the existing job is re-decided, it is Quarantined for study conflict | Example `image_for_study_under_correction_is_held`, G3b ③ |
| R-02 | Y2 | Registration request applies on server → response is lost (post-send timeout) | Result audit is Uncertain (not Failure). FHIR record is "may have been applied". Resending under the same decision and succeeding clears it with only one registration. If the order changes to another patient before resend, the job enters Needs Correction and the correction item displays "may have been applied" and the query result (auto-corrects if same patient or A40) | Example `lost_response_is_recorded_as_uncertain`, G3b ③ |
| R-03 | Y3 | Commit registration initiation → commit order change → actual request goes out | The request goes out (already-approved in-flight work). Once the outcome returns, it is re-decided. If the initiation deadline expired, the request is not sent (Failure). No new initiation occurs on the old version after the order change | G3b ③ (between initiation and request) |
| R-04 | Y4 | Record decision audit → commit decision application → audit outbox has not flushed yet | Audit store judgment is "verifying". Once the transition record arrives, it becomes "applied". Absence of a record alone is never judged "not applied" | G3b ⑧ |
| R-05 | AI small model (09 §9.14) | Archive failure sends job to Dead-Letter Queue → order changes → reprocess | The reprocessing transaction sees the version bump and returns the job to Pending Receipt (re-decide). It never returns to Linked under the old version's decision | G3b ③ |
| R-06 | AI small model | Register to P1 → order changes to P2, Needs Correction → human withdraws (or changes target) and that write becomes Uncertain (may arrive late) → order changes again, invalidating that decision → human corrects again to match current FHIR content (P1) | The second correction's write carries a distinct decision ID so it creates a new version, causing the late first correction to fail its version condition—even if the server would otherwise skip identical-content updates. The FHIR record is confirmed only after the second write succeeds. Without a decision ID, the second correction would be skipped as "same content" and the first correction would apply later | G3b ③ |
| R-07 | External review pass 1 X1 (09 §9.13) | After match and archive, in Pending Registration, order changes to another patient | Does not register. Because the initiation marker is set, transitions to Needs Correction | Example `order_moved_to_other_patient_is_not_registered` |
| R-08 | X2 | Crash after writing to main archive and before committing the result | On restart, returns to Linked, records Uncertain, and re-runs pre-archive check to archive. Archived once and registered once | Example `crash_between_archive_and_outbox_is_recovered`, G3b ⑪ |
| R-09 | N-01 (09 §9.13) | Receive A40 (P1→P9) after registration | Re-decides and auto-corrects. Archive step only checks presence in main archive, and FHIR target updates to P9 | Example `merge_after_registration_relinks_without_original` |
| R-10 | V-04 (09 §9.13) | Order changes during audit outage and triggers re-decision | On match, transitions to Pending Audit (not Needs Correction). Re-decides when audit recovers | G3b ⑧ |
| R-11 | AI prior review Z-01 (09 §9.14) | Register to P1 → order changes to P2, Needs Correction → human changes target to P2 | Jobs following the correction decision skip step 2 of comparison, so they are not blocked by main archive/FHIR records (P1). Correction completes and the task closes (no deadlock) | G3b ③ |
| R-12 | Z-03 | Crash during archive (write did not actually occur) → recovery records Uncertain → order changes, Needs Correction → human withdraws | The task does not close until the main archive's Uncertain state is confirmed. The original is not deleted until main archive reflection is confirmed or a human discards it. The acknowledged image survives in at least one place | G3b ⑪ |
| R-13 | Z-04 | Registration initiation → request delayed after reading resource (e.g., process pause) → another write (late prior attempt or external system) applies in the meantime → version conflict | Client does not re-read and overwrite; it terminates with Failure. Retrying starts from pre-registration check. Result API does not change state if job version changed. Because a second gateway process cannot start on the same workflow DB, restart recovery never reverts a live process's request | G3b ⑪ |
| R-14 | Z-05 | Human target-change (P2) write fails repeatedly and enters Dead-Letter Queue | Task does not close (Dead-Letter Queue is not terminal). FHIR record remains P1. Closing a task never alters the FHIR record | G3b ③ |
| R-15 | Z-06 | First registration's response is lost → order changes, Needs Correction → human decides not to register (withdraw) | Withdrawal conditionally creates an `entered-in-error` resource to claim the slot. A late-arriving first registration fails its condition and does not apply. If conditional creation returns an already-existing resource, it is not recorded as Success | G3b ③ |
| R-16 | Z-08 | Registration becomes Uncertain (actually applied as version v1) → human correction write conditioned on v1 also becomes Uncertain → query shows v1 matches first registration | Query retains the correction attempt whose conditional version is v1. FHIR record stays "may have been applied", not missing that the correction attempt could still apply late | G3b ③ |
| R-17 | AI small model (after adding query rule) | Same decision sent twice with the same conditional version → first attempt is Uncertain (may arrive late), second attempt is confirmed Failure → query | Only the second attempt (confirmed Failure) is removed. The first attempt remains, so the record stays "may have been applied" after query. Identifying attempts only by content would erroneously delete the first attempt too | G3b ③ |
| R-18 | Z-09 | Human changes target to P2 and correction finishes (header is P1) → only that order's procedure code changes (version bump) | Re-decision matches using the human-chosen P2 and auto-corrects. No correction task is reopened | G3b ③ |
| R-19 | Z-02 | Image quarantined for patient mismatch is assigned by a human to another patient P5's order (header has temporary ID) | On archive, patient/order attributes are coerced to P5 and original values are recorded in Original Attributes Sequence. If no coercion method is defined, v1 does not write to main archive and routes to review export | G3b ③, ⑤ (interoperability) |
| R-20 | External review pass 3 (09 §9.15) | Job linked to P1 initiates archive → request becomes Uncertain (may arrive late) → order changes to P2, Needs Correction → human changes target to P2 → correction decision initiates archive (coercing to P2) → earlier P1 archive request arrives first | Correction initiation adds P2 content without erasing "may be P1 content". Correction archive receives an archive content conflict. The record is confirmed as P1 content, the correction decision loses effect, and the task waits for a human again showing the confirmed record. When the human decides again, the archive step only checks presence, and upon task closure the instance is marked accepted and handed to the PACS procedure. A state where the record is confirmed as P2 while main archive holds P1 never occurs | G3b ③, model (09 §9.15) |
| R-21 | External review pass 3 | Image with two accession numbers (group case) is Quarantined → human assigns both orders and P1 and registers → one order in the bundle changes under the same patient (version bump) | Re-decision ignores the header's multiple orders and matches against the human-chosen order bundle and patient, auto-correcting rather than entering Needs Correction. The registered ImagingStudy retains accession numbers and procedure codes for both orders even after re-decision. If any order in the bundle changes to another patient or is cancelled, it no longer matches | Example `group_assignment_survives_order_change`, G3b ③ |
| R-22 | Author's model check (09 §9.15 A-5) | Job linked to P1 has Uncertain archive → order changes to P2, Needs Correction → human withdraws → main archive confirmed "none" by query → withdrawal FHIR write becomes Uncertain → order changes again, invalidating withdrawal decision → human withdraws again | Even though the job has nothing in main archive, the FHIR record still has "may have been withdrawn", so the job is bundled into the withdrawal batch to carry FHIR withdrawal again. On success, FHIR record is confirmed, job ends as Discarded, and task closes. Without this rule, the job would simply finish with nothing left to resolve FHIR uncertainty and the task would never close (15 steps) | G3b ③, model (09 §9.15) |
| R-23 | External review pass 4 (09 §9.16) | A different object (different pixel data) with the same SOP Instance UID already exists in main archive → image arrives, auto-match initiates archive → archive content conflict → human reassigns | Because the conflicting hash is not from an attempt of this original, it is unknown archived content. Job enters Needs Correction, and human reassignment ends it as Unarchivable. It does not finish archiving via existence check, does not delete the original, and does not register FHIR pointing to that object. The original is deleted only by explicit human discard | Example `unknown_archived_object_keeps_original`, G3b ⑪, model (09 §9.16) |
| R-24 | External review pass 4 | Image acquired without an order (missing accession number) is Quarantined → human releases to P1 without an order → A40 (P1→P9) arrives later | ImagingStudy is registered to target P1 without accession number or procedure code. Release decision depends only on P1's patient version. A40 bumps P1's patient version and in the same transaction returns the dependent release job (Registered) to Pending Receipt. Re-decision links to P1's surviving patient P9; target updates to P9 without entering Needs Correction. Tracking only order version would fail to re-decide this job after A40 (external review pass 5, 09 §9.17) | Example `release_registers_without_accession`, G3b ③ |
| R-25 | Author's model check (09 §9.16 A-9) | Correction task opens and human reassigns to P1 → job following that decision fails archiving and enters Dead-Letter Queue → order changes to P2 → reprocess | The instant the order changes, the correction decision loses effect and the task waits for a human again. Reprocessing sees the version bump and re-decides; on mismatch it enters Needs Correction. Once the human decides again, the task closes. Excluding Dead-Letter Queue jobs from this check would leave a live decision blocking task closure (15 steps) | G3b ③, model (09 §9.16) |
| R-26 | External review pass 5 (09 §9.17) | Different object with same UID exists in main archive → image archive receives archive content conflict whose response is lost (Uncertain) → query observes that object → correction task opens → human withdraws or reassigns | Query classifies identically to a conflict response: the job collided with unknown archived content. Whether withdrawn or reassigned, it ends as Unarchivable (or Withdrawn if carrying FHIR withdrawal) and the original can be discarded; reassignment never hits the same conflict again. Without query classification, reassignment would re-initiate archiving (P-9, 10 steps) and withdrawal would leave no path to delete the original (12 steps) | G3b ⑪, model (09 §9.17) |
| R-27 | External review pass 5 | First image of study is archived and registered → second image's archive collides with an unknown object of the same UID, opening a correction task → human withdraws | Because the FHIR record is not "none", both jobs are bundled into the withdrawal batch and become Withdrawn. The colliding job keeps its original. That original waits in Withdrawn-retaining-original for explicit human discard, and is deleted when discarded (18 steps) | Example `withdrawn_blocked_image_can_be_discarded`, G3b ⑪, model (09 §9.17) |
| R-28 | Author's model check (09 §9.17 A-10) | Job linked to P1 has Uncertain archive (actually applied) → order changes to P2, Needs Correction → human withdraws → withdrawal succeeds | Because main archive record is not confirmed "none", withdrawal does not end the job as Discarded; it becomes Withdrawn and keeps its original. The task closes after query confirms the main archive record. The original is deleted by explicit human discard—even if the query confirms "none". Without this discard path, there would be no way to delete the original (12 steps) | G3b ⑪, model (09 §9.17) |
| R-29 | Author's model check (09 §9.17 A-11) | Job archive becomes Uncertain → order changes to P2, Needs Correction → different object with same UID enters the empty slot in main archive → human reassigns → query observes that object → pre-archive check | Job is held as unknown archived content and the correction decision loses effect. Task waits for a human again, and human decision ends the job as Unarchivable. If the decision did not lose effect, the task would neither close nor re-decide (12 steps) | G3b ⑪, model (09 §9.17) |

## 6. Safety and Liveness Properties

The small model of the transition table (08 8.6) exhaustively explores a bounded state space to verify the following properties. Audit store judgment (R-04) is outside the model and is verified by the argument in 05 5.8 and G3b ⑧.

| ID | Property |
|---|---|
| P-1 | Automatic processing never newly links a single study to a different surviving patient externally (main archive, FHIR). Sole exception: a request initiated before a correction task opened arrives late during the task, in which case the correction item shows "may have been applied" and a human decides |
| P-2 | Actual FHIR state (none / linked / withdrawn), actual main archive state (none or content hash), and the outcome of any late-arriving gateway request that could apply are each contained in the record's possible states. Sole exception for actual main archive content: an object with the same UID written by another system into a slot where "none" is possible may lie outside the record until observed by the gateway, after which the record is confirmed to that content (Section 3) |
| P-3 | No initiation occurs under an old version after a version bump |
| P-4 | While a correction task is open for a study, only that task's correction decision initiates |
| P-5 | For any job in Linked, Pending Registration, or Registered, its decision version (depended order version and patient version) equals the current version. For any job in Archiving or Sending with a stale version, the re-decide flag is set |
| P-6 (liveness) | Once external outages and order changes stop and a human makes a correction decision (plus institutional PACS confirmation if needed), that decision completes and the correction task closes |
| P-7 | Unless explicitly discarded by a human, every image acknowledged with C-STORE success exists in at least one place: as the original in quarantine storage, or as content derived from that original in the main archive. A different object with the same UID in the main archive does not satisfy this condition |
| P-8 | When a correction task closes, the FHIR study reflection record matches the correction decision's outcome: reflected under that patient for target change/retain (or confirmed "none" if no job registered under that decision), and withdrawn for withdrawal (or confirmed "none" if nothing existed externally) |
| P-9 | A job whose main archive record contains unknown content never initiates archiving under any decision |
| P-10 | Whenever a job that terminated in Withdrawn or Unarchivable still retains an original, a human can explicitly discard that original. This covers these two terminal states that keep originals; any future state with that property must be added to this scope |

Lower bounds on exploration scope and model authorship are specified in 08 8.6. The pre-check in 09 §9.17 (`review/gateway-model`) verified P-1–P-5, P-7–P-10, and part of P-6 (no dead-end states). That model has only a single order and omits order bundles, release, and patient versions; a single model version stands in for the full decision version. The model includes an event where another system writes an object with the same UID to the main archive. P-7 holds under the model assumption that the main archive does not lose or mutate stored instances. The remainder of P-6 (absence of infinite loops) was not checked.

## Scope of Executable Evidence

When reviewing this transition table, inspect both the saved violation traces and the model version that replayed them. The A01 receiver restart rehearsal is a separate observation covering Patient, ACK, and audit. Because the two artifacts have different states and events, P3b acceptance must directly verify the archive, registration, and correction outcomes specified in this table. [Gateway Model Reproduction](../review/gateway-model/README.md) · [A01 Restart Test](../docs/prereg/m2-a01-equivalence.md#receiver-restart-and-replay)
