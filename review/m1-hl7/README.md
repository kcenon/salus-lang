# M1 HL7 v2 Terminology Dictionary

> **Language**: **English** | [한국어](README.ko.md)

Extracts 35 table entries for Salus to cross-check from 9 English CodeSystem JSON originals in [HL7 Terminology 7.5.0](https://terminology.hl7.org/7.5.0/en/index.html). Verifies per-input SHA-256, canonical system URI, and the CodeSystem's own version `3.0.0`. The THO release number is distinct from the HL7 v2 message version in MSH-12. Structures, messages, and events in this dictionary represent per-table vocabulary; message-combination conformance and interface acceptance conditions are separate. [Generator and source hashes](generate_dictionary.py) · [Version and ACK boundaries in HL7 design](../../docs/05-network-hl7.md#52-hl7-v2)

| Table | Purpose | Selected Codes |
|---|---|---|
| 0003 | MSH-9.2 event | A01, A08, A40, O01, O23 |
| 0076 | MSH-9.1 message type | ACK, ADT, OMI, ORM |
| 0354 | MSH-9.3 message structure | ACK, ADT_A01, ADT_A39, OMI_O23, ORM_O01 |
| 0008 | MSA-1 ACK result | AA, AE, AR, CA, CE, CR |
| 0155 | MSH-15/16 ACK conditions | AL, ER, NE, SU |
| 0357 | ERR-3 code | 101 (required field missing) |
| 0119 | ORC-1 order control | NW, XO, CA, DC |
| 0104 | MSH-12 message version | 2.3.1, 2.4, 2.5.1 |
| 0211 | MSH-18 character set | ASCII, KS X 1001, UNICODE UTF-8 |

ADT A01 and A08 use the `ADT_A01` structure, and A40 uses `ADT_A39`. `ORM^O01` is retained for checking legacy order interfaces, and `OMI^O23` for checking radiology order design. In the source, `O01` and `ORM_O01` have status `deprecated`. `ORM` in table 0076 has status `active` and publication comment `4 - Deprecated`. The dictionary preserves the distinction between status and publication comment verbatim. [Events 0003](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0003.html) · [Message types 0076](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0076.html) · [Structures 0354](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0354.html)

AA, AE, and AR are used for original acknowledgments and enhanced application acknowledgments. CA, CE, and CR are enhanced accept acknowledgment codes. Even for the same code `CA`, table 0008 means accept acknowledgment while table 0119 means cancel order request, so both entries are kept separately. Including condition codes and character set names allows subsequent corpora to cross-check vocabulary. Actual enhanced acknowledgment timing, character encoding/decoding, and runtime policies for orders and patient merges are separate test targets. [ACK 0008](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0008.html) · [Conditions 0155](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0155.html) · [Orders 0119](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0119.html) · [Character sets 0211](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0211.html)

## Reproduction

```sh
tho_work=$(mktemp -d)
for table in 0003 0008 0076 0104 0119 0155 0211 0354 0357; do
  curl -fsSL "https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-$table.json" -o "$tho_work/CodeSystem-v2-$table.json" || exit 1
done
python3 -IB review/m1-hl7/generate_dictionary.py "$tho_work" > "$tho_work/salus-hl7.json"
SALUS_HL7_THO_DIR="$tho_work" python3 -IB -m unittest discover -s tests/m1 -p test_hl7_dictionary.py
```

In schema 1, `tables` is keyed by the four-digit table number. Each table's `source` holds the source URL, canonical URI, version, and SHA-256, and `concepts` holds code, display, status, and the two source comments when present. The output is tagged with `kind: salus_m1_derived_vocabulary`. Offline generation reads files and writes only JSON to stdout, exiting with code 2 and an error if a source or version differs.

On 2026-11-24 on baseline `c8e63b2`, four tests written against synthetic sources produced 2 assertion failures and 2 output parse errors on an empty generator, and passed after implementation. Against the official sources, we cross-checked 10 request rows, 10 normalized ACK rows, and 1 ERR-3 row from the three existing M2 synthetic snapshots—including duplicate retransmissions and rejected inputs. For example, 2.4 is in the version table, though M2 rejects that input. Default output and macOS `LC_ALL=en_IE.ISO8859-1` output produced identical JSON using Unicode escapes, matching SHA-256 `998f91ccc54d82ead99639b7be1805fce9091863a2cb4f0c7e397530383fbcee`. Default CI runs the synthetic tests without the official sources. [Tests](../../tests/m1/test_hl7_dictionary.py) · [M2 synthetic snapshots](../m2-equivalence/examples)

The THO 7.5.0 notice applies CC0 to HL7-authored terminology content, while third-party content and the full HL7 v2 messaging specification have separate terms. Redistributed derivatives must be distinguished from HL7 originals and must not claim HL7 endorsement or approval. This work keeps source and generated files local, storing only the generator and self-tests in the repository. The raw corpus is documented below. Per-version schemas and remaining M1 deliverables are separate. [THO 7.5.0 license](https://terminology.hl7.org/7.5.0/en/license.html)

## Synthetic Raw HL7 Corpus

All [raw files](corpus/) are synthetic data. Each segment terminates with a single CR (`0D`) and contains no LF, BOM, or MLLP framing bytes. Raw bytes are pinned by per-file SHA-256 with Git line-ending conversion disabled. Separately recorded expected fields for 6 requests and 5 ACKs are read from the raw bytes and cross-checked. [Raw hash list](corpus/SHA256SUMS) · [Pinned expectations and tests](../../tests/m1/test_hl7_corpus.py)

| Request | Structure · Version | Encoding and What Is Verified | Paired Response |
|---|---|---|---|
| [A01 original](corpus/a01-original.hl7) | `ADT^A01^ADT_A01`, 2.5.1 | MSH-18 omitted, raw ASCII bytes. Identical to existing M2 registration input. | original AA |
| [A01 missing PID-3](corpus/a01-missing-id.hl7) | `ADT^A01^ADT_A01`, 2.5.1 | MSH-18 omitted, raw ASCII bytes. Identical to existing M2 rejection input. | original AE with ERR-3 101, ERR-4 E |
| [A08 update](corpus/a08-enhanced-utf8.hl7) | `ADT^A08^ADT_A01`, 2.5.1 | `UNICODE UTF-8`. PID-5 includes precomposed rare syllable `힣` (U+D7A3) and Hanja `漢字`. MSH-15/16 are AL/AL. | enhanced accept CA and later application AA |
| [A40 merge](corpus/a40-euc-kr.hl7) | `ADT^A40^ADT_A39`, 2.5.1 | Declares `KS X 1001`; this test uses EUC-KR bytes. `한`, `漢`, and `字` in PID-5 are selected 2-byte mappings. Cross-checks surviving ID in PID-3 and prior ID in MRG-1. | — |
| [ORM order](corpus/orm-o01-ascii.hl7) | `ORM^O01^ORM_O01`, 2.3.1 | `ASCII`. Cross-checks ORC-1 `NW`, order ID, OBR-4 procedure, and OBR-18 accession number in this example. | — |
| [OMI radiology order](corpus/omi-o23-ascii.hl7) | `OMI^O23^OMI_O23`, 2.5.1 | `ASCII`. Places accession number, procedure, study UID, step, and modality in IPC after ORC/OBR. MSH-15/16 are AL/NE. | enhanced accept CA |

The structure and merge direction of A01, A08, and A40 follow HL7 v2.5.1 Chapter 3, and the structures of ORM and OMI follow Chapter 4 of their respective message versions. IPC accession number and related fields were also cross-checked against ORM→OMI field migration in the IHE Radiology Technical Framework. OMI is an example pinning a subset of basic order fields and does not test all IHE RAD-4 requirements or ORI application responses. ORM's ORR is also separate. [HL7 v2.5.1 Patient Administration](https://hl7.eu/HL7v2x/v251/std251/ch03.html) · [HL7 v2.3.1 Order Entry](https://www.hl7.eu/HL7v2x/v231/std231/CH4.html) · [HL7 v2.5.1 Order Entry §4.4.12–13](https://hl7.eu/HL7v2x/v251/std251/ch04.html) · [IHE Radiology TF-2x Appendix N](https://www.ihe.net/uploadedFiles/Documents/Radiology/IHE_RAD_TF_Vol2x.pdf)

Each response swaps sending/receiving applications and facilities and assigns its own MSH-10. MSA-2 matches the original request's MSH-10. The accept and application responses for A08 use distinct message control IDs and timestamps, and the test checks those two responses as separate steps. PID-5 is pinned to `ed 9e a3 5e e6 bc a2 e5 ad 97` for UTF-8 A08 and `c7 d1 5e f9 d3 ed ae` for EUC-KR A40. The separate observation that CPython's `euc_kr` encodes `힣` as an eight-byte sequence does not imply a single 2-byte KS X 1001 mapping for that syllable or support by receiving equipment. [HL7 v2.5.1 Chapter 2 §§2.9, 2.15.8](https://www.hl7.eu/HL7v2x/v251/std251/ch02.html) · [Character set table 0211](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0211.html) · [CPython EUC-KR implementation](https://github.com/python/cpython/blob/v3.13.0/Modules/cjkcodecs/_codecs_kr.c#L50-L140)

```sh
python3 -IB -m unittest discover -s tests/m1 -p test_hl7_corpus.py
(cd review/m1-hl7/corpus && shasum -a 256 -c SHA256SUMS)
```

On 2026-11-24 on baseline `9901c70`, six pinned tests written before creating the files produced 1 list failure and 16 missing-file errors. During authoring, independent expectation cross-checking caught and fixed an incorrect receiving application in the A01 AA response. The final suite including hash and response-stage checks passed 8/8, and all 11 raw file hashes matched.

Actual M2 support comparison is limited to registration training and retransmission cases covering the A01 original and missing-PID-3 requests above. In the macOS arm64 pipe rehearsal, both registration cases matched the independent expectations across Rust 1.90.0 and Salus AST, MIR, and native, and each of the three Salus executors matched the Rust output. The current processor takes the path where additional headers in MSH-8 and after MSH-13 are empty for supported A01-T/D 2.5.1 inputs. The raw corpus's own ACK IDs and timestamps are independent values per test, corresponding to M2 output only in ACK code, original request ID, and ERR-3. Actual interoperability and merge/order effects for A08, A40, orders, explicit character sets, and enhanced ACKs are not yet judged by these tests. [M2 execution boundary](../../docs/prereg/m2-a01-equivalence.md)
