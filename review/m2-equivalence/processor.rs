// 로컬 동기식 ADT A01 리허설이다.
//
// 배치 모드: `processor DIRECTORY`는 stdin에서 MLLP 프레임을 읽고 stdout에 MLLP ACK 프레임을 쓴 뒤,
// 마지막으로 Patient 및 감사 싱크를 새 디렉터리에 쓴다.
//
// 워커 모드: `processor --worker`는 Salus 핸들러 레코드 프로토콜(admission.sal /
// salus_transport.py Stores.dispatch 참조)을 사용해 정확히 하나의 요청을 처리한다.
// stdin은 CR로 끝나는 원시 ER7 메시지 + LF, 이어서 10진수 서수 + LF를 전달한다.
// stdout은 GET/PUT/PATIENT/AUDIT/ACK 레코드를 전달하며, GET에는 LF 레코드 하나로 응답한다.
use std::collections::{BTreeMap, HashMap};
use std::fs::{self, File};
use std::io::{self, BufRead, BufReader, Read, Write};
use std::path::Path;
use std::process::ExitCode;

const VT: u8 = 0x0b;
const FS: u8 = 0x1c;
const CR: u8 = b'\r';
const LF: u8 = b'\n';
const MAX_FRAME: usize = 1 << 20;
const MAX_ORDINAL: usize = 12;
const MAX_STORE_VALUE: usize = 3 * MAX_FRAME;
const HL7_CLOCK: &str = "20261119010000+0000";
const JSON_CLOCK: &str = "2026-11-19T01:00:00Z";

struct Fail;

impl From<io::Error> for Fail {
    fn from(_: io::Error) -> Self {
        Fail
    }
}

fn is_token(s: &str) -> bool {
    !s.is_empty()
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"._-".contains(&b))
}

/// FHIR 식별자: [A-Za-z0-9\-\.]{1,64}
fn is_fhir_id(s: &str) -> bool {
    (1..=64).contains(&s.len())
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'.')
}

/// 다른 제어 문자가 없는 CR 종결 텍스트다(전송 계층 검사와 일치한다).
fn is_wire(s: &str) -> bool {
    s.ends_with('\r') && !s.chars().any(|c| c.is_control() && c != '\r')
}

struct Sequence {
    ack: u64,
    patient: u64,
    audit: u64,
}

trait Backend {
    fn next(&mut self) -> Sequence;
    /// 저장된 값을 반환하며, 없으면 빈 문자열을 반환한다.
    fn get(&mut self, key: &str) -> Result<String, Fail>;
    fn put(&mut self, key: &str, value: &str) -> Result<(), Fail>;
    fn patient(&mut self, identifier: &str, resource: &str) -> Result<(), Fail>;
    fn audit(&mut self, event: &str) -> Result<(), Fail>;
}

enum Verdict<'a> {
    Accept(&'a str),
    Reject,
    MissingId,
}

// 헤더와 세그먼트에서 분류 결과를 구한다. 확인할 수 없는 입력과 유효한 수신 건이 같은 등록 경로로 흐르지 않게 한다.
fn validate<'a>(msh: &[&str], segments: &[&'a str]) -> Verdict<'a> {
    // MSH-1은 구분자 자체다. MSH-n은 분할 인덱스 n-1에 있다.
    if msh[8] != "ADT^A01^ADT_A01"
        || !matches!(msh[10], "T" | "D")
        || msh.get(11) != Some(&"2.5.1")
        || !msh[7].is_empty()
        || msh.iter().skip(12).any(|s| !s.is_empty())
    {
        return Verdict::Reject;
    }
    let mut pid = None;
    for &segment in segments {
        let tag = segment.split('|').next().unwrap_or("");
        if tag == "MSH"
            || tag.len() != 3
            || !tag
                .bytes()
                .all(|b| b.is_ascii_uppercase() || b.is_ascii_digit())
        {
            return Verdict::Reject;
        }
        if tag == "PID" && pid.replace(segment).is_some() {
            return Verdict::Reject;
        }
    }
    let pid = match pid {
        Some(segment) => segment,
        None => return Verdict::MissingId,
    };
    let cx = pid.split('|').nth(3).unwrap_or("");
    if cx.contains('~') || cx.contains('&') || cx.contains('\\') {
        return Verdict::Reject;
    }
    let fields: Vec<_> = cx.split('^').collect();
    match fields.as_slice() {
        ["", ..] => Verdict::MissingId,
        [value, "", "", "SYNTH", "MR", tail @ ..]
            if is_token(value) && tail.iter().all(|v| v.is_empty()) =>
        {
            Verdict::Accept(value)
        }
        _ => Verdict::Reject,
    }
}

