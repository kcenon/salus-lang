# M2 Equivalence Comparison Draft · ADT A01

> **Language**: **English** | [한국어](m2-a01-equivalence.ko.md)

G0 adopted this document's A01 equivalence, normalization, quiescence, independent-expectation, and fault-comparison rules. Subsequent features are pinned separately at their respective stages. [2026-11-24 G0 Delegated Decision](g0-review.md)

The first case in the adopted A01 comparison scope consists of two runs that sequentially process the same synthetic admission messages (ADT A01). The ACKs, final FHIR `Patient` resources, and audit records collected from each run are compared. Comparison rules are tested with hand-crafted observation files, and the same inputs are sent to a local Rust processor and all three Salus engines to compare live observations against per-case expectations. G0 adopted these comparison rules by delegated decision. Once M2 and the Salus MVP are ready, each implementation's collector emits observations in the same format. [Roadmap 8.6](../08-roadmap.md#86-verification-strategy)

## Execution and Interpretation

Run from the repository root with Python 3.9 or later. The two arguments are the JSON observation files collected from the reference run and the candidate run respectively.

```sh
python3 -B review/m2-equivalence/compare.py review/m2-equivalence/examples/reference.json review/m2-equivalence/examples/candidate.json
python3 -IB tests/m2/test_equivalence.py
```

| Exit Code | JSON `status` | Interpretation |
|---|---|---|
| 0 | `equivalent` | All three observation domains normalized under the rules below match. |
| 1 | `different` | `differences` lists the differing domains in `acks`, `patients`, `audit` order. |
| 2 | `incomparable` | Check one of: file format, input match, quiescence condition, or referential integrity. Invalid CLI arguments print help and return exit code 2. |

The report contains only status, domain names, or failure reason codes; inspect actual business values and identifiers in the observation files. Because two implementations can make the same mistake, correctness is also checked against pre-registered expected outputs.

The two provided examples yield `equivalent` even though generated IDs, timestamps, and audit redelivery counts differ. Changing `MSA-1` from `AA` to `AE` in a copy of `candidate.json` and re-comparing produces `acks` in `differences`. Changing `boundary.pending.audit` to `1` in the same copy produces `incomparable` because audit delivery has not finished.

## Reproducing A01 with a Live Processor

Run from the repository root on macOS or Linux with Python 3.9+ and `rustc` on `PATH`. The default command builds a standard-library-only Rust processor in a temporary directory and runs 8 messages including retries and rejections. `--case training-admission` uses the raw message and expectations from the existing single-admission example.

```sh
python3 -IB review/m2-equivalence/rehearse.py
m2_dir=$(mktemp -d)
python3 -IB review/m2-equivalence/rehearse.py --case training-admission --output "$m2_dir/observed.json"
python3 -IB review/m2-equivalence/compare.py review/m2-equivalence/examples/reference.json "$m2_dir/observed.json"
python3 -IB tests/m2/test_rehearsal.py
```

| Case | Injection Order and Expected Outcome |
|---|---|
| `training-admission` | Returns `AA` and the original message ID for one training A01. Leaves 1 `Patient` and 1 registration audit pointing to that `Patient`. |
| `retry-and-rejection` | A byte-identical retry of the first A01 returns the identical ACK. Next, an A01 with only the sending app changed and a debugging A01 with the sending facility changed are each processed with the same original message ID. Missing `PID-3` returns `AE` with `ERR-3` `101`; production processing ID, A08, and unsupported version each return `AR` in turn. There are 8 ACKs, 3 final `Patient` resources, and 3 registration audit records. |

Expected ACKs, `Patient` resources, and audits for both cases live in fixed JSON files in the repository. The collector sends only raw messages to the processor, waits for each message's actual response before sending the next, and closes input after receiving the last ACK. After the processor exits cleanly and output closes, the collector reads the two final sinks to judge quiescence. `equivalent` means the run matched the case's expectations. Even if two runs return the exact same wrong original ID, comparing each against expectations yields `different` and `acks`. [Single-admission expectation](../../review/m2-equivalence/examples/reference.json) · [Retry-and-rejection expectation](../../review/m2-equivalence/examples/retry-and-rejection.json)

