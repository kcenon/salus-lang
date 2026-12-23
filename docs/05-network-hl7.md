# 05. Medical Standard Library ①: Network · HL7

## 5.0 Library Map

Current execution evidence consists of ACKs, final FHIR `Patient` resources, and audit records for 8 synthetic ADT A01 messages. The Salus handler computes the message processing result, while a Python receiver adapter handles TCP/FHIR communication and the SQLite journal. A Rust reference implementation and the three Salus engines are compared against fixed expectations, and tests using HAPI FHIR separately record the server version and restart points. The map below also includes APIs the language library will provide going forward. [A01 execution method and observed results](prereg/m2-a01-equivalence.md)

![Salus Standard & Medical Library Architecture](images/diagrams/med-library-map.svg)

| Module | Scope & Responsibilities | Spec |
|---|---|---|
| `std.net` | tcp · udp · tls · dns · http(1.1/2) · timeouts · retries · backpressure | §5.1 |
| `med.units` | UCUM dimensions, Quantity, display & input formatting policies | §5.0 |
| `med.phi` | `Phi<T>` · `Secret<T>` · masking · pseudonymization · read auditing | §5.6 |
| `med.audit` | Hash-chained audit log · decision/deferred audits · IHE ATNA export | §5.6 |
| `med.alert` | Technical alerts · study grouping · escalation · path heartbeat | §5.7 |
| `med.ops` | Operator HTTP API · reconciliation CLI · review export | §5.7 |
| `med.workflow` | Order/patient ledgers · work journal · quarantine · reflection log · outbox | §5.8 |
| `med.coding` | LOINC · SNOMED CT · ICD-10 · KCD · institutional systems | §5.5 |
| `med.hl7.v2` | Message model · versioned segments · MLLP · original/enhanced ACK | §5.2 |
| `med.fhir` / `med.cda` | FHIR R4/R5 JSON/XML · REST · SMART · FHIRPath · CDA R2 [opt] | §5.3–5.4 |
| `med.dicom` | Data model · PS3.6 dictionary · Part 10 files · codecs · de-id | [06](06-pacs-3d.md) |
| `med.pacs` | DIMSE SCU/SCP · archive storage · DICOMweb | [06](06-pacs-3d.md) |
| `med.image` / `med.render` | Volume · `Point3<Lps/Ras>` · measurement / WebGPU MPR & UI | [06](06-pacs-3d.md) |

## 5.1 Network: Secure by Default

| Item | Default | To Override |
|---|---|---|
| Transport security | TLS 1.3 preferred. TLS 1.2 (approved cipher suites) allowed via configuration; TLS 1.1 and below forbidden. Certificate verification is mandatory. Behavior in isolated networks that cannot reach revocation checks (OCSP/CRL) is specified in configuration. TLS is not implemented from scratch; a vetted implementation is used as SOUP [CL-49] | Requires both `bind_plaintext`/`connect_plaintext` and `#[allow(plaintext, ...)]` (below) |
| Node authentication | First-class mTLS support (IHE ATNA node authentication) | — |
| Timeouts | Target v1 default timeouts apply to connect, write, mid-message read, and dedicated MLLP idle timeout/keepalive settings. Prototype scope enforces bounded per-operation connect/write/read timeouts, while synchronous connect `getaddrinfo()` is not deadline-bounded and idle/keepalive timers remain target P3 work | Values may be adjusted, but "infinite" does not exist [CL-09] |
| Message size & nesting | Protocol-specific size caps (HL7 messages, DICOM PDUs) and nesting depth caps (DICOM SQ, FHIR JSON) | Explicitly raise limits |
| Queues | Bounded, with backpressure | Adjust capacity |
| Retries | Exponential backoff + jitter, applied automatically only to idempotent operations | Specify via policy object |

```salus
import std.net.{tls, TcpListener};

let cfg = tls::ServerConfig::builder()
    .cert_chain_file("node.crt")?
    .private_key_file("node.key")?
    .client_auth(tls::ClientAuth::Required(ca: "hospital-ca.pem"))    // Enables mTLS to verify client certificates too.
    .build()?;

let listener = TcpListener::bind("0.0.0.0:2575", tls: cfg)?
    .read_timeout(30[s])
    .max_connections(64); // Caps simultaneous open connections to bound resource usage per receiver.
```

`Tls::from_env()` reads deployment settings (certificate paths, CA, allowed peers) from the environment to build the configuration above.

**Pragmatic compromise**: Hospitals have many legacy devices that support only plaintext MLLP or DICOM. Plaintext communication is therefore not impossible, but it cannot be hidden.

```salus
#[allow(plaintext, risk = "RC-021", phi = "plaintext-accepted",
        reason = "Analyzer LAB-03 does not support TLS; operates on isolated VLAN")]
let legacy = TcpListener::bind_plaintext("10.20.0.5:2576")?; // Exemption reason and control ID apply to this plaintext listener.
```

- Plaintext communication requires a risk control ID (`risk`) in **all safety classes** to compile, because it is a security rule independent of safety class. It is forbidden in Class C. [CL-49]
- To send PHI (e.g., HL7 messages) over a plaintext channel, a PHI policy must also be declared via `phi = "plaintext-accepted"`. Without this declaration, a plaintext socket rejects `Phi` ([03](03-safety.md) 3.7).
- On plaintext segments, AE Titles can be spoofed; therefore, AE allowlists and network segmentation are documented together as risk controls.
- All plaintext segments are automatically reported as a list in `salus audit` and the evidence package.

## 5.2 HL7 v2

### Message Model

```text
Message ─ Segment(MSH, PID, PV1, ORC, OBR, OBX, …) ─ Field ─ Repetition(~) ─ Component(^) ─ Subcomponent(&)
```

- Delimiters are read from MSH-1 and MSH-2 rather than hard-coded.
- Escape sequences are handled automatically by the parser:
  - Delimiters: `\F\ \S\ \T\ \R\ \E\`
  - Hexadecimal: `\X..\`
  - Highlighting: `\H\ \N\`
  - Character set switching: `\Cxxyy\ \Mxxyyzz\`
  - Locally defined: `\Z..\`
- Character set follows MSH-18 (`UNICODE UTF-8`, `KS X 1001`, etc.), and the internal representation is always UTF-8. Three caveats apply:
  - **Messages with empty MSH-18**: The standard treats this as ASCII, but in Korea many systems send CP949/EUC-KR without setting MSH-18. Therefore, a default character set can be overridden per interface in configuration.
  - **Scope of KS X 1001**: Single 2-byte precomposed Hangul syllables cover 2,350 characters; for example, `U+D7A3` falls outside that range. CPython's `euc_kr` can encode `U+D7A3` as an eight-byte combining sequence, but whether the peer device decodes that sequence back to the same character must be verified per interface. `UNICODE UTF-8` is recommended for new integrations. [Synthetic charset cases](../review/m1-hl7/README.md#synthetic-raw-hl7-corpus) · [CPython EUC-KR implementation](https://github.com/python/cpython/blob/v3.13.0/Modules/cjkcodecs/_codecs_kr.c#L50-L140)
  - **Decoding failure**: Never silently substitute replacement characters. Do not construct `Phi<PersonName>` from such a value; report an error instead. [CL-50]

### Three Access Levels

```salus
// (1) Dynamic path: concise path expression for quick scripting
let family = msg.get("PID-5.1")?;             // Path literal syntax is verified at compile time

// (2) Typed segment: generated from the version schema
import med.hl7.v2.v251.{AdtA01, OrmO01};
let adt: AdtA01 = msg.parse()?;
let name: Phi<Xpn>? = adt.pid.patient_name.first();   // PID-5 is automatically wrapped as PHI

