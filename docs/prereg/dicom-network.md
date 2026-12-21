# Salus DICOM Receiver Implementation Plan

> **Language**: **English** | [한국어](dicom-network.ko.md)

This plan establishes a path for Salus programs to handle C-ECHO and C-STORE requests directly over DICOM TCP connections. The first target is a Verification SCP along with a test SCU to verify it, followed by extending to a CT Image Storage SCP. Reception belongs to P3b, and the test SCU is a tool for verifying negotiation and responses. The production C-STORE SCU and Query/Retrieve services follow the P4 schedule, while a loopback pilot for Query/Retrieve is documented in a section below. [Roadmap](../08-roadmap.md) · [PACS Design](../06-pacs-3d.md#62-pacs-network-services-dimse)

## Current Implementation and Feature Boundaries

The current prototype's `io::read_line()` is UTF-8 text only. Dynamic byte buffers and sockets are not yet in the public types, and `u8` and `extern` are reserved in the parser. The current module loader links local modules relative to the entry file. The TCP host in the existing A01 rehearsal is a transport boundary of the test harness. [Input API](../usage.md#reading-from-standard-input-during-execution) · [Types and built-ins](../../compiler/prototype/analysis.hpp) · [Reserved words](../../compiler/prototype/parse.cpp) · [Module linking](../../compiler/prototype/modules.cpp) · [A01 TCP harness](../../review/m2-equivalence/tcp_transport.py)

Salus source code owns Association state, Presentation Context selection, PDU/PDV encoding and decoding, DIMSE commands and status responses, and when received datasets are published. The shared C++ runtime provides OS TCP listeners and streams, length-bounded byte buffers, file writing/publishing, and resource cleanup. DCMTK and pynetdicom serve as independent test peers; neither tool needs to be installed for default builds or runs. Initial implementation starts in an isolated worktree using numeric IPv4 loopback addresses on macOS and Linux.

The test listener binds only to `127.0.0.1`, and the test SCU connects only to the same address. Plaintext usage is explicit in the API names and tested only with generated synthetic data. When extending to production environments, the `std.net` design's TLS-by-default, mTLS peer authentication, explicit plaintext exceptions, and PHI policy apply. AE Titles are used for call routing, while node authentication is bound to certificates. [Network defaults](../05-network-hl7.md#51-network-secure-by-default)

## P3b Prototype Results

The Salus Verification SCU/SCP and CT Image Storage SCU/SCP negotiate Associations and exchange DIMSE messages. The CT SCU reads a local PS3.10 file at a given path, and the SCP publishes per-UID PS3.10 files into a target directory. The synthetic loopback SCU is a test tool for verifying the P3b receive path and external PACS behavior; the production C-STORE SCU remains in P4 scope. [Usage and input contract](../../examples/dicom/README.md)

On macOS, AST, MIR, and native were run bidirectionally against pynetdicom 3.0.4. Checks covered C-ECHO ID, success status, and release; both CT transfer syntaxes; Implicit transfer fallback for an Explicit file; and 512×512 16-bit pixels. Exit states were also checked for fragmented TCP/PDVs, unsupported contexts, length-limit violations, and peer aborts. Stored files were re-read with pydicom 3.0.2 to verify transfer syntax, SOP UIDs, position/orientation/spacing, and pixel bytes. Identical replays keep a single file, while UID collisions and storage failures do not return a success response. [Independent Verification peer test](../../tests/dicom/test_echo.py) · [CT storage and replay test](../../tests/dicom/test_store.py)

On Linux shared loopback, DCMTK 3.6.9 Test SCU and PACS from `dcmtk-docker` revision `3ff75935d622039c0317ffb44fdd7df96c10cfbd` were used. Bidirectional C-ECHO passed on every Salus engine. For C-STORE, all 12 combinations of engine, direction, and transfer syntax succeeded, and independent file inspection confirmed that SOP UIDs, transfer syntax, image position/orientation, dimensions, and synthetic pixel bytes in both stored copies matched expectations. The referenced DICOM standard is the 2026e edition of PS3.5, PS3.7, PS3.8, and PS3.10. [Docker interop check](../../tests/dicom/test_dcmtk.sh) · [DCMTK test environment](https://github.com/kcenon/dcmtk-docker)

The prototype CT profile is limited to uncompressed datasets in Implicit VR Little Endian and Explicit VR Little Endian. Compressed transfer syntaxes and undefined-length datasets are out of scope. Production TLS/mTLS, PHI policy, persistent receive services, journal/recovery integration in the imaging gateway, and product-gate fuzzing remain in follow-up verification scope. [P3b gate](../08-roadmap.md#833-gates)

## Query/Retrieve Loopback Pilot

On 2026-11-26, Study Root Query/Retrieve C-FIND, C-MOVE, and C-GET were added to the same loopback pilot. In the product plan, these services belong to P4 (mini-PACS) after v1. This work is an advance experiment run only over plaintext loopback with synthetic data; there is no index recovery, AE authentication, or PHI policy. [Usage and supported profile](../../examples/dicom/README.md#queryretrieve-supported-profile) · [P4 scope](../08-roadmap.md#831-track-l-phases)

| Item | Scope |
|---|---|
| Information model | Study Root FIND, MOVE, GET. No Patient Root or Modality Worklist |
| Queries | Levels `STUDY`, `SERIES`, `IMAGE`. Single-value, universal, UID-list, and wildcard (`*`, `?`) matching. No date-range or sequence matching |
| Identifier | Implicit VR Little Endian, default character set (ASCII) |
| C-MOVE | Looks up destination AE Title in an input table and opens a new Association per instance for C-STORE. Unknown destination returns `A801H` |
| C-GET | Reverse C-STORE on the same Association. Uses only Storage contexts negotiated via SCP/SCU Role Selection |
| Archive | The receiver indexes a list of PS3.10 file paths provided as input. No directory-listing built-in exists |
| Not included | C-CANCEL handling, persistent serving (handles one connection and exits), compressed transfer syntaxes |

Two built-ins were added to the compiler/runtime: `tcp::try_connect_loopback_plaintext` does not panic on connection failure, and `tcp::connect_status` returns `0` on success, `−1` on connection error, and `−2` on timeout. This allows the receiver to count a down C-MOVE destination as a failed sub-operation and continue processing the rest. Existing `tcp::connect_loopback_plaintext` behavior is unchanged.

The reference edition is PS3.4 and PS3.7 2026e. Several items were corrected against the standard text during implementation:

- **Final status.** `0000H` if all sub-operations succeed, **Failure if all fail** (`C001H` in this implementation), and `B000H` otherwise. The initial contract returned `B000H` whenever any failure occurred, which conflicted with 2026e C.4.2.3.1 ("Failure if all sub-operations yielded a Failure status") and was fixed.
- **Retrieve AE Title in C-FIND responses.** C.4.1.1.3.2 requires either Retrieve AE Title or Storage Media File-Set in response identifiers. The first implementation omitted it, and conversely the SCU rejected responses containing that element.
- **Unique key for the query level.** Required in requests per C.4.1.2.1; if omitted by the caller, the SCU inserts it with zero length.
- **Count elements.** The receiver omits Remaining in final responses (C.4.2.1.6). However, because pynetdicom 3.0.4 was observed sending `Remaining=0` in a final Success response, the SCU ignores Remaining in final responses rather than treating it as an error—strict in what it sends, tolerant in what it receives.
- **Priority.** The request's Priority is propagated unchanged to sub-operation C-STORE requests (C.4.2.1.2).

Verification used three layers:

| Method | Scope | Result |
|---|---|---|
| Salus unit tests (`salus test --engines=both examples/dicom`) | Identifier codec, matching boundaries, hierarchy rules, command encoding, role negotiation, context transfer-syntax selection, socketless protocol round-trips | Passed on AST, MIR, and native |
| Live-socket tests (`tests/dicom/test_query_retrieve.py`) | Salus-to-Salus and bidirectional against pynetdicom 3.0.4. Failure paths (unknown destination, down destination, store refusal, hierarchy violations, C-GET without role selection, non-conformant responses) | Full `tests/dicom` passed on macOS arm64 |
| DCMTK 3.6.9 interop (`tests/dicom/test_dcmtk.sh`) | `findscu`, `movescu`, and `getscu` from the pinned `kcenon/dcmtk-docker` image against Salus receivers, and Salus request samples against `dcmqrscp` PACS. C-MOVE destination is DCMTK `storescp` registered via `EXTRA_PEERS`. Received files are re-checked with `dcmdump` for UIDs and pixels | Bidirectional pass on all three engines in a Linux aarch64 container |
| Independent cross-check in a separate session | Standard conformance of wire bytes, matching, input robustness, counting, new built-ins, test validity | Findings applied and narrowly re-verified |

Even after all live-socket tests passed, the cross-check uncovered standard deviations. In the independent peer test, the test code itself constructed the pynetdicom-side responses in the shape Salus expected, so both sides shared the same omission. Linking a different library does not provide independence if the test author scripts the peer's behavior. Both the standard text (to verify outbound bytes) and conversation with a real implementation (to verify inbound resilience) were necessary.

When tested against DCMTK, C-GET association negotiation failed in both directions even after all pynetdicom tests passed. Capturing the actual wire bytes revealed the causes. [Captures](../../tests/dicom/captures)

- **Large association request.** DCMTK `getscu` proposes 121 Presentation Contexts and 120 Role Selection items by default, making `A-ASSOCIATE-RQ` 17,429 bytes. The receiver had applied the 16,384-byte `P-DATA-TF` limit to association requests and closed the connection. A separate 65,536-byte limit was set for association requests, accepting up to 128 Presentation Contexts and returning a result for every context.
- **Duplicate Role Selection.** DCMTK `dcmqrscp`'s accept response sends one Role Selection item per context using the same SOP Class. The requester treated duplicates as an error and aborted. Identical duplicates are now collapsed while conflicting values remain an error, and parsing no longer assumes ordering of context results or User Information sub-items.
- **Narrow cross-review after the fix.** Because association-negotiation parsing on external input changed, that area was reviewed again. No blockers were found; fixes addressed checking item length before reading a Role Selection UID length and a regression where `echo_scp` and `store_scp` rejected requests with role values `(0,0)`. Role Selection validates the structure of all items while inspecting values only for the CT Image Storage item used by this pilot.

pynetdicom proposes only the needed contexts and sends tidy responses, whereas DCMTK proposes all possible contexts with different item counts and ordering. Aligning with only one implementation tunes to that implementation's habits.

Remaining limitations: this has not been run on the official target Linux x86-64 (DCMTK checks ran in a Linux aarch64 container and pynetdicom checks ran on macOS arm64). The implementation sandbox blocked loopback binding and Docker, so the implementer could not run live-socket tests directly and reworked from results and captured bytes gathered in a separate environment. The timeout (`−2`) path could not be triggered reliably on live sockets and was verified only via error injection.

## Implementation Order and Pass Criteria

| Stage | Implementation | Pass Criteria |
|---|---|---|
| 1. Bytes and TCP | Length-bounded byte buffer with byte read/append, loopback TCP listener and stream read/write/close. Endian conversion for protocol fields lives in Salus functions. | AST, MIR, and native pass inputs containing `NUL` and non-UTF-8 bytes intact. Verify partial reads/writes, clean EOF and mid-stream EOF, read/write deadlines, length limits, and resource cleanup after panics. Use OS-assigned ports on macOS and Linux. |
| 2. Verification SCP | Handle `A-ASSOCIATE`, `P-DATA-TF`, `A-RELEASE`, `A-ABORT`, and Verification SOP Context. Correlate `C-ECHO-RQ` Message ID in the response and reply with no dataset. | External `echoscu` connects to each Salus engine's SCP and observes status `0x0000`, matching response Message ID, and clean release. Reverse direction verified with a small Salus test SCU against an external Verification SCP. Verify states on fragmented TCP/multiple PDVs, unsupported contexts, limit violations, and peer aborts. |
| 3. CT Image Storage SCP | Negotiate Implicit VR Little Endian and Explicit VR Little Endian for CT Image Storage. DIMSE commands use fixed encoding. Enforce received file size limits and verify SOP UID consistency across command, negotiation, and dataset. Build PS3.10 file meta and append received dataset bytes. | Tested by DCMTK and an independent implementation across both transfer syntaxes. Compare transfer syntax observed by both peers, C-STORE responses, and stored outputs. Open stored files with an independent reader to compare SOP Class/Instance UIDs, transfer syntax, image position, and pixel bytes. Temp-file write failures, mid-transfer disconnects, and UID collisions return no success response and leave existing final files intact. |
| 4. Replays and P3b integration | Publish storage before sending a success response, and verify lost responses and replays. When integrating with the imaging gateway, align original preservation and job commit. | Replaying the same UID with identical content converges to one final file. Different content for the same UID does not overwrite the existing file. Distinguish storage failure from lost response. In gateway integration, originals are preserved in quarantine and jobs are committed before replying with success, passing restart tests. |

UL-layer PDUs/PDVs and association state follow PS3.8; command sets and response correlation follow PS3.7; service-specific statuses follow PS3.4. In this plan's Verification and uncompressed CT Image Storage test profile, the SCU includes the default transfer syntax Implicit VR Little Endian for every proposed abstract syntax. The transfer syntax UID in stored file meta reflects the received dataset encoding. Standard editions and external peer versions used in tests are recorded in run outputs. [PS3.8](https://dicom.nema.org/medical/dicom/current/output/html/part08.html) · [PS3.7](https://dicom.nema.org/medical/dicom/current/output/html/part07.html) · [PS3.4](https://dicom.nema.org/medical/dicom/current/output/html/part04.html) · [PS3.5 §10.1](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_10.html#sect_10.1) · [PS3.10](https://dicom.nema.org/medical/dicom/current/output/html/part10.html)

Limits on transferred bytes and PDU/command/dataset sizes are checked before allocation. In C-STORE, temporary files are closed and published before moving to the final name. If the sender observes a timeout, persistence is uncertain. Storage verified by these tests is single-file publishing; the product imaging gateway's job journal, failure recovery, and auditing apply separate integration criteria. [Imaging gateway contract](../05-network-hl7.md#58-radiology-gateway-job-journal-and-order-changes-v1)

### Bytes and Length Fields

In Salus, a single byte is read and written as an `i32` in `0..255`. Before decoding a length field, its full width is checked against remaining input; big-endian iterates front-to-back and little-endian back-to-front, accumulating from the most significant byte. The accumulator `prefix` starts at `0`. For each byte `digit`, if `prefix > max / 256` or (`prefix == max / 256` and `digit > max % 256`), a range error is returned. Only when neither check trips is `prefix * 256 + digit` computed. `max` is the smaller of the maximum positive `i32` and the field's upper bound. The validated length is also compared against actual remaining bytes before use.

PS3.8 UL PDU/PDV lengths are unsigned big-endian values. `FF FF FF FF` is never interpreted as an undefined-length sentinel and is rejected before allocation for exceeding the upper bound. In PS3.5 dataset 32-bit Value Lengths, `FF FF FF FF` is classified as `Undefined Length` only for VRs and transfer syntaxes permitted by the standard—for example `SQ`, `UN` in Explicit VR, and `OB` pixel data permitted under encapsulated transfer syntaxes. Undefined-length Items are accepted only in structurally valid positions. Where supported, Item headers and lengths are parsed in order and Item/Sequence Delimitation is checked at the corresponding nesting level. The initial synthetic CT profile places undefined-length constructs out of scope and rejects C-STORE if an undefined-length sentinel appears in either a disallowed or unsupported position. This context check runs before numeric length validation on the received dataset. [PS3.8 §9.3](https://dicom.nema.org/medical/dicom/current/output/html/part08.html#sect_9.3) · [PS3.5 §7.1](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_7.html) · [PS3.5 §7.5](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_7.5.html)

AST, MIR, and native verify that `00`, `7F`, `80`, and `FF` round-trip to `0`, `127`, `128`, and `255` respectively. In both endiannesses, `0x7fffffff` passes as the boundary value of the accumulator test with `max = 2147483647`, while `0x80000000` and `0xffffffff` are rejected as numeric lengths. Actual field upper bounds and input lengths are tested separately. In UL, `0xffffffff` is always a length error; in datasets, permitted-context undefined length is distinguished from context violations, and neither produces a final file under the initial profile.

## Public API and Engine Support

Initial public-boundary candidates are `TcpListener::bind_loopback_plaintext`, `accept`, `TcpStream::connect_loopback_plaintext`, `read`, `write_all`, and `close`. `read` distinguishes bytes read, clean EOF, and errors. Byte buffer indexing is bounds-checked, and descriptors are non-copyable types; dropping an owned value closes the connection or listener. The first version handles requests sequentially on a single connection.

Above that, the Salus module first exposes `Association::echo`, `Association::release`, and SCP request reception and response. For C-STORE, the archive target is wired to the handler so that only requests whose storage has completed receive a success response. The API separates transport errors from received DIMSE statuses and excludes identifiers and image payloads from default logs. Public module names and exact function signatures are finalized after validating with the first communication implementation.

Built-in calls are wired into type checking and the AST interpreter in `engine.cpp`, the MIR pipeline in `mir_lower.cpp` and `mir_vm.cpp`, and C ABI calls in `mir_llvm.cpp`. Socket and file operations across all three engines use the shared runtime. The Makefile ensures the compiler, standard runtime, and sanitizer runtime targets expose the same entry points. Because I/O has side effects, it cannot be called from contracts, `assert` conditions, or CPU jobs. In the first version, requests to record/replay live network/file effects or run them in the native REPL are diagnosed before any effect occurs. [Type checking and AST](../../compiler/prototype/engine.cpp) · [MIR lowering](../../compiler/prototype/mir_lower.cpp) · [MIR VM](../../compiler/prototype/mir_vm.cpp) · [LLVM codegen](../../compiler/prototype/mir_llvm.cpp) · [Build targets](../../compiler/prototype/Makefile)

Unit tests feed byte fixtures into the Salus modules to compare per-engine state and output bytes, while live-socket tests run against independent external peers. Loopback C-ECHO passage is verified before moving on to CT reception. At the product P3b gate, interoperability with two external DICOM implementations, UL/parser fuzzing, and gateway recovery scenarios are additionally verified. [DCMTK SCU API](https://support.dcmtk.org/docs/classDcmSCU.html) · [pynetdicom SCP docs](https://pydicom.github.io/pynetdicom/stable/tutorials/create_scp.html) · [G3b gate](../08-roadmap.md#833-gates)

## M1 PS3.6 Tag Dictionary Generation

M1 takes the publisher's unmodified PS3.6 **2026d** DocBook XML as input, verifying SHA-256 `fa9f0f8d67eba692dcf95cfeae0a8f4e071beeb7844215a860bc4b9d5dfaad25` and the document edition. The 2026e citation in the interop section reflects the source used in that review; here, byte-pinned 2026d is used for dictionary reproduction. [Pinned source XML](https://dicom.nema.org/medical/dicom/2026d/source/docbook/part06/part06.xml) · [Dictionary generator](../../review/m1-dicom/generate_dictionary.py)

| Source Table | JSON Registry | Output Rows |
|---|---|---:|
| 6-1 Data Elements | `data_elements` | 5,268 |
| 7-1 File Meta | `file_meta` | 22 |
| 8-1 Directory Structure | `directory` | 19 |
| 9-1 RTP | `rtp` | 1 |

`source` in schema 1 records the edition, source hash, provenance, and table numbers. Entries within each registry are sorted by tag. `tag` is the 8-character concatenation of group and element with `x` for repeating digits. `tag_value` and `tag_mask` are hex strings representing the fixed 4-bit nibbles of the tag, preserving the table's notation. Actual Overlay group restrictions (even `6000–601E`) and private-tag usage rules follow separate PS3.5 rules. [PS3.5 §7.6 Repeating Groups](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_7.6.html)

`vr` preserves alternative ordering and represents blanks and note references as `unspecified` and `see_note` respectively. `vm_expression` holds the original VM text, and `vm` holds each alternative's minimum, maximum, and multiplicity. `max: null` denotes an unbounded alternative and `vm: null` denotes a blank in the source. `status` distinguishes retired markers, the last edition in which the element was documented, note references, and DICOS/DICONDE tags. IOD requirements, runtime VR selection, and message parsing are not decided by this dictionary.

```sh
dicom_work=$(mktemp -d)
curl -fsSL https://dicom.nema.org/medical/dicom/2026d/source/docbook/part06/part06.xml -o "$dicom_work/part06.xml"
python3 -IB review/m1-dicom/generate_dictionary.py "$dicom_work/part06.xml" > "$dicom_work/salus-ps36.json"
SALUS_DICOM_PS36_XML="$dicom_work/part06.xml" python3 -IB -m unittest discover -s tests/m1 -p test_dicom_dictionary.py
```

On 2026-11-24, expectations were written first on baseline `eaa18d6`. Five tests against synthetic source XML failed on an empty generator and passed after implementation. Tests run against the pinned source confirmed the per-table counts totaling 5,310 rows and cross-checked tags and VRs for 38 CT data elements, 7 file meta elements, and 4 reference sequences in the existing PACS source. An independent Sol review cross-checked all output fields of the 5,310 rows against the source using a different XML parser. Two independent runs produced identical SHA-256 `29fdf21aaac8674746cb41be6fb8c7f19583bcce8e71ffb4cbb6d30fd29055d1`. Default offline CI uses synthetic XML and does not download the source. [Synthetic and source verification](../../tests/m1/test_dicom_dictionary.py) · [Compared PACS example](../../examples/dicom/dicom/dataset.sal)

NEMA's DICOM Committee Procedures §8.8 attach attribution, maintenance, liability, and warranty conditions to the use and publication of unmodified excerpts. The repository holds only the generator and synthetic tests; the source XML and generated JSON are used locally. Before distributing, verify the rights applicable to the actual artifact. The current generator covers the four element tables. UID and context lists, PS3.7 command fields, private tags, transfer parsers, and actual DICOM conformance are separate. The HL7 vocabulary dictionary and raw corpus reside in a separate path; remaining M1 artifacts are tracked separately. [HL7 vocabulary dictionary](../../review/m1-hl7/README.md) · [NEMA DICOM Committee Procedures §8.8](https://dicom.nema.org/dicom/geninfo/procedures.pdf)

## M1 Synthetic Part 10 Corpus

Based on the existing 2×2 uncompressed CT from Salus `ct_fixture.sal`, four files were generated by crossing Explicit VR Little Endian and Implicit VR Little Endian with two Korean PN encodings. All file meta headers use Explicit VR Little Endian. The generator inserts Specific Character Set into the source dataset and replaces Patient Name, matching per-charset SOP Instance UIDs to the same length in both File Meta and the dataset. Study/Series UIDs, geometry, and Pixel Data use the original values. [Existing CT fixture source](../../examples/dicom/ct_fixture.sal) · [Corpus generator](../../review/m1-dicom/make_corpus.py) · [PS3.10 §7](https://dicom.nema.org/medical/dicom/2026d/output/chtml/part10/chapter_7.html)

| Raw Filename | (0008,0005) | (0010,0010) |
|---|---|---|
<!-- doccheck-allow-start: hangul -->
| `ct-utf8-{explicit,implicit}.dcm` | Single value `ISO_IR 192` | `Han^CaseU=韓^漢字=한^힣`. Pins alphabetic, ideographic, and phonetic groups plus UTF-8 for U+D7A3. |
| `ct-iso2022-{explicit,implicit}.dcm` | Empty first value `\ISO 2022 IR 149` | `Han^CaseA=韓^漢字=한^가람`. Pins alphabetic, ideographic, and phonetic groups plus trailing SPACE padding. |
<!-- doccheck-allow-end: hangul -->

The ISO 2022 cases follow PS3.5 §6.1.2.5.3 and Annex I.2. After every `^` or `=` where default ASCII applies, G1 is re-designated with `ESC $ ) C` (`1B 24 29 43`) for each Hangul/Hanja component. ASCII G0 remains active, and legacy components use only selected 2-byte KS X 1001 mappings. The UTF-8 cases contain no code-extension escapes, placing ASCII in the first group, Hanja in the second, and Hangul in the third. [PS3.5 §6.2.1.2](https://dicom.nema.org/medical/dicom/2026d/output/chtml/part05/sect_6.2.html#sect_6.2.1.2) · [PS3.5 §6.1.2.5.3](https://dicom.nema.org/medical/dicom/2026d/output/chtml/part05/chapter_6.html#sect_6.1.2.5.3) · [PS3.5 Annex I.2](https://dicom.nema.org/medical/dicom/2026d/output/chtml/part05/sect_I.2.html)

Raw verification checks the preamble, `DICM`, meta length, File Meta/dataset UID consistency, tag encoding, and exact bytes of both PNs. It verifies LPS position `[10,20,30]`, orientation `[1,0,0,0,1,0]`, and row/column spacing of 0.5 mm each. Pixels are 8 bytes of 16-bit unsigned Little Endian `[0,127,128,65535]`. On a separate offline read path, pydicom 3.0.2 verified the strings, geometry, and pixels of all four files. [Raw corpus and hashes](../../review/m1-dicom/corpus/) · [Independent decode and regeneration test](../../tests/m1/test_dicom_corpus.py)

```sh
make -C compiler/prototype
python3 -IB -m unittest discover -s tests/m1 -p test_dicom_corpus.py
dicom_work=$(mktemp -d)
python3 -IB review/m1-dicom/make_corpus.py --salus compiler/prototype/build/salus "$dicom_work/corpus"
(cd "$dicom_work/corpus" && shasum -a 256 -c SHA256SUMS)
```

Independent decoding is reproduced with the same unittest command and `SALUS_DICOM_CORPUS_DECODE=1` in a Python environment with `tests/dicom/requirements.txt` installed; CI uses the existing DICOM virtual environment. On baseline `7796a4f`, before adding the files and generator, the tests confirmed manifest failure and missing files; afterward, all 4 generation, raw, and independent-decode tests passed. Regenerated bytes for all four files matched the stored SHA-256 digests.

The scope of this result is Part 10 structure of the synthetic files, specified values in both transfer syntaxes, and PN decoding. Passing PNs through Salus APIs, full CT IOD conformance, clinical image processing, and network round-trips are separate.