To attach another synchronous processor in default pipe mode, pass `--processor /path/to/executable`. The executable receives one argument: the path to an empty observation directory. Stdin and stdout exchange per message the MLLP start byte `0B`, the ER7 raw message with `CR`-terminated segments, and end bytes `1C 0D`. The collector checks ACK routing (sender/receiver) and converts `MSH-7` with UTC offset to UTC. ACKs in these cases consist of `MSH`, `MSA`, and an optional `ERR` segment. [MLLP block format](https://hl7.eu/refactored/transport01mllp.html) · [Repository original ACK handling rules](../05-network-hl7.md)

When input closes, the processor writes the final `Patient` array to `patients.json` and the delivery-order audit array to `audit.json`, then exits. The collector maps synthetic identifiers `TEST-001` through `TEST-004` under `urn:salus:example:patient` to test keys `case-a` through `case-d`. Any other identifier, duplicate patient, or unresolvable reference is `incomparable`. If a rejected registration appears under a test key, it surfaces as a diff against expectations. Passing a new file path to `--output` saves the live observation whether equivalent or different.

Exit codes match the comparator above. On `different`, inspect the reported domain in the saved observation. Under `incomparable`, `rustc_unavailable` points to the build-tool path, `ack_route` to ACK sender/receiver, `processor_timeout` to the whole-case deadline including input close (default 10 s), and `output_exists` to the output path. `--timeout` adjusts the local run deadline.

The rehearsal covers sequential A01s with empty `MSH-18` ASCII raw messages and one synthetic identifier, in-process `Patient` state, and audit delivery. Names are not mapped onto `Patient`. The replay key is `(sending app, sending facility, original message ID)`. Receiving a different raw message under an already accepted key terminates execution without publishing a finalized observation. Rehearsal procedures using TCP and a FHIR R4 server are below. [Rust processor](../../review/m2-equivalence/processor.rs) · [Execution collector](../../review/m2-equivalence/rehearse.py) · [Character-set and correlated ACK test boundary](m3-mvp-hazards.md#a01-character-set-boundary)

## Execution Comparison Between Rust and Salus

Reproduce from the repository root with Python 3.9+, a C++20 compiler, `clang++` supporting LLVM 16+, and `rustc`. `--engine all` runs one scenario against Rust and Salus AST, MIR, and native, each with an isolated store. Specifying `--engine ast`, `mir`, or `native` compares that single run against fixed expectations. Point to a Salus compiler elsewhere with `--salus PATH` or a prebuilt reference executable with `--processor PATH`. Running Salus alone does not require the Rust toolchain.

```sh
make -C compiler/prototype
m2_dir=$(mktemp -d)
python3 -IB review/m2-equivalence/rehearse.py --engine all --case training-admission
python3 -IB review/m2-equivalence/rehearse.py --engine all --output "$m2_dir/captures"
python3 -IB review/m2-equivalence/compare.py "$m2_dir/captures/rust.json" "$m2_dir/captures/native.json"
python3 -IB -m unittest discover -s tests/m2 -p 'test_*.py'
```

When stderr is attached to a terminal, the command prints a single-line training/debugging-only synthetic demo banner after validating arguments; stdout is reserved strictly for the JSON report. No banner is printed when stderr is piped or redirected to a file. [Demo banner tests and scope](m3-mvp-hazards.md#a01-demo-startup-banner)

In the report, `expected` holds comparison results of all four runs against fixed expectations, and `against_rust` holds comparison results between Rust and each Salus engine. Exit code is `0` if all seven comparisons match, `1` if any comparison differs, and `2` if any run's observation is incomplete. If all four engines return the same wrong ACK, all three `against_rust` entries match while `expected` catches the difference. `--output` takes a new file path for a single engine, or a new directory path holding `rust.json`, `ast.json`, `mir.json`, and `native.json` for `--engine all`. [Per-engine verification tests](../../tests/m2/test_salus.py)

Salus parses segments and fields, determines replay status from sender and original ID, and constructs the raw ACK and FHIR `Patient`/audit JSON directly. The Python adapter invokes the same Salus program once per raw message. Lookups and writes are exchanged as key-value pairs; after the processor emits the final ACK and exits cleanly, the adapter commits writes and audit delivery together. If processing fails mid-way, that ACK is not sent. Default pipe mode observes that process's final files. [Salus processor](../../review/m2-equivalence/admission.sal) · [Transport and storage adapter](../../review/m2-equivalence/salus_transport.py) · [Classifier hazard-control traceability](m3-mvp-hazards.md#salus-a01-classifier-traceability)

## Reproducing with TCP and FHIR R4

With `--fhir-base`, the collector opens a loopback MLLP receiver and sends the same synthetic messages over a live TCP connection. The receiver checks `CapabilityStatement.fhirVersion` and uses FHIR R4 `Patient` read, search, and client-assigned-ID `PUT` create/update. Test resources remain on the server; use a dedicated synthetic-data server with no concurrent writers. The base URL must start with `http://127.0.0.1` or `http://[::1]`. [FHIR R4 REST API](https://hl7.org/fhir/R4/http.html)

The commands below start a dedicated HAPI FHIR server with Docker and curl. You can continue straight into the restart exercise and server shutdown in the same terminal; the observation directory remains after stopping the server. If a dedicated server is already running, pass its base URL to `--fhir-base` for the two Python commands. [HAPI FHIR JPA Starter](https://github.com/hapifhir/hapi-fhir-jpaserver-starter)

```sh
make -C compiler/prototype
m2_dir=$(mktemp -d)
m2_hapi=$(docker run --rm -d -p 127.0.0.1::8080 hapiproject/hapi@sha256:0ff86aac4c7bd13a1ee226444a70263bb46ed1c28ef543c30a44f865b80ca04e)
m2_port=$(docker port "$m2_hapi" 8080/tcp | cut -d: -f2)
m2_base="http://127.0.0.1:$m2_port/fhir"
curl -fsS --retry 45 --retry-all-errors --retry-delay 2 --retry-max-time 120 --max-time 5 \
  -H 'Accept: application/fhir+json' "$m2_base/metadata" -o /dev/null
python3 -IB review/m2-equivalence/rehearse.py --engine all --fhir-base "$m2_base" \
  --timeout 30 --case training-admission --output "$m2_dir/admission"
python3 -IB review/m2-equivalence/rehearse.py --engine all --fhir-base "$m2_base" \
  --timeout 30 --case retry-and-rejection --output "$m2_dir/retries"
```

The receiver first records the raw message, planned ACK, `Patient`, and audit in SQLite. After confirming FHIR storage success, it commits the replay receipt and audit record in a single transaction and sends `AA`. If an ACK is lost, it resends the stored ACK for the identical raw message. If the FHIR request fails, it sends a correlated `AR`. For a `PUT` whose response is lost, it retains the patient ID and queries that ID on retry; if the server already holds matching content, it reuses the existing version. Closing input while a `PUT` outcome is still unresolved returns exit code 2 and `not_quiescent`. Server lookup or version-check failure yields `fhir_unavailable`.

The collector searches `Patient` IDs before and after each run, following all pagination links, and reads each full resource via `GET Patient/{id}` for every new ID and every ID previously committed in that journal. Server version and last-updated timestamp are included in the observation. Searches send `Cache-Control: no-cache` so freshly saved `Patient` resources are not hidden by search caching. Audits are compared in receiver delivery order. To use `--processor PATH` in TCP mode, the executable must support `PATH --worker`, reading one raw message and sequence number and outputting that item's ACK and storage requests. [HAPI search cache](https://hapifhir.io/hapi-fhir/docs/server_jpa/configuration.html) · [Reference processor](../../review/m2-equivalence/processor.rs)

`python3 -IB tests/m2/test_network.py` reproduces storage delays, TCP disconnects, HTTP 503, and lost responses immediately after storage followed by retries using a local mock server without Docker. Default TCP rehearsal uses a temporary journal. Receiver recovery tests are reproduced below; formal M2 implementation comparison with shared inputs and independent expectations belongs to follow-up verification. [TCP receiver](../../review/m2-equivalence/tcp_transport.py) · [Fault regression tests](../../tests/m2/test_network.py)

## M2 Local Commit-Start Contention

In the synthetic TCP rehearsal, if `BEGIN IMMEDIATE` in `Journal.finish` fails with SQLite write-lock contention after confirming FHIR content, a correlated `AR` is returned. It is classified this way only when the connection has no active transaction both before and after the attempt. Because the staged intent and remote `Patient` are preserved, when the same request arrives again or the receiver restarts, it re-reads and retries commit. Contention during startup has no caller to receive an ACK, leaving work pending; collecting results while work remains pending yields `not_quiescent`. This `AR` classification is not applied to `BUSY` at `COMMIT`, audit `INSERT` integrity errors, other journal failures, or rollback uncertainty. [SQLite transactions](https://www.sqlite.org/lang_transaction.html) · [M3 audit failure boundary](m3-mvp-hazards.md#a01-local-audit-write-failure-and-recovery)

On Python 3.11+, `sqlite_errorcode` on that statement must equal primary code `SQLITE_BUSY` exactly; missing or other codes are not handled as this `AR`. On Python 3.9 and 3.10 lacking that attribute, it is classified only when the single `OperationalError` argument on that statement is literally `database is locked`. Rehearsal SQLite connections keep the default 5-second lock timeout; only regression tests set `busy_timeout=0` to control the end of read/write contention. If the collector's overall or per-request ACK deadline is shorter than this wait, the sender may observe a timeout before `AR`. This is excluded from 250 ms conformance observations. [Python 3.11 sqlite3 error attributes](https://docs.python.org/3.11/library/sqlite3.html#sqlite3.Error) · [Python connect timeout](https://docs.python.org/3.9/library/sqlite3.html#sqlite3.connect) · [SQLite busy_timeout](https://www.sqlite.org/pragma.html#pragma_busy_timeout)

On 2026-11-24 at baseline `c4088aa`, tests were added first. Across four runs where a separate SQLite write connection held a lock, exiting without an ACK diverged from the new expectation. After the fix, the same stimulus verifies correlated `AR`, restart after unresolved exit, byte-identical `AA` replay, and 1 each of remote `PUT`, receipt, and audit. Contention at `COMMIT` caused by a separate read connection remains exit code 7 without an ACK. On macOS arm64, all 71 M2 tests passed under both Python 3.9.6 / SQLite 3.54.0 and Python 3.13.18 / SQLite 3.54.1. [Write-lock regression](../../tests/m2/test_restart.py#L691) · [Commit-contention regression](../../tests/m2/test_restart.py#L694)

## M1 Simulator Cross-Check

| Tool | Reproduced Scope | Separate Verification |
|---|---|---|
| MLLP sender | `rehearse.py` sends synthetic single-admission and retry-and-rejection raw messages over pipe or TCP. Measures on loopback from send completion through correlated ACK validation; the 250 ms criterion and Linux QEMU measurements are recorded below. Network tests also check fragmented frames, disconnects, and retries. | Real networks, load, field failure drills, response verdicts for A08, A40, and order processing. [Loopback rehearsal](#loopback-technical-rehearsal-and-adopted-criterion) · [Linux measurement](#linux-x86-64-qemu-re-measurement) |
| Modality SCU | Reuses the existing test SCU sending synthetic CT and archive comparison. Existing loopback records against pinned `kcenon/dcmtk-docker` cover 6 bidirectional C-ECHO and 12 C-STORE runs. | G3b interoperability with two or more external implementations; product gateway state and fault boundaries. [DCMTK records and test scope](dicom-network.md#p3b-prototype-results) |
| FHIR mock server | Local HTTP `Patient` store commits current resource and per-version history copies of successful writes under the same lock. Waiting requests do not block other requests from storing. Live `GET Patient/{id}` and `GET Patient/{id}/_history` read content and versions. | Mock history records only actual commits during tests; persistent-server recovery, full FHIR REST conformance, and M4 imaging-transition comparison are separate. [Mock server and tests](../../tests/m2/test_network.py) |

Two tests sent the same synthetic raw message to live Rust and Salus MIR A01 workers using the shared TCP receiver, SQLite, and FHIR client. The first drops only the HTTP response after storing `Patient` version 1: both workers return correlated `AR` ACKs, HTTP re-read shows the expected `Patient` and history version 1, and sending the raw message twice more ends in identical correlated `AA` ACKs with `Patient` content/version 1 and 1 registration audit.

The second holds each worker's A01 create `PUT` body and `If-None-Match: *` before storing while `Patient` and history are empty. Another request sequentially commits differing content at version 1 and version 2 on the same ID, after which the hold is released to check the original `PUT`'s precondition. The response is `412`, leaving current version 2 and history 2 and 1 intact. Both workers emit correlated `AR` ACKs, and closing the receiver terminates unresolved without publishing an observation file. The mock server holds the request while the client awaits a response, ordering steps with synchronization signals rather than clocks. Separately, the shared FHIR client holds an `If-Match: W/"1"` update: without a competing update it commits version 2 with the requested content; if differing content commits version 2 first, it returns `412` and the late request's content never appears in history. This is not interpreted as A01 worker updates or G3b imaging correction results. [FHIR R4 §3.1.0.5](https://hl7.org/fhir/R4/http.html#concurrency) · [RFC 9110 §13.1.2](https://www.rfc-editor.org/rfc/rfc9110.html#name-if-none-match)

Run from the repository root with a C++ build environment and `rustc` on `PATH`. This cross-check referenced existing DCMTK records and performed no new DICOM network traffic.

```sh
python3 -IB tests/m2/test_network.py
```

## Monotonic-Clock ACK Instrumentation

`--ack-deadline-ms N` applies a positive-integer millisecond limit per request in the same MLLP sender. The start point is immediately after the sender writes through the trailing `1C 0D` of the frame and finishes `drain`. The end point is immediately after reading the reply frame through its trailing `1C 0D` and verifying structure, routing, original control ID (`MSH-10` ↔ `MSA-2`), and the case's expected response (`AA`, `AE`, `AR`, and any required `ERR`). The difference is taken with `time.monotonic_ns()`; observations equal to the deadline pass. Even when a read completes late, validation-completion time is checked again. Host time from wait end through frame validation is included. `drain` is the sender-side buffer boundary: send waits count only toward the whole-case deadline, and an already-buffered ACK may be read immediately. This instrumentation does not provide wire-level last-byte timestamps or peer receive timestamps.

`--timeout` remains the whole-case deadline covering connection, sending, final EOF, and processor exit. The per-request deadline resets independently on each request. Both MLLP pipe mode and loopback TCP use the same check path, with `transport` in the result indicating which was used. `ack_timing` is reported only when the entire command exits with code 0. Per-engine `elapsed_ns` arrays follow the case's request order. No success samples are emitted on ACK errors, incomplete runs, or final expectation mismatches. Existing observation JSON omits timing, keeping the comparison schema and expectation files unchanged.

| Live Failure | Result |
|---|---|
| Response wait or validation exceeds deadline | `ack_timeout` |
| Peer closes with EOF without replying | `missing_ack` |
| Truncated final frame at EOF, malformed frame/code, or missing/mismatched required `ERR` | `invalid_ack` |
| Sender/receiver mismatch or original control ID mismatch | `ack_route` or `ack_correlation` |

Reproduce against a dedicated loopback FHIR server as below. The full response must also satisfy the existing 4 expectation checks and 3 Rust comparisons of `--engine all`. [Local mock FHIR and tests](../../tests/m2/test_network.py) · [Delay, missing, and exact-boundary regressions](../../tests/m2/test_rehearsal.py)

```sh
python3 -IB review/m2-equivalence/rehearse.py --engine all --case retry-and-rejection \
  --fhir-base "$m2_base" --timeout 15 --ack-deadline-ms 250
```

### Checking the loopback measurements

`review/m2-equivalence/measure_ack.py --fail-on-error` requires a nonempty list of distinct engines. Selecting all four engines in any order also checks the three Salus results against Rust. Each successful trial must include one TCP ACK for `training-admission` or eight for `retry-and-rejection` per engine. The harness checks integer nanoseconds against the requested deadline before rounding. Missing or inconsistent timing data invalidates the trial.

The G3 Linux job runs `tests/m2/test_g3_evidence_contract.py --check-dir artifacts/g3-linux-x86-64` against the current checkout's output. It checks the revision, both comparisons, the twenty case and repeat pairs, and the summary recalculated from the raw measurements. Without that option the test reads the archived run.

The Linux workflow runs the regression suites and builds `processor.rs` and `admission.sal` on the build runner. The two offline comparisons use the same compiler and workers that the next job downloads onto a fresh runner. The measurement job checks the commit and the SHA-256 manifest from the build job before running the binaries and after measurement even if a trial failed. It flushes pending writes before the series. The retained manifest binds the worker hashes, build metadata and comparison reports. Checking the archived records alone cannot authenticate the executables.

`measure_ack.py` passes `--processor` and `--native-processor` to `rehearse.py`. Omitting either option retains the per-trial build for that engine. Every trial starts a new mock server, each engine opens a fresh journal, and each request launches a worker process. The first invocation on the measurement host counts. There is no warmup, automatic retry or change to the 250 ms limit.

On 2026-12-15 the [single-runner check on `37a3415`](https://github.com/kcenon/salus-lang/actions/runs/49449100840) completed 79/80 trials and retained 328 ACKs. In `retry-and-rejection` repeat 9, Rust request 4 timed out in `frame_wait` at 250.441492 ms. The receiver reached `finish` 67.797 ms after entering `ordinal`. There is no subsequent send marker. The trace cannot identify the precise cause of the stall. The [raw report](../../review/m2-equivalence/evidence/37a3415-linux-x86-64/ack-measure.jsonl), [summary](../../review/m2-equivalence/evidence/37a3415-linux-x86-64/ack-summary.json) and [host records](../../review/m2-equivalence/evidence/37a3415-linux-x86-64/) remain a failing sample. Separating the jobs removes build traffic from this runner. Shared host delays are still possible.

The Linux job records the journal filesystem and, where available, CPU and I/O pressure counters around the series. It enables `--trace-receiver`. The receiver still uses SQLite on disk with `synchronous=FULL`. The raw JSONL contains a `receiver_phases_ns` list per engine in frame order. Adjacent monotonic timestamps delimit ordinal persistence, worker dispatch, journal staging, FHIR checks, attempt persistence, HTTP PUT, journal completion and ACK transmission. Replay and rejection can skip phases. A forced stop can leave only a prefix. The last entry shows where observation stopped and cannot establish the cause of a delay. The sender's 250 ms deadline still includes validation of the entire ACK.

The [two-runner check on `2b11b69`](https://github.com/kcenon/salus-lang/actions/runs/49461584595) completed 80/80 trials and validated all 360 ACKs on Linux x86-64. The maximum was 8.837 ms. The [archived measurements and build records](../../review/m2-equivalence/evidence/2b11b69-linux-x86-64/) describe this synthetic run only. A separate macOS arm64 trial missed the deadline on the first launch of two workers. See the [review](../../review/quality/quality-d41e7d1.md) for the measurement limits.

On the [next two-runner check at `d41e7d1`](https://github.com/kcenon/salus-lang/actions/runs/49465420045), AST timed out on the first training admission at 250.426532 ms. The [failed series](../../review/m2-equivalence/evidence/d41e7d1-linux-x86-64/) retained 79 completed trials and 356 ACK timings. The last event for that frame was `mark_attempt`. A separate runner does not guarantee the deadline.

The measurement job now uses `measure_ack.py --journal-root DIR` to create a fresh private state directory per launch. It prefers a writable ext4 or XFS mount on a separate guest block device if available. The fallback uses the scratch area on a verified ext4 or XFS block device. The build has no compiler debug sections. Device identifiers describe guest topology only.

With `--trace-receiver`, `_locked` marks a successful BEGIN and `_commit` marks the instant **before** COMMIT. Trace writes can add latency while the lock is held. On a timed failure the separate `validated_ack_ns` field retains validated ACK durations through restarts for diagnosis only. A failed four-engine comparison still has no `ack_timing`. Successful CI runs must have a complete ordered trace for each request.

### ACK Deadline-Exceeded Diagnostics

When a per-request deadline is exceeded, exit code 2, `incomparable`, and `ack_timeout` are preserved while appending an `ack_timeout` object with exactly four fields. `request_ordinal` is the 1-based request index across the entire case, continuing seamlessly across receiver restarts. `deadline_ms` is the configured limit, and `elapsed_ns` is the monotonic-clock measurement from right after send `drain` to that boundary. Raw messages, ACKs, patient identifiers, and control IDs are excluded from this object. Under `--engine all`, the object appears inside the timed-out engine's `expected` entry. Whenever this error makes the overall result `incomparable`, no success timing samples or observation files are published.

- `frame_wait` indicates either that the timer waiting for a complete frame expired, or that the event loop finished reading a valid frame after the deadline had already elapsed. The former records when the timer fired to the sender; the latter records when reading the complete frame finished.
- `post_validation` indicates that the frame was read within the deadline, but structural, correlation, and expected-response validation finished after the deadline. Validation finishing exactly at the deadline passes. Both phases include sender event-loop scheduling latency, so this split alone cannot attribute delay solely to remote processing or validation code.
- Whole-case `--timeout` reports `processor_timeout`. Closed connections and malformed frames/responses keep their existing error reasons.

Against the local mock FHIR server, restarting the receiver after the first ACK and holding the second `PUT` pauses the third request (since the second request is a byte-identical retry). Running the command below from the repository root with `rustc` on `PATH` prints the failure report on synthetic input; 1,500 ms is a test setting for reproducing a controlled delay.

```sh
python3 -IB - <<'PY'
import json
import subprocess
import sys

sys.path.insert(0, 'tests/m2')
from test_network import Fixture

fixture = Fixture()
try:
    fixture.pause_put_number = 2
    run = subprocess.run([sys.executable, '-IB', 'review/m2-equivalence/rehearse.py',
                          '--case', 'retry-and-rejection', '--fhir-base', fixture.base,
                          '--restart-after', '1', '--ack-deadline-ms', '1500'],
                         capture_output=True, text=True, timeout=90)
finally:
    fixture.close()
print(run.stdout.strip())
report = json.loads(run.stdout)
assert run.returncode == 2 and report['reason'] == 'ack_timeout'
assert report['ack_timeout']['request_ordinal'] == 3 and report['ack_timeout']['phase'] == 'frame_wait'
PY
```

In the example output, `elapsed_ns` varies per run.

```json
{
  "status": "incomparable",
  "reason": "ack_timeout",
  "ack_timeout": {
    "request_ordinal": 3,
    "phase": "frame_wait",
    "elapsed_ns": 1501141042,
    "deadline_ms": 1500
  }
}
```

This reproduction is a controlled failure checking diagnostic format and request ordering. It did not re-run the prior Linux x86-64 QEMU observation or reclassify its earlier failure. [Monotonic-clock boundary tests](../../tests/m2/test_rehearsal.py) · [TCP restart and no-publish tests](../../tests/m2/test_network.py)

### Loopback Technical Rehearsal and Adopted Criterion

Executed on a macOS 27.2.1 arm64 host with instrumentation applied on top of `38f8a1d`, using Python 3.9.6, Rust 1.90.0, Apple Clang 21.0.0, and the standard Salus build. Fixed cases `training-admission` and `retry-and-rejection` were each run 10 times sequentially, starting a fresh mock FHIR server per case and a fresh temporary journal per engine. Each invocation ran Rust, AST, MIR, and native on 1 or 8 messages respectively. All 360 ACKs were validated within 250 ms, and all 20 runs passed fixed expectations and Rust comparisons. [Raw monotonic-clock samples](../../review/m2-equivalence/evidence/g0-ack-250ms.json) · SHA-256 `cd07184a2721da5c002c6583a75cfee5d37b2f53c9784e71ed08a662a93b7f76`

| Engine | ACK Count | Min ms | Median ms | Max ms |
|---|---:|---:|---:|---:|
| Rust | 90 | 3.973 | 5.900 | 102.273 |
| Salus AST | 90 | 5.083 | 6.690 | 14.304 |
| Salus MIR | 90 | 4.919 | 5.663 | 13.996 |
| Salus Native | 90 | 4.036 | 5.987 | 144.588 |

By user decision on 2026-11-24, **≤ 250 ms per request on the loopback MLLP simulator** was adopted, using the same monotonic-clock interval from right after send `drain` to validation of the complete ACK's correlation and accept/reject response. The slowest validation in this rehearsal was 144.588 ms. Linux x86-64 QEMU re-measurements are recorded below. Latencies under real servers, real networks, concurrent load, and restarts/failures lie outside this measurement's scope; product response-time criteria and G3 judgment remain open.

Reproduce the same 10-repeat loop from the repository root with `rustc` on `PATH`. Each element in the output array is one case report's `ack_timing` tagged with repeat number and case name.

```sh
make -C compiler/prototype
python3 -IB - <<'PY'
import json
import subprocess
import sys

sys.path.insert(0, 'tests/m2')
from test_network import Fixture

rows = []
for repetition in range(1, 11):
    for case in ('training-admission', 'retry-and-rejection'):
        fixture = Fixture()
        try:
            command = [sys.executable, '-IB', 'review/m2-equivalence/rehearse.py',
                       '--engine', 'all', '--case', case, '--fhir-base', fixture.base,
                       '--timeout', '15', '--ack-deadline-ms', '250']
            run = subprocess.run(command, capture_output=True, check=True, timeout=75)
            report = json.loads(run.stdout)
            assert report['status'] == 'equivalent'
            rows.append({'repeat': repetition, 'case': case, **report['ack_timing']})
        finally:
            fixture.close()
print(json.dumps(rows, indent=2))
PY
```

### Linux x86-64 QEMU Re-Measurement

On 2026-11-24, a Git archive of `bce65f1166a91f1d33692e1d0e9dc553b24d6074` was unpacked and run inside an Ubuntu 24.04.5 LTS `linux/amd64` container, checking all 463 tracked archive files against the container. The Apple Virtualization-backed Colima 0.10.3 VM on macOS 27.2.1 arm64 ran Linux `6.8.0-117-generic` aarch64 with 4 vCPUs and 4 GiB RAM, executing x86-64 ELFs via QEMU 7.0.0 user mode with Rosetta disabled. Salus was built with GCC 13.3.0 `-O1` and `-j2`, and the standard runtime with default `-O2`; Clang 18.1.3 handled native linking alongside Rust 1.75.0, Python 3.12.3, and GNU Make 4.3. [Tool/input hashes and ELF check](../../review/m2-equivalence/evidence/bce65f1-linux-x86-64/environment.txt)

During the first build, compiling `repl.cpp` exited with status 139 and Make exited with status 2. Cleaning the failed target's artifact and re-running with the same settings succeeded; this setup failure was not counted among ACK attempts.

As in the macOS rehearsal, `training-admission` (1 request) and `retry-and-rejection` (8 requests) were run 10 times each in that order, with a fresh loopback mock FHIR server and temporary journal per invocation. `--engine all --timeout 15 --ack-deadline-ms 250` ran Rust, AST, MIR, and native in sequence under the adopted **≤ 250 ms** per-request limit. Exit codes and raw comparison reports for all 20 attempts are preserved. [Measurement collector](../../review/m2-equivalence/evidence/bce65f1-linux-x86-64/measure-loopback.py) · [Per-attempt raw data](../../review/m2-equivalence/evidence/bce65f1-linux-x86-64/measure.jsonl) · SHA-256 `a777af210c2ad1a3de494dfeff447781d840206d4f38e4d7b18d18219c3658da`

**19/20 runs completed**, with all **328** collected ACK samples ≤ 250 ms (`training-admission` 10/10, `retry-and-rejection` 9/10). Repeat 5 of `retry-and-rejection` exited with overall status 2 due to Rust `build_failed`. Although all three Salus engines matched fixed expectations in that invocation, the collector does not emit timing samples when overall status is `incomparable`; this attempt was neither replaced nor imputed. No `ack_timeout` occurred in the 20 fixed runs. `build_failed` reports a build-stage failure without detailed compiler-error cause in the report.

| Engine | ACK Samples | Min ms | Median ms | Max ms |
|---|---:|---:|---:|---:|
| Rust | 82 | 24.927 | 27.711 | 81.920 |
| Salus AST | 82 | 57.320 | 61.053 | 99.087 |
| Salus MIR | 82 | 54.313 | 58.609 | 139.359 |
| Salus Native | 82 | 26.428 | 28.977 | 73.189 |

The longest ACK interval among completed invocations was 139.359 ms on MIR in repeat 8 of `training-admission`.

**Separate independent check** · After the 20 fixed runs, both cases were run once more in the same container. All four engines matched on `training-admission`. On `retry-and-rejection`, Rust, AST, and MIR matched fixed expectations while native hit `ack_timeout` for overall exit status 2. This result is a review-console summary and was not merged into the 20-run raw dataset; it shows that consistent compliance with 250 ms cannot be claimed in that emulated environment.

`ack_timeout` occurs along the path waiting for the full ACK frame after send `drain` or checking the deadline upon validation completion. The failure report at that time lacked which request timed out, whether it occurred during frame wait or post-validation, the overrun amount, or internal stage breakdown. The follow-up [deadline-exceeded diagnostics](#ack-deadline-exceeded-diagnostics) record that boundary and request ordinal on new runs. These records are loopback results under emulation with a mock FHIR server; product response-time criteria and G0 entry decisions remain separate.

After finishing the standard build in `/work` prepared with the same environment, run the collector. It preserves one output line even when the underlying command exits non-zero; inspect per-row `exit_code` and `report`.

```sh
make -C compiler/prototype -j2 CXX=g++ CXXFLAGS=-O1
python3 -IB /tmp/measure-loopback.py --repeats 10 > measure.jsonl
```

### 2026-12-10 Linux x86-64 CI Re-Measurement (Issues #12, #21)

On a GitHub Actions `ubuntu-latest` Linux x86-64 runner (`.github/workflows/linux-x86-64-g3.yml`, run `48524009900`, `x86_64`, Linux `7.0.0-1020-azure`, `16365620 KiB` RAM, `Ubuntu clang version 21.1.8`, `rustc 1.100.1`, `Python 3.14.4`), both scenarios and all 4 engines (`rust`, `ast`, `mir`, `native`) were repeatedly measured with per-request instrumentation enabled via `review/m2-equivalence/measure_ack.py --repeats 10 --ack-deadline-ms 250`.

| Scenario | Engine | Attempts | Completed | ACK Overruns (>250 ms) | Build Failures | Aborts | ACK Count | p95 (ms) | Max (ms) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `training-admission` | Rust | 10 | 10 | 0 | 0 | 0 | 10 | 9.822 | 9.822 |
| `training-admission` | Salus AST | 10 | 10 | 0 | 0 | 0 | 10 | 10.041 | 10.041 |
| `training-admission` | Salus MIR | 10 | 10 | 0 | 0 | 0 | 10 | 9.753 | 9.753 |
| `training-admission` | Salus Native | 10 | 10 | 0 | 0 | 0 | 10 | 7.645 | 7.645 |
| `retry-and-rejection` | Rust | 10 | 10 | 0 | 0 | 0 | 80 | 8.291 | 8.684 |
| `retry-and-rejection` | Salus AST | 10 | 10 | 0 | 0 | 0 | 80 | 9.242 | 9.608 |
| `retry-and-rejection` | Salus MIR | 10 | 10 | 0 | 0 | 0 | 80 | 9.060 | 9.252 |
| `retry-and-rejection` | Salus Native | 10 | 10 | 0 | 0 | 0 | 80 | 6.615 | 6.791 |

- **Totals**: 80 attempts, 80 completed, `0` ACK overruns (>250 ms), `0` build failures, `0` aborts, `360` total ACKs collected.
- **Root cause of initial QEMU overrun**: `ack_timeout` did not reproduce across 10 repeats on native Linux x86-64 (360 ACKs total); it is explicitly recorded that the cause of the single overrun under `bce65f1` QEMU remains unconfirmed due to the absence of phase-level logging at that time.
- **Rust vs. Salus comparison (`#21`)**: Both `training-admission` and `retry-and-rejection` are `equivalent` (`0` differences) for AST, MIR, and native against both independent expectations and the Rust reference, with all `tests/m2/` tests passing (including `test_restart.py` across all 4 kill points).
- **Raw artifacts**: [env.txt](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/env.txt) · [ack-summary.json](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/ack-summary.json) · [ack-measure.jsonl](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/ack-measure.jsonl) · [a01-training-admission.json](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/a01-training-admission.json) · [a01-retry-and-rejection.json](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/a01-retry-and-rejection.json) · Contract test: `python3 -IB tests/m2/test_g3_evidence_contract.py -v`.

## Receiver Restart and Replay

Run the retry-and-rejection scenario twice against the dedicated synthetic-data HAPI server started above. `--restart-after 1` sends `SIGKILL` to the receiver immediately after the first ACK while keeping the TCP connection open, then continues from the second message in a new process. Valid values range from `1` through the scenario's message count; killing after the final ACK makes the new receiver collect final state with no further input.

```sh
m2_state="$m2_dir/state"
python3 -IB review/m2-equivalence/rehearse.py --engine all --fhir-base "$m2_base" \
  --state-dir "$m2_state" --restart-after 1 --timeout 40 --output "$m2_dir/first-run"
python3 -IB review/m2-equivalence/rehearse.py --engine all --fhir-base "$m2_base" \
  --state-dir "$m2_state" --restart-after 8 --timeout 40 --output "$m2_dir/replayed"
python3 -IB review/m2-equivalence/compare.py "$m2_dir/first-run/rust.json" "$m2_dir/replayed/rust.json"
```

The second run sends the same 8 raw messages from the beginning. The ACKs for the four previously accepted requests (including duplicate replay), the 3 `Patient` resources, and the 3 registration audits all match between both observations. Each engine uses `$m2_state/<scenario>/<engine>.sqlite3`; omitting `--state-dir` keeps the journal only for a single command. Because the journal stores raw messages and ACKs verbatim, reproduce only with synthetic input. A new state directory starts a separate experiment. If a differing raw message arrives under an already reserved sender and control ID, that TCP connection is closed and the original request is preserved.

On startup, the receiver checks the FHIR server and finishes any stored unfinished requests in order before accepting TCP connections. It persists the candidate resource ID to disk immediately before the first `PUT`; on restart, if the `Patient` at that ID matches the requested content, it reuses the existing version. Receipt, audit, `Patient` ownership record, and removal of the unfinished intent commit together in one SQLite transaction. If FHIR remains unavailable, unfinished requests remain pending until the next restart. [Journal implementation](../../review/m2-equivalence/a01_journal.py) · [SQLite atomic commit](https://www.sqlite.org/atomiccommit.html)

| Forced Kill Point | Outcome Verified After Restart |
|---|---|
| After staging request, during first FHIR lookup | Stores `Patient` once under the original ID before the sender retries. |
| After FHIR store, before HTTP response | Re-reads the server and commits receipt and audit against the existing version. |
| Immediately before SQLite `COMMIT` of receipt and audit | Atomically recovers the unfinished state and commits 1 audit record. |
| After local `COMMIT`, before TCP ACK | Replays the already committed ACK byte-for-byte for the identical raw message. |

`python3 -IB tests/m2/test_restart.py` reproduces these four points against the local mock server. To run the same checks including live HAPI `Patient/{id}/_history` reads, use the command below. Under public exit code 2, `journal_in_use` means another receiver is running on the same journal, `journal_mismatch` means journal-bound parameters such as server URL or engine changed, `journal_invalid` means the journal cannot be read or committed, and `fhir_state_mismatch` means a previously observed `Patient` vanished from the server. [Restart regression tests](../../tests/m2/test_restart.py)

```sh
python3 -IB tests/m2/test_restart.py --fhir-base "$m2_base"
docker stop "$m2_hapi"
```

These tests restart the receiver process while keeping the same FHIR database and local journal intact. Host power loss, disk loss, and disaster recovery of the FHIR database itself are separate verification targets.

## Observation File

| Top-Level Field | Collected Value |
|---|---|
| `format`, `scenario` | Format is `m2-a01-v1`. Both runs use the same scenario name. |
| `inputs` | Array of raw message strings injected in the same order. Must contain at least one message, none empty; delimiters and segment terminators are also compared. |
| `boundary` | Collected when `input_closed` is `true` and `in_flight` plus `pending.work`, `pending.fhir`, and `pending.audit` are all integer `0`. |
| `acks` | Array of ACKs in send order. Each entry maps observed field names to values. Original ACKs in this draft must include `MSH-7`, `MSH-10`, `MSA-1` (`AA`, `AE`, `AR`), and `MSA-2`. |
| `patients` | Object mapping pre-agreed test patient keys to actual `Patient` resources. Both collectors use the same test keys, and resource IDs must be distinct within a run. |
| `audit` | Array of audits in delivery order. Each entry consists of `record_id`, `recorded_at`, and `body` (object), which may carry event type, subject, and outcome. |

Files are UTF-8 JSON. Duplicate JSON keys, non-finite numbers, and numeric representations that the processor cannot parse accurately are `incomparable`. The top-level fields, quiescence fields, and audit-entry fields above are fixed. Additional fields in ACKs, `Patient` bodies, and audit bodies are compared. Object key order does not matter; array order, field presence, strings, booleans, and numeric values are preserved. Collectors record generated timestamps in this format's UTC string (`YYYY-MM-DDTHH:MM:SS[.fractional]Z`, 1–6 fractional digits). Raw messages in `inputs` are preserved verbatim.

## Normalization Rules

1. **ACK**: `MSH-7` creation timestamp is format-checked while allowing value differences. Outbound message ID `MSH-10` is canonicalized by first appearance to preserve any ID-reuse pattern. `MSA-1` response code and `MSA-2` echoed original message ID are compared verbatim.
2. **Patient**: Top-level `id` is mapped to the test patient key. Generated fields `meta.versionId` and `meta.lastUpdated` preserve presence while allowing value differences. `meta.security`, `meta.profile`, `meta.tag`, and business dates/identifiers are compared verbatim. [FHIR R4 Resource Metadata](https://hl7.org/fhir/R4/resource.html#Meta)
3. Local `Patient/<id>` values in `reference` fields of `Patient` and audit bodies resolve to that run's test patient key. Unregistered IDs or local versioned references are `incomparable`. Other reference kinds and plain strings are compared verbatim.
4. **Audit**: Within one run, identical records redelivered with the same `record_id` are counted once; differing timestamp or body under the same ID is `incomparable`. Distinct record count and first-delivery order are preserved, while differences in generated record IDs and timestamps across runs are allowed.

This draft covers sequential A01 inputs and final quiescent state. Rules for A08, A40, and injecting events at imaging-gateway intake, request, and result boundaries are extended in their respective scenario pre-registrations. [Two observation files](../../review/m2-equivalence/examples/) · [Independent CLI tests](../../tests/m2/test_equivalence.py)

## 2026-11-18 Technical Rehearsal

On macOS, 17 independent CLI tests passed. Even when two runs assigned the same resource ID to different patients, audit records were checked against the actual test patient they referenced. Changing only an ACK in the example produced exit code 1 and `acks`, and leaving 1 undelivered audit produced exit code 2 and `not_quiescent`. Synthetic files were used at that time; live M2/Salus comparison and current G0 review procedures are recorded above.

Two Claude Opus (`claude-opus-5-5`) runs used for implementation and fixes recorded 70,022 input tokens (14 uncached, 29,229 cache writes, 40,779 cache reads) and 19,557 output tokens. Total Opus runtime was 2 minutes 53 seconds, and wall-clock time from first run start through verification to end of the fix run was about 6 minutes 41 seconds.

## 2026-11-19 Live Processor Rehearsal

On macOS arm64 (Rust 1.88, Python 3.9) and Ubuntu 24.04 x86-64 (Rosetta, Rust 1.75, Python 3.12), 17 observation-file comparison tests and 12 live-process tests each passed, and saved observations matched across both environments per scenario. Public commands verified retries and sender disambiguation, empty sinks after rejections, invalid original IDs and audit references, incomplete frames, and pre/post-ACK timeouts. [Live processor regression tests](../../tests/m2/test_rehearsal.py)

One Claude Opus (`claude-opus-5-5`) run drafting the Rust processor took 1 minute 46 seconds, with 22,868 input tokens (6 uncached, 13,056 cache writes, 9,806 cache reads) and 11,512 output tokens. During integration, an `MSH` field-position error on the first frame was reproduced and fixed; collector authoring and verification time were not tallied separately.

## 2026-11-19 Salus Processor Differential Rehearsal

On macOS arm64 and Ubuntu 24.04 x86-64 (Rosetta), 36 M2 regression tests passed on each platform. Single admission (1 message) and retry-and-rejection (8 messages) were sent to Rust and all three Salus engines; for each scenario, all 4 fixed-expectation checks and 3 Rust-reference checks matched. Eight pairs of observation files collected per engine across both OSes also matched under the same rules. A draft `AR` on a completely missing `PID` segment was reproduced and fixed to `AE` with `ERR` code `101`, and registration of identifiers absent from expectation files was verified from raw messages. [Salus processor and regression tests](../../tests/m2/test_salus.py)

In a test where all four engines returned the same wrong original message ID, all three pairwise engine comparisons matched while all four expectation checks failed on `acks`. Standard input preserved `CR`, `LF`, and trailing-newline presence, and invalid UTF-8 stopped at the read site while freeing already-created resources. Native allocation counts were checked across 20 repeats each of normal exit and panic. [Input and native lifetime tests](../../tests/g2/test_engines.py)

In isolated working directories, Claude Opus (`claude-opus-5-5`) drafted the compiler frontend/MIR, LLVM/native runtime, and Salus processor respectively. Wall-clock time from first start to last finish across the three calls was 2 minutes 22 seconds (sum of individual runtimes 6 minutes 48 seconds), recording 1,024,874 input tokens (42 uncached, 163,597 cache writes, 861,235 cache reads) and 37,814 output tokens across those three Opus calls.

## 2026-11-19 TCP and HAPI FHIR Technical Rehearsal

HAPI FHIR JPA Starter 8.12.0 (image `v8.12.0-2`, FHIR 4.0.1) ran as a dedicated local server. On macOS arm64 and Ubuntu 24.04 x86-64 (Rosetta), both scenarios were injected into Rust and all three Salus engines; for each environment and scenario, all 4 fixed-expectation checks and 3 Rust-reference checks matched, and 8 cross-OS observation pairs matched as well. On the first run, HAPI reused a pre-save search result so audit `Patient` references failed to resolve; refreshing the search cache and re-reading each ID verified 1 `Patient` in `training-admission` and 3 in `retry-and-rejection`.

In front of Rust and native Salus, a local HTTP proxy reproduced 503, lost HTTP response immediately after HAPI storage, and TCP sender disconnect while delaying the HAPI response. After replay in all six cases, HAPI's `Patient/{id}/_history` held 1 version and the receiver held 1 registration audit. In a separate regression, mutating only `active` on final `GET` kept all four engines matching each other while all four expectation checks reported `patients` differences. [Reproduction procedure](#reproducing-with-tcp-and-fhir-r4)

Claude Opus (`claude-opus-5-5`) drafted the single-message Rust worker and FHIR HTTP client respectively in 1 minute 55 seconds and 1 minute 45 seconds, measuring 69,155 input tokens (12 uncached, 42,090 cache writes, 27,053 cache reads) and 24,289 output tokens across those two unit tasks.

## 2026-11-19 Receiver Restart Verification

Using HAPI FHIR 8.12.0 (R4 4.0.1) on macOS arm64 and Ubuntu 24.04 x86-64 (Rosetta), the receiver process was killed for Rust and Salus AST, MIR, and native at four points: during initial FHIR lookup, after FHIR store before response, immediately before SQLite `COMMIT`, and after local `COMMIT` before ACK. Across 16 kills per OS, restart verified `Patient` and audit without further sender input; re-sending the identical raw message returned the planned ACK byte-for-byte with 1 `Patient` version in HAPI history and 1 audit record. [Forced-kill tests and commands](#receiver-restart-and-replay)

Running both `training-admission` and `retry-and-rejection` twice with the same journal via the public command matched all 16 cross-OS observation pairs; the second run reused acceptance receipts and audits while preserving `Patient` versions. Separate tests verified that failing an audit write rolls back the receipt as well, encountering a differing `Patient` after a lost response prevents overwriting, and a vanished `Patient` referenced by an existing receipt is detected before accepting TCP connections. [Restart regression tests](../../tests/m2/test_restart.py)

Claude Opus (`claude-opus-5-5`) drafted the SQLite journal and forced-kill tests respectively in 2 minutes 39 seconds and 4 minutes 2 seconds, measuring 116,673 input tokens (14 uncached, 58,561 cache writes, 58,098 cache reads) and 41,586 output tokens.

## Reading Results in Follow-Up Sessions

Routine regressions are checked via the `m2-live`, `m2-salus`, `m2-network`, and `m2-restart` stages of `python3 -IB tools/verify.py --full --json`. When capturing fresh observations against a live HAPI FHIR server, record `--fhir-base` and the server version as above. The 8 public inputs, fixed ACK/`Patient`/audit expectations, and restart points preserve the rehearsal conditions from that run. [Full regression and exit codes](../usage.md#verify-everything-at-once)