// (3) Site-specific Z-segment
#[derive(Hl7Segment)]
#[segment("ZBD")]
struct ZbdBed {                              // Fields of a Z-segment default to Phi
    #[field(1)] #[not_phi] ward: St;         // Only explicitly annotated non-PHI fields are plaintext (allowlist)
    #[field(2)] #[not_phi] bed:  St;
    #[field(3)] isolation: Phi<Id>?;         // Isolation reason is health information
}
```

- The schema generator wraps identifying fields in `Phi<...>`: PID-3 (patient identifier), PID-5 (name), PID-7 (date of birth), PID-11 (address), PID-13/14 (phone), as well as personal details in NK1, GT1, and IN1. Free-text fields (TX/FT-typed OBX-5, NTE) may also contain names or numbers and are treated as `Phi` by default.
- Optional segments and groups are generated as `T?`. For example, the `PATIENT` group (`PID`) in `ORM^O01` is optional, so `orm.patient` has type `Patient?`.
- Version modules (`v231`, `v251`, ...) are separate. Mixing segments of the same name across versions is a compile error. [CL-51]
- The example order message uses `ORM^O01`, widely deployed since v2.3.1. IHE SWF.b (v2.5.1) uses `OMI^O23`.

### Parsing Policy

- **Receiving is strict by default.** Missing fields required for identification and orders (PID-3, MSH-10, ORC-1, OBR-4, accession number, etc.) are treated as errors [CL-21]. The response is `AE` with an `ERR` segment (Table 0357 code `101` "Required field missing").
- **Lenient handling is opt-in.** Syntactic deviations such as non-standard delimiters or trailing empty fields are accepted only when declared in a per-interface conformance profile, and even then are recorded as structured warnings (`ParseReport`). The robustness principle ("be liberal in what you accept") is being reconsidered for security and safety (RFC 9413). [CL-51]
- **Sending is strict**: The generator cannot emit messages that deviate from the schema. [CL-71]
- A helper is provided to detect duplicate retransmissions. The key is `(MSH-3, MSH-4, MSH-10)` rather than `MSH-10` alone, because multiple sending systems may produce overlapping `MSH-10` values.

### MLLP Server and Automatic ACK

```salus
module interface.adt;

import std.env;
import std.net.Tls;
import std.sync.Arc;
import med.hl7.v2.{mllp, Message, Ack};
import med.hl7.v2.v251 as v251;
import med.fhir.{Client, Smart};

export async fn main() -> Result<void> {
    // Server-to-server access uses Backend Services.
    // Shared across handlers via Arc captured with move; compiles even under borrowck pass 1 (08 8.5)
    let fhir = Arc::new(Client::connect(env::get("FHIR_URL")?, auth: Smart::from_env()?)?);

    mllp::Server::bind("0.0.0.0:2575", tls: Tls::from_env()?)?
        .on_message(move |msg: Message| {
            let fhir = fhir.clone();
            async move {                                                      // Future owns its captured values
                match msg.typed::<v251::Message>()? {
                    v251::Message::AdtA01(adt) => {
                        fhir.upsert(adt_to_patient(&adt)?).await?;            // Futures holding borrows await in place
                        Ok(Ack::accept(&msg))                                 // Signal processing success with MSA-1 AA.
                    }
                    other => Ok(Ack::reject(&msg, f"unsupported event {other.event()}")),  // Reply AR for unsupported events.
                }
                // If the handler returns Err, the server sends an ACK matching the error kind (below)
            }
        })
        .serve()
        .await
}
```

- **Choosing ACK codes** (original mode): [CL-51]
  - Content error: `AE`, with an `ERR` segment (Table 0357 code).
  - Unsupported message type, processing ID, or version: `AR`.
  - Transient failure such as FHIR server outage or internal error: `AR`, indicating the message could not be processed for reasons unrelated to its content. Whether the sender retries upon `AR` is defined by interface agreement. Returning `AE` for a transient failure can cause interface engines that wait for manual edits instead of retrying to drop messages.
- Enhanced mode (MSH-15/16, `CA`/`CE`/`CR`) is enabled via interface configuration.
- This example handles only `A01`. A real ADT interface must also handle events such as `A08` (update) and `A40` (merge). Rejecting unhandled events with `AR` can cause the sender to discard them, losing patient updates or merges.
- If the FHIR server is slow, ACKs are delayed as well. In production, it is recommended to persist the message first, send the ACK, and update FHIR via an outbox—the same architecture as the radiology gateway's job journal (5.8, [examples/radiology_gateway.sal](../examples/radiology_gateway.sal)).

### Converting v2 to FHIR

```salus
import med.fhir.r4;

fn adt_to_patient(adt: &v251::AdtA01) -> Result<r4::Patient> {
    Ok(r4::Patient {
        identifier: adt.pid.patient_identifier_list.iter().map(r4::Identifier::from).collect(),
        name:       adt.pid.patient_name.iter().map(r4::HumanName::from).collect(),   // Phi preserved
        birth_date: adt.pid.date_of_birth?.map(|ts| ts.date()),                       // Protected as Phi<Date> even after converting to date.
        ..r4::Patient::default()
    })
}
```

Default mapping rules follow the HL7 v2-to-FHIR Mapping Guide and can be overridden per institution.

## 5.3 FHIR

On a stored synthetic R4 dataset, expectations for required structure, value-less primitive extensions, and decimal lexical spelling are cross-checked. The observation scopes of public JSON Schema and `StructureDefinition` are also distinguished. [M1 FHIR corpus](../review/m1-fhir/README.md)

### Resource Types

- Resource types are generated from official `StructureDefinition`s:
  - `0..1` becomes `T?`, and `0..*` becomes `Vec<T>`.
  - Choice elements such as `value[x]` become enums.
  - Missing required elements are rejected at construction time. [CL-52]
- Versioned modules are separated (`med.fhir.r4`, `med.fhir.r5`).
- **Profile (IG) validation**: Declaring an IG package (`.tgz`) as a dependency enables `resource.validate(&profile)`. Domestic profiles are validated the same way. Because full FHIR validation (terminology bindings, invariants, slicing) is large in scope, initial releases provide structural validation while full conformance is verified in CI using the official validator.
- **Serialization**: Supports JSON (default) and XML. Unknown regular extensions are preserved verbatim. To ensure safe round-tripping, original decimal precision (e.g., `1.50`) and value-less primitive extensions (`_birthDate`) are also preserved. [CL-52]
- **`modifierExtension`**: Because a modifier alters the meaning of an element, it is not merely preserved and ignored. Accessing an element carrying an unknown modifier through a typed accessor returns `Err(UnknownModifier)` [CL-22]. For display-only use, receive it as `Unverified<T>` (FHIR R4 2.5.0.2).

### REST Client

```salus
let fhir = Client::connect("https://fhir.hospital.local/r4", auth: Smart::backend_services(&cfg)?)?;

let p: r4::Patient = fhir.read(&id).await?;
let labs = fhir.search::<r4::Observation>()
    .param("patient", &p.id)
    .param("code", loinc!("2345-7"))                // Typed code acts as search token
    .param("date", ge(today() - 30[d]))
    .stream();                                      // Stream following `next` links automatically