// 이미 배정된 환자 ID를 먼저 조회해 재전송이나 후속 입원이 별도 환자를 만들지 않도록 한다.
fn register(store: &mut dyn Backend, value: &str, seq: &Sequence) -> Result<(), Fail> {
    let key = format!("patient:{value}");
    let prior = store.get(&key)?;
    let id = if prior.is_empty() {
        let fresh = format!("pt-{}", seq.patient);
        store.put(&key, &fresh)?;
        fresh
    } else if is_fhir_id(&prior) {
        prior
    } else {
        return Err(Fail);
    };
    // 입력에서 파생된 JSON 문자열은 검사를 거친 토큰 / id / 숫자뿐이다.
    let patient = format!(
        concat!(
            r#"{{"resourceType":"Patient","id":"{}","meta":{{"versionId":"1","lastUpdated":"{}","#,
            r#""tag":[{{"system":"urn:salus:example:kind","code":"synthetic"}}]}},"#,
            r#""identifier":[{{"system":"urn:salus:example:patient","value":"{}"}}],"active":true}}"#,
        ),
        id, JSON_CLOCK, value
    );
    let event = format!(
        concat!(
            r#"{{"record_id":"rec-{}","recorded_at":"{}","body":{{"event":"patient-registered","#,
            r#""subject":{{"reference":"Patient/{}"}},"outcome":"success"}}}}"#,
        ),
        seq.audit, JSON_CLOCK, id
    );
    store.patient(value, &patient)?;
    store.audit(&event)
}

/// 원시 요청 하나를 처리하며, ACK 텍스트를 반환하거나 ACK 없이 실패한다.
fn handle(raw: &[u8], store: &mut dyn Backend) -> Result<String, Fail> {
    // ACK를 상관시킬 MSH 필드가 없으면 저장을 건드리기 전에 응답 없이 실패한다.
    let text = std::str::from_utf8(raw).map_err(|_| Fail)?;
    if !is_wire(text) {
        return Err(Fail);
    }
    let body = &text[..text.len() - 1];
    let mut segments = body.split('\r');
    let msh: Vec<_> = segments.next().ok_or(Fail)?.split('|').collect();
    if msh.len() < 11 || msh[..2] != ["MSH", "^~\\&"] {
        return Err(Fail);
    }
    let (app, site, receiver, destination) = (msh[2], msh[3], msh[4], msh[5]);
    let (control, mode) = (msh[9], msh[10]);
    if ![app, site, receiver, destination, control, mode]
        .iter()
        .all(|s| is_token(s))
    {
        return Err(Fail);
    }
    let kind: Vec<_> = msh[8].split('^').collect();
    if !(2..=3).contains(&kind.len()) || !kind.iter().all(|s| is_token(s)) {
        return Err(Fail);
    }
    let trigger = kind[1];

    // 토큰에는 ':'가 절대 들어가지 않으므로 키가 모호하지 않다.
    let key = format!("msg:{app}:{site}:{control}");
    let receipt = store.get(&key)?;
    if !receipt.is_empty() {
        let (prior, ack) = receipt.split_once('\t').ok_or(Fail)?;
        return if prior == text && !ack.contains('\t') && is_wire(ack) {
            Ok(ack.to_owned())
        } else {
            Err(Fail)
        };
    }

    // 이 좁은 프로파일은 MSH-18이 비어 있는 기본 ASCII 원문만 받는다.
    let verdict = if text.is_ascii() {
        validate(&msh, &segments.collect::<Vec<_>>())
    } else {
        Verdict::Reject
    };
    let code = match verdict {
        Verdict::Accept(_) => "AA",
        Verdict::MissingId => "AE",
        Verdict::Reject => "AR",
    };
    let seq = store.next();
    let mut ack = format!(
        "MSH|^~\\&|{receiver}|{destination}|{app}|{site}|{HL7_CLOCK}||ACK^{trigger}^ACK|SACK-{}|{mode}|2.5.1\rMSA|{code}|{control}\r", seq.ack
    );
    if let Verdict::MissingId = verdict {
        ack.push_str("ERR|||101^Required field missing^HL70357\r");
    }
    if let Verdict::Accept(value) = verdict {
        register(store, value, &seq)?;
        store.put(&key, &format!("{text}\t{ack}"))?;
    }
    Ok(ack)
}

#[derive(Default)]
struct MemoryStore {
    values: HashMap<String, String>,
    patients: BTreeMap<String, String>,
    audit: Vec<String>,
    ack_seq: u64,
}

impl Backend for MemoryStore {
    fn next(&mut self) -> Sequence {
        self.ack_seq += 1;
        Sequence {
            ack: self.ack_seq,
            patient: self.patients.len() as u64 + 1,
            audit: self.audit.len() as u64 + 1,
        }
    }

    fn get(&mut self, key: &str) -> Result<String, Fail> {
        Ok(self.values.get(key).cloned().unwrap_or_default())
    }

    fn put(&mut self, key: &str, value: &str) -> Result<(), Fail> {
        self.values.insert(key.to_owned(), value.to_owned());
        Ok(())
    }

    fn patient(&mut self, identifier: &str, resource: &str) -> Result<(), Fail> {
        self.patients
            .insert(identifier.to_owned(), resource.to_owned());
        Ok(())
    }

    fn audit(&mut self, event: &str) -> Result<(), Fail> {
        self.audit.push(event.to_owned());
        Ok(())
    }
}

