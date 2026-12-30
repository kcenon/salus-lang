#!/usr/bin/env python3
"""Tests for Salus #580 first implementation unit: PACS v2 synthetic list decoder (V42) and protected types (V45).

Synthetic data scope:
- Patient IDs and names for P1..P3 come directly from upstream kcenon/pacs_system validation/phi/w03/expected.json
  at pinned commit 28e16bcdd8b7d4c434f447d33536845165563222 (fixture_revision 69b7941ebea0c1defe8327ec11cf36911b143012):
  P1=(TEST-001, SAMPLE^A), P2=(TEST-002, SAMPLE^A), P3=(TEST-003, 합성^시험).
- Opaque `patient_ref` tokens are self-constructed synthetic strings (`SYN-REF-{U1,U2,UA}-{P1,P2,P3}`) because
  expected.json specifies opaque session-bound references structurally without fixed literal tokens.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv

ENGINES = ("mir", "native")
CANARY_TOKENS = (
    "TEST-001", "TEST-002", "TEST-003", "SAMPLE^A", "SAMPLE^B",
    "합성^시험", "SYN-REF-", "pref_syn_", "20000101", "20010202", "20020303",
)

SYNTHETIC_PATIENTS = {
    "P1": {"patient_id": "TEST-001", "patient_name": "SAMPLE^A"},
    "P2": {"patient_id": "TEST-002", "patient_name": "SAMPLE^A"},
    "P3": {"patient_id": "TEST-003", "patient_name": "합성^시험"},
}

# Independent oracle derived from kcenon/pacs_system validation/phi/w03/expected.json @ 28e16bcd.
EXPECTED_LIST_CASES = (
    {
        "id": "T002",
        "subject": "U1",
        "rows": ["P1", "P3"],
        "fields": ["patient_ref", "patient_id", "patient_name"],
        "count": 2,
        "total": 2,
        "has_rows": True,
        "has_more": False,
        "allow_name": True,
    },
    {
        "id": "T007",
        "subject": "U2",
        "rows": ["P2", "P3"],
        "fields": ["patient_ref", "patient_id"],
        "count": 2,
        "total": 2,
        "has_rows": True,
        "has_more": False,
        "allow_name": False,
    },
    {
        "id": "T012",
        "subject": "U0",
        "rows": [],
        "fields": [],
        "count": 0,
        "total": 0,
        "has_rows": False,
        "has_more": False,
        "allow_name": False,
    },
    {
        "id": "T022",
        "subject": "UA",
        "rows": ["P1", "P2", "P3"],
        "fields": ["patient_ref", "patient_id", "patient_name"],
        "count": 3,
        "total": 3,
        "has_rows": True,
        "has_more": False,
        "allow_name": True,
    },
    {
        "id": "T026",
        "subject": "U1",
        "rows": ["P1"],
        "fields": ["patient_ref", "patient_id", "patient_name"],
        "count": 1,
        "total": 2,
        "has_rows": True,
        "has_more": True,
        "allow_name": True,
    },
    {
        "id": "T027",
        "subject": "U1",
        "rows": ["P3"],
        "fields": ["patient_ref", "patient_id", "patient_name"],
        "count": 1,
        "total": 2,
        "has_rows": True,
        "has_more": True,
        "allow_name": True,
    },
    {
        "id": "T028",
        "subject": "U1",
        "rows": [],
        "fields": [],
        "count": 0,
        "total": 2,
        "has_rows": False,
        "has_more": True,
        "allow_name": True,
    },
    {
        "id": "T029",
        "subject": "U1",
        "rows": ["P1"],
        "fields": ["patient_ref", "patient_id", "patient_name"],
        "count": 1,
        "total": 1,
        "has_rows": True,
        "has_more": False,
        "allow_name": True,
    },
    {
        "id": "T030",
        "subject": "U1",
        "rows": [],
        "fields": [],
        "count": 0,
        "total": 0,
        "has_rows": False,
        "has_more": False,
        "allow_name": True,
    },
    {
        "id": "T031",
        "subject": "U2",
        "rows": ["P3"],
        "fields": ["patient_ref", "patient_id"],
        "count": 1,
        "total": 1,
        "has_rows": True,
        "has_more": False,
        "allow_name": False,
    },
)


def sanitizer_env() -> dict[str, str]:
    env = dict(os.environ)
    asan_opts = "exitcode=42:abort_on_error=0:halt_on_error=1"
    asan_opts += ":detect_leaks=0" if sys.platform == "darwin" else ":detect_leaks=1"
    env["ASAN_OPTIONS"] = asan_opts
    env["UBSAN_OPTIONS"] = "exitcode=43:halt_on_error=1:print_stacktrace=1"
    return env


def salus_escape(text: str) -> str:
    return text.replace("\\", "\\\\").replace('"', '\\"')


def build_synthetic_list_json(case: dict) -> str:
    rows = []
    for pkey in case["rows"]:
        p = SYNTHETIC_PATIENTS[pkey]
        row: dict[str, str] = {}
        if "patient_ref" in case["fields"]:
            row["patient_ref"] = f"SYN-REF-{case['subject']}-{pkey}"
        if "patient_id" in case["fields"]:
            row["patient_id"] = p["patient_id"]
        if "patient_name" in case["fields"]:
            row["patient_name"] = p["patient_name"]
        rows.append(row)
    payload = {
        "data": rows,
        "pagination": {
            "count": case["count"],
            "total": case["total"],
        },
    }
    return json.dumps(payload, ensure_ascii=False, separators=(",", ":"))


class PacsV2DecoderTests(unittest.TestCase):
    def run_salus(self, *args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd or ROOT,
            capture_output=True,
            text=True,
            timeout=90,
            check=False,
        )

    def write_case(self, tmp: Path, rel: str, code: str) -> Path:
        path = tmp / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(textwrap.dedent(code).lstrip(), encoding="utf-8")
        return path

    def assert_no_canaries(self, *streams: str) -> None:
        combined = "\n".join(streams)
        for token in CANARY_TOKENS:
            self.assertNotIn(token, combined, f"sensitive canary leaked: {token!r}")

    def assert_no_sanitizer_errors(self, proc: subprocess.CompletedProcess[str]) -> None:
        self.assertGreaterEqual(proc.returncode, 0, f"killed by signal: {proc.stderr}")
        self.assertNotIn(proc.returncode, (42, 43), f"sanitizer error ({proc.returncode}):\n{proc.stderr}")
        for marker in ("AddressSanitizer", "UndefinedBehaviorSanitizer", "LeakSanitizer", "runtime error:"):
            self.assertNotIn(marker, proc.stderr, proc.stderr)

    def assert_mir_native_release_and_asan(
        self,
        tmp: Path,
        name: str,
        code: str,
        expected_stdout: str,
        expected_audits: list[str] | None = None,
    ) -> None:
        src = self.write_case(tmp, name, code)
        chk = self.run_salus("check", str(src))
        self.assertEqual(chk.returncode, 0, chk.stderr)

        outputs = []
        for engine in ENGINES:
            with self.subTest(case=name, engine=engine):
                res = self.run_salus("run", "--engine", engine, str(src))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_stdout, f"{engine}: {res.stdout!r}")
                self.assert_no_canaries(res.stdout, res.stderr)
                if expected_audits is not None:
                    audits = [ln for ln in res.stderr.splitlines() if ln.startswith("audit:")]
                    self.assertEqual(audits, expected_audits, f"{engine}: {res.stderr}")
                outputs.append((res.stdout, res.stderr))

        rel_bin = tmp / f"{Path(name).stem}_release"
        rel_bld = self.run_salus("build", "--release", "-o", str(rel_bin), str(src))
        self.assertEqual(rel_bld.returncode, 0, rel_bld.stderr)
        rel_audit = tmp / f"{Path(name).stem}_release_audit.jsonl"
        rel_env = dict(os.environ, SALUS_AUDIT_LOG=str(rel_audit))
        rel_run = subprocess.run(
            [str(rel_bin)], cwd=ROOT, env=rel_env, capture_output=True, text=True, timeout=60, check=False
        )
        self.assertEqual(rel_run.returncode, 0, rel_run.stderr)
        self.assertEqual(rel_run.stdout, expected_stdout)
        self.assert_no_canaries(rel_run.stdout, rel_run.stderr)
        self.assertEqual((rel_run.stdout, rel_run.stderr), outputs[1])
        if expected_audits:
            self.assertTrue(rel_audit.is_file(), f"missing SALUS_AUDIT_LOG at {rel_audit}")
            audit_text = rel_audit.read_text(encoding="utf-8")
            self.assertEqual(len(audit_text.splitlines()), len(expected_audits))
            self.assert_no_canaries(audit_text)

        san_bin = tmp / f"{Path(name).stem}_asan"
        san_bld = self.run_salus("build", "--sanitize-native", "-o", str(san_bin), str(src))
        self.assertEqual(san_bld.returncode, 0, san_bld.stderr)
        san_run = subprocess.run(
            [str(san_bin)], cwd=ROOT, env=sanitizer_env(), capture_output=True, text=True, timeout=60, check=False
        )
        self.assertEqual(san_run.returncode, 0, san_run.stderr)
        self.assert_no_sanitizer_errors(san_run)
        self.assertEqual(san_run.stdout, expected_stdout)
        self.assert_no_canaries(san_run.stdout, san_run.stderr)
        self.assertEqual((san_run.stdout, san_run.stderr), outputs[1])

    def test_w03_normal_list_10_cases_mir_native_release_and_asan(self) -> None:
        case_calls = []
        expected_lines = []
        for case in EXPECTED_LIST_CASES:
            cid = case["id"]
            doc_esc = salus_escape(build_synthetic_list_json(case))
            subj_esc = salus_escape(case["subject"])
            exp_ids_var = f"ids_{cid.lower()}"
            push_stmts = "\n".join(
                f'    {exp_ids_var}.push(PatientId::new("{salus_escape(SYNTHETIC_PATIENTS[p]["patient_id"])}"));'
                for p in case["rows"]
            )
            name_lens = ":".join(
                str(len(SYNTHETIC_PATIENTS[p]["patient_name"].encode("utf-8")) if case["allow_name"] else 0)
                for p in case["rows"]
            )
            row_has_name = bool(case["rows"]) and case["allow_name"]
            case_calls.append(
                f'    var {exp_ids_var} = Vec::<PatientId>::new();\n'
                f'{push_stmts}\n'
                f'    check_w03("{cid}", "{subj_esc}", "{doc_esc}", &{exp_ids_var}, '
                f'{case["count"]}, {case["total"]}, '
                f'{"true" if case["has_rows"] else "false"}, '
                f'{"true" if case["has_more"] else "false"}, '
                f'{"true" if case["allow_name"] else "false"}, '
                f'{"true" if row_has_name else "false"}, '
                f'"{name_lens}");'
            )
            expected_lines.append(
                f'{cid} ok=true count={case["count"]} total={case["total"]} '
                f'has_rows={"true" if case["has_rows"] else "false"} '
                f'has_more={"true" if case["has_more"] else "false"} '
                f'allow_name={"true" if case["allow_name"] else "false"} '
                f'row_has_name={"true" if row_has_name else "false"} '
                f'name_lens={name_lens}'
            )

        expected_lines.append("DIFF t012_vs_t028=true t002_vs_t007=true reverse_order_rejected=true")

        code = f"""
        module pacs_v2_w03_normal;
        import salus.pacs.v2;

        fn check_w03(
            cid: str,
            subject: str,
            body: str,
            exp_ids: &Vec<PatientId>,
            exp_count: i64,
            exp_total: i64,
            exp_has_rows: bool,
            exp_has_more: bool,
            exp_allow_name: bool,
            exp_row_has_name: bool,
            exp_name_lens: str
        ) {{
            let pol = match v2::policy_for_principal(subject) {{
                Some(p) => p,
                None => {{
                    io::println(f"{{cid}} err=no_policy");
                    return;
                }}
            }};
            match v2::decode_patient_list(200, "application/json; charset=utf-8", body, &pol) {{
                Err(e) => {{
                    let kn = v2::kind_name(&e.kind);
                    io::println(f"{{cid}} err={{kn}}");
                }}
                Ok(page) => {{
                    let meta = page.meta_phi().map(|m| v2::PageMeta {{
                        http_status: m.http_status,
                        count: m.count,
                        total: m.total,
                        has_rows: m.has_rows,
                        has_more: m.has_more,
                        allow_patient_name: m.allow_patient_name,
                    }}).reveal("w03-meta");
                    let order_ok = page.matches_patient_order(exp_ids).reveal("w03-order");
                    let row0_has_name = page.row_has_name_phi(0).reveal("w03-row-name");
                    var actual_lens = "";
                    var refs_ok = true;
                    var ids_ok = true;
                    var i: i32 = 0;
                    while i < exp_ids.len() {{
                        let exp_i = exp_ids[i].clone();
                        if !page.row_matches_patient_id(i, &exp_i).reveal("w03-id-item") {{
                            ids_ok = false;
                        }}
                        let ref_ok = page.row_ref_phi(i).map(|opt| match opt {{
                            Some(r) => text::byte_len(r) > 0,
                            None => false,
                        }}).reveal("w03-ref-item");
                        if !ref_ok {{
                            refs_ok = false;
                        }}
                        let nlen = page.row_name_phi(i).map(|opt| match opt {{
                            Some(nm) => text::byte_len(nm),
                            None => 0,
                        }}).reveal("w03-name-item");
                        if i > 0 {{
                            actual_lens = f"{{actual_lens}}:{{nlen}}";
                        }} else {{
                            actual_lens = f"{{nlen}}";
                        }}
                        i += 1;
                    }}
                    let fields_ok = Phi::<bool>::new(refs_ok && ids_ok).reveal("w03-fields");
                    let meta_ok =
                        meta.http_status == 200 &&
                        meta.count == exp_count &&
                        meta.total == exp_total &&
                        meta.has_rows == exp_has_rows &&
                        meta.has_more == exp_has_more &&
                        meta.allow_patient_name == exp_allow_name;
                    let ok = meta_ok && order_ok && fields_ok && row0_has_name == exp_row_has_name && actual_lens == exp_name_lens;
                    io::println(
                        f"{{cid}} ok={{ok}} count={{meta.count}} total={{meta.total}} "
                        f"has_rows={{meta.has_rows}} has_more={{meta.has_more}} "
                        f"allow_name={{meta.allow_patient_name}} row_has_name={{row0_has_name}} name_lens={{actual_lens}}"
                    );
                }}
            }}
        }}

        fn main() {{
{chr(10).join(case_calls)}

            let pol_u1 = v2::policy_with_name();
            let pol_u2 = v2::policy_without_name();
            let t012_body = "{salus_escape(build_synthetic_list_json(EXPECTED_LIST_CASES[2]))}";
            let t028_body = "{salus_escape(build_synthetic_list_json(EXPECTED_LIST_CASES[6]))}";
            let t002_body = "{salus_escape(build_synthetic_list_json(EXPECTED_LIST_CASES[0]))}";
            let t007_body = "{salus_escape(build_synthetic_list_json(EXPECTED_LIST_CASES[1]))}";

            var diff_12_28 = false;
            if let Ok(p12) = v2::decode_patient_list(200, "application/json", t012_body, &pol_u2) {{
                if let Ok(p28) = v2::decode_patient_list(200, "application/json", t028_body, &pol_u1) {{
                    let m12 = p12.meta_phi().reveal("w03-diff-12-28");
                    let m28 = p28.meta_phi().reveal("w03-diff-12-28");
                    diff_12_28 = (m12.count == 0 && m12.total == 0 && !m12.has_more) &&
                                 (m28.count == 0 && m28.total == 2 && m28.has_more);
                }}
            }}

            var diff_02_07 = false;
            var rev_rejected = false;
            if let Ok(p02) = v2::decode_patient_list(200, "application/json", t002_body, &pol_u1) {{
                if let Ok(p07) = v2::decode_patient_list(200, "application/json", t007_body, &pol_u2) {{
                    let m02 = p02.meta_phi().reveal("w03-diff-02-07");
                    let m07 = p07.meta_phi().reveal("w03-diff-02-07");
                    diff_02_07 = m02.allow_patient_name && !m07.allow_patient_name &&
                                 p02.row_has_name_phi(0).reveal("w03-diff-02-07") &&
                                 !p07.row_has_name_phi(0).reveal("w03-diff-02-07");
                }}
                var rev = Vec::<PatientId>::new();
                rev.push(PatientId::new("TEST-003"));
                rev.push(PatientId::new("TEST-001"));
                rev_rejected = !p02.matches_patient_order(&rev).reveal("w03-rev-order");
            }}
            io::println(f"DIFF t012_vs_t028={{diff_12_28}} t002_vs_t007={{diff_02_07}} reverse_order_rejected={{rev_rejected}}");
        }}
        """
        # Wait: check single-line f-string without adjacent literal concat and compute exact audits.
        code = code.replace(
            '                    io::println(\n'
            '                        f"{cid} ok={ok} count={meta.count} total={meta.total} "\n'
            '                        f"has_rows={meta.has_rows} has_more={meta.has_more} "\n'
            '                        f"allow_name={meta.allow_patient_name} row_has_name={row0_has_name} name_lens={actual_lens}"\n'
            '                    );',
            '                    io::println(f"{cid} ok={ok} count={meta.count} total={meta.total} has_rows={meta.has_rows} has_more={meta.has_more} allow_name={meta.allow_patient_name} row_has_name={row0_has_name} name_lens={actual_lens}");',
        )
        exact_audits = []
        for case in EXPECTED_LIST_CASES:
            exact_audits.extend(["audit:w03-meta", "audit:w03-order", "audit:w03-row-name"])
            for _ in case["rows"]:
                exact_audits.extend(["audit:w03-id-item", "audit:w03-ref-item", "audit:w03-name-item"])
            exact_audits.append("audit:w03-fields")
        exact_audits.extend(
            [
                "audit:w03-diff-12-28",
                "audit:w03-diff-12-28",
                "audit:w03-diff-02-07",
                "audit:w03-diff-02-07",
                "audit:w03-diff-02-07",
                "audit:w03-diff-02-07",
                "audit:w03-rev-order",
            ]
        )

        with tempfile.TemporaryDirectory() as td:
            self.assert_mir_native_release_and_asan(
                Path(td),
                "w03_normal_list_10.sal",
                code,
                "\n".join(expected_lines) + "\n",
                expected_audits=exact_audits,
            )

    def test_v42_negative_and_boundary_rejections_mir_native_and_asan(self) -> None:
        empty_valid = '{"data":[],"pagination":{"count":0,"total":0}}'
        one_row_u1 = '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_name":"SAMPLE^A"}],"pagination":{"count":1,"total":1}}'
        one_row_u2 = '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001"}],"pagination":{"count":1,"total":1}}'

        text_cases = [
            # Accepted media types
            ("mt_ok_plain", 200, "application/json", empty_valid, True, "OK"),
            ("mt_ok_case", 200, "Application/JSON", empty_valid, False, "OK"),
            ("mt_ok_utf8_lower", 200, "application/json; charset=utf-8", empty_valid, False, "OK"),
            ("mt_ok_utf8_upper", 200, "application/json; charset=UTF-8", empty_valid, False, "OK"),
            ("mt_ok_utf8_quoted", 200, 'application/json; charset="utf-8"', empty_valid, False, "OK"),
            # HTTP error statuses
            ("status_400", 400, "application/json", empty_valid, False, "ErrorStatus"),
            ("status_401", 401, "application/json", empty_valid, False, "ErrorStatus"),
            ("status_403", 403, "application/json", empty_valid, False, "ErrorStatus"),
            ("status_404", 404, "application/json", empty_valid, False, "ErrorStatus"),
            ("status_500", 500, "application/json", empty_valid, False, "ErrorStatus"),
            ("status_503", 503, "application/json", empty_valid, False, "ErrorStatus"),
            ("status_204", 204, "application/json", empty_valid, False, "ErrorStatus"),
            # Media type rejections
            ("mt_empty", 200, "", empty_valid, False, "InvalidMediaType"),
            ("mt_text_plain", 200, "text/plain", empty_valid, False, "InvalidMediaType"),
            ("mt_text_html", 200, "text/html", empty_valid, False, "InvalidMediaType"),
            ("mt_problem_json", 200, "application/problem+json", empty_valid, False, "InvalidMediaType"),
            ("mt_dicom_json", 200, "application/dicom+json", empty_valid, False, "InvalidMediaType"),
            ("mt_trailing_semi", 200, "application/json;", empty_valid, False, "InvalidMediaType"),
            ("mt_extra_param", 200, "application/json; profile=v2", empty_valid, False, "InvalidMediaType"),
            ("mt_crlf_inject", 200, "application/json\r\nX: 1", empty_valid, False, "InvalidMediaType"),
            # Encoding header & escaped NUL rejections
            ("enc_latin1", 200, "application/json; charset=iso-8859-1", empty_valid, False, "InvalidEncoding"),
            ("enc_utf16", 200, "application/json; charset=utf-16", empty_valid, False, "InvalidEncoding"),
            ("enc_utf8_nohyphen", 200, "application/json; charset=utf8", empty_valid, False, "InvalidEncoding"),
            ("enc_empty_charset", 200, "application/json; charset=", empty_valid, False, "InvalidEncoding"),
            ("enc_dup_charset", 200, "application/json; charset=utf-8; charset=latin1", empty_valid, False, "InvalidEncoding"),
            ("enc_half_quoted", 200, 'application/json; charset="utf-8', empty_valid, False, "InvalidEncoding"),
            (
                "enc_escaped_nul",
                200,
                "application/json",
                '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001\\u0000"}],"pagination":{"count":1,"total":1}}',
                False,
                "InvalidEncoding",
            ),
            # Malformed JSON
            ("json_empty", 200, "application/json", "", False, "MalformedJson"),
            ("json_ws", 200, "application/json", "   ", False, "MalformedJson"),
            ("json_open_brace", 200, "application/json", "{", False, "MalformedJson"),
            ("json_open_arr", 200, "application/json", "[1,", False, "MalformedJson"),
            ("json_trailing", 200, "application/json", "{} 1", False, "MalformedJson"),
            ("json_trailing_comma", 200, "application/json", '{"data":[],}', False, "MalformedJson"),
            # Duplicate keys (top-level, unicode-escaped, pagination identical/different, row)
            ("dup_top", 200, "application/json", '{"data":[],"data":[],"pagination":{"count":0,"total":0}}', False, "DuplicateKey"),
            ("dup_top_unicode", 200, "application/json", '{"data":[],"\\u0064ata":[],"pagination":{"count":0,"total":0}}', False, "DuplicateKey"),
            ("dup_pag_diff", 200, "application/json", '{"data":[],"pagination":{"count":0,"count":1,"total":0}}', False, "DuplicateKey"),
            ("dup_pag_same", 200, "application/json", '{"data":[],"pagination":{"count":0,"count":0,"total":0}}', False, "DuplicateKey"),
            (
                "dup_row_id",
                200,
                "application/json",
                '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_id":"TEST-002"}],"pagination":{"count":1,"total":1}}',
                False,
                "DuplicateKey",
            ),
            (
                "dup_row_name",
                200,
                "application/json",
                '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_name":"SAMPLE^A","patient_name":"SAMPLE^A"}],"pagination":{"count":1,"total":1}}',
                True,
                "DuplicateKey",
            ),
            # Schema errors
            ("schema_root_arr", 200, "application/json", "[]", False, "InvalidSchema"),
            ("schema_root_str", 200, "application/json", '"str"', False, "InvalidSchema"),
            ("schema_root_int", 200, "application/json", "123", False, "InvalidSchema"),
            ("schema_root_bool", 200, "application/json", "true", False, "InvalidSchema"),
            ("schema_extra_top", 200, "application/json", '{"data":[],"pagination":{"count":0,"total":0},"meta":1}', False, "InvalidSchema"),
            ("schema_extra_pag", 200, "application/json", '{"data":[],"pagination":{"count":0,"total":0,"limit":20}}', False, "InvalidSchema"),
            # Disallowed / blocked fields (including empty and null disallowed values)
            ("dis_blocked_pk", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","pk":1}],"pagination":{"count":1,"total":1}}', False, "DisallowedField"),
            ("dis_blocked_other_ids", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","other_ids":""}],"pagination":{"count":1,"total":1}}', False, "DisallowedField"),
            ("dis_blocked_ethnic", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","ethnic_group":null}],"pagination":{"count":1,"total":1}}', False, "DisallowedField"),
            ("dis_blocked_comments", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","comments":""}],"pagination":{"count":1,"total":1}}', False, "DisallowedField"),
            ("dis_u2_name_val", 200, "application/json", one_row_u1, False, "DisallowedField"),
            ("dis_u2_name_empty", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_name":""}],"pagination":{"count":1,"total":1}}', False, "DisallowedField"),
            ("dis_u2_name_null", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_name":null}],"pagination":{"count":1,"total":1}}', False, "DisallowedField"),
            ("dis_row_birth_date", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","birth_date":"20000101"}],"pagination":{"count":1,"total":1}}', False, "DisallowedField"),
            ("dis_row_sex", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","sex":"O"}],"pagination":{"count":1,"total":1}}', False, "DisallowedField"),
            # Missing fields
            ("miss_data", 200, "application/json", '{"pagination":{"count":0,"total":0}}', False, "MissingField"),
            ("miss_pag", 200, "application/json", '{"data":[]}', False, "MissingField"),
            ("miss_count", 200, "application/json", '{"data":[],"pagination":{"total":0}}', False, "MissingField"),
            ("miss_total", 200, "application/json", '{"data":[],"pagination":{"count":0}}', False, "MissingField"),
            ("miss_ref", 200, "application/json", '{"data":[{"patient_id":"TEST-001"}],"pagination":{"count":1,"total":1}}', False, "MissingField"),
            ("miss_pid", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1"}],"pagination":{"count":1,"total":1}}', False, "MissingField"),
            ("miss_u1_name", 200, "application/json", one_row_u2, True, "MissingField"),
            # Null values
            ("null_root", 200, "application/json", "null", False, "NullValue"),
            ("null_data", 200, "application/json", '{"data":null,"pagination":{"count":0,"total":0}}', False, "NullValue"),
            ("null_pag", 200, "application/json", '{"data":[],"pagination":null}', False, "NullValue"),
            ("null_count", 200, "application/json", '{"data":[],"pagination":{"count":null,"total":0}}', False, "NullValue"),
            ("null_total", 200, "application/json", '{"data":[],"pagination":{"count":0,"total":null}}', False, "NullValue"),
            ("null_row", 200, "application/json", '{"data":[null],"pagination":{"count":1,"total":1}}', False, "NullValue"),
            ("null_ref", 200, "application/json", '{"data":[{"patient_ref":null,"patient_id":"TEST-001"}],"pagination":{"count":1,"total":1}}', False, "NullValue"),
            ("null_pid", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":null}],"pagination":{"count":1,"total":1}}', False, "NullValue"),
            ("null_u1_name", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_name":null}],"pagination":{"count":1,"total":1}}', True, "NullValue"),
            # Empty values
            ("empty_ref", 200, "application/json", '{"data":[{"patient_ref":"","patient_id":"TEST-001"}],"pagination":{"count":1,"total":1}}', False, "EmptyValue"),
            ("empty_ref_ws", 200, "application/json", '{"data":[{"patient_ref":"   ","patient_id":"TEST-001"}],"pagination":{"count":1,"total":1}}', False, "EmptyValue"),
            ("empty_pid", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":""}],"pagination":{"count":1,"total":1}}', False, "EmptyValue"),
            ("empty_pid_ws", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"\\t "}],"pagination":{"count":1,"total":1}}', False, "EmptyValue"),
            ("empty_u1_name", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_name":""}],"pagination":{"count":1,"total":1}}', True, "EmptyValue"),
            ("empty_u1_name_ws", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_name":"   "}],"pagination":{"count":1,"total":1}}', True, "EmptyValue"),
            # Wrong types
            ("type_data_obj", 200, "application/json", '{"data":{},"pagination":{"count":0,"total":0}}', False, "InvalidType"),
            ("type_pag_arr", 200, "application/json", '{"data":[],"pagination":[]}', False, "InvalidType"),
            ("type_count_str", 200, "application/json", '{"data":[],"pagination":{"count":"0","total":0}}', False, "InvalidType"),
            ("type_count_flt", 200, "application/json", '{"data":[],"pagination":{"count":1.5,"total":2}}', False, "InvalidType"),
            ("type_total_bool", 200, "application/json", '{"data":[],"pagination":{"count":0,"total":false}}', False, "InvalidType"),
            ("type_row_int", 200, "application/json", '{"data":[123],"pagination":{"count":1,"total":1}}', False, "InvalidType"),
            ("type_ref_int", 200, "application/json", '{"data":[{"patient_ref":123,"patient_id":"TEST-001"}],"pagination":{"count":1,"total":1}}', False, "InvalidType"),
            ("type_pid_bool", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":true}],"pagination":{"count":1,"total":1}}', False, "InvalidType"),
            ("type_u1_name_int", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001","patient_name":456}],"pagination":{"count":1,"total":1}}', True, "InvalidType"),
            # Count mismatches
            ("cnt_ne_rows", 200, "application/json", '{"data":[],"pagination":{"count":1,"total":1}}', False, "CountMismatch"),
            ("cnt_gt_total", 200, "application/json", '{"data":[{"patient_ref":"SYN-REF-1","patient_id":"TEST-001"},{"patient_ref":"SYN-REF-2","patient_id":"TEST-002"}],"pagination":{"count":2,"total":1}}', False, "CountMismatch"),
            ("cnt_negative", 200, "application/json", '{"data":[],"pagination":{"count":-1,"total":0}}', False, "CountMismatch"),
            ("total_negative", 200, "application/json", '{"data":[],"pagination":{"count":0,"total":-1}}', False, "CountMismatch"),
        ]

        byte_cases = [
            ("bytes_invalid_ff_fe", [0xFF, 0xFE], "InvalidEncoding"),
            ("bytes_overlong", [0xC0, 0xAF], "InvalidEncoding"),
            ("bytes_surrogate", [0xED, 0xA0, 0x80], "InvalidEncoding"),
            ("bytes_truncated", [0xE2, 0x82], "InvalidEncoding"),
            ("bytes_utf8_bom", [0xEF, 0xBB, 0xBF, 0x7B, 0x7D], "InvalidEncoding"),
            ("bytes_embedded_nul", [0x7B, 0x00, 0x7D], "InvalidEncoding"),
        ]

        sal_lines = [
            "module pacs_v2_v42_neg;",
            "import salus.pacs.v2;",
            "fn check_case(cid: str, status: i32, ct: str, body: str, allow_name: bool, expected: str) {",
            "    let pol = if allow_name { v2::policy_with_name() } else { v2::policy_without_name() };",
            "    let actual = match v2::decode_patient_list(status, ct, body, &pol) {",
            '        Ok(_) => "OK",',
            "        Err(e) => v2::kind_name(&e.kind),",
            "    };",
            '    io::println(f"{cid} pass={actual == expected} actual={actual}");',
            "}",
            "fn main() {",
        ]
        expected_out = []
        for cid, status, ct, body, allow_name, expected in text_cases:
            ct_esc = salus_escape(ct).replace("\r", "\\r").replace("\n", "\\n").replace("\t", "\\t")
            body_esc = salus_escape(body).replace("\t", "\\t")
            allow_lit = "true" if allow_name else "false"
            sal_lines.append(f'    check_case("{cid}", {status}, "{ct_esc}", "{body_esc}", {allow_lit}, "{expected}");')
            expected_out.append(f"{cid} pass=true actual={expected}")

        # Exceeds max_limit 100 (101 rows)
        sal_lines.extend(
            [
                '    let ob = "{";',
                '    let cb = "}";',
                '    let dq = "\\"";',
                '    var big = f"{ob}{dq}data{dq}:[";',
                "    var k: i32 = 0;",
                "    while k < 101 {",
                '        if k > 0 { big = f"{big},"; }',
                '        big = f"{big}{ob}{dq}patient_ref{dq}:{dq}SYN-REF-{k}{dq},{dq}patient_id{dq}:{dq}SYN-ID-{k}{dq}{cb}";',
                "        k += 1;",
                "    }",
                '    big = f"{big}],{dq}pagination{dq}:{ob}{dq}count{dq}:101,{dq}total{dq}:101{cb}{cb}";',
                '    check_case("cnt_over_100", 200, "application/json", big, false, "CountMismatch");',
            ]
        )
        expected_out.append("cnt_over_100 pass=true actual=CountMismatch")

        sal_lines.append("    let pol_b = v2::policy_without_name();")
        for idx, (cid, raw_bytes, expected) in enumerate(byte_cases):
            bvar = f"buf_{idx}"
            sal_lines.append(f"    let {bvar} = bytes::new({len(raw_bytes) + 4});")
            for b in raw_bytes:
                sal_lines.append(f"    bytes::push({bvar}, {b});")
            sal_lines.append(
                f'    let act_{idx} = match v2::decode_patient_list_bytes(200, "application/json", {bvar}, &pol_b) {{\n'
                f'        Ok(_) => "OK",\n'
                f'        Err(e) => v2::kind_name(&e.kind),\n'
                f'    }};\n'
                f'    let ok_{idx} = act_{idx} == "{expected}";\n'
                f'    io::println(f"{cid} pass={{ok_{idx}}} actual={{act_{idx}}}");'
            )
            expected_out.append(f"{cid} pass=true actual={expected}")

        sal_lines.append("}")
        code = "\n".join(sal_lines) + "\n"

        with tempfile.TemporaryDirectory() as td:
            self.assert_mir_native_release_and_asan(
                Path(td),
                "v42_negatives.sal",
                code,
                "\n".join(expected_out) + "\n",
                expected_audits=[],
            )

    def test_v45_protected_types_and_compile_diagnostics(self) -> None:
        positive_code = """
        module pacs_v2_v45_pos;
        import salus.pacs.v2;

        fn main() {
            let pol = v2::policy_with_name();
            let doc = "{\\"data\\":[{\\"patient_ref\\":\\"SYN-REF-U1-P3\\",\\"patient_id\\":\\"TEST-003\\",\\"patient_name\\":\\"합성^시험\\"}],\\"pagination\\":{\\"count\\":1,\\"total\\":2}}";
            match v2::decode_patient_list(200, "application/json", doc, &pol) {
                Ok(page) => {
                    let derived = page.meta_phi()
                        .map(|m| if m.has_more { m.total - m.count } else { 0 })
                        .map(|rem| rem + 10);
                    let ref_nonempty = page.row_ref_phi(0).map(|opt| match opt {
                        Some(r) => text::byte_len(r) > 0,
                        None => false,
                    });
                    let name_utf8 = page.row_name_phi(0).map(|opt| match opt {
                        Some(nm) => v2::is_valid_utf8_text(nm) && text::byte_len(nm) == 13,
                        None => false,
                    });
                    let exp = PatientId::new("  TEST-003 ");
                    let pid_match = page.row_matches_patient_id(0, &exp);
                    io::println(
                        f"pos={derived.reveal("v45-pos-derived")}:{ref_nonempty.reveal("v45-pos-ref")}:{name_utf8.reveal("v45-pos-name")}:{pid_match.reveal("v45-pos-pid")}"
                    );
                }
                Err(_) => io::println("err"),
            }
        }
        """

        sample_preamble = (
            "module pacs_v2_v45_neg;\n"
            "import salus.pacs.v2;\n"
            "fn sample_page() -> v2::ProtectedPatientListPage {\n"
            "    let pol = v2::policy_with_name();\n"
            '    let doc = "{\\"data\\":[{\\"patient_ref\\":\\"SYN-REF-U1-P1\\",\\"patient_id\\":\\"TEST-001\\",\\"patient_name\\":\\"SAMPLE^A\\"}],\\"pagination\\":{\\"count\\":1,\\"total\\":1}}";\n'
            "    match v2::decode_patient_list(200, \"application/json\", doc, &pol) {\n"
            "        Ok(p) => p,\n"
            "        Err(_) => { assert(false); sample_page() }\n"
            "    }\n"
            "}\n"
        )

        negative_specs = [
            (
                "impure_helper_println_in_phi_map",
                sample_preamble
                + "fn impure_sink(n: i64) -> i64 { io::println(n); n }\n"
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    let _x = page.total_phi().map(|n| impure_sink(n));\n"
                + "}\n",
                "E_TYPE",
                "impure_sink(n)",
                0,
                "Phi.map closure calls `impure_sink`",
            ),
            (
                "impure_helper_cell_in_phi_map",
                sample_preamble
                + "fn impure_cell(n: i64) -> i64 { let c = Cell::new(0); c.set(1); n }\n"
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    let _x = page.count_phi().map(|n| impure_cell(n));\n"
                + "}\n",
                "E_TYPE",
                "impure_cell(n)",
                0,
                "Phi.map closure calls `impure_cell`",
            ),
            (
                "direct_println_in_phi_map",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    let _x = page.count_phi().map(|n| { io::println(n); n });\n"
                + "}\n",
                "E_PHI",
                "io::println(n)",
                0,
                "Phi.map closure must be pure",
            ),
            (
                "direct_reveal_in_phi_map",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + '    let _x = page.count_phi().map(|n| { let _r = Phi::new("X").reveal("sneak"); n });\n'
                + "}\n",
                "E_PHI",
                'reveal("sneak")',
                0,
                "cannot call `.reveal()`",
            ),
            (
                "direct_output_patient_id",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    io::println(page.row_patient_id_or_empty(0));\n"
                + "}\n",
                "E_PHI",
                "row_patient_id_or_empty(0)",
                0,
                "protected PatientId",
            ),
            (
                "direct_output_meta_phi",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    io::println(page.meta_phi());\n"
                + "}\n",
                "E_PHI",
                "meta_phi()",
                0,
                "protected Phi<salus.pacs.v2::PageMeta>",
            ),
            (
                "direct_output_count_phi",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    io::println(page.count_phi());\n"
                + "}\n",
                "E_PHI",
                "count_phi()",
                0,
                "protected Phi<i64>",
            ),
            (
                "direct_output_has_rows_phi",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    io::println(page.has_rows_phi());\n"
                + "}\n",
                "E_PHI",
                "has_rows_phi()",
                0,
                "protected Phi<bool>",
            ),
            (
                "direct_output_status_phi",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    io::println(page.status_phi());\n"
                + "}\n",
                "E_PHI",
                "status_phi()",
                0,
                "protected Phi<i32>",
            ),
            (
                "direct_output_mapped_phi",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    let mapped = page.meta_phi().map(|m| m.has_more);\n"
                + "    io::println(mapped);\n"
                + "}\n",
                "E_PHI",
                "mapped);",
                0,
                "protected Phi<bool>",
            ),
            (
                "format_patient_id",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    let pid = page.row_patient_id_or_empty(0);\n"
                + '    let _s = f"{pid}";\n'
                + "}\n",
                "E_PHI",
                "{pid}",
                1,
                "protected PatientId",
            ),
            (
                "log_row_name_phi",
                sample_preamble
                + "fn main() {\n"
                + "    let page = sample_page();\n"
                + "    log::info(page.row_name_phi(0));\n"
                + "}\n",
                "E_PHI",
                "row_name_phi(0)",
                0,
                "protected Phi<Option<str>>",
            ),
        ]

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_mir_native_release_and_asan(
                tmp,
                "v45_positive.sal",
                positive_code,
                "pos=11:true:true:true\n",
                expected_audits=[
                    "audit:v45-pos-derived",
                    "audit:v45-pos-ref",
                    "audit:v45-pos-name",
                    "audit:v45-pos-pid",
                ],
            )

            for name, src_code, exp_code, needle, col_offset, msg_fragment in negative_specs:
                with self.subTest(case=name):
                    src = self.write_case(tmp, f"{name}.sal", src_code)
                    lines = src.read_text(encoding="utf-8").splitlines()
                    matches = [
                        (idx + 1, ln.index(needle) + 1 + col_offset)
                        for idx, ln in enumerate(lines)
                        if needle in ln
                    ]
                    self.assertEqual(len(matches), 1, f"{name}: expected 1 match for {needle!r}")
                    exp_line, exp_col = matches[0]

                    chk = self.run_salus("check", str(src))
                    self.assertNotEqual(chk.returncode, 0, f"{name} unexpectedly passed check")
                    self.assertIn(f"{src}:{exp_line}:{exp_col}: [{exp_code}]", chk.stderr, chk.stderr)
                    self.assertIn(msg_fragment, chk.stderr, chk.stderr)
                    self.assert_no_canaries(chk.stdout, chk.stderr)

    def test_ast_freeze_and_declarative_fixtures_and_lint(self) -> None:
        ast_probe = """
        module pacs_v2_ast_freeze;
        import salus.pacs.v2;

        fn main() {
            io::println("must-not-print");
            let pol = v2::policy_without_name();
            let _ = v2::decode_patient_list(200, "application/json", "{\\"data\\":[],\\"pagination\\":{\\"count\\":0,\\"total\\":0}}", &pol);
        }
        """
        with tempfile.TemporaryDirectory() as td:
            src = self.write_case(Path(td), "ast_freeze_pacs_v2.sal", ast_probe)
            ast_res = self.run_salus("run", "--engine", "ast", str(src))
            self.assertEqual(ast_res.returncode, 1, ast_res.stderr)
            self.assertEqual(ast_res.stdout, "", "AST engine printed before E_AST")
            self.assertIn("[E_AST]", ast_res.stderr)

        run_fixture = ROOT / "tests/run/declarative/pacs_v2_list_decoder.sal"
        run_res = self.run_salus("test", "--json", "--engines=both", str(run_fixture))
        self.assertEqual(run_res.returncode, 0, run_res.stdout + run_res.stderr)
        run_report = json.loads(run_res.stdout)
        self.assertEqual(run_report["engines"], "mir,native")
        self.assertEqual(run_report["without_ast"], 1)
        self.assertEqual(run_report["errors"], [])
        self.assertEqual(len(run_report["cases"]), 1)
        self.assertEqual(run_report["cases"][0]["status"], "passed")
        self.assertEqual(run_report["cases"][0]["engines"], ["mir", "native"])
        self.assert_no_canaries(run_res.stdout, run_res.stderr)

        for ui_rel in (
            "tests/ui/declarative/pacs_v2_phi_output_reject.sal",
            "tests/ui/declarative/pacs_v2_phi_map_impure_reject.sal",
            "tests/ui/declarative/pacs_v2_phi_map_cell_reject.sal",
            "tests/ui/declarative/pacs_v2_v45_extended_reject.sal",
            "tests/ui/declarative/pacs_v2_v45_counts_impure_reject.sal",
        ):
            with self.subTest(ui_fixture=ui_rel):
                ui_res = self.run_salus("test", "--json", "--engines=both", str(ROOT / ui_rel))
                self.assertEqual(ui_res.returncode, 0, ui_res.stdout + ui_res.stderr)
                ui_report = json.loads(ui_res.stdout)
                self.assertEqual(ui_report["errors"], [])
                self.assertEqual(len(ui_report["cases"]), 1)
                self.assertEqual(ui_report["cases"][0]["status"], "passed")
                self.assert_no_canaries(ui_res.stdout, ui_res.stderr)

        contracts_res = self.run_salus(
            "test", "--json", "--engines=both",
            str(ROOT / "tests/run/declarative/pacs_v2_contracts.sal"),
        )
        self.assertEqual(contracts_res.returncode, 0, contracts_res.stdout + contracts_res.stderr)
        contracts_report = json.loads(contracts_res.stdout)
        self.assertEqual(contracts_report["engines"], "mir,native")
        self.assertEqual(contracts_report["without_ast"], 1)
        self.assertEqual(contracts_report["errors"], [])
        self.assertEqual(contracts_report["cases"][0]["status"], "passed")
        self.assertEqual(contracts_report["cases"][0]["engines"], ["mir", "native"])
        self.assert_no_canaries(contracts_res.stdout, contracts_res.stderr)

        for lib_rel in ("stdlib/salus/pacs/v2.sal", "stdlib/salus/pacs/client.sal"):
            lint_res = self.run_salus("lint", "--library", str(ROOT / lib_rel))
            self.assertEqual(lint_res.returncode, 0, lint_res.stdout + lint_res.stderr)

    def test_w03_capabilities_counts_detail_headers_and_v45_extended_mir_native_release_asan(self) -> None:
        detail_cases = [
            ("T003", "U1", "TEST-001", "SAMPLE^A", "20000101", None, "pref_syn_01"),
            ("T005", "U1", "TEST-003", "합성^시험", "20020303", None, "pref_syn_03"),
            ("T009", "U2", "TEST-002", None, None, None, "pref_syn_02"),
            ("T010", "U2", "TEST-003", None, None, None, "pref_syn_03"),
            ("T023", "UA", "TEST-001", "SAMPLE^A", "20000101", "O", "pref_syn_01"),
            ("T024", "UA", "TEST-002", "SAMPLE^B", "20010202", "O", "pref_syn_02"),
            ("T025", "UA", "TEST-003", "합성^시험", "20020303", "O", "pref_syn_03"),
            ("T058", "U0", "TEST-003", None, None, None, "pref_syn_03"),
        ]
        counts_cases = [
            ("T001", 2, 3),
            ("T006", 2, 1),
            ("T011", 0, 0),
            ("T021", 3, 4),
        ]
        cap_json = json.dumps(
            {
                "contract_version": "2.0",
                "protected_patient_reads": True,
                "endpoints": [
                    "/api/v2/capabilities",
                    "/api/v2/dashboard/counts",
                    "/api/v2/patients",
                    "/api/v2/patients/{patient_ref}",
                ],
                "max_limit": 100,
                "default_limit": 20,
                "supported_sorts": ["patient_id_asc", "patient_name_asc"],
                "supported_filters": [
                    "patient_id",
                    "patient_name",
                    "birth_date",
                    "birth_date_from",
                    "birth_date_to",
                    "sex",
                ],
                "legacy_patient_routes_closed": True,
                "direct_qido_closed": True,
            },
            separators=(",", ":"),
        )
        sal_blocks = [
            "module p2c_contracts_check;",
            "import salus.pacs.v2;",
            "fn main() {",
            f'    let cap_doc = "{salus_escape(cap_json)}";',
            '    let cap = match v2::decode_capabilities(200, "application/json", cap_doc) {',
            '        Ok(c) => c,',
            '        Err(_) => { assert(false); v2::Capabilities { contract_version: "", protected_patient_reads: false, max_limit: 0, default_limit: 0, legacy_patient_routes_closed: false, direct_qido_closed: false, has_all_required_endpoints: false } }',
            '    };',
            '    assert(cap.contract_version == "2.0" && cap.protected_patient_reads && cap.has_all_required_endpoints);',
        ]
        expected_lines = []
        expected_audits = []
        for cid, tp, ts in counts_cases:
            cdoc = salus_escape(json.dumps({"total_patients": tp, "total_studies": ts}, separators=(",", ":")))
            sal_blocks.extend([
                f'    let c_{cid} = match v2::decode_dashboard_counts(200, "application/json", "{cdoc}") {{',
                f'        Ok(v) => v.counts_phi().reveal("w03-{cid}"),',
                f'        Err(_) => {{ assert(false); v2::DashboardCounts {{ http_status: 0, total_patients: -1, total_studies: -1, has_patients: false, has_studies: false }} }}',
                '    };',
                f'    assert(c_{cid}.total_patients == {tp} && c_{cid}.total_studies == {ts});',
                f'    io::println(f"CNT {cid}={{c_{cid}.total_patients}}/{{c_{cid}.total_studies}}");',
            ])
            expected_lines.append(f"CNT {cid}={tp}/{ts}\n")
            expected_audits.append(f"audit:w03-{cid}")

        for cid, subj, pid, pname, bdate, sex, pref in detail_cases:
            obj = {"patient_ref": pref, "patient_id": pid}
            if pname is not None:
                obj["patient_name"] = pname
            if bdate is not None:
                obj["birth_date"] = bdate
            if sex is not None:
                obj["sex"] = sex
            ddoc = salus_escape(json.dumps(obj, ensure_ascii=False, separators=(",", ":")))
            sal_blocks.extend([
                f'    let pol_{cid} = match v2::detail_policy_for_principal("{subj}") {{ Some(p) => p, None => {{ assert(false); v2::DetailFieldPolicy {{ allow_patient_name: false, allow_birth_date: false, allow_sex: false }} }} }};',
            f'    match v2::decode_patient_detail(200, "application/json; charset=utf-8", "{ddoc}", &pol_{cid}) {{',
            '        Err(_) => { assert(false); },',
            f'        Ok(det_{cid}) => {{',
            f'            let ep_{cid} = PatientId::new("{pid}");',
            f'            let dp_{cid} = det_{cid}.patient_id();',
            f'            assert(dp_{cid}.matches(&ep_{cid}));',
            f'            let nb_{cid} = det_{cid}.patient_name_phi().map(|o| match o {{ Some(s) => text::byte_len(s), None => 0 }}).reveal("w03-{cid}-n");',
            f'            let bb_{cid} = det_{cid}.birth_date_phi().map(|o| match o {{ Some(s) => text::byte_len(s), None => 0 }}).reveal("w03-{cid}-b");',
            f'            let sb_{cid} = det_{cid}.sex_phi().map(|o| match o {{ Some(s) => text::byte_len(s), None => 0 }}).reveal("w03-{cid}-s");',
            f'            io::println(f"DET {cid}=true:{{nb_{cid}}}:{{bb_{cid}}}:{{sb_{cid}}}");',
            '        },',
            '    }',
            ])
            exp_nb = len(pname.encode("utf-8")) if pname else 0
            exp_bb = len(bdate.encode("utf-8")) if bdate else 0
            exp_sb = len(sex.encode("utf-8")) if sex else 0
            expected_lines.append(f"DET {cid}=true:{exp_nb}:{exp_bb}:{exp_sb}\n")
            expected_audits.extend([f"audit:w03-{cid}-n", f"audit:w03-{cid}-b", f"audit:w03-{cid}-s"])

        for s404_cid in ("T004", "T008", "T013", "T014", "T015", "T040", "T041", "T042", "T043"):
            sal_blocks.extend([
                f'    let r_{s404_cid} = v2::decode_patient_detail(404, "application/json", "{{\\"error\\":\\"not_found\\"}}", &pol_T003);',
                f'    match r_{s404_cid} {{ Ok(_) => assert(false), Err(e) => assert(v2::kind_name(&e.kind) == "ErrorStatus" && e.http_status == 404) }}',
            ])

        sal_blocks.extend([
            '    io::println("W03_EXT_ALL_OK");',
            '}',
        ])
        expected_lines.append("W03_EXT_ALL_OK\n")

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_mir_native_release_and_asan(
                tmp,
                "w03_contracts_full.sal",
                "\n".join(sal_blocks) + "\n",
                "".join(expected_lines),
                expected_audits=expected_audits,
            )

            neg_preamble = textwrap.dedent("""
                module v45_ext_neg;
                import salus.pacs.v2;
                fn mk_cnt() -> v2::ProtectedDashboardCounts {
                    match v2::decode_dashboard_counts(200, "application/json", "{\\"total_patients\\":2,\\"total_studies\\":3}") {
                        Ok(v) => v,
                        Err(_) => { assert(false); mk_cnt() }
                    }
                }
                fn mk_det() -> v2::ProtectedPatientDetail {
                    let pol = match v2::detail_policy_for_principal("UA") {
                        Some(p) => p,
                        None => { assert(false); v2::DetailFieldPolicy { allow_patient_name: false, allow_birth_date: false, allow_sex: false } }
                    };
                    match v2::decode_patient_detail(200, "application/json", "{\\"patient_ref\\":\\"pref_syn_01\\",\\"patient_id\\":\\"TEST-001\\",\\"patient_name\\":\\"SAMPLE^A\\",\\"birth_date\\":\\"20000101\\",\\"sex\\":\\"O\\"}", &pol) {
                        Ok(d) => d,
                        Err(_) => { assert(false); mk_det() }
                    }
                }
            """).lstrip()
            for name, body_line, err_code, needle, msg_frag in (
                ("cnt_total_patients", "io::println(mk_cnt().total_patients_phi());", "E_PHI", "total_patients_phi()", "protected Phi<i64>"),
                ("det_birth_date", "io::println(mk_det().birth_date_phi());", "E_PHI", "birth_date_phi()", "protected Phi<Option<str>>"),
                ("det_sex", "log::info(mk_det().sex_phi());", "E_PHI", "sex_phi()", "protected Phi<Option<str>>"),
                ("secret_bearer", 'let s = Secret::new("tok-secret"); io::println(s);', "E_PHI", "s);", "Secret<str>"),
            ):
                with self.subTest(neg=name):
                    src = self.write_case(tmp, f"{name}.sal", f"{neg_preamble}\nfn main() {{\n    {body_line}\n}}\n")
                    src_lines = src.read_text(encoding="utf-8").splitlines()
                    matches = [
                        (idx + 1, ln.index(needle) + 1)
                        for idx, ln in enumerate(src_lines)
                        if needle in ln
                    ]
                    self.assertEqual(len(matches), 1, f"{name}: expected 1 match for {needle!r}")
                    exp_line, exp_col = matches[0]
                    chk = self.run_salus("check", str(src))
                    self.assertNotEqual(chk.returncode, 0, f"{name} passed check unexpectedly")
                    self.assertIn(f"{src}:{exp_line}:{exp_col}: [{err_code}]", chk.stderr, chk.stderr)
                    self.assertIn(msg_frag, chk.stderr, chk.stderr)
                    self.assert_no_canaries(chk.stdout, chk.stderr)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
