# Salus DICOM Loopback Walkthrough

> **Language**: **English** | [한국어](README.ko.md)

Salus code negotiates DICOM associations over TCP and handles Verification, CT Image Storage, and Study Root Query/Retrieve. The SCP handles a single association on IPv4 loopback, and the SCU also uses loopback only. This walkthrough runs in cleartext with synthetic data. [Implementation Plan](../../docs/prereg/dicom-network.md)

## Running C-ECHO Between Salus Peers

Build the prototype from the repository root, then start the receiver in the first terminal.

```sh
make -C compiler/prototype
compiler/prototype/build/salus run --engine mir examples/dicom/echo_scp.sal
```

Read the actual port number from output such as `ready 12345`, and pass it in a second terminal. The second input line is the Called AE Title and defaults to `SALUS` if omitted.

```sh
printf '%s\nSALUS\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/echo_scu.sal
```

The SCU sends a request with Message ID 51966, checks the response ID and clean release, and prints `status 0 id 51966 released`. The SCP's final output is `released`. For AST execution, use `--engine ast` in both commands. Prepare native executables as follows and launch them in the same order.

```sh
work=$(mktemp -d)
salus=compiler/prototype/build/salus
"$salus" build -o "$work/echo_scp" examples/dicom/echo_scp.sal
"$salus" build -o "$work/echo_scu" examples/dicom/echo_scu.sal
"$work/echo_scp"
```

In a separate terminal, pass the port to `echo_scu` in the same temporary directory. `$salus test --engines=both examples/dicom` compares tests for binary numeric boundaries, association negotiation, Command Set, and file codecs across all three execution engines.

## Sending and Receiving CT Files with C-STORE

From the repository root in the first terminal, generate a synthetic CT file and specify the directory for received files.

```sh
salus=compiler/prototype/build/salus
work=$(mktemp -d)
mkdir "$work/received"
printf '%s\nexplicit\n' "$work/input.dcm" |
  "$salus" run --engine mir examples/dicom/ct_fixture.sal
printf 'input file: %s\n' "$work/input.dcm"
printf '%s\n' "$work/received" |
  "$salus" run --engine mir examples/dicom/store_scp.sal
```

Pass the path printed after `fixture written` and the port shown in `ready PORT` to the second terminal command. The third input line can be the path to the synthetic file just created or any local PS3.10 CT file matching the supported profile. Generating with `implicit` runs the same flow using the default transfer syntax.

```sh
printf '%s\nSALUS\n%s\n' 12345 /path/to/input.dcm |
  compiler/prototype/build/salus run --engine mir examples/dicom/store_scu.sal
```

The SCU prints `status 0 id 51966 released`, and the SCP prints `released`. If you sent the synthetic file, the file in the receive directory is named `2.25.251823734814795433188356063467571808540.dcm`. Opening it reveals the CT SOP Class, the same SOP Instance UID and transfer syntax as sent, LPS position `10\20\30`, and pixel bytes `00 00 7f 00 80 00 ff ff`. Switch to `--engine ast` for AST execution; for native execution, build each of the three entry files with `build -o` and pass the same input to the executables. [CT Fixture Generator](ct_fixture.sal) · [C-STORE SCU](store_scu.sal) · [C-STORE SCP](store_scp.sal)