impl MemoryStore {
    fn write_sinks(&self, dir: &Path) -> Result<(), Fail> {
        let patients = self.patients.values().map(String::as_str);
        write_array(&dir.join("patients.json"), patients)?;
        write_array(&dir.join("audit.json"), self.audit.iter().map(String::as_str))?;
        Ok(())
    }
}

fn write_array<'a>(path: &Path, rows: impl Iterator<Item = &'a str>) -> io::Result<()> {
    let mut output = File::options().write(true).create_new(true).open(path)?;
    write!(output, "[")?;
    for (i, row) in rows.enumerate() {
        if i != 0 {
            write!(output, ",")?;
        }
        write!(output, "{row}")?;
    }
    writeln!(output, "]")
}

fn run_batch(dir: &Path) -> Result<(), Fail> {
    if fs::read_dir(dir)?.next().is_some() {
        return Err(Fail);
    }
    let mut input = BufReader::new(io::stdin().lock());
    let mut output = io::stdout().lock();
    let mut store = MemoryStore::default();
    let mut frame = Vec::new();
    while !input.fill_buf()?.is_empty() {
        let mut byte = [0];
        input.read_exact(&mut byte)?;
        if byte != [VT] {
            return Err(Fail);
        }
        frame.clear();
        input
            .by_ref()
            .take(MAX_FRAME as u64 + 1)
            .read_until(FS, &mut frame)?;
        if frame.pop() != Some(FS) {
            return Err(Fail);
        }
        input.read_exact(&mut byte)?;
        if byte != [CR] {
            return Err(Fail);
        }
        let ack = handle(&frame, &mut store)?;
        output.write_all(&[VT])?;
        output.write_all(ack.as_bytes())?;
        output.write_all(&[FS, CR])?;
        output.flush()?;
    }
    if store.ack_seq == 0 {
        return Err(Fail);
    }
    store.write_sinks(dir)
}

struct LineBackend<R, W> {
    input: R,
    output: W,
    ordinal: u64,
}

fn record(input: &mut impl BufRead, limit: usize) -> Result<Vec<u8>, Fail> {
    let mut line = Vec::new();
    input.take(limit as u64 + 1).read_until(LF, &mut line)?;
    if line.pop() != Some(LF) {
        return Err(Fail);
    }
    Ok(line)
}

impl<R: BufRead, W: Write> LineBackend<R, W> {
    fn emit(&mut self, op: &str, fields: &[&str]) -> Result<(), Fail> {
        if fields.iter().any(|f| f.contains('\n')) {
            return Err(Fail);
        }
        let mut line = String::from(op);
        for field in fields {
            line.push('\t');
            line.push_str(field);
        }
        line.push('\n');
        self.output.write_all(line.as_bytes())?;
        self.output.flush()?;
        Ok(())
    }
}

impl<R: BufRead, W: Write> Backend for LineBackend<R, W> {
    fn next(&mut self) -> Sequence {
        Sequence {
            ack: self.ordinal,
            patient: self.ordinal,
            audit: self.ordinal,
        }
    }

    fn get(&mut self, key: &str) -> Result<String, Fail> {
        if key.is_empty() || key.contains('\t') {
            return Err(Fail);
        }
        self.emit("GET", &[key])?;
        String::from_utf8(record(&mut self.input, MAX_STORE_VALUE)?).map_err(|_| Fail)
    }

    fn put(&mut self, key: &str, value: &str) -> Result<(), Fail> {
        if key.is_empty() || key.contains('\t') {
            return Err(Fail);
        }
        self.emit("PUT", &[key, value])
    }

    fn patient(&mut self, _id: &str, resource: &str) -> Result<(), Fail> {
        self.emit("PATIENT", &[resource])
    }

    fn audit(&mut self, event: &str) -> Result<(), Fail> {
        self.emit("AUDIT", &[event])
    }
}

// 줄 기반 요청·응답으로 바깥 저장소와 통신한다. 메모리 비교판과 같은 처리 로직을 실제 전송 리허설에서도 사용한다.
fn run_worker() -> Result<(), Fail> {
    let mut input = BufReader::new(io::stdin().lock());
    let raw = record(&mut input, MAX_FRAME)?;
    let serial = record(&mut input, MAX_ORDINAL)?;
    if serial.is_empty() || !serial.iter().all(u8::is_ascii_digit) {
        return Err(Fail);
    }
    let ordinal = std::str::from_utf8(&serial)
        .map_err(|_| Fail)?
        .parse()
        .map_err(|_| Fail)?;
    let mut backend = LineBackend {
        input,
        output: io::stdout().lock(),
        ordinal,
    };
    let ack = handle(&raw, &mut backend)?;
    backend.emit("ACK", &[&ack])
}

fn main() -> ExitCode {
    eprintln!("Salus M2 A01 rehearsal (synthetic demo)");
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    let result = match args.as_slice() {
        [flag] if flag == "--worker" => run_worker(),
        [dir] => run_batch(Path::new(dir)),
        _ => Err(Fail),
    };
    if result.is_ok() {
        ExitCode::SUCCESS
    } else {
        eprintln!("Rehearsal processing failed");
        ExitCode::FAILURE
    }
}
