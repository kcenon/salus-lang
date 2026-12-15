# M1 Unit Conversion Oracle and Prototype Comparison

> **Language**: **English** | [한국어](m1-unit-oracle.ko.md)

To catch cases where both execution engines make the same conversion mistake, G2 uses independently computed expected values. The rehearsal verifies the C++ prototype's `check` and AST interpreter in default mode, and checks shared frontend validation plus MIR and native results with `--engines both`. The cases and expectations below were fixed prior to implementation. The G2 minimum count and breakdown were adopted by `kcenon` on 2026-11-24; the formal oracle and observation edition undergo separate pre-review and freeze. [Verification Strategy](../08-roadmap.md#86-verification-strategy)

## Source of Expected Values

The reference is the case-sensitive definition of UCUM 2.2. The SHA-256 of the source `ucum-essence.xml` is `dfccea1b5dc284245ebae97edd1dc03c45864da4e87df55bc9851797b4fd0b61`. Mass, time, and length use `g`, `s`, and `m` as base units with decimal prefix multipliers. A minute expands to 60 seconds, an hour to 60 minutes, `L` to cubic decimeters, and `%` to `1/100`. The oracle computes these relationships in exact rational arithmetic and does not need network access or the compiler's conversion tables at runtime. [Pinned UCUM definition file](https://github.com/ucum-org/ucum/blob/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml) · [UCUM Specification](https://ucum.org/ucum)

The atomic symbols permitted in the first rehearsal are `1 % ug mg g kg ms s min h mm cm m mL L`. Multiplication `.` and division `/` apply left-to-right, and a leading `/` denotes a reciprocal. Volume is computed as length cubed. Symbols outside this set or unsupported syntax are treated as input errors.

## UCUM Supported Unit Dictionary Generation

