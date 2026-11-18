// Local, synchronous ADT A01 rehearsal. stdin/stdout carry MLLP frames.
// The sole argument names the fresh directory for the final Patient and audit sinks.
use std::collections::{BTreeMap, HashMap};
use std::fs::{self, File};
use std::io::{self, BufRead, BufReader, Read, Write};
use std::path::Path;
use std::process::ExitCode;

const VT: u8 = 0x0b;
const FS: u8 = 0x1c;
const CR: u8 = b'\r';
const MAX_FRAME: usize = 1 << 20;
const HL7_CLOCK: &str = "20261119010000+0000";
const JSON_CLOCK: &str = "2026-11-19T01:00:00Z";

struct Fail;

impl From<io::Error> for Fail {
    fn from(_: io::Error) -> Self {
        Fail
    }
}

struct Accepted {
    request: String,
    ack: String,
}

#[derive(Default)]
struct State {
    patients: BTreeMap<String, String>, // business identifier -> generated FHIR id
    audit: Vec<String>,                 // delivered registrations, in order, by FHIR id
    accepted: HashMap<(String, String, String), Accepted>,
    ack_seq: usize,
}

fn is_token(s: &str) -> bool {
    !s.is_empty()
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"._-".contains(&b))
}

enum Verdict<'a> {
    Accept(&'a str),
    Reject,
    MissingId,
}

fn validate<'a>(msh: &[&str], segments: &[&'a str]) -> Verdict<'a> {
    // MSH-1 is the separator itself. MSH-n is at split index n-1.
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

impl State {
    fn process(&mut self, frame: &[u8]) -> Result<String, Fail> {
        let text = std::str::from_utf8(frame).map_err(|_| Fail)?;
        let body = text.strip_suffix('\r').ok_or(Fail)?;
        if body.chars().any(|c| c.is_control() && c != '\r') {
            return Err(Fail);
        }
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
        let key = (app.to_owned(), site.to_owned(), control.to_owned());
        if let Some(prior) = self.accepted.get(&key) {
            return if prior.request == text {
                Ok(prior.ack.clone())
            } else {
                Err(Fail)
            };
        }

        let verdict = validate(&msh, &segments.collect::<Vec<_>>());
        let code = match verdict {
            Verdict::Accept(_) => "AA",
            Verdict::MissingId => "AE",
            Verdict::Reject => "AR",
        };
        self.ack_seq += 1;
        let id = self.ack_seq;
        let mut ack = format!(
            "MSH|^~\\&|{receiver}|{destination}|{app}|{site}|{HL7_CLOCK}||ACK^{trigger}^ACK|SACK-{id}|{mode}|2.5.1\rMSA|{code}|{control}\r"
        );
        if let Verdict::MissingId = verdict {
            ack.push_str("ERR|||101^Required field missing^HL70357\r");
        }
        if let Verdict::Accept(value) = verdict {
            let next = self.patients.len() + 1;
            let patient = self
                .patients
                .entry(value.to_owned())
                .or_insert_with(|| format!("pt-{next}"));
            self.audit.push(patient.clone());
            self.accepted.insert(
                key,
                Accepted {
                    request: text.to_owned(),
                    ack: ack.clone(),
                },
            );
        }
        Ok(ack)
    }

    fn write_sinks(&self, dir: &Path) -> Result<(), Fail> {
        // The sole input-derived JSON string is an identifier checked by is_token.
        let patients = self.patients.iter().map(|(value, id)| {
            format!(concat!(
                r#"{{"resourceType":"Patient","id":"{}","meta":{{"versionId":"1","lastUpdated":"{}","#,
                r#""tag":[{{"system":"urn:salus:example:kind","code":"synthetic"}}]}},"#,
                r#""identifier":[{{"system":"urn:salus:example:patient","value":"{}"}}],"active":true}}"#,
            ), id, JSON_CLOCK, value)
        });
        let audit = self.audit.iter().enumerate().map(|(i, id)| {
            format!(concat!(
                r#"{{"record_id":"rec-{}","recorded_at":"{}","body":{{"event":"patient-registered","#,
                r#""subject":{{"reference":"Patient/{}"}},"outcome":"success"}}}}"#,
            ), i + 1, JSON_CLOCK, id)
        });
        write_array(&dir.join("patients.json"), patients)?;
        write_array(&dir.join("audit.json"), audit)?;
        Ok(())
    }
}

fn write_array(path: &Path, rows: impl Iterator<Item = String>) -> io::Result<()> {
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

fn run(dir: &Path) -> Result<(), Fail> {
    if fs::read_dir(dir)?.next().is_some() {
        return Err(Fail);
    }
    let mut input = BufReader::new(io::stdin().lock());
    let mut output = io::stdout().lock();
    let mut state = State::default();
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
        let ack = state.process(&frame)?;
        output.write_all(&[VT])?;
        output.write_all(ack.as_bytes())?;
        output.write_all(&[FS, CR])?;
        output.flush()?;
    }
    if state.ack_seq == 0 {
        return Err(Fail);
    }
    state.write_sinks(dir)
}

fn main() -> ExitCode {
    eprintln!("Salus M2 A01 rehearsal (synthetic demo)");
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    if args.len() == 1 && run(Path::new(&args[0])).is_ok() {
        ExitCode::SUCCESS
    } else {
        eprintln!("Rehearsal processing failed");
        ExitCode::FAILURE
    }
}