for await obs in labs {
    let obs = obs?;
    if let Some(q) = obs.value_quantity() {
        let glucose: f64[mg/dL] = q.as_unit()?;     // Validates UCUM code into unit type; mmol/L fails dimension check with Err (see 03 3.5 for molar conversion)
        trend.push(obs.effective_time(), glucose);
    }
}
```

- Supports transaction bundles, conditional create (`If-None-Exist`), conditional update (`PUT [base]/[type]?[search params]`), `_include`, and optimistic locking using `ETag` and `If-Match`.
- **Three-way write outcomes**: Errors on write requests report whether the write may have taken effect. They distinguish confirmed **failure** (failure before sending the request, or responses defined as not processed by the server) from **uncertain** (post-send timeout or disconnect, server errors with undefined semantics). Unclassifiable errors are treated as uncertain. A read error before writing has nothing to apply and is a failure; an error after sending a write within the same request is uncertain even if it occurs while reading the response. Which responses count as failure will be listed in P3 based on the FHIR R4 specification (5.8, [08](08-roadmap.md) 8.11). [CL-53]
- Built-in SMART on FHIR EHR Launch flow and Backend Services flow (client credentials + JWT):
  - User-facing apps (such as viewers) obtain user context via App Launch (EHR launch or standalone launch, PKCE).
  - Backend Services is used strictly for server-to-server access without a user. Web (`wasm`) clients are public clients and have no safe place to hold private keys.
- FHIRPath: `fhirpath!(...)` literals are parsed and type-checked at compile time.

## 5.4 CDA (Optional Module)

- Generates and parses CDA R2 documents (such as domestic Health Information Exchange documents).
- Generates types from Template IDs and integrates with digital signatures and encryption.

## 5.5 What Is Visible in the Interpreter

- `--trace=net` (HL7 decoding belongs to the `net` category, [04](04-dual-execution.md) 4.4.4)
  - Decodes received messages into a segment tree (with PHI masked).
  - Displays ACK round-trip time and parsing warnings alongside.
- Event breakpoints: "break on receiving `ADT^A08`", "break right before sending an `AE` ACK".
- `salus replay`: Replays `.salrec` recordings deterministically. Message archives or plaintext pcaps can be re-fed as input, but identical execution is not guaranteed ([04](04-dual-execution.md) 4.4.5).

## 5.6 Audit Logging

```salus
audit::record(Event::PatientRecordAccess {
    who:     user.id(),
    from:    session.peer_addr(),   // Client endpoint info
    patient: p.id.clone(),          // Sends actual identifier to hospital audit store (secure channel)
    action:  Action::Read,
    purpose: Purpose::Treatment,
})?;                                // Timestamp attaches automatically on write; if logging fails, returns Err and aborts access
```

- **Why real identifiers are used**: The purpose of auditing is to answer "who viewed which patient's record." Therefore, records sent to the hospital audit repository contain real patient identifiers (IHE ATNA `ParticipantObject`), transmitted strictly over a secure channel such as TLS syslog.
- **Exported copies are pseudonymized**: Copies exported to the manufacturer are pseudonymized. This pseudonymization is a technical measure and is distinct from the pseudonymized-information exception under the Personal Information Protection Act (Article 28-2 et seq.).
- **Scope of access logs**: Access logs under Article 2(3) of the Standards for Measures to Ensure the Security of Personal Information include the accessor's identifier, access date/time and access location, information on the data subject processed, and details of tasks performed. "Access" refers to a state of being connected to the system capable of sending or receiving data. The read audit above is an example of recording one such task; in deployment, if the access timestamp differs from the read-event timestamp, the access timestamp is recorded separately. [Notice No. 2026-9 text](https://www.law.go.kr/LSW/admRulInfoR.do?admRulSeq=2100000281400)
- **Retention and inspection**: Under Article 8(1), personal information controllers must retain and manage access logs of persons accessing the system (excluding data subjects' own access) for at least 1 year. A 2-year minimum applies to systems processing personal information of 50,000 or more data subjects, systems processing unique identifying or sensitive information, or controllers that are facilities-based telecommunications business operators registered or reported under Article 6(1) of the Telecommunications Business Act. Controllers must establish and execute an internal management plan specifying the frequency, method, and follow-up procedures for inspecting personal information handlers' access logs and downloads, and implement secure storage measures to prevent forgery, alteration, theft, or loss of logs (Article 8(2)–(3)). Salus's audit records and transmission paths can be used for these measures; the controller verifies applicable provisions and effective dates to configure actual logging scope, retention, and inspection settings. [Article 8 and Addenda text](https://www.law.go.kr/LSW/admRulInfoR.do?admRulSeq=2100000281400)
- **Hash chain**: Each record includes the hash of the preceding record, enabling detection of deletion or tampering of intermediate records. However, truncation of the tail or recomputation of the entire chain cannot be detected without an external anchor; therefore, signed checkpoints are periodically sent externally (remote syslog, WORM storage). [CL-54]
- **Transport format**: Sent to the hospital audit repository in IHE ATNA format (audit message + TLS syslog, RFC 5425). Can also be emitted as FHIR `AuditEvent`.
- **Operational records retained in compiled mode**: Three channels—audit logs, security events, and diagnostic metrics ([04](04-dual-execution.md) 4.5.3). All three record only items explicitly specified in code. Technical alerts, the operator boundary API, and review exports are output channels rather than logs, and appear alongside them in the allowlist of 04 4.5.3. [CL-67]

## 5.7 Operator Boundary API and Technical Alerts (v1)

The UI for v1 products is built outside Salus ([08](08-roadmap.md) 8.14). Salus provides the HTTP API (`med.ops`) consumed by the UI and technical alerts (`med.alert`). Below is the minimum specification serving as the basis for stubs and tests; detailed schemas will be finalized in P3.

| Resource | Operations | Role |
|---|---|---|
| Quarantined / Pending-Audit items (5.8) | List, detail (headers), assign order, release, discard, review export, open study-level correction (for study-conflict items). Assigning/releasing pending-audit items is allowed only via the emergency action path | Reconciliation operator |
| Correction tasks (5.8, per study) | List, detail (headers, changed order, jobs in the study and each job's revision, study reflection record: Primary Archive and FHIR each as reflected / possibly reflected / none / retracted; if possibly reflected, query result), correct (assign another order, change FHIR registration target or retract), keep decision, enter institutional PACS check result (when archive uncertainty cannot be resolved by query), review export (while originals remain in quarantine store; archived images are viewed in the institutional PACS) | Reconciliation operator |
| Unarchivable items and retracted-with-original items (5.8) | List, detail (headers of received original, primary archive record; if unknown object, its hash and headers; if retracted, retraction decision), review export, discard (explicit decision that deletes the original without altering the study reflection record or correction task). Handling objects in the primary archive follows institutional PACS procedures | Reconciliation operator |
| Dead-letter queue items | List, cause, study reflection record, reprocess (re-decide if revisions changed, otherwise re-run initiation check), discard | Operations staff |
| Alerts | List, acknowledge, escalation history | Operations staff |
| Configuration changes | Propose, preview (sample messages), approve (two-person approval for patient-matching settings), roll back | Config operator, approver |

**Response contract**

- Values carry the raw value, the display string formatted via `med.units` display policy, and the update timestamp, preventing external UIs from re-formatting numbers and allowing stale values to be recognized.
- PHI enters responses only through the display policy: masked values in list views, policy-permitted values in detail views. [CL-55]
- Errors return an error code and a PHI-free message. [CL-55]

**Authentication, session, and auditing**

- Authentication integrates with the hospital's identity system (e.g., OIDC). Role-based permissions restrict actions such as releasing from quarantine to authorized roles. [CL-55]
- For browser clients, CSRF protection and CORS policies are enforced, with short token lifetimes. [CL-55]
- `med.ops` expires operator sessions server-side after a configured work-idle period, blocking access and requiring re-authentication [CL-55]. Article 6(4) of the Notice requires controllers to take necessary measures such as automatic session blocking when a personal information handler does not process work for a certain period. The Notice does not specify a universal idle duration; how work activity is judged, the idle timeout value, and UI PHI masking/locking are configured by the operating controller. [Article 6 text](https://www.law.go.kr/LSW/admRulInfoR.do?admRulSeq=2100000281400)
- Authorized users accessing externally via an information and communications network must use secure authentication means; data subjects are excluded from Article 6(2). For systems processing personal information of data subjects who are not information and communications service users, either secure access means (such as VPN) or secure authentication means may be applied. The controller verifies external access boundaries in the deployment environment and configures authentication/access controls matching Article 6(2). [Article 6(2) text](https://www.law.go.kr/LSW/admRulInfoR.do?admRulSeq=2100000281400)
- The unit of auditing is what the API can observe: "delivering patient details to an authenticated user session." If an audit record cannot be written, both detail delivery and any action on that patient are refused. [CL-55]
- **Emergency action path**: Even during an audit buffer outage, urgent actions such as releasing an emergency study may be necessary, so an emergency action path is provided:
  - Detail viewing required for the action is also opened through this path so operators never assign without seeing identifying information. Assignment still shows both identifiers side by side and requires a confirmation step.
  - Emergency assignment still undergoes study-level comparison (5.8). For a study with an open correction task, this path may make a study-level correction decision (correction during audit outage in 5.8). Products that do not enable this capability immediately display "Cannot correct during audit outage" and escalate the alert.
  - Restricted to designated roles and requires entering a reason.
  - Records are written to the deferred audit log and merged into the audit log upon recovery. The deferred audit log is a durable local log separate from the failed audit buffer; because it contains real identifiers, it is encrypted and access-controlled ([04](04-dual-execution.md) 4.5.3). Audits for images received during an audit outage are also recorded here ([03](03-safety.md) 3.7).
  - Using this path raises a high-priority technical alert and is time-bounded. [CL-55]
  - Because filling the disk to trigger an audit outage opens this path, it is included in the threat model and G3b test scope.
  - Whether to enable it is decided by the product's risk analysis.
- This API and the reconciliation CLI are targets of threat modeling, fuzzing, and penetration testing (08 8.6).

**Technical alerts (`med.alert`)**

- `raise` returns a `Result`. On failure, it is recorded via diagnostic metrics and security events. Periodically re-evaluated alerts (such as quarantine dwell-time alerts) compensate for transient failures.
- Alerts are grouped by code and grouping key, tracking occurrence counts. Alert sinks and grouping keys reject `Phi` at the type level [CL-26].
- Acknowledgment applies only to occurrences up to that point; new occurrences afterward alert again. A grouped alert closes only when all underlying items are resolved. Safety-related alerts (quarantine, pending audit, correction task, dead-letter queue, registration delay, uncertain outcome) include a PHI-free per-study surrogate key alongside the reason in the grouping key to track per study. When additional images arrive for the same study, the count increments and re-alerts if already acknowledged (since additional images for a study under correction do not go to the primary archive). Dwell time is also evaluated per study.
- Provides priority, latching until acknowledged, escalation timers, delivery confirmation, and notification-path heartbeats. Acknowledgment is received via the API above [CL-24]. Priority and escalation paths are configured by the product.
- Events that raise technical alerts are listed below (referenced by other documents):
  - Audit buffer outage
  - Dwell-time exceedance in quarantine or pending audit
  - Registration delay: dwell-time exceedance in pending registration (prolonged FHIR outage)
  - Dwell-time exceedance in in-progress states (Archiving, Sending)
  - Uncertain outcome: external-effect uncertainty not resolved within the configured time
  - Creation of a correction task, quarantine due to study conflict or content conflict, unknown archive content (Unarchivable)
  - Dead-letter queue backlog
  - Audit outbox delivery delay
  - Supervisor restart abandonment

## 5.8 Radiology Gateway Job Journal and Order Changes (v1)

In the radiology gateway ([examples/radiology_gateway.sal](../examples/radiology_gateway.sal), P3b), receipt, matching, archival, and FHIR registration occur with time gaps in between. During those gaps, the process may crash, orders may change, or external system responses may be lost. Below is the contract of `med.workflow`, followed by the example and the M4 reference implementation. Expected outcomes for every state-event combination are specified in the [transition table](../spec/gateway-transitions.md). Any discrepancy between this section and the transition table is a defect, and until fixed, the more conservative (holding) behavior applies. Detailed schemas will be finalized before P3b starts.

**What changes in a single transaction**

- The order ledger, job journal, quarantine index, study reflection record, outbox, and audit outbox live in a single workflow DB. Transactions run at serializable isolation, preventing write skew where two decisions for the same study commit without seeing each other.
- Only a single gateway process attaches to one workflow DB (v1). A second process is prevented from starting via a DB lock (mechanism finalized in P3b), ensuring restart recovery never rolls back in-progress work of another live process. [CL-29]
- Order updates, job state transitions, and outbox enqueue/dequeue are all transactions in this DB, so intermediate states like "archived but no registration job" are never committed.
- Every `med.workflow` API that mutates a job's state increments the job's revision (`job_rev`) and writes a transition record (job, old revision, new revision, cause) to the audit outbox in the same transaction. Application code does not write these separately, so every transition is recorded.
- Image originals live outside the DB in the quarantine store and primary archive. The original is written and `fsync`ed first, and the state referencing it is committed afterward.
- **External effects** are primary archive writes and FHIR create/update/retract operations:
  - An external effect is sent only after initiation. **Initiation** is the commit of the transaction claiming that effect (pre-archive check, pre-registration check). This transaction verifies the decision revisions (order revisions and patient revisions on which the decision relied, below) and study-level consistency (below). Together, these form the **initiation check**.
  - Initiation carries a deadline. The worker checks the deadline immediately before sending the request and does not send if expired (outcome: failure), bounding the window from initiation to dispatch. (It cannot prevent a process pause occurring after the deadline check.)
  - An order change committed after initiation does not cancel the in-flight request. That request runs to completion as an already-approved in-progress operation and is re-decided once its result arrives (the re-decide flag below).
  - The result API applies a result to job state only if the job revision still matches the revision at initiation. If another path (such as restart recovery) already rolled back the job, only the result record is written; the sent link is already recorded in the study reflection record at initiation.
- The workflow DB holds real identifiers (order patient identifiers, audit outbox records), and the quarantine store holds PHI images. Both therefore require the same protections as the deferred audit log (encryption at rest, access control, audit outbox integrity), assured by deployment configuration ([04](04-dual-execution.md) 4.5.3).

**Jobs and states**

One job corresponds to one instance (SOP Instance UID). After writing the original to the quarantine store, matching keys (accession number and issuer, patient identifier and issuer, Study Instance UID) are extracted and stored on the job. Key extraction never fails: malformed values are recorded as invalid keys and become a quarantine reason (`invalid matching key`) during matching, so images are never rejected because of key issues. Matching and re-decision operate on these keys (or on a human-specified link if one exists, below), so the original does not need to be re-read.

| State | Meaning | Next Step |
|---|---|---|
| Pending | Original written to quarantine store and job committed. C-STORE responds with success at this point | Decision |
| Quarantined | Matching failed or blocked by study-level comparison (reason: study under correction, study conflict). Sits in the reconciliation queue | Order arrival, A08/A40 → Pending (re-decide). Human assignment/release → Linked. If reason is study under correction / study conflict, also → Pending when that study's correction task closes |
| Pending Audit | Decision deferred because decision audit could not be written (receipt exception, [03](03-safety.md) 3.7). Shown in reconciliation queue as "audit unavailable" | Audit recovery → Pending. Assignment/release via emergency action path (5.7) → Linked |
| Linked | Matching succeeded and decision audit was written. Decision ID and order key/revision are recorded on the job | Pre-archive check → Archiving |
| Archiving | Archival initiated; writing to primary archive. If the job was already archived previously, only checks presence in primary archive | Success → Pending Registration; failure or uncertain → Linked. If re-decide flag is set → Pending regardless of outcome (never sent to dead-letter queue) |
| Pending Registration | Present in primary archive (a job carrying a retraction may not be, see Correction below). Has an outbox entry | Pre-registration check → Sending |
| Sending | Registration initiated | Success → Registered (or Retracted for a retraction decision); failure or uncertain → Pending Registration; permanent error → Dead-letter Queue. If re-decide flag is set → Pending regardless of outcome (never sent to dead-letter queue) |
| Registered | Registered in FHIR | Re-decide if order changes |
| Needs Correction | A job that had previously initiated an external effect failed re-matching or study-level comparison. Opens a correction task for the study | Human correction (below) |
| Retracted | Updated FHIR `ImagingStudy` to `entered-in-error` per human retraction decision | Terminal. If original remains (see Original's lifetime below), explicit human discard → terminal (deletes original at that time) |
| Unarchivable | An unknown object with the same SOP Instance UID exists in the primary archive, so this original cannot be archived under any decision (see Archive content conflict below). Original stays in quarantine store | Explicit human discard → terminal. The archive object is handled via institutional PACS procedures |
| Dead-letter Queue | A stage hit a permanent error or exceeded retry limits. Any link the job may have left externally remains in the study reflection record | Human reprocess → prior state of the stopped stage if revisions unchanged (re-runs initiation check), or Pending if changed. Discard → terminal |

**Grouped cases**: When a single study fulfills multiple orders (two or more accession numbers in Request Attribute Sequence), it is outside v1 automatic matching. If matching keys contain multiple accession numbers, the job is quarantined (reason: multiple orders) for human assignment. Human assignment records the study's jobs under one decision (same patient, multiple orders), recording each order's key and revision in the decision record.

**External-effect outcomes and idempotency**

- Libraries performing external effects (`med.pacs.store`, `med.fhir`) return three-way outcomes, which `med.workflow` result APIs (archive result, registration result) record verbatim:
  - **Success**: Confirmed applied.
  - **Failure**: Confirmed not applied. Includes pre-send failures (connection failure, initiation deadline exceeded, pre-write read error) and responses defined as not processed by the server. Primary-archive content conflict (below) is also a form of failure. Which responses qualify is specified from authoritative standards in P3 (`med.fhir`) and P3b (`med.pacs.store`) ([08](08-roadmap.md) 8.11).
  - **Uncertain**: Unknown whether applied. Includes post-send timeouts and disconnects, server errors with undefined semantics, unclassifiable errors, and errors thrown elsewhere after initiation. Any error after sending a write within a request is uncertain even if it happens during a read.
- **Content conflict on receipt**: If the same SOP Instance UID arrives again with different content, the previous copy is not overwritten. The new copy is preserved separately, quarantined (reason: content conflict), and raises an alert. `med.workflow` enforces this rule itself on receipt.
- **Primary archive writes** are non-overwriting (`med.pacs.store`). If the SOP Instance UID is absent from the primary archive, it is written; if already present, it is not overwritten. If the existing content hash matches the content being written, the result is success (idempotent); if it differs, it is an **archive content conflict**. An archive content conflict is a form of failure that reports both that this write was not applied and the hash of the content currently in the primary archive. Do not connect to an archive that cannot guarantee non-overwriting writes; the verification method is finalized before P3b starts (08 8.11).
  - Even for the same instance, the archived content varies by decision (see Attribute coercion below). Thus, re-archiving under a different decision after an uncertain archive can produce an archive content conflict (09 §9.15).
  - Upon receiving an archive content conflict, the instance's study reflection record is confirmed to the existing content, handled differently depending on what that content is:
    - If the existing hash matches **an attempt derived from this original** (the original as-is or with coerced attributes sent by this job), it is confirmed as that attempt's link. The instance is now confirmed to have an archived copy of this original in the primary archive.
    - Otherwise, it is **unknown archive content**—meaning a different object with the same UID (written by another system, potentially with different pixel data) is in the primary archive. It is not treated as an archived copy of this original. In study-level comparison, until a human handles the job, it is treated as a link differing from every decision. Because the job cannot be archived under any decision, it is held (reason: unknown archive content) and raises an alert (09 §9.16).
  - The job is held: an automatic job moves to Needs Correction; a job following a correction decision invalidates that correction decision so the task awaits human input again while displaying the confirmed record; if the re-decide flag is set, it moves to Pending. The original is not deleted. For unknown archive content, any subsequent human decision (reassign, change target, keep) ends that job as Unarchivable without archiving it, keeping the original until an explicit human discard decision—so a linking decision never implicitly discards the original.
  - Discovering unknown archive content via query (below) is classified identically to receiving an archive content conflict: the job is marked as conflicted with unknown archive content, and any subsequent human decision ends it as Unarchivable. Because the job is not in progress during a query, it is held at its next pre-archive check, invalidating any correction decision it was following; otherwise reassignment would hit the already-known conflict again and there would be no way to delete the original after retraction (09 §9.17).
- **Attribute coercion**: When the decision's patient differs from the header's patient (human assignment or correction; automatic matching succeeds only for the same surviving patient and thus does not trigger this), patient and order attributes are rewritten at archival time to match the decision, preserving original values in Original Attributes Sequence so the primary archive header matches the archiving decision. Idempotency is judged by the post-coercion content hash. Exact attributes and rules are finalized before P3b from DICOM/IHE standards (PS3.3, PIR) and verified by domain reviewers (08 8.11, 8.15 Decision 13). If not finalized, such instances are not placed in the primary archive in v1 and instead go to review export. Already-archived instances are not coerced again (primary archive correction is outside v1). [CL-78]
- All FHIR writes are conditional. A write reads the current resource, overlays this batch's content (see Registration content below), and sends the update conditioned on the version read. If no resource exists, it creates one conditioned on "does not exist yet" (conditional create). Lookup uses Study Instance UID, preventing delayed earlier requests from overwriting later writes.
  - **Registration content**: All jobs in a batch share the same decision link (order bundle and patient). The written content includes the target patient, instances, decision ID, and for each order in the bundle, the accession number (ACSN identifier) and procedure code (one order for automatic matching, multiple for grouped assignment; none for release without an order). R4 `ImagingStudy.identifier` and `procedureCode` have cardinality `0..*`. Updates replace the previous decision's accession numbers and procedure codes with those of the current decision. A retraction batch sets status to `entered-in-error` (see Correction below).
  - If the condition fails (version conflict), the write fails without writing. The client does not internally re-read and retry; retrying goes through the initiation check again. If conditional create returns an already-existing resource (did not create), that is also treated as a version conflict rather than success.
  - Written content includes the decision ID, so a write from a different decision creates a new version even if target and procedure codes are identical, causing delayed requests from earlier decisions to fail the version condition—even if the server skips no-op updates. If a delayed request from the same decision arrives, its content is identical so nothing changes. Decision IDs are non-PHI monotonic internal IDs; if a batch spans multiple decisions (with the same link), the latest ID is stored. The exact field location is finalized before P3b.
  - If the same decision has already been registered, FHIR is not updated again. Re-deciding assigns a new decision ID and writes a new version.
  - An automatic write fails (content conflict) without writing if the read `ImagingStudy` targets a different surviving patient than the decision or has status `entered-in-error`.
  - Conditional mechanisms (conditional create, `If-Match`) and how to verify server support are finalized before P3b from the FHIR R4 specification (08 8.11). Do not connect to servers lacking support.
- **Three ways uncertainty is resolved**:
  - Resending under the same decision succeeds.
  - Querying. For the primary archive, look up by SOP Instance UID: if present, confirm to the existing content (hash); if that hash does not match any attempt from this original, treat as unknown archive content (following the classification and transitions above); if absent, confirm "none" only when it is certain no delayed write can still apply (below). For FHIR, judge by conditional version: the study reflection record logs every sent FHIR attempt along with its conditional version (written right before sending). Reading the current version and content via query eliminates attempts whose conditional version precedes the current version, leaving only the current content and attempts whose conditional version equals the current version as possible states.
  - A subsequent conditional write (correction) succeeds, ruling out attempts conditioned on earlier versions.
  - When an attempt is confirmed failed, only that attempt's record is removed (other attempts with the same content and condition remain). When an attempt succeeds, attempts conditioned on versions earlier than the succeeded write are also removed.
  - Confirming "none" from an archive miss requires that no delayed write can still land for that instance. A local write inside the gateway process is no longer in flight once the call returns; a write sent to a remote archive may still be processed by the server after disconnect, so remote archives never confirm "none" by query (likewise for human checks in institutional PACS). Whether v1's primary archive is local or remote is decided before P3b (08 8.15 Decision 13).
- Originals in the quarantine store are deleted only after the job's archive stage succeeds or after human discard completes (including retraction of a job that left nothing externally, below). Archive-stage success means either archival success was committed, or the primary archive's content was confirmed by hash to come from this original and committed. If the process stops before deletion, the worker deletes it on startup. For all other jobs (Quarantined, Pending Audit, Dead-letter Queue, Needs Correction, Unarchivable, Retracted with original retained, uncertain archive, archive content conflict), the original is kept until then. Thus, every image acknowledged with C-STORE success exists in at least one place—either as the quarantine original or as content derived from that original in the primary archive (another object with the same UID in the primary archive does not satisfy this). Originals lingering in quarantine trigger dwell-time alerts (5.7), preventing the quarantine store from becoming a second permanent PHI image archive.
  - **Retracted with original retained**: A retraction decision ends as discard only for jobs confirmed at that time to have left nothing externally (see Correction below). The following jobs retain their originals even after ending as Retracted:
    - Jobs whose primary archive status was uncertain at retraction time (even if a later query confirms none or this original's content).
    - Jobs whose primary archive record was confirmed as this original's content but never completed the archive stage as success.
    - Jobs that conflicted with unknown archive content.

    These originals are deleted via explicit human discard, just like Unarchivable items. Discard deletes only the original and does not alter the study reflection record or correction-task closure conditions. Without this path, originals could never be deleted and would remain in quarantine forever (09 §9.17); dwell-time alerts surface them, and a deletion path allows closing the alert.
- When re-linking a job confirmed to have an archived copy of this original in the primary archive (archived marker set, or hash matched this original's attempt via conflict or query) through automatic correction or human reassignment, the archive stage does not write again; it only verifies the instance exists and its hash matches the confirmed record, because the original may already be deleted and primary archive instances are never overwritten. A hash mismatch is handled as unknown archive content (above). If the existing content's link differs from the decision, that instance is recorded as accepted when the correction task closes and handed off to institutional PACS procedures (see Correction below). If missing from the primary archive, it is an error and moves to Dead-letter Queue once retries are exhausted.

**Restart recovery** [CL-29]

- Workers (job journal, outbox) roll back their own stage's in-progress states on startup—both at process start and when the supervisor restarts a task:
  - Archiving rolls back to Linked; Sending rolls back to Pending Registration; if the re-decide flag (below) is set, either rolls back to Pending. Because the outcome was never committed, the rollback transaction records the result as uncertain and leaves the study reflection record (including sent attempt records) intact.
  - External effects are therefore always re-sent only after passing the initiation check again: even if a pre-crash request may have reached the server, revisions and study-level consistency are re-verified before resending.
  - If an original exists in the quarantine store with no job (crash after writing original, before committing), it is promoted to a Pending job using the same receipt rules (same instance = same job, content conflict = Quarantined) with keys extracted from the original. Concurrent receipt and recovery serialize on SOP Instance UID and content hash, yielding one job. Because C-STORE never responded, the modality may resend; the resent instance merges into the same job.
- One job's failure stays isolated to that job. External-effect outcomes are applied in three ways by the result API:
  - Archive content conflicts follow the handling above. Failure and uncertain roll back the in-progress state to its predecessor (Archiving → Linked, Sending → Pending Registration, or Pending if the re-decide flag is set). The study reflection record reverts to pre-initiation on failure and remains "possibly reflected" on uncertain. Retries occur after backoff; exceeding the limit moves the job to Dead-letter Queue and raises an alert.
  - Leaving an in-progress state via any path other than the result API (worker error handling, restart recovery) records the outcome as uncertain.
- Lingering in Pending Registration or Pending Audit (prolonged FHIR or audit outage), lingering in Archiving or Sending (unresponsive external system), or unresolved uncertainty triggers dwell-time alerts (5.7).

**Order revisions, patient revisions, and re-deciding** [CL-30]

- The order ledger maintains a revision (`rev`) per order. Revisions increment on ORC-1 change/cancel/discontinue, ADT A40 for that patient, and A08 modifying matching fields (identifiers and any secondary identifiers the product uses for matching). Grouped assignments re-decide if any order in the bundle increments its revision.
- The patient ledger also maintains a revision per patient. A40 increments the revision of every patient whose surviving patient changes (the merged patient and any patient already merged into it). A08 modifying matching fields increments that patient's revision.
- **Decision revisions** collectively refer to all revisions a decision relied upon, all of which are recorded on the decision:
  - Order revision for each order in the bundle.
  - Patient revision for each patient identifier relied upon in matching (both order patient and header patient for automatic matching; the human-chosen patient for human links).
  - A release decision (no order) relies solely on the patient revision; checking only order revisions would fail to re-decide released jobs after A40 (09 §9.17).

  Initiation checks and reprocess revision checks verify that all decision revisions still match current revisions.
- The transaction that increments a revision processes all jobs relying on that revision within the same transaction (jobs on that order for an order revision; jobs whose decision relied on that patient, including released jobs, for a patient revision), leaving zero gap between order/patient update and job invalidation:
  - Linked, Pending Registration, Registered jobs, and Quarantined jobs waiting on that order or patient return to Pending (re-decide).
  - Archiving and Sending jobs receive the re-decide flag; once their external effect finishes, they move to Pending regardless of outcome (success, failure, uncertain) and are never sent to Dead-letter Queue even if retries are exceeded. If registration succeeded, the registered revision is recorded on the job.
  - Pending Audit, Needs Correction, and Dead-letter Queue remain as-is: Pending Audit re-decides on audit recovery, Needs Correction is handled by a human (showing the changed order or patient), and Dead-letter Queue checks revisions upon reprocessing.
  - Revision-incrementing transactions and initiation transactions serialize in the same DB, so an effect never initiates on a stale revision; effects initiated before the revision change are re-decided via the flag above.
  - If a revision changes after executing a correction decision but before its effects complete, that correction decision is invalidated and the correction task awaits human input again—even if a job following that decision is in Dead-letter Queue (Dead-letter Queue is not terminal). Otherwise, reprocessing would see the revision change, re-decide and hold the job, while the still-valid decision would prevent the task from either closing or re-deciding (09 §9.16 A-9).
- **Expiration**: Expiration does not increment revisions. Expired orders are excluded only from matching new images; when re-deciding jobs already linked to an order, that order is still treated as live and remains eligible for revision increments. While jobs bound to a correction task are waiting, that study's orders are not treated as expired. Orders purged after the retention period no longer reflect later changes; the retention period is therefore chosen by the product and documented in the safety manual.
- **Re-deciding** runs the same matching and study-level comparison (below) as initial decision. A match succeeds if the order is live (not canceled/discontinued) and the job's patient identifier and order's patient identifier resolve to the same surviving patient via A40 merge records. Automatic re-matching of quarantined images (late orders, A08/A40) is a case of re-deciding.
  - Human-specified links (assign, release, reassign/change target/keep, grouped assignment) persist on the job as an order bundle and patient. Re-deciding such a job matches against that link rather than the header's matching keys (accession number, patient identifier):
    - Matches if all orders in the link (all orders in the bundle for grouped assignment) are live and each order's patient and the human-chosen patient resolve to the same surviving patient via A40 merge records. Fails if any order in the bundle is canceled/discontinued or patients diverge.
    - Release (no order) links to the surviving patient of the human-chosen patient.
    - Consequently, images handled by a human due to invalid matching keys, multiple orders, or patient mismatch do not trip on the same reason on subsequent revision increments (procedure code change, A40), nor do human-corrected studies re-enter correction tasks on every revision increment.
    - Images with malformed Study Instance UID cannot be grouped into a study and therefore cannot be assigned in v1; only review export and discard are permitted.
- The outcome depends on whether the job has ever initiated an external effect. This **initiation marker** is set when initiation commits, regardless of whether the effect actually landed externally.

| Re-decision Outcome | Never Initiated | Previously Initiated |
|---|---|---|
| Match (same patient content change, or confirmed same person via A40) | Write new decision audit and move to Linked | Automatic correction: write new decision audit and proceed with new revision. If already registered, update FHIR (switching target to surviving patient on A40) |
| Mismatch (changed to different patient, canceled/discontinued), or blocked by study-level comparison | Quarantined | Needs Correction: stop sending, open a correction task for the study, and raise an alert |
| Match, but decision audit cannot be written | Pending Audit | Pending Audit (do not move to Needs Correction; re-decide once audit recovers) |

- Automatic correction is restricted to cases where re-matching still yields the same patient or where the source system (ADT A40) confirms the same person. All other cases are decided by a human via the reconciliation CLI.

**Study-level consistency** [CL-30]

Automatic processing reflects a single study (Study Instance UID) to at most one link. The "same link" means the same order (or same human-assigned order bundle for grouped assignment) and a patient resolving to the same surviving patient via A40 merge records. Human release links to a patient without an order: `(no order, patient)`. Comparing only job states would miss links left externally by jobs now in Needs Correction or Dead-letter Queue; therefore, links reflected or possibly reflected externally (primary archive, FHIR) are tracked separately and compared against.

- The **study reflection record** tracks, per study, for the single FHIR `ImagingStudy` and each primary archive instance, the set of possible states (`none`, `reflected under link L`, `retracted`) derived from writes sent by the gateway and confirmed outcomes. A singleton set is confirmed (`reflected`, `none`, `retracted`); two or more states mean "possibly reflected." Decision ID is not part of the link, so two decisions with the same link count as one. A primary archive instance's link is that of the archiving decision (headers match via attribute coercion). Possible states in the primary archive are keyed by content (hash) rather than link, recording the link per content, because the same instance can have different content under different decisions; sent content hashes are logged per attempt. For FHIR, sent attempts and their conditional versions (see resolution methods above) are also stored.
  - If `none` is possible in the primary archive record, another system may have written a different object with the same UID into that slot. When the gateway observes this via conflict response or query, it confirms the record to the actual hash; if the hash matches no archive attempt from this original, the original is preserved ([transition table P-2, P-7](../spec/gateway-transitions.md#6-safety-and-liveness-properties)).
  - An initiation transaction adds the link (or content, for primary archive) to be sent to the set of possible states without removing or altering existing possible states. Success retains only what was sent; failure reverts to pre-initiation; archive content conflict confirms to existing content; uncertain leaves the set as-is (see resolution methods above).
  - Persists independently of job state: even if a job re-decides or moves to Needs Correction, Dead-letter Queue, or Quarantined, any link it may have left externally stays in this record.
  - Mutated only by outcomes and queries, except that when closing a correction task, accepted instances count under the correction decision's link (see Correction below).
  - Follows the same retention period as the order ledger; records for studies with open correction tasks are never purged until the task closes.
- **Comparison**: Decision transactions and initiation transactions check in the following order:
  1. When the study has an open correction task:
     - Jobs following that task's correction decision skip step 2, because a human decided after inspecting the study reflection record. Pre-registration checks still apply step 3's waiting and revision checks.
     - Other jobs are held at decision and pre-archive checks (reason: study under correction). At pre-registration checks, they wait rather than being held; such jobs belong to the next correction decision.
  2. All `reflected` / `possibly reflected` links in the study reflection record and all decided sibling jobs in the study (Linked, Archiving, Pending Registration, Sending, Registered) must share the same link as this decision. A `retracted` FHIR record is treated as differing from every automatic decision. Any mismatch holds the job (reason: study conflict).
  3. Pre-registration checks additionally verify: if any job in the study is mid-decision (Pending, Linked, Archiving) or another batch for the study is Sending, wait. Jobs with stale revisions return to Pending (re-decide). If decisions still diverge, decided jobs in the study are escalated to Needs Correction.
- Held jobs move to Quarantined if never initiated, or Needs Correction if previously initiated (which opens the study's correction task). Jobs quarantined for study under correction or study conflict return to Pending (re-decide) when the correction task closes. To assign such a job to a link different from the study's link, a human uses study-level correction.
- Undecided jobs (Quarantined, Pending Audit) do not participate in comparison as decisions, so one quarantined image or one-by-one human assignment does not block registering the rest. However, any link such a job may previously have left externally still participates via the study reflection record.

**Correction**

- Correction tasks are per study. One opens when any job in the study enters Needs Correction, or when a human chooses study-level correction from a study-conflict quarantined item.
- Task details include the study identifier, changed order, jobs in the study (including jobs bound to the task) with each job's revision, and the study reflection record (both primary archive and FHIR). Any "possibly reflected" entry includes query results; even if the query found nothing, it still displays as "possibly reflected."
- Correction begins with a human decision (decision audit). The decision record lists the study's jobs and their revisions; all Needs Correction jobs in the study must be included.
  - Will not execute while any job in the study is in progress (Archiving, Sending); wait for those effects to finish.
  - Will not execute if any job's revision differs from the decision record at execution time; re-inspect and re-decide. Jobs absent from the decision record (bound to the task after the decision) are excluded from this decision and re-decide after the task closes.
  - Reassigning another order or changing target moves jobs to Linked under the new decision and runs the normal stages, applying attribute coercion at archival if the patient differs from the header (above). Jobs that conflicted with unknown archive content end as Unarchivable under any correction decision without archiving (above). Even if a retraction decision groups such a job to carry FHIR retraction, its original is not deleted after ending as Retracted—it waits as Retracted with original retained for explicit human discard (see Original's lifetime above).
  - Registration retraction moves jobs to Pending Registration under the retraction decision, passing through pre-registration check and Sending; once the outbox updates FHIR `ImagingStudy` to `entered-in-error`, they end as Retracted. If the FHIR record includes `none` (initial registration uncertain), retraction conditionally creates an `entered-in-error` resource to claim the slot so a delayed initial registration cannot land afterward. Humans also use retraction for "do not register." Jobs that left nothing externally (primary archive confirmed `none` and not archived, and study FHIR record confirmed `none`) finish without entering Pending Registration, recorded as discarded in the retraction decision with originals deleted (shown as "discarded" in the UI before confirmation). If the study's FHIR record is not confirmed `none` (prior retraction or registration uncertain), even jobs with nothing in the primary archive join the retraction batch to carry FHIR retraction, ending as discarded with originals deleted upon retraction success; otherwise no write would resolve FHIR uncertainty and the task could never close (09 §9.15 A-5). Upon retraction success, jobs whose primary archive record is not confirmed `none` (possibly reflected, this original's content, unknown content) end as Retracted while keeping originals for explicit human discard (see Retracted with original retained above).
  - Keep is a correction that re-links under the current link: jobs move to Linked with a new decision ID and current revisions, run the normal stages, and end as Registered. Writing the new decision ID to FHIR blocks delayed earlier requests. The rationale is recorded in the decision audit.
  - Discard terminates the job but does not erase external link records (study reflection record).
  - Corrections modifying FHIR go through the same initiation checks, restart recovery, three-way outcomes, and outcome audits.
- A correction task closes only when all of the following hold:
  - Every job following the correction decision has ended in success (Registered, Retracted), human discard, or Unarchivable. Failure, retrying, and Dead-letter Queue are not terminal.
  - The study's FHIR record has no "possibly reflected" state.
  - The study's FHIR record matches the correction decision's outcome: reflected for that patient on target change / keep (or confirmed `none` if no job registered under that decision, e.g., all ended Unarchivable), or `retracted` on retraction (or confirmed `none` if nothing existed externally). With decision IDs, satisfying the first two conditions implies this one (09 §9.14), yet the closing transaction still verifies it and refuses to close if mismatched, re-displaying the task.
  - Primary archive records of the decision's jobs have no "possibly reflected" state. For archiving decisions, re-archiving from the original (idempotent) confirms it; for non-archiving decisions (retraction, discard), query confirms it, or if query cannot confirm, a human checks institutional PACS and records the result as a decision audit. In either case, `none` is confirmed only when no delayed write can land (above). If a remote archive can never confirm, the task stays open and surfaces via dwell-time alerts.
- The closing transaction does not alter the FHIR record. Already-archived instances whose link differs from the correction decision are recorded as accepted by the correction decision and handed off to institutional PACS procedures. Jobs bound to the task and jobs quarantined for study conflict return to Pending.
- **Retracted studies**: Never registered automatically. Images arriving later for a retracted study are quarantined for study conflict and handled by a human via study-level correction. Whether to reuse (revive) the retracted `ImagingStudy` or create a new resource is finalized before P3b from FHIR R4 and IHE standards (08 8.11); meanwhile, originals stay in quarantine and surface via dwell-time alerts (5.7).
- **Correction during audit outage**: If a study with an open correction task requires emergency handling during an audit outage, the emergency action path (5.7) may issue a study-level correction decision using a deferred decision reference. All other correction rules (in-progress jobs, job revisions, closure conditions) remain identical. Whether to enable this is decided by product risk analysis; if disabled, the reconciliation UI immediately displays "Cannot correct during audit outage" and escalates the alert.
- The gateway never automatically deletes or moves images already in the primary archive, as they may already be under clinical reading. Primary archive correction (such as IHE IOCM rejection notes) is outside v1 and follows institutional PACS procedures; instances whose link differs from the correction decision are listed in the correction item and decision record for handoff.

**When audits apply** [CL-28]

- **Decision audit**: Written first before every decision that creates or changes a patient link—automatic matching links and human assign, release, correct, and discard decisions. Archival and FHIR registration follow that decision.
  - Records include job ID and job revision, decision type, target patient, order key and revision (per order for grouped assignment), actor (human or automatic), and reason.
  - `audit::decide` writes the decision audit and returns a decision reference (`DecisionRef`). `DecisionRef` can be constructed only by `audit::decide` and is non-copyable (move-only). Ordinary audits such as read audits (`audit::record`) cannot construct this type.
  - `med.workflow` APIs that create a decision (link, assign, release, correct, discard) take and consume a `DecisionRef`, writing the decision ID (a copyable identifier) onto the job. Thus no code path can invoke these APIs without first writing a decision audit, nor apply a reference to jobs not listed in the decision record (one job for automatic matching; a study's jobs for human correction). At execution time, the API checks the reference's contents (jobs, job revisions, patient, order revisions) against the action and returns `Err` on mismatch, so a decision is never applied if the job changed after auditing.
- **Scope of authorization**: One decision authorizes only that exact link and subsequent archival/registration:
  - Retries and study-level registration use the decision ID stored on the job without needing a new decision audit; initiation checks verify decision revisions (order and patient revisions) against current revisions.
  - Once any decision revision changes, that decision authorizes nothing further; the job re-decides and writes a new decision audit.
  - Reprocessing from Dead-letter Queue retries the same decision and needs no new decision audit (the reprocess operation itself is audited). Discard is a decision.
- **Emergency action path** (5.7): Emergency decisions during an audit outage are written by `audit::decide_deferred` to the deferred audit log, returning a deferred decision reference (`DeferredDecisionRef`) accepted only by emergency-path APIs. The deferred decision ID is stored on the job, and archival/registration follow it. Upon audit recovery, deferred records merge into the audit log without creating new decisions.
- **Other audits via the audit outbox**: The following audits are written as "pending audits" inside the state-mutating transaction and dispatched after commit. Job transition records are written by `med.workflow` APIs (above) with one of the causes below; changes to the study reflection record are written the same way:
  - Receipt
  - Decision applied: written with the decision ID by the transaction recording the decision on the job (link, assign, release, correct, discard, keep)
  - Hold: Quarantined, Pending Audit, Needs Correction (with reason)
  - External-effect initiation: written by the initiation transaction
  - External-effect outcome: written by the result API (success, failure, uncertain); worker startup rollback transactions write uncertain
  - Uncertainty resolution: records whether resolved by same-decision success, query, correction conditional write, or human PACS verification
  - Re-decide flag set
- Thus only committed state changes appear in the audit log. Crashes before dispatch resend on startup; duplicates are eliminated by record ID when inserting into the audit buffer, and record IDs are also sent to the hospital audit repository so it can recognize redeliveries.
- Mismatches (Quarantined, Needs Correction) create no link and need no decision audit; during an audit outage, their hold audits go to the deferred audit log.
- During an audit outage, audits route to the deferred audit log (receipt exception, [03](03-safety.md) 3.7). Archival and registration of already-decided jobs continue during an audit outage, recording their initiation and outcome audits in the deferred audit log.
- **Determining execution**: Whether a decision was applied can be judged from the audit log alone; the job journal is used only for recovery. Because audit outbox records arrive asynchronously after commit, absence of a record alone is not conclusive:
  - Suppose decision `D` was made for job `J` at revision `v`. If the transition record leaving revision `v` of `J` has cause `D`, then `D` was applied; if its cause is not `D`, then `D` was not applied (because the applying transaction commits only when the job's revision matches the decision record, and only one transition leaves revision `v`).
  - If no transition record leaving revision `v` exists yet, the status is "pending verification"—the applying transaction has not committed, the record is in transit, or the job stopped after auditing and has not yet been reprocessed. Audit outbox delivery delays and job dwell times surface via alerts (5.7).
  - Each initiation record is followed by at least one outcome record (success, failure, uncertain); if none exists yet, it is pending verification. Crashing after the effect finishes but before commit leaves the outcome as uncertain.
  - Uncertainty is cleared by a resolution record. Note that when uncertainty is cleared by a correction conditional write, the audit log cannot tell whether the earlier request had briefly landed; what the audit answers is what can currently remain externally.

### Summary: Transactional Pipeline & 3-Outcome Recovery

![Imaging Gateway Transactional Pipeline & Correction Loop](images/diagrams/hl7-a01-pipeline.svg)

| External Effect Outcome | Archive Storage (`med.pacs.store`) | FHIR R4 (`ImagingStudy`) | Study Reflection Record & Quarantine Lifecycle |
|---|---|---|---|
| **Success** | Content hash verified in primary archive | Conditional create / `If-Match` version committed | Quarantine original deleted only after confirmed archive commit |
| **Failure / Conflict** | Connect/deadline failure or unknown object hash collision | Version conflict (`412`) or semantic mismatch (`entered-in-error`) | Retry backoff → Dead-Letter Queue, or **Unarchivable** (original retained) |
| **Uncertain** | Post-write timeout / crash before commit | Request sent but ACK/version confirmation lost | Stays in Study Reflection Log; resolved via same-decision retry, query, or conditional correction |

---
> **Language**: **English** | [한국어](05-network-hl7.ko.md)