A separate M1 generator verifies the SHA-256 and edition of the pinned source XML and emits a JSON numeric dictionary for the 19 case-sensitive notations in the M1 baseline subset. Among these, `1` is the dimensionless identity; the rest are resolved from base units, derived units, and prefixes in the XML. For example, `mL` is computed from prefix `m` and `L → l → dm3`, and `%` from `10*-2`. Scale factors for `Cel` and `[degF]` come from the XML function arguments, and inverse-function constants come from UCUM text §§30 and 43. The generator invokes neither the oracle nor the compiler, and neither consumes this artifact as input. [Generator](../../review/m1-units/generate_dictionary.py) · [Source cross-check](#pre-p1a-ucum-source-cross-check)

`source` in schema 1 records the version, revision date, commit, XML SHA-256, provenance, and license link. `dimension_order` and `base_units` define the order of mass, time, length, temperature and `g`, `s`, `m`, `K`. Each `units` entry contains `code`, four integer exponents `dimension`, and `transform`. Reduced fractions are JSON integer pairs `[numerator, denominator]`. `linear` multiplies input by `scale` to convert to base units, and `affine` additionally adds `offset`. This dictionary is restricted to the supported notations and expansion of their definitions; affine functions cover only `cel(1 K)` and `degf(5 K/9)` from the pinned edition.

Once the official source XML is obtained, generation runs offline. Only the dictionary is written to stdout; byte or edition mismatches exit with code 2 and an error. Offline regressions use a synthetic XML with different multipliers to verify all 19 exponents/scales, both temperature offsets, reproducible output, and input rejection.

```sh
ucum_work=$(mktemp -d)
curl -fsSL https://raw.githubusercontent.com/ucum-org/ucum/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml \
  -o "$ucum_work/ucum-essence.xml"
python3 -IB review/m1-units/generate_dictionary.py "$ucum_work/ucum-essence.xml" > "$ucum_work/salus-units.json"
python3 -IB -m unittest discover -s tests/m1 -p test_ucum_dictionary.py
```

On 2026-11-24, tests were written first on baseline `ab6d948`. An empty stub generator produced 3 assertion failures and 3 JSON parse errors on empty output; after implementation, 6/6 passed. All 19 outputs from the pinned XML were checked against independently computed reduced fractions, dimensions, and transform kinds. Two generation runs produced identical SHA-256 `d2b27e1256b7aaa19e23cf46d6bf08d50fb135a9459b6e6bb97f2a224337d854`. [Offline regression](../../tests/m1/test_ucum_dictionary.py)

The pinned release's license restricts modifying the source or creating derivative works and requires copyright, license, and warranty-disclaimer notices if redistributing the full text. This procedure reads the unmodified source locally and outputs only Salus's supported subset and computed values. The repository stores only the generator and synthetic tests, managing the source XML and generated dictionary as local artifacts. Before including them in a distribution, verify the materials and rights separately. DICOM/HL7 dictionary generators and remaining M1 artifacts are separate. [Pinned release license §§1.3, 2, 3, 12.1](https://github.com/ucum-org/ucum/blob/d060c6d3dfe3b0deb196c190b8024d95385e0b92/LICENSE.md)

## Initially Pre-Registered Cases

| Case Group | Count | Expected Outcome |
|---|---:|---|
| All ordered pairs of atomic symbols | 225 | Converts value `1`. The 49 same-dimension pairs match in value and unit; the 176 cross-dimension pairs emit `E_UNIT`. |
| Valid conversions of compound units and boundaries | 14 | Checks volume vs. cubed length, ratios and percentages, quantity per time, chained division, negative/zero/fractional values, and five-factor conversions. |
| Cross-dimension compound expressions | 6 | Distinguishes area vs. volume, time vs. inverse time, etc. The same rule applies even when the input value is `0`. |
| Prototype precision limit | 2 | The oracle returns exact conversion values for six-factor mass ratios. The prototype rejects two cases with `E_UNIT` where the reduced scale factor's numerator or denominator exceeds 2⁵³. |

In total there are 63 numeric conversions, 182 dimension mismatches, and 2 prototype precision-limit cases. For valid cases, `check` must succeed with no output, and `run` must print one line with the exact fraction rounded to nearest binary64 followed by the target unit (number only when the target unit is `1`). Case inputs were chosen as `0` or signed powers of 2 so value multiplication introduces no extra rounding. For rejected cases, both commands must exit with code 1 before producing output and report `E_UNIT` on the corresponding source line of stderr. [Case list and expected fractions for compound expressions](../../review/m1-units/corpus.json)

## Execution and Interpretation

Use the following commands to check the stored expectations against the rational reference and cast rules without building Salus.

```sh
python3 -IB review/m1-units/rehearse.py --oracle-only
python3 -IB review/m1-units/rehearse.py --oracle-only --pressure-pairs
```

The JSON result labels this scope `oracle-only`. It reports 398 corpus cases or 39 supplemental pressure pairs. An inconsistent expectation or unknown case returns 2. Use `--case` to select a case in the chosen set. The option is incompatible with `--engines` and `--salus`. Engine parity requires a separate run.

Run from the repository root with Python 3.9+. The first command below runs only the oracle and prints `5/18`. The subsequent commands use a C++20 compiler and GNU Make to build the prototype and compare all cases.

```sh
python3 -B review/m1-units/oracle.py 1 g/h mg/s
make -C compiler/prototype
python3 -B review/m1-units/rehearse.py --salus compiler/prototype/build/salus
python3 -IB review/m1-units/rehearse.py --engines both
```

Inputs to the oracle may be integers, decimals, scientific notation, or fractions like `-3/2`. It exits with `0` and the reduced fraction on success, `1` on dimension mismatch, and `2` if the input or output numeric representation cannot be processed. For the rehearsal harness, exit code `0` means all cases passed, `1` means a prototype mismatch, and `2` means comparison could not complete due to binary execution or case/oracle errors. Case IDs and failing stages appear in `failures` in the JSON report. [Oracle](../../review/m1-units/oracle.py) · [Prototype comparator](../../review/m1-units/rehearse.py)

`--engines both` runs MIR and builds/runs a fresh native binary for every convertible case. After comparing both engines' numeric values and unit strings against the oracle, it also checks that exit code, stdout, and stderr match between engines. For rejected cases, `check`, MIR execution, and native build must all emit the same `E_UNIT` diagnostic on source line 3. `engine_passed` counts per-engine oracle passes, and `passed` counts unique cases passing both shared checks and cross-engine comparison. If both engines fail the same case, total failures count as one.

To re-run a single case, specify its ID such as `python3 -B review/m1-units/rehearse.py --case mass-rate`; atomic pairs can be selected with `--case atom:mg:g`. Regression tests for the comparator and oracle run with the command below after building the prototype. [Independent CLI tests](../../tests/m1/test_unit_oracle.py)

```sh
python3 -IB -m unittest discover -s tests/m1 -p 'test_*.py' -v
```

## 2026-11-18 Technical Rehearsal

Comparing 247 cases against the prototype's `check` and `run` found 0 mismatches. Recomputing independently from the UCUM source XML also matched the oracle. The 65 conversions valid under the source definition include the 2 prototype precision-limit cases. A mutated build that scaled liters by 10× caught 6 numeric errors: it printed `1 L` as `0.01 m.m.m` where the oracle expected `0.001 m.m.m`.

In the verification tool, a bug was found and fixed where a misplaced precision-limit marker could mask a compiler error; the tool now verifies that marker against the unit scale factor before running each case. All 16 independent oracle/comparator tests passed on macOS under both Python 3.9 and 3.13. The two engines for formal G2 and independent reviewer sign-off belong to subsequent stages. [CI workflow](../../.github/workflows/prototype-units.yml)

The oracle and comparator were implemented in separate Claude Opus sessions. Four `claude-opus-5-5` runs for implementation and fixes used 96,152 input tokens (26 uncached, 38,373 cache writes, 57,753 cache reads) and 25,683 output tokens. Wall-clock time from first run start to final fix end was about 7 minutes 55 seconds, with individual run durations totaling about 4 minutes 5 seconds.

## 2026-11-19 MIR vs. Native Comparison

`--engines both` was run on macOS arm64 and Ubuntu 24.04 x86-64 userspace. In both environments, all 63 conversions, 182 dimension mismatches, and 2 precision-limit cases met expectations, and outputs and diagnostics matched between both engines. On Ubuntu, x86-64 ELFs ran under Apple Silicon Rosetta.

In regression tests, injecting the same wrong numeric value into both engines was caught by the oracle. Changing only one engine's numeric formatting or shifting a rejection diagnostic's column failed the cross-engine check. If a build reported success without producing an executable, the comparator returned that case ID and exit code 2. [Regression tests](../../tests/m1/test_unit_oracle.py) · [Reproduction commands](../usage.md#reproducing-unit-conversions-and-native-memory-checks)

## Temperature Conversions and Rounding

### Pre-P1a UCUM Source Cross-Check

On 2026-11-24, the XML pinned by M1 was re-fetched from the publisher's `v2.2` tag commit `d060c6d3dfe3b0deb196c190b8024d95385e0b92` and confirmed to match the SHA-256 above. The specification date recorded in the XML and text is 2024-06-17. This M1 baseline edition was used for the §8.11 source cross-check. [Official v2.2 release](https://github.com/ucum-org/ucum/releases/tag/v2.2) · [Pinned XML source](https://raw.githubusercontent.com/ucum-org/ucum/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml)

| Item | UCUM 2.2 Definition and Salus Application |
|---|---|
| `K`, `[degR]` | `K` is a base unit and `[degR]` is a ratio unit equal to `(5/9) K`. In Salus, the difference of two temperature points yields `K` or `[degR]` matching the original interval, and rates of change such as `K/h` and `[degR]/h` are permitted. [§28 Table 2](https://ucum.org/ucum#para-28) · [§43 Table 17](https://ucum.org/ucum#para-43) |
| `Cel`, `[degF]` | The XML marks both codes as special units with a function name and reference unit. By the inverse functions in the text, Celsius `x` is `x + 273.15` K and Fahrenheit `x` is `(x + 459.67) × 5/9` K. The oracle represents these scales and origins as exact rationals, giving exact Fahrenheit-to-Celsius coefficients `5/9` and `−160/9`. Salus permits `as` between temperature points and from points to ratio units, while requiring `Cel::from_absolute` or `DegF::from_absolute` from ratio units to points. Rounding order and static rejections are Salus design choices. [§21·§23](https://ucum.org/ucum#para-21) · [§30 Table 4](https://ucum.org/ucum#para-30) · [§43 Table 17](https://ucum.org/ucum#para-43) · [Salus types and conversions](../03-safety.md#35-unit-types-ucum) |
| Combining special units | §22 restricts general algebraic operations on special units while defining scaling by numeric/dimensionless factors and SI prefixes on Celsius. The Salus prototype's temperature-point syntax is narrower: it accepts standalone `Cel` and `[degF]` and rejects scaled `mCel`, `1.Cel`, and `Cel/1`. `[degRe]` and logarithmic `[pH]` are also unsupported. Support for other special units was not decided in this cross-check. [§22](https://ucum.org/ucum#para-22) · [Temperature point and compound implementation](../../compiler/prototype/units.cpp) |

With `salus check` on baseline `43834d2`, 3 standalone/rate notations were accepted and 5 excluded notations emitted `E_UNIT`. Frontend regressions covering point vs. difference kinds, `as`, explicit constructors, and compound rejections passed 3/3. On macOS arm64, `python3 -IB review/m1-units/rehearse.py --engines both` reproduced all 398 supported `f64` conversions on both MIR and native. Support for other special units, full UCUM conformance, and P1a entry decisions are separate. [Frontend regressions](../../tests/unit/frontend.cpp) · [Salus conversion rounding](../02-syntax.md#23-bindings-and-primitive-types)

When temperature was added, the suite comprised 361 ordered pairs of 19 atoms plus 36 compound and boundary cases. Of the 397 total cases, 87 were valid conversions, 302 dimension mismatches, 3 precision limits, and 5 conversions requiring an explicit absolute-temperature constructor. Valid cases record both the exact mathematical value and the binary64 expectation under the execution rules. Because multiplication and addition round separately, 13 °F in Celsius yields `-10.555555555555557`. Tests also inject a single-rounding executor to verify that the suite fails on it.

```sh
python3 -IB review/m1-units/oracle.py 13 '[degF]' Cel
python3 -IB review/m1-units/rehearse.py --engines both --case fahrenheit-separate-rounding
python3 -IB review/m1-units/rehearse.py --engines both --case ratio-expression-needs-constructor
```

The first command returns the exact mathematical value `-95/9`. The second verifies step-by-step rounding on Fahrenheit input, and the third verifies static rejection when passing a ratio-unit expression to a temperature point via `as`. [Rational oracle](../../review/m1-units/oracle.py) · [Test corpus](../../review/m1-units/corpus.json)

Drafts of the unit definitions/parser and executors were written with Claude Opus (`claude-opus-5-5`). The two calls took 5 minutes 33 seconds and 7 minutes 21 seconds, totaling 4,568,325 input tokens (including 4,388,520 cache reads) and 70,145 output tokens.

## G2 Minimum Cases and Adoption Criteria

On 2026-11-24, `kcenon` adopted a **minimum of 398 distinct cases** per approved target. It consists of all ordered pairs of the 19 baseline atoms at adoption (361 cases) plus 37 designated compound and boundary cases. Re-runs with identical `from`, `to`, `value`, and conversion syntax count as one case; verifying the same case on both engines on a target also counts as one. This count is a minimum corpus to prevent missing directions or dimensions in the supported `f64` unit-conversion subset, not a statistical sample or full UCUM coverage. [Corpus](../../review/m1-units/corpus.json)

| Verdict Direction | Minimum | Scope |
|---|---:|---|
| Finite `f64` conversion | 88 | 71 zero-offset cases (including identity) and 17 origin-shifted cases. Covers atomic conversions, ratios/reciprocals/compounds, temperature-point `as`/`from_absolute`, decimal inputs, and step-by-step rounding. |
| Cross-dimension | 302 | 296 cross-dimension atomic pairs and 6 compound cases. Invalid units are rejected even when the value is `0`. |
| Scale/offset precision rejection | 3 | Covers oversized scale numerators/denominators and temperature-offset denominators. Not a dense probe immediately straddling 2⁵³. |
| Explicit absolute-temperature constructor required | 5 | Attempts direct `as` from `K`, `[degR]`, and compound ratio scales to origin-shifted point units. Valid constructor calls are counted in the 88 valid cases. |

For the 88 passing cases, the formal edition proposes comparing actual pre-formatting binary64 bits from MIR and native on each supported target against independent expectations. The current comparator parses decimal output back into binary64 to check numeric value and unit notation; round-trip exact output for finite non-zero values confirms expected bits, but output alone cannot directly observe internal bit preservation or signed zeros. The 310 static cases are rejected by the frontend and are not execution samples of the two engines. The current harness checks `E_UNIT` and source line across `check`, MIR, and native build and compares diagnostics across engines. In the formal edition, expected rejection reason and source location are pinned per case so wrong rejections are not counted as passes. [Numeric semantics](../02-syntax.md#23-bindings-and-primitive-types) · [Dual-engine comparison scope](../04-dual-execution.md#46-guaranteeing-semantic-equivalence)

Adoption of the count and breakdown is recorded; pre-P2 freeze of targets, inputs, oracle edition, bit-observation method, and expected diagnostics remains. G0 is approved; formal G2 verdict is pending. Oracle coefficients are derived from the pinned UCUM definition and rational arithmetic, never from compiler/dictionary implementations or engine outputs. New cases are re-derived in an independent Sol pre-review. The formal edition fills all 398+ cases and sub-counts on every approved target, with 0 mismatches for both MIR and native against the independent oracle and expected diagnostics. Execution errors, omissions, and out-of-scope moves are never counted as passes and record their reasons. Integer unit conversion lies outside the current `f64` harness; once in comparison scope, tests and minimum counts for exact integer multiplication, overflow, and lossy rejection will be fixed separately. The DICOM HU conversion oracle and case count are handled separately at G3b. [G2/G3b gates](../08-roadmap.md#833-gates)

## 2026-11-24 Common-Error Experiment on Non-Binary Decimal Input

`mass-rate-fractional-rounding` observes `0.1[g/h] as f64[mg/s]`. From UCUM `1 g = 1000 mg` and `1 h = 3600 s`, the scale is `5/18`, the input is mathematically `1/10`, and the exact result is `1/36`. Under Salus execution rules, rounding `1/10` and `5/18` individually to binary64 and rounding their product once gives `0x1.c71c71c71c71dp-6`, differing by 1 ULP from rounding the exact rational `1/36` once (`0x1.c71c71c71c71cp-6`). Previously, all non-temperature valid scale cases used `0` or exact binary powers of 2; this case adds a boundary where input rounding affects scaled conversion. [UCUM 2.2 definition](https://raw.githubusercontent.com/ucum-org/ucum/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml) · [Comparator regression tests](../../tests/m1/test_unit_oracle.py)

On macOS arm64, the standard build printed `0.02777777777777778 mg/s` on both engines and matched the oracle. In an isolated `024c0de` compiler checkout, only the shared scale factor `5/18` was lowered by 1 ULP via `std::nextafter(*scale, 0.0)`. Both MIR and native of the mutant exited 0 with empty stderr and printed `0.027777777777777776 mg/s`, matching each other (confirmed by running the mutant individually). The oracle rejected both as `wrong numeric value`, reporting 1 mismatch and overall exit code 1. When per-engine oracle checks fail, the comparator skips separate cross-engine comparison. This mutation checks one shared-coefficient fault site.

```sh
python3 -IB review/m1-units/oracle.py 0.1 g/h mg/s
python3 -IB review/m1-units/rehearse.py --engines both --case mass-rate-fractional-rounding
mutant_dir=$(mktemp -d)
git archive 024c0de compiler/prototype | tar -x -C "$mutant_dir"
python3 - "$mutant_dir/compiler/prototype/units.cpp" <<'PY'
from pathlib import Path
import sys

source = Path(sys.argv[1])
text = source.read_text()
old = '    return UnitConversion{*scale, *shift};'
assert text.count(old) == 1
source.write_text(text.replace('#include <array>\n', '#include <array>\n#include <cmath>\n').replace(old,
    '    const double mutated = *scale == 5.0 / 18.0 ? std::nextafter(*scale, 0.0) : *scale;\n'
    '    return UnitConversion{mutated, *shift};'))
PY
make -C "$mutant_dir/compiler/prototype" -j2
python3 -IB review/m1-units/rehearse.py --engines both --case mass-rate-fractional-rounding \
  --salus "$mutant_dir/compiler/prototype/build/salus"
```

## Reproduction Scope in the Current Prototype

Running `python3 -IB review/m1-units/rehearse.py --engines both` from the repository root checks all 398 cases—including temperature points, temperature differences, and the 1 non-binary decimal input—against independent expectations. All 398 passed on the standard build on macOS arm64 on 2026-11-24. The input corpus SHA-256 is `7210cb5592c52040c002f0f49a5141b1352c443b78e77956ef82ff07523c12f7`. This count reflects numeric output and diagnostic observation of the prototype. For general projects, `salus verify` runs the project's declared tests across all three engines; mathematical values and rounding rationale for unit conversions use this document's oracle. [Execution and JSON interpretation](../usage.md#reproducing-unit-conversions-and-native-memory-checks)

## Additional Check for Pressure Unit `mm[Hg]`

UCUM 2.2 §44 Table 18 defines `1 m[Hg] = 133.3220 kPa` and permits prefixes on `m[Hg]`. Applying milli and `1 Pa = 1 kg/(m·s²)` yields `1 mm[Hg] = 133.322 kg/(m·s²) = 133322 g/(m·s²)`. The compiler uses this dimension and factorization `133322 = 2 × 7 × 89 × 107`. In compound expressions as well, prime-factor exponents cancel first and only reduced fractions within the existing 53-bit range are rounded once. `mm[Hg]` is a single case-sensitive atom and converts using the already supported `kg/m/s/s` instead of `Pa`. [UCUM 2.2 §44 Table 18](https://ucum.org/ucum#clinical) · [Pinned source XML](https://raw.githubusercontent.com/ucum-org/ucum/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml)

After adding one pressure atom, ordered pairs of baseline notations (including dimensionless `1`) total 20² = 400 cases. Of these, the **39 cases** outside the previous 19² = 361 were run separately; both MIR and native matched reference expectations on all 39 (1 identity conversion for the new atom and 38 bidirectional cross-dimension rejections against the 19 existing atoms). The adopted G2 baseline of 398 cases, the pinned corpus, and the 19-notation dictionary generator are kept unchanged. [Supplemental runner](../../review/m1-units/rehearse.py) · [Adoption criteria](#g2-minimum-cases-and-adoption-criteria)

The pressure scale cannot be verified by identity conversion alone. Separate unit tests check the exact value `133322`, squared scale, reciprocal, and precision rejection on the fourth power. Three-engine parity tests convert `1 mm[Hg]` to `133322 g/m/s/s` and `133.322 kg/m/s/s`, and `66661 kg/m/s/s` to `500 mm[Hg]`, printing both values with their exact target notations. [Unit tests](../../tests/unit/frontend.cpp) · [Three-engine parity](../../tests/g2/test_engine_parity.py)

```sh
python3 -IB review/m1-units/rehearse.py --engines both
python3 -IB review/m1-units/rehearse.py --pressure-pairs --engines both
python3 -IB tests/g2/test_engine_parity.py compiler/prototype/build/salus -k drop_order_contracts_units_and_coordinates
```
