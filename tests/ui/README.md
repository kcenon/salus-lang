# P1a Static Diagnostic Freeze Baseline

> **Language**: **English** | [한국어](README.ko.md)

Before entering P1a, we freeze a minimal set of ownership, unit, PHI, and coordinate-frame violation cases. On 2026-11-24, four cases were selected from the existing diagnostic catalog of prototype revision `4b227a9b4ae08bdeb69c522213cf9428f965e97f`. The [freeze manifest](p1a-baseline.json) records the SHA-256 of each input's UTF-8 bytes and of its exact stderr snapshot before path substitution. The original source files and expected outputs are owned by the catalog. [P1a Exit Criteria](../../docs/08-roadmap.md#831-track-l-phases) · [Test Set Freeze](../../docs/08-roadmap.md#833-gates) · [Diagnostics Catalog](../prototype/test_diagnostics_catalog.py)

| Case | Diagnostic and Location Derived from Source & Spec | Passing Fix Example |
|---|---|---|
| `E_UNIT-different-dimension` | Adding mass `mg` and time `s` mixes incompatible dimensions. Expect `E_UNIT` at 3:17, the start of operator `+`. | To add a mass corresponding to elapsed time, use an explicit synthetic rate such as `1.0[mg] + (2.0[s] * 3.0[mg/s])`. The actual rate must be determined separately for the domain problem. |
| `E_SPACE-distance-frames` | Passing an RAS point `b` to the distance method of an LPS receiver. Expect `E_SPACE` at 3:134, the start of the mismatched-frame argument. | Transform the source RAS point into LPS, e.g. `a.distance(Affine::<Ras,Lps>::flip_xy() * b)`. |
| `E_PHI-println` | Passing a `Phi<str>` holding a synthetic identifier to plaintext output. Expect `E_PHI` at 3:41, the start of the blocked argument `id`. | To report status only, exclude the protected value from output: `io::println("received")`. |
| `E_MOVE-use-after-move` | Two calls to `take(g)`, which consumes its value. Expect `E_MOVE` at 4:53, the start of argument `g` in the second call. | If two items must be processed, pass a newly owned `G { label: "b" }` to the second call. Do not reuse a moved value. |

Diagnostic IDs are determined by the violated rule, and locations are 1-based line and column counts of the selected token in the source. Because the prototype CLI reports only the start location, end locations are not frozen. Fix examples are derived from calculation intent, coordinate transform direction, protection boundaries, or ownership rules. The prototype's actual English diagnostic text is compared against separate snapshots in the existing catalog. The current move diagnostic reports the moved variable name, while this table provides the fix example. [Diagnostic IDs and Implementation Scope](../../spec/diagnostics.md)

```sh
python3 -IB tests/prototype/test_diagnostics_catalog.py DiagnosticsCatalog.test_p1a_ui_baseline
shasum -a 256 tests/ui/p1a-baseline.json
```

On macOS arm64, the commands above verified that all four original cases exit `salus check` with code 1, empty stdout, and exact stderr, and that all four fixed versions exit with code 0 and no output. The default prototype test suite also runs the same method. The comparator writes only temporary files and never regenerates snapshots. Modifying either an input literal or an expected message in a separate temporary copy detected both hash mismatches. The manifest SHA-256 is `bc265908d82ee29052ffd058882a3bef1c3ceb938d5a3beb1514d0fc0333242d`.

`E_BORROW`/`E_LIFETIME`, the effects of `Phi::map`, Voxel coordinates, and the second-phase borrow examples in the docs are expectations for separate phases. At the time of the freeze, `p0-integer-unit.sal` produced a syntax error on `i32[ms]` (its current diagnostic is listed in the table below). There is also a separate catalog case where a mismatched transform direction erroneously suggests a self-frame transform. None of these observations are counted toward fulfilling the four controls above. [Doc Diagnostic Markers](../../tools/doccheck/README.md) · [Scope of the Small Semantics Model](../../review/p1a-semantics/README.md) · [Prototype Scope and Technical Anomalies](../../spec/p0-hazards.md#reading-verification-ids)

In a separate pre-review, `kcenon` verified each expected rule, location, and fix, and recorded the revision and hash of the pre-P1a minimal set in the approval log. Any subsequent change to inputs or snapshots must verify the diff and rationale and record a new revision under the same procedure. In the 2026-11-24 delegated decision, the revision and hashes of this manifest and catalog were frozen and P1a entry was approved. [Freeze and P1a Entry Decision](../../docs/prereg/p1a-entry.md)

`p0-forbidden-unit.sal` is registered in the HZ-P0-10 execution verification. It rejects `cc` at **line 5, column 18** with `E_UNIT` and suggests `mL`. Path, line/column, and guidance are matched verbatim. [Hazard Control Verification](../../spec/p0-hazards.md#reading-verification-ids)

## P0 Hazard Control Sources Registered After the Freeze

Separate from the four-case freeze manifest above, the P0 hazard control execution verifier (`tools/verify.py --hazard ID`) reads sources from this directory. As of prototype `f8a1582` on 2026-11-26, the first diagnostic emitted by `salus check` for each file is listed below. The scope of judgment for each control is defined in the [P0 Hazard Registry](../../spec/p0-hazards.md).

| Source | Hazard Control | Diagnostic |
|---|---|---|
| `p0-unused-result.sal` | HZ-P0-09 | 6:5 `E_TYPE` unhandled `Result` |
| `p0-unused-owned-future.sal` | HZ-P0-09 | 4:5 `E_TYPE` unawaited owned future |
| `p0-unused-async-call.sal` | HZ-P0-09 | 6:5 `E_TYPE` unawaited async call |
| `p0-forbidden-unit.sal` | HZ-P0-10 | 5:18 `E_UNIT` forbidden abbreviation `cc`, suggests `mL` |
| `p0-range-of.sal` | HZ-P0-11 | 3:46 `E_TYPE` constant outside range `0..350` |
| `p0-f32-range-of.sal` | HZ-P0-11 | 3:32 `E_TYPE` `f32` constant outside range `0..=100` |
| `p0-integer-unit.sal` | HZ-P0-12 | 5:13 `E_UNIT` integer unit conversion that may lose remainder |