The supported profile is uncompressed Implicit VR Little Endian and Explicit VR Little Endian for CT Image Storage. Datasets are limited to 1,044,480 bytes, and up to 4,096 bytes are allowed at the start of a local file. 512×512 16-bit images are verified by tests. If an undefined length is encountered during reception, no file is created. When the SCU sends an Explicit VR file, it also proposes the default transfer syntax. If only the default syntax is accepted, element headers in a flat dataset are converted to Implicit VR before sending the request. Files that cannot be converted due to sequence or UN elements release the association before sending the C-STORE command and print `store failed -5`. [PS3.7 Command Set](https://dicom.nema.org/medical/dicom/current/output/html/part07.html) · [PS3.5 Data Set](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_7.html) · [PS3.10 File Meta Information](https://dicom.nema.org/medical/dicom/current/output/chtml/part10/chapter_7.html)

The SCP verifies the negotiated CT SOP Class and UID agreement between the command and dataset, and responds with success only after publishing the PS3.10 file. If an identical file already exists, it responds with success; if the UID matches but the content differs, it preserves the existing file and returns status `0xC211`. Storage failure is `0xA700`, dataset UID mismatch is `0xA900`, and dataset syntax error is `0xC210`. The SCU prints the received status in decimal. If framing breaks or the dataset limit is exceeded, the connection is closed without sending a success response or publishing a file. [Storage Status](https://dicom.nema.org/medical/dicom/current/output/chtml/part04/sect_B.2.3.html) · [File Codec](dicom/dataset.sal) · [Storage Flow](dicom/storage.sal)

## Preparing a Study Root Archive

From the repository root, create four synthetic archive files in a separate directory and record their paths. The first Study `2.25.902.1` contains Series `2.25.903.1` and `2.25.903.2`. The first Series contains SOP Instances `2.25.901.1` and `2.25.901.2`. The second Study `2.25.902.2` contains the remaining single instance.

```sh
salus=compiler/prototype/build/salus
work=$(mktemp -d)
mkdir "$work/archive" "$work/received" "$work/moved"
printf '%s\nexplicit\n' "$work/archive" |
  "$salus" run --engine mir examples/dicom/qr_fixture.sal > "$work/paths"
cat "$work/paths"
```

The first input line to `qr_fixture.sal` is an existing directory, and the second line is `explicit` or `implicit`. Paths to the generated PS3.10 files are printed one per line. On error, it prints `invalid directory or transfer syntax` or `fixture failed STATUS`.

Pass the following in order to `qr_scp.sal`: file count (0–128), file paths (one per line), MOVE destination count (0–64), and for each destination its AE Title and loopback TCP port (one per line). Below is the startup command with no MOVE destinations.

```sh
{ printf '4\n'; cat "$work/paths"; printf '0\n'; } |
  "$salus" run --engine mir examples/dicom/qr_scp.sal
```

The SCP reads the keys from the archive files and prints `ready PORT`. It processes requests sequentially on a single association and prints `released` after a clean release. On input error, it prints `invalid archive` or `invalid destinations`. Each SCU below sends one request and then releases, so restart the SCP when running a different command. Use `--engine ast` for AST execution; for native execution, build each entry file with `build -o` and pass the same input to the executables.

## Querying with C-FIND

Pass to `find_scu.sal` in order: the port, Called AE Title (defaults to `SALUS` if blank), and query level (`STUDY`, `SERIES`, or `IMAGE`). Then supply `DICOMKeyword=value` one per line, ending with a blank line or EOF. `Keyword=` indicates universal matching and requests that the attribute be returned. If the unique UID key for the current query level is omitted, the SCU adds a zero-length element.

```sh
printf '%s\nSALUS\nSTUDY\nPatientName=SYNTHETIC^QR*\nPatientID=\n\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/find_scu.sal
```

With the actual port substituted, one line is printed per match as shown below. If there are no matches, only the last line is printed.

```text
match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS PatientName=SYNTHETIC^QR1 PatientID=SYNTHETIC-1 StudyInstanceUID=2.25.902.1
match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS PatientName=SYNTHETIC^QR2 PatientID=SYNTHETIC-2 StudyInstanceUID=2.25.902.2
status 0 released
```

## Transferring to a Separate Receiver with C-MOVE

Start the CT Image Storage receiver in the first terminal. This receiver handles a single association.

```sh
printf '%s\n' "$work/moved" |
  "$salus" run --engine mir examples/dicom/store_scp.sal
```

Substitute the port printed by the receiver for `12346` and start the Q/R SCP in another terminal. Set `salus` and `work` in each terminal to the paths prepared earlier.

```sh
{ printf '4\n'; cat "$work/paths"; printf '1\nSALUS\n%s\n' 12346; } |
  "$salus" run --engine mir examples/dicom/qr_scp.sal
```

Pass to `move_scu.sal` in order: the Q/R SCP port, Called AE Title, Move Destination AE Title, and query level. Then pass the UID lines one per line: Study UID for `STUDY`, Study and Series UIDs for `SERIES`, and Study, Series, and SOP Instance UIDs for `IMAGE`. The command below sends a single image to the destination.

```sh
printf '%s\nSALUS\nSALUS\nIMAGE\n2.25.902.1\n2.25.903.1\n2.25.901.1\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/move_scu.sal
```

The output is `status 0 completed 1 failed 0 warning 0 released`. The received file is at `$work/moved/2.25.901.1.dcm`. When sending multiple instances, a new Storage Association is opened for each instance. For a destination that accepts multiple associations, a separate pynetdicom Storage SCP can be used.

## Receiving on the Same Association with C-GET

Start the Q/R SCP with no MOVE destinations. Pass to `get_scu.sal`: the port, Called AE Title, an existing receive directory, the query level, and the UID lines in the same order as C-MOVE.

```sh
printf '%s\nSALUS\n%s\nSERIES\n2.25.902.1\n2.25.903.1\n' 12345 "$work/received" |
  compiler/prototype/build/salus run --engine mir examples/dicom/get_scu.sal
```

The output is `status 0 completed 2 failed 0 warning 0 released`. The two files received over the Storage context on the same association are published into `$work/received` named by their SOP Instance UID. Storage follows the same identical-retransmission and conflict-handling rules as C-STORE.

## Query/Retrieve Supported Profile

- The Q/R baseline edition is DICOM PS3.4 2026e. Study Root FIND/MOVE/GET, Implicit VR Little Endian identifiers, the default ASCII character set, and `STUDY`/`SERIES`/`IMAGE` levels are supported. CT sub-operations inherit the existing C-STORE transfer syntaxes and size limits. Reverse C-STORE is performed only on CT Storage contexts whose Role Selection (54H) was accepted. [Study Root Service](https://dicom.nema.org/medical/dicom/2026e/output/chtml/part04/chapter_C.html) · [Role Selection](https://dicom.nema.org/medical/dicom/current/output/chtml/part07/sect_D.3.3.4.html)
- Study keys are `StudyInstanceUID`, `PatientID`, `PatientName`, `StudyDate`, and `AccessionNumber`. Series keys are `SeriesInstanceUID`, `Modality`, and `SeriesNumber`. Image keys are `SOPInstanceUID`, `SOPClassUID`, and `InstanceNumber`. The SCP returns empty values for missing optional attributes, and deduplicates Study and Series entries by their unique UIDs. Archive files with missing or empty Study or Series Instance UIDs are rejected during indexing with `invalid archive`.
- Without negotiating Relational Query, keys at the current level and unique UID keys at parent levels are permitted. `SERIES` requires a single parent Study UID, and `IMAGE` requires a single parent Study UID and Series UID. Matching supports single values, empty values, UID lists (`\`-delimited), and `*`/`?` wildcards on non-UID strings. ASCII comparison is case-sensitive. The current level of MOVE and GET accepts a single UID or a UID list up to 8,192 bytes including delimiters. FIND UID lists are subject to the overall 16,384-byte identifier limit. Invalid identifiers are rejected by the SCP with `0xA900`, and the SCU samples also filter invalid inputs before sending.
- FIND sends `0xFF00` with an identifier for each match and `0x0000` at the end. Pending identifiers carry the requested keys, query level, the unique UID of that level, and Retrieve AE Title `(0008,0054)` in ascending tag order. Retrieve AE Title is set to the request's Called AE Title. The SCU prints known keys from structurally valid responses, including `RetrieveAETitle=value` when present.
- The final status of MOVE and GET is `0x0000` when all sub-operations succeed or there are 0 matches, `0xC001` (decimal `49153`) when all fail, and `0xB000` when there are partial failures or warnings. The Salus SCP includes completed/failed/warning counts in the final response. If any instances failed, it sends the Failed SOP Instance UID List; if there are only warnings, the identifier is omitted. Before sub-operations begin, unregistered MOVE destinations are rejected with `0xA801` (decimal `43009`) and invalid MOVE/GET identifiers with `0xA900` (decimal `43264`), both with `0/0/0` counts and no identifier.
- Pending responses for MOVE and GET require remaining, completed, failed, and warning counts. The SCU ignores the remaining count in final responses. Final Success and Warning responses require all three completed/failed/warning counts. Failure (`0xAxxx`, `0xCxxx`) responses may include all three counts or omit all three. When counts are present, output is `status <status> completed <completed> failed <failed> warning <warning> released`; when omitted, `status <status> released`. Status is printed in decimal.
- Failure responses may omit the identifier. Warning responses with a failed count of 1 or more require an identifier. When a Failure or Warning response includes an identifier, the SCU reads the Failed SOP Instance UID List and prints `failed-uids UID[\UID...]` before the status line. Identifiers are not allowed on Success or Pending responses. Missing required counts or failed UID lists, or identifiers inconsistent with the status, produce `move failed` or `get failed`.
- In C-GET, if both syntaxes are proposed in a single CT Storage context, Implicit VR Little Endian is accepted. Flat Explicit VR archive files are converted with the existing C-STORE converter, preserving UIDs and pixel bytes. If Explicit VR is also accepted in a separate context, that context is preferred for Explicit archive files. An archive file that cannot be sent on any accepted context fails only that sub-operation—for example, an Implicit VR archive file with only an Explicit VR context, or an Explicit VR archive file containing SQ/UN elements with only an Implicit VR context.
- Sub-operation C-STORE requests preserve the Priority of the MOVE or GET request. In C-MOVE, if connecting/negotiating with the destination or receiving a C-STORE response fails, that instance is counted as failed and the remaining sub-operations continue. When a C-STORE response is received, completed/failed/warning counts are tallied from its status. Regardless of how the Storage Association releases, the same Q/R Association remains able to handle subsequent requests.
- Identifiers are limited to 16,384 bytes, file paths to 4,096 bytes, and each indexed key value to 256 bytes. Archive files are not replaced while running. Patient Root, Modality Worklist, date range matching, sequence matching, C-CANCEL-RQ, and production storage policies are out of scope. Protocol errors never print identifiers or patient names. SCU results are written to stdout.

## Protocol and Errors

- UL header and item lengths are big endian. Command Set fields are always Implicit VR Little Endian regardless of negotiated transfer syntax. [PS3.8 §9.3](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/sect_9.3.html) · [PS3.7 §9.3.5](https://dicom.nema.org/medical/dicom/current/output/chtml/part07/sect_9.3.5.html)
- The SCP accepts A-ASSOCIATE-RQ bodies up to 65,536 bytes and checks the header length before allocating memory for the body. Up to 128 presentation contexts may be proposed using odd IDs 1–255. Every proposed context receives one of acceptance (0), unsupported abstract syntax (3), or unsupported transfer syntax (4).
- The SCU maps A-ASSOCIATE-AC presentation context results by ID. Unproposed IDs, duplicate IDs, or acceptance of an unproposed transfer syntax are protocol errors. User Information sub-items are read in any order, and unrecognized items with valid lengths are skipped.
- Both SCP and SCU validate every Role Selection (54H) item: body length must be at least 5 bytes, the UID length plus 4 bytes must equal the body length, and both role bytes must be 0 or 1. Identical role items for CT Image Storage are deduplicated; conflicting role items are a protocol error. Other SOP Classes are checked structurally only, ignoring role values and duplicates.
- The Q/R SCP sends a role response when it accepts a CT Storage context and the requestor proposed the CT SCP role (`SCP=1`). If `SCP=0`, the association may still be accepted, but the reverse C-STORE role is not negotiated. Echo SCP and Storage SCP respond with their normal association acceptance to valid role proposals including `(SCU=0, SCP=0)`. The C-GET SCU proposes only the CT SCP role; a response granting the CT SCU role is a protocol error.
- The P-DATA-TF receive body limit is 16,384 bytes and the command receive limit is 1,024 bytes. Commands spanning multiple PDVs or PDUs are reassembled within the same context. Outgoing transmissions respect the P-DATA-TF body limit advertised by the peer in Maximum Length (51H). [PS3.8 Annex D](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/chapter_D.html) · [PS3.8 Annex E](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/chapter_E.html)
- `peer-eof` is an EOF before a new PDU starts; `truncated-pdu` is an EOF mid-frame. Format violations send A-ABORT and print `protocol-error`. If the peer sends A-ABORT, the program prints `peer-abort` and closes. Examples wait 10 seconds for a connection and enforce a 3-second timeout on reads and writes per request after connecting.
- The protocol is split into Salus modules for [byte boundaries](dicom/wire.sal), [association and context negotiation](dicom/ul.sal), [Command Set and PDVs](dicom/dimse.sal), and [Verification flow](dicom/verification.sal).

## Multi-Association TLS 1.3 PACS Daemon (`pacs_scp.sal` / `pacs_scu.sal`)

Alongside the pure-Salus single-association examples above, [pacs_scp.sal](pacs_scp.sal) and [pacs_scu.sal](pacs_scu.sal) demonstrate native `salus.dicom` FFI integration for multi-association TCP and TLS 1.3 mTLS C-ECHO/C-STORE over large (`> 2 MiB` PixelData), nested `SQ`, Implicit/Explicit VR LE, and Korean-charset DICOM Part 10 datasets:

```sh
compiler/prototype/build/salus build -o /tmp/pacs_scp examples/dicom/pacs_scp.sal
compiler/prototype/build/salus build -o /tmp/pacs_scu examples/dicom/pacs_scu.sal
/tmp/pacs_scp tls SALUS /tmp/received /tmp/scp.port 3 server.pem server.key ca.pem
```

## Bidirectional Validation with Independent Peers

Create a separate Python virtual environment to cross-check pynetdicom Verification, CT Image Storage, and Study Root Query/Retrieve SCUs and SCPs against all three Salus engines. The tests verify returned Message IDs and statuses, clean release, split TCP headers and multiple PDVs, context rejection and invalid lengths, file archival, and identical/conflicting retransmissions. pydicom verifies the archived files' UIDs, transfer syntax, image position, and pixel bytes.

```sh
work=$(mktemp -d)
python3 -m venv "$work/venv"
"$work/venv/bin/python" -m pip install -r tests/dicom/requirements.txt
"$work/venv/bin/python" -IB -m unittest discover -s tests/dicom -v
```

DCMTK validation uses the Test SCU and PACS roles from [kcenon/dcmtk-docker](https://github.com/kcenon/dcmtk-docker), without installing DCMTK separately. The pinned external repository revision is `3ff75935d622039c0317ffb44fdd7df96c10cfbd`, and the image built from its Dockerfile is passed in. The Salus build image installs GCC, Clang, Make (supporting C++20), and Python 3. Both peers communicate solely over loopback inside the same container network namespace, without publishing DICOM ports to the host.

```sh
peer=$(mktemp -d)
git init "$peer"
git -C "$peer" fetch --depth=1 https://github.com/kcenon/dcmtk-docker.git 3ff75935d622039c0317ffb44fdd7df96c10cfbd
git -C "$peer" checkout --detach FETCH_HEAD
docker build -t salus-dcmtk-validation:3ff7593 "$peer"
docker build -t salus-test-toolchain:trixie - <<'EOF'
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends g++ clang make python3 \
    && rm -rf /var/lib/apt/lists/*
EOF

SALUS_DOCKER_TOOLCHAIN=salus-test-toolchain:trixie \
  SALUS_DCMTK_IMAGE=salus-dcmtk-validation:3ff7593 \
  bash tests/dicom/test_dcmtk.sh
```

Inside a Linux container, C-ECHO was verified bidirectionally against DCMTK 3.6.9 across all three Salus engines. C-STORE was cross-checked bidirectionally across all three engines and both transfer syntaxes, confirming success and clean release in all 12 cases. Received files on both sides were reopened with `dcmdump` to compare file meta and dataset SOP UIDs, transfer syntaxes, LPS position/orientation, 2×2 dimensions, and the 8 raw pixel bytes. Study Root query and retrieve are also verified bidirectionally across all three engines by the same script: DCMTK `findscu`/`movescu`/`getscu` connect to Salus `qr_scp`, and Salus `find_scu`/`get_scu`/`move_scu` connect to DCMTK PACS (`dcmqrscp`). The PACS C-MOVE destination is DCMTK `storescp` registered via dcmtk-docker's `EXTRA_PEERS`. The tests check the Retrieve AE Title in C-FIND responses, `A801H` for unregistered destinations, and the UIDs and pixels of received files. The large association request sent by default by `getscu` (121 presentation contexts) and the acceptance response from `dcmqrscp` are [captured](../../tests/dicom/captures) and replayed in the pynetdicom test suite as well. Normal execution and Salus compilation do not require any independent test peer. [Docker Interoperability Test](../../tests/dicom/test_dcmtk.sh)
