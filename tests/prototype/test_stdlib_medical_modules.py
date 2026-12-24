"""Track S3 tests: salus.hl7, salus.fhir, salus.workflow (3 engines), and RAII salus.dicom (native)."""
from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
SHIM_C = ROOT / "stdlib/salus/pacs_bridge_shim.c"
ABI_DIR = ROOT / "runtime/abi"
ENGINES = ("ast", "mir", "native")


def find_cc() -> str | None:
    for name in (os.environ.get("CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def find_openssl_flags():
    for prefix in ("/opt/homebrew/opt/openssl@3", "/usr/local/opt/openssl@3"):
        inc = Path(prefix) / "include" / "openssl" / "ssl.h"
        if inc.is_file():
            return [f"-I{prefix}/include"], [f"-L{prefix}/lib", "-lssl", "-lcrypto"]
    pkg = shutil.which("pkg-config")
    if pkg:
        c = subprocess.run([pkg, "--cflags", "openssl"], capture_output=True, text=True)
        l = subprocess.run([pkg, "--libs", "openssl"], capture_output=True, text=True)
        if c.returncode == 0 and l.returncode == 0:
            return c.stdout.split(), l.stdout.split()
    if Path("/usr/include/openssl/ssl.h").is_file():
        return [], ["-lssl", "-lcrypto"]
    return None


class StdlibMedicalModulesTests(unittest.TestCase):
    def assert_three_engines(self, src_text: str, expected_out: str) -> None:
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "app.sal"
            src.write_text(src_text, encoding="utf-8")
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    res = subprocess.run(
                        [str(SALUS), "run", "--engine", engine, str(src)],
                        cwd=td,
                        capture_output=True,
                        text=True,
                        timeout=60,
                    )
                    self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, expected_out)

    def test_salus_hl7_three_engines(self) -> None:
        src = (
            "module demo.test_hl7;\n"
            "import salus.hl7;\n"
            "fn main() {\n"
            "    let raw = \"MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261214||ADT^A01|CTRL-9001|P|2.5.1\\rPID|1||PAT-0042^^^HOSP||KIM^MINJUN||19900101|M\\r\";\n"
            "    let parsed = hl7::parse(raw);\n"
            "    match parsed {\n"
            "        Ok(msg) => {\n"
            "            io::println(msg.segment_count());\n"
            "            io::println(msg.field(\"MSH\", 1).unwrap_or(\"\"));\n"
            "            io::println(msg.field(\"MSH\", 2).unwrap_or(\"\"));\n"
            "            io::println(msg.message_type());\n"
            "            io::println(msg.control_id());\n"
            "            io::println(msg.version());\n"
            "            io::println(msg.patient_id().unwrap_or(\"\"));\n"
            "            io::println(msg.component(\"PID\", 5, 1).unwrap_or(\"\"));\n"
            "            let ack = hl7::build_ack(&msg, \"AA\", \"ACCEPTED\", \"RIS\", \"PACS\");\n"
            "            match ack {\n"
            "                Ok(a) => {\n"
            "                    let ack_msg = hl7::parse(a);\n"
            "                    match ack_msg {\n"
            "                        Ok(am) => {\n"
            "                            io::println(am.field(\"MSA\", 1).unwrap_or(\"\"));\n"
            "                            io::println(am.field(\"MSA\", 2).unwrap_or(\"\"));\n"
            "                        },\n"
            "                        Err(e) => io::println(e.code),\n"
            "                    }\n"
            "                },\n"
            "                Err(e) => io::println(e.code),\n"
            "            }\n"
            "            let bad_ack = hl7::build_ack(&msg, \"ZZ\", \"BAD\", \"RIS\", \"PACS\");\n"
            "            io::println(bad_ack.is_err());\n"
            "            // Injection prevention (SL-1): delimiters in sending_app or CR in text_msg rejected\n"
            "            let inj_app = hl7::build_ack(&msg, \"AA\", \"ok\", \"RIS|EVIL\", \"PACS\");\n"
            "            io::println(inj_app.is_err());\n"
            "            let inj_cr = hl7::build_ack(&msg, \"AA\", \"ok\\rEVN|A01\", \"RIS\", \"PACS\");\n"
            "            io::println(inj_cr.is_err());\n"
            "            let esc_ok = hl7::build_ack(&msg, \"AA\", \"a|b^c\", \"RIS\", \"PACS\");\n"
            "            io::println(esc_ok.is_ok());\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    // MSH-2 repetition & subcomponent extraction (SL-14)\n"
            "    let rep_raw = \"MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261214||ORU^R01|CTRL-2|P|2.5.1\\rPID|1||ID1~ID2||KIM^MIN&JR\\r\";\n"
            "    match hl7::parse(rep_raw) {\n"
            "        Ok(rm) => {\n"
            "            let reps = rm.repetitions(\"PID\", 3);\n"
            "            io::println(reps.len());\n"
            "            io::println(rm.subcomponent(\"PID\", 5, 2, 2).unwrap_or(\"\"));\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    let bad = hl7::parse(\"PID|1||PAT-1\");\n"
            "    io::println(bad.is_err());\n"
            "}\n"
        )
        expected = "2\n|\n^~\\&\nADT^A01\nCTRL-9001\n2.5.1\nPAT-0042\nKIM\nAA\nCTRL-9001\ntrue\ntrue\ntrue\ntrue\n2\nJR\ntrue\n"
        self.assert_three_engines(src, expected)

    def test_salus_fhir_three_engines(self) -> None:
        src = (
            "module demo.test_fhir;\n"
            "import salus.fhir;\n"
            "fn main() {\n"
            "    let p = fhir::FhirPatient {\n"
            "        id: \"pat-101\",\n"
            "        family: \"Kim\",\n"
            "        given: \"Jisoo\",\n"
            "        birth_date: \"1992-05-10\",\n"
            "        gender: \"female\",\n"
            "    };\n"
            "    let p_json = fhir::build_patient_json(&p).unwrap_or(\"\");\n"
            "    let parsed = fhir::parse_patient(p_json);\n"
            "    match parsed {\n"
            "        Ok(pp) => {\n"
            "            io::println(pp.id);\n"
            "            io::println(pp.family);\n"
            "            io::println(pp.given);\n"
            "            io::println(pp.gender);\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    let obs = fhir::FhirObservation {\n"
            "        id: \"obs-55\",\n"
            "        status: \"final\",\n"
            "        loinc_code: \"8867-4\",\n"
            "        display: \"Heart rate\",\n"
            "        has_value_quantity: true,\n"
            "        value_num: 72.0,\n"
            "        unit: \"/min\",\n"
            "        subject_ref: \"Patient/pat-101\",\n"
            "    };\n"
            "    let o_json = fhir::build_observation_json(&obs).unwrap_or(\"\");\n"
            "    io::println(fhir::parse_observation_status(o_json).unwrap_or(\"bad\"));\n"
            "    var entries: Vec<str> = Vec::<str>::new();\n"
            "    entries.push(p_json);\n"
            "    entries.push(o_json);\n"
            "    let bundle = fhir::build_bundle_json(\"collection\", &entries).unwrap_or(\"\");\n"
            "    io::println(fhir::parse_resource_type(bundle).unwrap_or(\"bad\"));\n"
            "    let bad_p = fhir::FhirPatient {\n"
            "        id: \"pat-102\",\n"
            "        family: \"Lee\",\n"
            "        given: \"Min\",\n"
            "        birth_date: \"1980-01-01\",\n"
            "        gender: \"invalid\",\n"
            "    };\n"
            "    io::println(fhir::build_patient_json(&bad_p).is_err());\n"
            "    var bad_entries: Vec<str> = Vec::<str>::new();\n"
            "    bad_entries.push(\"not json\");\n"
            "    io::println(fhir::build_bundle_json(\"collection\", &bad_entries).is_err());\n"
            "}\n"
        )
        expected = "pat-101\nKim\nJisoo\nfemale\nfinal\nBundle\ntrue\ntrue\n"
        self.assert_three_engines(src, expected)

    def test_hl7_fhir_domain_hardening_three_engines(self) -> None:
        src = (
            "module demo.test_hl7_fhir_hardening;\n"
            "import salus.hl7;\n"
            "import salus.fhir;\n"
            "import salus.strings;\n"
            "fn main() {\n"
            "    // HL7 repeating fields in component() + find_all_segments + MSH-11 echo\n"
            "    let raw = \"MSH|^~\\\\&|HIS|H|RIS|P|20261214||ORU^R01|C-9|T|2.5.1\\rPID|1||MRN1^^^HOSP^MR~SSN^^^SSA^SS\\rOBX|1|NM|HR||72\\rOBX|2|NM|BP||120\";\n"
            "    match hl7::parse(raw) {\n"
            "        Ok(m) => {\n"
            "            io::println(m.component(\"PID\", 3, 5).unwrap_or(\"\"));\n"
            "            io::println(m.component_at(\"PID\", 3, 1, 1).unwrap_or(\"\"));\n"
            "            io::println(m.find_all_segments(\"OBX\").len());\n"
            "            let ack = hl7::build_ack_at(&m, \"AA\", \"ok\", \"RIS\", \"P\", \"20261214120000\").unwrap_or(\"\");\n"
            "            match hl7::parse(ack) {\n"
            "                Ok(am) => io::println(am.field(\"MSH\", 11).unwrap_or(\"\")),\n"
            "                Err(e) => io::println(e.code),\n"
            "            }\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    // FHIR recursive modifierExtension detection (top, nested, non-array, escaped u0045) vs benign value\n"
            "    let top_me = \"{\\\"resourceType\\\":\\\"Patient\\\",\\\"id\\\":\\\"p1\\\",\\\"modifierExtension\\\":[{\\\"url\\\":\\\"x\\\"}]}\";\n"
            "    let nested_me = \"{\\\"resourceType\\\":\\\"Patient\\\",\\\"id\\\":\\\"p1\\\",\\\"name\\\":[{\\\"modifierExtension\\\":{\\\"url\\\":\\\"x\\\"}}]}\";\n"
            "    let esc_me = \"{\\\"resourceType\\\":\\\"Observation\\\",\\\"status\\\":\\\"final\\\",\\\"modifier\\\\u0045xtension\\\":[{}]}\";\n"
            "    let benign = \"{\\\"resourceType\\\":\\\"Patient\\\",\\\"id\\\":\\\"p1\\\",\\\"name\\\":[{\\\"use\\\":\\\"old\\\",\\\"family\\\":\\\"Old\\\"},{\\\"use\\\":\\\"official\\\",\\\"family\\\":\\\"Kim\\\",\\\"given\\\":[\\\"Jisoo\\\"]}],\\\"note\\\":\\\"text mentions modifierExtension\\\"}\";\n"
            "    io::println(fhir::parse_patient(top_me).is_err());\n"
            "    io::println(fhir::parse_patient(nested_me).is_err());\n"
            "    io::println(fhir::parse_observation_status(esc_me).is_err());\n"
            "    match fhir::parse_patient(benign) {\n"
            "        Ok(bp) => io::println(bp.family),\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    let obs = fhir::FhirObservation { id: \"o1\", status: \"final\", loinc_code: \"8867-4\", display: \"HR\", has_value_quantity: true, value_num: 72.0, unit: \"/min\", subject_ref: \"Patient/p1\" };\n"
            "    let oj = fhir::build_observation_json(&obs).unwrap_or(\"\");\n"
            "    io::println(strings::contains(oj, \"http://unitsofmeasure.org\"));\n"
            "    var ents: Vec<str> = Vec::<str>::new();\n"
            "    ents.push(oj);\n"
            "    let tx = fhir::build_bundle_json(\"transaction\", &ents).unwrap_or(\"\");\n"
            "    io::println(strings::contains(tx, \"\\\"request\\\":{\\\"method\\\":\\\"POST\\\",\\\"url\\\":\\\"Observation\\\"}\"));\n"
            "}\n"
        )
        expected = "MR\nSSN\n2\nT\ntrue\ntrue\ntrue\nKim\ntrue\ntrue\n"
        self.assert_three_engines(src, expected)

    def test_salus_workflow_three_engines(self) -> None:
        src = (
            "module demo.test_workflow;\n"
            "import salus.workflow;\n"
            "fn main() {\n"
            "    let s0 = workflow::DeliveryState::Pending;\n"
            "    let s1 = workflow::transition(s0, workflow::DeliveryState::InFlight);\n"
            "    io::println(s1.is_ok());\n"
            "    let bad_jump = workflow::transition(workflow::DeliveryState::Pending, workflow::DeliveryState::Delivered);\n"
            "    io::println(bad_jump.is_err());\n"
            "    let s2 = workflow::transition(workflow::DeliveryState::InFlight, workflow::DeliveryState::Uncertain);\n"
            "    io::println(s2.is_ok());\n"
            "    let s3 = workflow::transition(workflow::DeliveryState::Uncertain, workflow::DeliveryState::Delivered);\n"
            "    io::println(s3.is_ok());\n"
            "    io::println(workflow::is_terminal(workflow::DeliveryState::Delivered));\n"
            "    io::println(workflow::is_terminal(workflow::DeliveryState::Uncertain));\n"
            "    let after_term = workflow::transition(workflow::DeliveryState::Delivered, workflow::DeliveryState::Pending);\n"
            "    io::println(after_term.is_err());\n"
            "    io::println(workflow::retry_backoff_ms(0, 100, 1000));\n"
            "    io::println(workflow::retry_backoff_ms(1, 100, 1000));\n"
            "    io::println(workflow::retry_backoff_ms(4, 100, 1000));\n"
            "    io::println(workflow::idempotency_key(\"HIS\", \"M-99\", \"ADT_A01\"));\n"
            "    let k1 = workflow::idempotency_key(\"sys:a\", \"c\", \"b\");\n"
            "    let k2 = workflow::idempotency_key(\"sys\", \"c\", \"a:b\");\n"
            "    io::println(k1 != k2);\n"
            "}\n"
        )
        expected = "true\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\n100\n200\n1000\n3:HIS|7:ADT_A01|4:M-99\ntrue\n"
        self.assert_three_engines(src, expected)

    def test_salus_dicom_raii_native(self) -> None:
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler available")
        ossl = find_openssl_flags()
        if ossl:
            cflags, ldflags = ossl
        else:
            cflags, ldflags = ["-DSALUS_PACS_NO_TLS=1"], []
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            shim_obj = td_path / "pacs_bridge_shim.o"
            compile_shim = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", *cflags, "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(compile_shim.returncode, 0, compile_shim.stderr)

            dcm_path = td_path / "raii_out.dcm"
            imp_path = td_path / "raii_imp.dcm"
            src = td_path / "dicom_raii.sal"
            src.write_text(
                "module demo.dicom_raii;\n"
                "import salus.dicom;\n"
                "import salus.env;\n"
                "export fn main() -> i32 {\n"
                "    let out_path = env::arg(0);\n"
                "    let imp_path = env::arg(1);\n"
                "    match dicom::open_new() {\n"
                "        Ok(ds) => {\n"
                "            var d = ds;\n"
                "            if d.set(dicom::tag_patient_id(), \"LO\", \"SYN-PAT-99\").is_err() { return 10; }\n"
                "            if d.set(dicom::tag_modality(), \"CS\", \"CT\").is_err() { return 11; }\n"
                "            if d.set(\"00280301\", \"CS\", \"NO\").is_err() { return 11; }\n"
                "            if d.set(\"00081030\", \"LO\", \"\").is_err() { return 19; }\n"
                "            match d.attr(\"00081030\") {\n"
                "                Ok(dicom::AttrValue::Empty) => {},\n"
                "                _ => return 20,\n"
                "            }\n"
                "            match d.attr(\"00089999\") {\n"
                "                Ok(dicom::AttrValue::Absent) => {},\n"
                "                _ => return 21,\n"
                "            }\n"
                "            match d.attr(dicom::tag_modality()) {\n"
                "                Ok(dicom::AttrValue::Value(mv)) => {\n"
                "                    if mv != \"CT\" { return 22; }\n"
                "                },\n"
                "                _ => return 23,\n"
                "            }\n"
                "            if d.tag_vr(\"00280301\") != \"CS\" { return 24; }\n"
                "            if d.set_u16(\"00280010\", 512).is_err() { return 25; }\n"
                "            if d.set_f64(\"00181160\", 120.5).is_err() { return 26; }\n"
                "            if d.set_at(\"00280009\", \"00200013\").is_err() { return 27; }\n"
                "            if d.get_at(\"00280009\") != \"00200013\" { return 28; }\n"
                "            let sq_res = d.seq_add_item(\"00081115\");\n"
                "            match sq_res {\n"
                "                Ok(idx) => {\n"
                "                    if d.seq_set(\"00081115\", idx, \"00081150\", \"UI\", \"1.2.840.10008.5.1.4.1.1.2\").is_err() { return 29; }\n"
                "                    if d.seq_get(\"00081115\", idx, \"00081150\") != \"1.2.840.10008.5.1.4.1.1.2\" { return 30; }\n"
                "                },\n"
                "                Err(_) => return 31,\n"
                "            }\n"
                "            if d.get(dicom::tag_patient_id()).unwrap_or(\"\") != \"SYN-PAT-99\" { return 12; }\n"
                "            if d.write(out_path).is_err() { return 13; }\n"
                "            if d.write_with_ts(imp_path, dicom::ts_implicit_vr_le()).is_err() { return 32; }\n"
                "        },\n"
                "        Err(_) => return 14,\n"
                "    }\n"
                "    match dicom::open_part10(out_path) {\n"
                "        Ok(ds2) => {\n"
                "            var d2 = ds2;\n"
                "            if d2.get(dicom::tag_modality()).unwrap_or(\"\") != \"CT\" { return 15; }\n"
                "            if d2.get_u16(\"00280010\").unwrap_or(0) != 512 { return 33; }\n"
                "            if d2.get_f64(\"00181160\") < 120.4 || d2.get_f64(\"00181160\") > 120.6 { return 34; }\n"
                "            if d2.deidentify().is_err() { return 16; }\n"
                "            if d2.get(dicom::tag_patient_id()).unwrap_or(\"\") == \"SYN-PAT-99\" { return 17; }\n"
                "            if d2.get_u16(\"00280010\").unwrap_or(0) != 512 { return 35; }\n"
                "            if d2.seq_get(\"00081115\", 0, \"00081150\") != \"1.2.840.10008.5.1.4.1.1.2\" { return 36; }\n"
                "        },\n"
                "        Err(_) => return 18,\n"
                "    }\n"
                "    match dicom::open_part10(imp_path) {\n"
                "        Ok(ds3) => {\n"
                "            if ds3.get_u16(\"00280010\").unwrap_or(0) != 512 { return 37; }\n"
                "        },\n"
                "        Err(_) => return 38,\n"
                "    }\n"
                "    io::println(\"SALUS_DICOM_RAII_OK\");\n"
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            exe = td_path / "dicom_raii"
            build_cmd = [str(SALUS), "build", "--link-arg", str(shim_obj)]
            for flag in ldflags:
                build_cmd.extend(["--link-arg", flag])
            build_cmd.extend(["-o", str(exe), str(src)])
            build = subprocess.run(
                build_cmd,
                cwd=td_path,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe), str(dcm_path), str(imp_path)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, f"exit={run.returncode} stderr={run.stderr}")
            self.assertIn("SALUS_DICOM_RAII_OK", run.stdout)

    def test_salus_dicom_attr_enum_and_hl7_wave5a_three_engines(self) -> None:
        src = (
            "module demo.test_wave5a_medical;\n"
            "import salus.dicom;\n"
            "import salus.hl7;\n"
            "fn fmt_attr(a: dicom::AttrValue) -> str {\n"
            "    match a {\n"
            "        dicom::AttrValue::Absent => \"absent\",\n"
            "        dicom::AttrValue::Empty => \"empty\",\n"
            "        dicom::AttrValue::Value(v) => v,\n"
            "    }\n"
            "}\n"
            "fn main() {\n"
            "    io::println(fmt_attr(dicom::AttrValue::Absent));\n"
            "    io::println(fmt_attr(dicom::AttrValue::Empty));\n"
            "    io::println(fmt_attr(dicom::AttrValue::Value(\"CT\")));\n"
            "    io::println(dicom::ts_explicit_vr_le());\n"
            "    io::println(dicom::ts_implicit_vr_le());\n"
            "\n"
            '    let raw = "MSH|!@#&|HIS|HOSP|RIS|PACS|||ORU!O01|CTRL-W5|P|2.5\\r'
            'PID|1||PAT-W5^^^HOSP||KIM!MINJUN||19880203|M|||||ACC-W5\\r'
            'PID|2||PAT-ALT||LEE!HANA\\r'
            'OBX|1|NM|8867-4!HR||72|/min|60-100|N|||F\\r'
            'NTE|1||line1#.br#line2#F#ok#X4142#\\r'
            'OBX|2|ST|NOTE||ok#X00#bad\\r";\n'
            "    match hl7::parse(raw) {\n"
            "        Ok(msg) => {\n"
            "            io::println(msg.segment_count_of(\"PID\"));\n"
            "            io::println(msg.component_in(\"PID\", 1, 5, 0, 1).unwrap_or(\"\"));\n"
            "            io::println(msg.patient_id().unwrap_or(\"\"));\n"
            "            match msg.patient_id_phi() {\n"
            "                Some(p) => io::println(p.reveal(\"test\") == \"PAT-W5^^^HOSP\"),\n"
            "                None => io::println(false),\n"
            "            }\n"
            "            let demo = msg.patient_demographics();\n"
            "            io::println(demo.family_name.is_some());\n"
            '            let esc_res = msg.escape("a|b!c@d#e&f");\n'
            '            match esc_res {\n'
            '                Ok(es) => {\n'
            '                    io::println(es == "a#F#b#S#c#R#d#E#e#T#f");\n'
            '                    io::println(msg.unescape(es).unwrap_or("") == "a|b!c@d#e&f");\n'
            '                },\n'
            '                Err(e) => io::println(e.code),\n'
            '            }\n'
            '            io::println(msg.escape("bad\\nline").is_err());\n'
            '            io::println(msg.unescape("bad#X00#z").is_err());\n'
            '            io::println(msg.unescape("line#.br#X#X4142#").unwrap_or("") == "line\\nXAB");\n'
            "            let obs = msg.observations();\n"
            "            io::println(obs.len());\n"
            "            io::println(obs[0].value);\n"
            "            io::println(obs[0].notes.len());\n"
            "            match hl7::build_ack(&msg, \"AA\", \"OK\", \"RIS\", \"PACS\") {\n"
            "                Ok(_) => io::println(\"unexpected-ok\"),\n"
            "                Err(e) => io::println(e.code),\n"
            "            }\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "}\n"
        )
        expected = (
            "absent\nempty\nCT\n1.2.840.10008.1.2.1\n1.2.840.10008.1.2\n"
            "2\nLEE\nPAT-W5^^^HOSP\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n"
            "2\n72\n1\nE_HL7_MISSING_TS\n"
        )
        self.assert_three_engines(src, expected)

    def test_fhir_parse_observation_bundle_guard_and_corpus_roundtrip_three_engines(self) -> None:
        corpus_dir = ROOT / "review/m1-fhir/corpus"
        pat_raw = (corpus_dir / "patient-primitive-extension.json").read_text(encoding="utf-8")
        obs_raw = (corpus_dir / "observation-decimal.json").read_text(encoding="utf-8")
        std_raw = (corpus_dir / "study-available.json").read_text(encoding="utf-8")

        def sal_lit(s: str) -> str:
            return s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")

        src = (
            "module demo.test_fhir_corpus;\n"
            "import salus.fhir;\n"
            "import salus.json;\n"
            "import salus.strings;\n"
            "fn main() {\n"
            "    // 1. parse_observation round-trip + invalid-JSON/modifierExtension bundle checks (CL-22)\n"
            "    let obs_in = fhir::FhirObservation {\n"
            "        id: \"obs-99\",\n"
            "        status: \"final\",\n"
            "        loinc_code: \"8867-4\",\n"
            "        display: \"Heart rate\",\n"
            "        has_value_quantity: true,\n"
            "        value_num: 72.5,\n"
            "        unit: \"/min\",\n"
            "        subject_ref: \"Patient/p-1\",\n"
            "    };\n"
            "    let o_json = fhir::build_observation_json(&obs_in).unwrap_or(\"\");\n"
            "    match fhir::parse_observation(o_json) {\n"
            "        Ok(po) => {\n"
            "            io::println(po.id);\n"
            "            io::println(po.loinc_code);\n"
            "            io::println(po.unit);\n"
            "            io::println(po.value_num > 72.4 && po.value_num < 72.6);\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    var bad_me: Vec<str> = Vec::<str>::new();\n"
            "    bad_me.push(\"{\\\"resourceType\\\":\\\"Patient\\\",\\\"id\\\":\\\"p1\\\",\\\"modifierExtension\\\":[{}]}\");\n"
            "    io::println(fhir::build_bundle_json(\"collection\", &bad_me).is_err());\n"
            "    var bad_json_ent: Vec<str> = Vec::<str>::new();\n"
            "    bad_json_ent.push(\"{\\\"resourceType\\\":\\\"Patient\\\", broken}\");\n"
            "    io::println(fhir::build_bundle_json(\"collection\", &bad_json_ent).is_err());\n"
            "\n"
            "    // 2. Real corpus CL-52 lossless round-trip (Patient primitive ext, Observation 1.50, ImagingStudy)\n"
            f"    let c_pat: str = \"{sal_lit(pat_raw)}\";\n"
            "    match fhir::parse_patient_doc(c_pat) {\n"
            "        Ok(pd) => {\n"
            "            let rebuilt_pat = fhir::build_patient_doc_json(&pd).unwrap_or(\"\");\n"
            "            io::println(json::is_valid(rebuilt_pat));\n"
            "            io::println(json::has_path(rebuilt_pat, \"_birthDate.extension.0.valueCode\"));\n"
            "            io::println(json::get_str(rebuilt_pat, \"extension.0.valueString\"));\n"
            "            io::println(json::get_str(rebuilt_pat, \"_birthDate.extension.0.valueCode\"));\n"
            "            match fhir::parse_patient_doc(rebuilt_pat) {\n"
            "                Ok(pd2) => io::println(pd2.active_present && pd2.active),\n"
            "                Err(_) => io::println(false),\n"
            "            }\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "\n"
            f"    let c_obs: str = \"{sal_lit(obs_raw)}\";\n"
            "    match fhir::parse_observation_doc(c_obs) {\n"
            "        Ok(od) => {\n"
            "            let rebuilt_obs = fhir::build_observation_doc_json(&od).unwrap_or(\"\");\n"
            "            io::println(json::is_valid(rebuilt_obs));\n"
            "            io::println(od.value_decimal_raw);\n"
            "            io::println(strings::contains(rebuilt_obs, \"\\\"value\\\":1.50\"));\n"
            "            io::println(json::get_str(rebuilt_obs, \"code.text\"));\n"
            "            io::println(json::get_str(rebuilt_obs, \"valueQuantity.system\"));\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "\n"
            f"    let c_std: str = \"{sal_lit(std_raw)}\";\n"
            "    match fhir::parse_imaging_study(c_std) {\n"
            "        Ok(st) => {\n"
            "            let rebuilt_st = fhir::build_imaging_study_json(&st).unwrap_or(\"\");\n"
            "            io::println(json::is_valid(rebuilt_st));\n"
            "            io::println(json::get_str(rebuilt_st, \"status\"));\n"
            "            io::println(json::get_str(rebuilt_st, \"identifier.0.value\"));\n"
            "            io::println(json::get_str(rebuilt_st, \"subject.reference\"));\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "}\n"
        )
        expected = (
            "obs-99\n8867-4\n/min\ntrue\ntrue\ntrue\n"
            "true\ntrue\nsynthetic\nunknown\ntrue\n"
            "true\n1.50\ntrue\nSynthetic length\nhttp://unitsofmeasure.org\n"
            "true\navailable\nurn:oid:2.25.321001\nPatient/p-71\n"
        )
        self.assert_three_engines(src, expected)

    def test_fhir_observation_no_fabricated_zero_and_patient_names_three_engines(self) -> None:
        names_json = ",".join(
            [f'{{"use":"old","family":"F{i}"}}' for i in range(9)]
            + [
                '{"use":"official","text":"Dr. Jane Marie Doe Jr.","family":"Doe",'
                '"given":["Jane","Marie"],"prefix":["Dr."],"suffix":["Jr."]}'
            ]
        )
        pat_doc_raw = f'{{"resourceType":"Patient","id":"pat-multi","name":[{names_json}]}}'

        def sal_lit(s: str) -> str:
            return s.replace("\\", "\\\\").replace('"', '\\"')

        src = (
            "module demo.test_fhir_518;\n"
            "import salus.fhir;\n"
            "import salus.json;\n"
            "import salus.strings;\n"
            "fn main() {\n"
            "    // 1. valueString Observation must NOT fabricate valueQuantity: 0\n"
            "    let obs_str_doc = \"{\\\"resourceType\\\":\\\"Observation\\\",\\\"id\\\":\\\"obs-vs\\\",\\\"status\\\":\\\"final\\\",\\\"code\\\":{\\\"coding\\\":[{\\\"system\\\":\\\"http://loinc.org\\\",\\\"code\\\":\\\"5778-6\\\"}]},\\\"valueString\\\":\\\"Yellow\\\"}\";\n"
            "    match fhir::parse_observation(obs_str_doc) {\n"
            "        Ok(o) => io::println(!o.has_value_quantity),\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    match fhir::parse_observation_doc(obs_str_doc) {\n"
            "        Ok(od) => {\n"
            "            let rebuilt = fhir::build_observation_doc_json(&od).unwrap_or(\"\");\n"
            "            io::println(json::is_valid(rebuilt) && !json::has_path(rebuilt, \"valueQuantity\") && json::get_str(rebuilt, \"valueString\") == \"Yellow\");\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "\n"
            "    // 2. valueCodeableConcept Observation must NOT fabricate valueQuantity: 0\n"
            "    let obs_cc_doc = \"{\\\"resourceType\\\":\\\"Observation\\\",\\\"id\\\":\\\"obs-cc\\\",\\\"status\\\":\\\"final\\\",\\\"code\\\":{\\\"text\\\":\\\"Blood group\\\"},\\\"valueCodeableConcept\\\":{\\\"coding\\\":[{\\\"code\\\":\\\"A-pos\\\"}],\\\"text\\\":\\\"Type A+\\\"}}\";\n"
            "    match fhir::parse_observation(obs_cc_doc) {\n"
            "        Ok(o) => io::println(!o.has_value_quantity),\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    match fhir::parse_observation_doc(obs_cc_doc) {\n"
            "        Ok(od) => {\n"
            "            let rebuilt = fhir::build_observation_doc_json(&od).unwrap_or(\"\");\n"
            "            io::println(json::is_valid(rebuilt) && !json::has_path(rebuilt, \"valueQuantity\") && json::get_str(rebuilt, \"valueCodeableConcept.text\") == \"Type A+\");\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "\n"
            "    // 3. component[] BP Observation must NOT fabricate top-level valueQuantity: 0\n"
            "    let obs_bp_doc = \"{\\\"resourceType\\\":\\\"Observation\\\",\\\"id\\\":\\\"obs-bp\\\",\\\"status\\\":\\\"final\\\",\\\"code\\\":{\\\"text\\\":\\\"BP\\\"},\\\"component\\\":[{\\\"code\\\":{\\\"text\\\":\\\"Sys\\\"},\\\"valueQuantity\\\":{\\\"value\\\":120}},{\\\"code\\\":{\\\"text\\\":\\\"Dia\\\"},\\\"valueQuantity\\\":{\\\"value\\\":80}}]}\";\n"
            "    match fhir::parse_observation(obs_bp_doc) {\n"
            "        Ok(o) => io::println(!o.has_value_quantity),\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    match fhir::parse_observation_doc(obs_bp_doc) {\n"
            "        Ok(od) => {\n"
            "            let rebuilt = fhir::build_observation_doc_json(&od).unwrap_or(\"\");\n"
            "            io::println(json::is_valid(rebuilt) && !json::has_path(rebuilt, \"valueQuantity\") && json::array_len(rebuilt, \"component\") == 2);\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "\n"
            "    // 4. Legitimate explicit 0 valueQuantity IS preserved\n"
            "    let obs_zero_doc = \"{\\\"resourceType\\\":\\\"Observation\\\",\\\"id\\\":\\\"obs-z\\\",\\\"status\\\":\\\"final\\\",\\\"code\\\":{\\\"text\\\":\\\"Score\\\"},\\\"valueQuantity\\\":{\\\"value\\\":0,\\\"unit\\\":\\\"pts\\\"}}\";\n"
            "    match fhir::parse_observation(obs_zero_doc) {\n"
            "        Ok(o) => io::println(o.has_value_quantity && o.value_num == 0.0),\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    match fhir::parse_observation_doc(obs_zero_doc) {\n"
            "        Ok(od) => {\n"
            "            let rebuilt = fhir::build_observation_doc_json(&od).unwrap_or(\"\");\n"
            "            io::println(json::is_valid(rebuilt) && json::has_path(rebuilt, \"valueQuantity.value\") && json::get_i64(rebuilt, \"valueQuantity.value\") == 0);\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "\n"
            "    // 5. build_observation_json with has_value_quantity: false omits valueQuantity\n"
            "    let obs_no_val = fhir::FhirObservation {\n"
            "        id: \"obs-nv\", status: \"final\", loinc_code: \"5778-6\", display: \"Color\",\n"
            "        has_value_quantity: false, value_num: 0.0, unit: \"\", subject_ref: \"Patient/p1\",\n"
            "    };\n"
            "    let obs_nv_json = fhir::build_observation_json(&obs_no_val).unwrap_or(\"\");\n"
            "    io::println(json::is_valid(obs_nv_json) && !json::has_path(obs_nv_json, \"valueQuantity\"));\n"
            "\n"
            "    // 6. Patient with 10 names (official at index 9) and multi-given + prefix/suffix preserves all entries\n"
            f"    let pat_doc = \"{sal_lit(pat_doc_raw)}\";\n"
            "    match fhir::parse_patient(pat_doc) {\n"
            "        Ok(pb) => io::println(pb.family == \"Doe\" && pb.given == \"Jane Marie\"),\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    match fhir::parse_patient_doc(pat_doc) {\n"
            "        Ok(pd) => {\n"
            "            let pat_rebuilt = fhir::build_patient_doc_json(&pd).unwrap_or(\"\");\n"
            "            io::println(json::is_valid(pat_rebuilt) && json::array_len(pat_rebuilt, \"name\") == 10\n"
            "                && json::get_str(pat_rebuilt, \"name.9.given.1\") == \"Marie\"\n"
            "                && json::get_str(pat_rebuilt, \"name.9.prefix.0\") == \"Dr.\"\n"
            "                && json::get_str(pat_rebuilt, \"name.9.suffix.0\") == \"Jr.\"\n"
            "                && json::get_str(pat_rebuilt, \"name.9.text\") == \"Dr. Jane Marie Doe Jr.\");\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "}\n"
        )
        expected = "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n"
        self.assert_three_engines(src, expected)

    def test_framing_str_and_hl7_enhanced_ack_and_adversarial_three_engines(self) -> None:
        src = (
            "module demo.test_framing_hl7_edges;\n"
            "import salus.framing;\n"
            "import salus.hl7;\n"
            "fn main() {\n"
            "    let payload = \"MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261214120000||ADT^A01^ADT_A01|CTRL-77|D|2.5.1\";\n"
            "    match framing::mllp_wrap_str(payload) {\n"
            "        Ok(wrapped) => {\n"
            "            match framing::mllp_unwrap_str(wrapped) {\n"
            "                Ok(unwrapped) => io::println(unwrapped == payload),\n"
            "                Err(e) => io::println(e.op),\n"
            "            }\n"
            "        },\n"
            "        Err(e) => io::println(e.op),\n"
            "    }\n"
            "    // Smuggled 0x0B / 0x1C rejected on both mllp_wrap_str (-2) and mllp_unwrap_str (-4), short frame (-3).\n"
            "    match framing::mllp_wrap_str(\"bad\\u{000B}vt\") {\n"
            "        Err(e) => io::println(e.code),\n"
            "        Ok(_) => io::println(\"UNEXPECTED_OK\"),\n"
            "    }\n"
            "    match framing::mllp_wrap_str(\"bad\\u{001C}fs\") {\n"
            "        Err(e) => io::println(e.code),\n"
            "        Ok(_) => io::println(\"UNEXPECTED_OK\"),\n"
            "    }\n"
            "    match framing::mllp_unwrap_str(\"ab\") {\n"
            "        Err(e) => io::println(e.code),\n"
            "        Ok(_) => io::println(\"UNEXPECTED_OK\"),\n"
            "    }\n"
            "    match framing::mllp_unwrap_str(\"\\u{000B}A\\u{000B}B\\u{001C}\\r\") {\n"
            "        Err(e) => io::println(e.code),\n"
            "        Ok(_) => io::println(\"UNEXPECTED_OK\"),\n"
            "    }\n"
            "    match framing::mllp_unwrap_str(\"\\u{000B}A\\u{001C}B\\u{001C}\\r\") {\n"
            "        Err(e) => io::println(e.code),\n"
            "        Ok(_) => io::println(\"UNEXPECTED_OK\"),\n"
            "    }\n"
            "    // Enhanced CA/CE/CR and reject AR/AE with 3-part MSH-9 and MSH-11=D echo.\n"
            "    match hl7::parse(payload) {\n"
            "        Ok(m) => {\n"
            "            io::println(m.message_type());\n"
            "            let ca = hl7::build_ack(&m, \"CA\", \"commit accept\", \"RIS\", \"PACS\").unwrap_or(\"\");\n"
            "            let ce = hl7::build_ack(&m, \"CE\", \"commit error\", \"RIS\", \"PACS\").unwrap_or(\"\");\n"
            "            let cr = hl7::build_ack(&m, \"CR\", \"audit outage\", \"RIS\", \"PACS\").unwrap_or(\"\");\n"
            "            let ar = hl7::build_ack(&m, \"AR\", \"missing consent\", \"RIS\", \"PACS\").unwrap_or(\"\");\n"
            "            let ae = hl7::build_ack(&m, \"AE\", \"bad pid\", \"RIS\", \"PACS\").unwrap_or(\"\");\n"
            "            let am_ca = hl7::parse(ca).unwrap_or(m);\n"
            "            io::println(am_ca.field(\"MSH\", 11).unwrap_or(\"\"));\n"
            "            io::println(am_ca.field(\"MSH\", 12).unwrap_or(\"\"));\n"
            "            io::println(am_ca.field(\"MSA\", 1).unwrap_or(\"\"));\n"
            "            io::println(am_ca.field(\"MSA\", 2).unwrap_or(\"\"));\n"
            "            io::println(am_ca.field(\"MSA\", 3).unwrap_or(\"\"));\n"
            "            io::println(hl7::parse(ce).map(|x| x.field(\"MSA\", 1).unwrap_or(\"\")).unwrap_or(\"\"));\n"
            "            io::println(hl7::parse(cr).map(|x| x.field(\"MSA\", 1).unwrap_or(\"\")).unwrap_or(\"\"));\n"
            "            io::println(hl7::parse(ar).map(|x| x.field(\"MSA\", 3).unwrap_or(\"\")).unwrap_or(\"\"));\n"
            "            io::println(hl7::parse(ae).map(|x| x.field(\"MSA\", 1).unwrap_or(\"\")).unwrap_or(\"\"));\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    // Structured adversarial HL7 inputs fail closed with Err.\n"
            "    io::println(hl7::parse(\"\").is_err());\n"
            "    io::println(hl7::parse(\"MSH|^~\\\\&\").is_err());\n"
            "    io::println(hl7::parse(\"PID|1||P1\").is_err());\n"
            "    io::println(hl7::parse(\"MSH ^~\\\\& A B C D 2026  ADT^A01 CTRL P 2.5\").is_err());\n"
            "    io::println(hl7::parse(\"MSH|^^^^|A|B|C|D|2026||ADT^A01|CTRL|P|2.5\").is_err());\n"
            "    io::println(hl7::parse(\"MSH|^~\\\\&|A|B|C|D|2026||ADT^A01||P|2.5\").is_err());\n"
            "}\n"
        )
        expected = (
            "true\n-2\n-2\n-3\n-4\n-4\n"
            "ADT^A01^ADT_A01\nD\n2.5.1\nCA\nCTRL-77\ncommit accept\nCE\nCR\nmissing consent\nAE\n"
            "true\ntrue\ntrue\ntrue\ntrue\ntrue\n"
        )
        self.assert_three_engines(src, expected)

    def test_fhir_deep_nested_modifier_extension_depths_1_to_7_three_engines(self) -> None:
        import json as _json

        def sal_lit(s: str) -> str:
            return s.replace("\\", "\\\\").replace('"', '\\"')

        depth_docs: list[str] = []
        for depth in range(1, 8):
            node: object = {"modifierExtension": [{"url": "http://example.org/ext"}]}
            # Wrap with alternating array and object containers to test depths 1..7 (including [[{modifierExtension}]]).
            for level in range(1, depth):
                if level % 2 == 1:
                    node = [node]
                else:
                    node = {"wrap": node}
            if depth == 2:
                # Explicitly cover nested-list [[{modifierExtension}]] shape too.
                node = [[{"modifierExtension": [{"url": "http://example.org/ext"}]}]]
            doc = {
                "resourceType": "Patient",
                "id": f"pat-d{depth}",
                "extension": node,
            }
            depth_docs.append(_json.dumps(doc))

        benign_deep = _json.dumps({
            "resourceType": "Patient",
            "id": "pat-benign",
            "name": [{"family": "Lee", "given": ["Min"], "text": "modifierExtension note"}],
            "extension": [{"wrap": [{"note": "harmless"}]}],
        })

        checks = "\n".join(
            f"    let d{idx + 1} = \"{sal_lit(raw)}\";\n"
            f"    io::println(fhir::has_modifier_extension(d{idx + 1}));\n"
            f"    io::println(fhir::parse_patient(d{idx + 1}).is_err());"
            for idx, raw in enumerate(depth_docs)
        )
        src = (
            "module demo.test_fhir_depth;\n"
            "import salus.fhir;\n"
            "fn main() {\n"
            f"{checks}\n"
            f"    let benign = \"{sal_lit(benign_deep)}\";\n"
            "    io::println(fhir::has_modifier_extension(benign));\n"
            "    io::println(fhir::parse_patient(benign).is_ok());\n"
            "}\n"
        )
        expected = ("true\ntrue\n" * 7) + "false\ntrue\n"
        self.assert_three_engines(src, expected)

    def test_hl7_charset_and_order_groups_three_engines(self) -> None:
        src = (
            "module demo.test_hl7_526;\n"
            "import salus.hl7;\n"
            "fn check_cs(raw: str) {\n"
            "    match hl7::parse(raw) {\n"
            "        Ok(m) => {\n"
            "            io::println(m.charset().is_none());\n"
            '            io::println(m.charset().unwrap_or("NONE"));\n'
            "            io::println(m.is_utf8_compatible_charset());\n"
            "        },\n"
            '        Err(e) => io::println(f"ERR|{e.code}"),\n'
            "    }\n"
            "}\n"
            "fn main() {\n"
            '    check_cs("MSH|^~\\\\&|A|B|C|D|2026||ORU^R01|C1|P|2.5");\n'
            '    check_cs("MSH|^~\\\\&|A|B|C|D|2026||ORU^R01|C2|P|2.5||||||UNICODE UTF-8~ASCII");\n'
            '    check_cs("MSH|^~\\\\&|A|B|C|D|2026||ORU^R01|C3|P|2.5||||||8859/1");\n'
            '    check_cs("MSH|^~\\\\&|A|B|C|D|2026||ORU^R01|C4|P|2.5||||||KS X 1001");\n'
            "\n"
            '    let raw_oru = "'
            "MSH|^~\\\\&|LAB|HOSP|HIS|HOSP|2026||ORU^R01|C5|P|2.5||||||UTF-8\\r"
            "PID|1||P1\\r"
            "OBX|0|ST|STRAY||ignored-in-group\\r"
            "OBR|1|PL1|FL1|PANEL_A\\r"
            "OBX|1|NM|GLU||95|mg/dL||||F\\r"
            "NTE|1||fasting\\r"
            "OBX|2|NM|NA||140|mmol/L||||F\\r"
            "ORC|RE|PL2\\r"
            "OBX|0|ST|INTERLEAVED||ignored-between-orc-and-obr\\r"
            "OBR|2|PL2|FL2|PANEL_B\\r"
            'OBX|1|ST|IMP||NORMAL||||F";\n'
            "    match hl7::parse(raw_oru) {\n"
            "        Ok(oru) => {\n"
            "            let groups = oru.order_groups();\n"
            "            let all_obs = oru.observations();\n"
            '            io::println(f"{groups.len()}|{all_obs.len()}");\n'
            '            io::println(f"{groups[0].universal_service_id}|{groups[0].observations.len()}|{groups[0].observations[0].value}|{groups[0].observations[0].notes[0]}");\n'
            '            io::println(f"{groups[1].placer_order_number}|{groups[1].observations.len()}|{groups[1].observations[0].value}");\n'
            "        },\n"
            '        Err(e) => io::println(f"ERR|{e.code}"),\n'
            "    }\n"
            "}\n"
        )
        expected = (
            "true\nNONE\ntrue\n"
            "false\nUNICODE UTF-8\ntrue\n"
            "false\n8859/1\nfalse\n"
            "false\nKS X 1001\nfalse\n"
            "2|5\n"
            "PANEL_A|2|95|fasting\n"
            "PL2|1|NORMAL\n"
        )
        self.assert_three_engines(src, expected)

    def test_hl7_dynamic_msh1_and_err_builder_three_engines(self) -> None:
        src = (
            "module demo.test_hl7_msh1_err;\n"
            "import salus.hl7;\n"
            "fn main() {\n"
            "    // Dynamic MSH-1 separators: '$' and '#' accepted with distinct MSH-2 and closing MSH-1\n"
            "    let raw_dollar = \"MSH$^~\\\\&$HIS$HOSP$RIS$PACS$20261214$$ORU^R01$CTRL-D$P$2.5.1\\rPID$1$$ID99\\rOBR$1$P1$F1$PNL\\rOBX$1$NM$HR$$88$bpm\\r\";\n"
            "    match hl7::parse(raw_dollar) {\n"
            "        Ok(m) => {\n"
            "            let fsep_s = m.field(\"MSH\", 1).unwrap_or(\"\");\n"
            "            let pid_s = m.patient_id().unwrap_or(\"\");\n"
            "            let v_s = m.order_groups()[0].observations[0].value;\n"
            "            io::println(f\"{fsep_s}|{m.control_id()}|{pid_s}|{v_s}\");\n"
            "            let ack_ok = hl7::build_ack_at(&m, \"AA\", \"ok\", \"RIS\", \"PACS\", \"20261214120000\");\n"
            "            io::println(ack_ok.is_ok());\n"
            "            let err_det = hl7::Hl7ErrDetail {\n"
            "                severity: \"E\",\n"
            "                error_code: \"207\",\n"
            "                location: \"PID^1^3\",\n"
            "                diagnostic: \"bad|id\",\n"
            "            };\n"
            "            match hl7::build_ack_with_err_at(&m, \"AE\", \"rejected\", \"RIS\", \"PACS\", \"20261214120001\", &err_det) {\n"
            "                Ok(eack) => {\n"
            "                    let em = hl7::parse(eack).unwrap_or(m);\n"
            "                    let f1 = em.field(\"MSA\", 1).unwrap_or(\"\");\n"
            "                    let f2 = em.field(\"ERR\", 2).unwrap_or(\"\");\n"
            "                    let f3 = em.field(\"ERR\", 3).unwrap_or(\"\");\n"
            "                    let f4 = em.field(\"ERR\", 4).unwrap_or(\"\");\n"
            "                    let f8 = em.field(\"ERR\", 8).unwrap_or(\"\");\n"
            "                    io::println(f\"{f1}|{f2}|{f3}|{f4}|{f8}\");\n"
            "                },\n"
            "                Err(e) => io::println(e.code),\n"
            "            }\n"
            "        },\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    // Non-default MSH-1 injection guard in build_ack_at & invalid MSH-1 cases\n"
            "    io::println(hl7::parse(\"MSH$^~\\\\&|A$B$C$D$2026$$ADT^A01$CTRL$P$2.5\").is_err());\n"
            "    io::println(hl7::parse(\"MSH#^~\\\\~#A#B#C#D#2026##ADT^A01#CTRL#P#2.5\").is_err());\n"
            "    match hl7::parse(\"MSH#^~\\\\&#HIS#H#RIS#P#20261214##ADT^A01#C1#P#2.5\\r\") {\n"
            "        Ok(mh) => {\n"
            "            io::println(hl7::build_ack_at(&mh, \"AA\", \"ok\", \"RIS#1\", \"P\", \"20261214120000\").is_err());\n"
            "        },\n"
            "        Err(_) => io::println(false),\n"
            "    }\n"
            "    // ERR severity helper and fail-closed guards\n"
            "    io::println(hl7::is_valid_err_severity(\"E\"));\n"
            "    io::println(hl7::is_valid_err_severity(\"F\"));\n"
            "    io::println(hl7::is_valid_err_severity(\"X\"));\n"
            "    match hl7::parse(\"MSH|^~\\\\&|HIS|H|RIS|P|20261214120000||ADT^A01|C2|P|2.5\\r\") {\n"
            "        Ok(stdm) => {\n"
            "            let bad_sev = hl7::Hl7ErrDetail { severity: \"Z\", error_code: \"207\", location: \"PID-3\", diagnostic: \"bad\" };\n"
            "            io::println(hl7::build_ack_with_err(&stdm, \"AE\", \"bad\", \"RIS\", \"P\", &bad_sev).is_err());\n"
            "            let bad_inj = hl7::Hl7ErrDetail { severity: \"E\", error_code: \"207|0\", location: \"PID-3\", diagnostic: \"bad\" };\n"
            "            io::println(hl7::build_ack_with_err(&stdm, \"AE\", \"bad\", \"RIS\", \"P\", &bad_inj).is_err());\n"
            "        },\n"
            "        Err(_) => io::println(false),\n"
            "    }\n"
            "}\n"
        )
        expected = (
            "$|CTRL-D|ID99|88\n"
            "true\n"
            "AE|PID^1^3|207|E|bad\\F\\id\n"
            "true\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\n"
        )
        self.assert_three_engines(src, expected)

    def test_fhir_unverified_and_write_outcome_three_engines(self) -> None:
        src = (
            "module demo.test_fhir_unverified;\n"
            "import salus.fhir;\n"
            "fn main() {\n"
            "    let p = fhir::FhirPatient { id: \"p1\", family: \"Kim\", given: \"Min\", birth_date: \"1990-01-01\", gender: \"male\" };\n"
            "    let gated = fhir::unverified::<fhir::FhirPatient>(p);\n"
            "    match gated.verify(fhir::validate_fhir_id(\"p1\"), \"id ok\") {\n"
            "        Ok(vp) => io::println(f\"{vp.id}:{vp.family}\"),\n"
            "        Err(e) => io::println(e.code),\n"
            "    }\n"
            "    let rejected_gate = fhir::unverified::<i32>(99);\n"
            "    match rejected_gate.verify(false, \"signature check failed\") {\n"
            "        Ok(n) => io::println(f\"unexpected:{n}\"),\n"
            "        Err(e) => io::println(f\"{e.code}:{e.detail}\"),\n"
            "    }\n"
            "    let o1 = fhir::classify_http_write(201, true, \"created\");\n"
            "    let o2 = fhir::classify_http_write(422, true, \"invalid-resource\");\n"
            "    let o3 = fhir::classify_http_write(503, true, \"unavailable\");\n"
            "    let o4 = fhir::classify_http_write(200, false, \"timeout\");\n"
            "    let fmt = |o: fhir::WriteOutcome| -> str {\n"
            "        match o {\n"
            "            fhir::WriteOutcome::Committed(d) => f\"C:{d}\",\n"
            "            fhir::WriteOutcome::Rejected(d) => f\"R:{d}\",\n"
            "            fhir::WriteOutcome::Uncertain(d) => f\"U:{d}\",\n"
            "        }\n"
            "    };\n"
            "    io::println(fmt(o1));\n"
            "    io::println(fmt(o2));\n"
            "    io::println(fmt(o3));\n"
            "    io::println(fmt(o4));\n"
            "}\n"
        )
        expected = (
            "p1:Kim\n"
            "E_FHIR_UNVERIFIED:signature check failed\n"
            "C:created\n"
            "R:invalid-resource\n"
            "U:unavailable\n"
            "U:timeout\n"
        )
        self.assert_three_engines(src, expected)

    def test_salus_workflow_12_state_fsm_three_engines(self) -> None:
        src = (
            "module demo.test_workflow_fsm;\n"
            "import salus.workflow;\n"
            "fn must_step(res: Result<workflow::GatewayJob, workflow::TransitionError>) -> workflow::GatewayJob {\n"
            "    match res {\n"
            "        Ok(j) => j,\n"
            "        Err(_) => workflow::GatewayJob {\n"
            "            job_id: \"ERR\", study_uid: \"\", patient_id: \"\",\n"
            "            order_version: -1, job_version: -1,\n"
            "            state: workflow::GatewayState::Unarchivable,\n"
            "            redecide_flagged: false, has_initiation_marker: false,\n"
            "        },\n"
            "    }\n"
            "}\n"
            "fn main() {\n"
            "    var codes_ok: i32 = 0;\n"
            "    var i: i32 = 0;\n"
            "    while i < 12 {\n"
            "        match workflow::gateway_state_from_code(i) {\n"
            "            Some(s) => {\n"
            "                if workflow::gateway_state_code(s) == i {\n"
            "                    codes_ok += 1;\n"
            "                }\n"
            "            },\n"
            "            None => {},\n"
            "        }\n"
            "        i += 1;\n"
            "    }\n"
            "    io::println(codes_ok);\n"
            "    match workflow::gateway_state_from_code(10) {\n"
            "        Some(s10) => io::println(workflow::gateway_state_name(s10)),\n"
            "        None => io::println(\"NONE\"),\n"
            "    }\n"
            "    io::println(workflow::is_gateway_terminal(workflow::GatewayState::Withdrawn));\n"
            "    io::println(workflow::is_gateway_terminal(workflow::GatewayState::Unarchivable));\n"
            "    io::println(workflow::is_gateway_terminal(workflow::GatewayState::Registered));\n"
            "    io::println(workflow::gateway_can_transition(\n"
            "        workflow::GatewayState::PendingReceipt,\n"
            "        workflow::GatewayEvent::WorkerProcess,\n"
            "        workflow::GatewayState::Linked));\n"
            "    io::println(workflow::gateway_can_transition(\n"
            "        workflow::GatewayState::Withdrawn,\n"
            "        workflow::GatewayEvent::WorkerProcess,\n"
            "        workflow::GatewayState::Linked));\n"
            "    let j0 = workflow::GatewayJob {\n"
            "        job_id: \"J-100\",\n"
            "        study_uid: \"1.2.3\",\n"
            "        patient_id: \"PAT-1\",\n"
            "        order_version: 1,\n"
            "        job_version: 0,\n"
            "        state: workflow::GatewayState::PendingReceipt,\n"
            "        redecide_flagged: false,\n"
            "        has_initiation_marker: false,\n"
            "    };\n"
            "    let j1 = must_step(workflow::gateway_step(j0, workflow::GatewayEvent::WorkerProcess, workflow::GatewayState::Linked));\n"
            "    let j2 = must_step(workflow::gateway_step(j1, workflow::GatewayEvent::WorkerProcess, workflow::GatewayState::Archiving));\n"
            "    let j2_vb = must_step(workflow::gateway_step(j2, workflow::GatewayEvent::VersionBump, workflow::GatewayState::Archiving));\n"
            "    io::println(j2_vb.redecide_flagged);\n"
            "    io::println(j2_vb.has_initiation_marker);\n"
            "    match workflow::gateway_step(j2_vb, workflow::GatewayEvent::ResultSuccess, workflow::GatewayState::PendingRegistration) {\n"
            "        Ok(_) => io::println(\"UNEXPECTED\"),\n"
            "        Err(e) => io::println(e.reason),\n"
            "    }\n"
            "    let j2_vb2 = workflow::GatewayJob {\n"
            "        job_id: \"J-100\", study_uid: \"1.2.3\", patient_id: \"PAT-1\",\n"
            "        order_version: 1, job_version: 2, state: workflow::GatewayState::Archiving,\n"
            "        redecide_flagged: true, has_initiation_marker: true,\n"
            "    };\n"
            "    let j_re = must_step(workflow::gateway_step(j2_vb2, workflow::GatewayEvent::ResultSuccess, workflow::GatewayState::PendingReceipt));\n"
            "    io::println(j_re.redecide_flagged);\n"
            "    let j3 = must_step(workflow::gateway_step(\n"
            "        must_step(workflow::gateway_step(\n"
            "            must_step(workflow::gateway_step(j_re, workflow::GatewayEvent::WorkerProcess, workflow::GatewayState::Linked)),\n"
            "            workflow::GatewayEvent::WorkerProcess, workflow::GatewayState::Archiving)),\n"
            "        workflow::GatewayEvent::ResultSuccess, workflow::GatewayState::PendingRegistration));\n"
            "    let j4 = must_step(workflow::gateway_step(j3, workflow::GatewayEvent::WorkerProcess, workflow::GatewayState::Sending));\n"
            "    let j4_rb = must_step(workflow::gateway_step(j4, workflow::GatewayEvent::WorkerStartup, workflow::GatewayState::PendingRegistration));\n"
            "    io::println(j4_rb.job_version);\n"
            "    let j5 = must_step(workflow::gateway_step(\n"
            "        must_step(workflow::gateway_step(j4_rb, workflow::GatewayEvent::WorkerProcess, workflow::GatewayState::Sending)),\n"
            "        workflow::GatewayEvent::ResultSuccess, workflow::GatewayState::Registered));\n"
            "    match workflow::gateway_step(j5, workflow::GatewayEvent::RetryLimitExceeded, workflow::GatewayState::DeadLetterQueue) {\n"
            "        Ok(_) => io::println(\"UNEXPECTED\"),\n"
            "        Err(e) => io::println(e.reason),\n"
            "    }\n"
            "    let j5_chk = must_step(workflow::gateway_step(\n"
            "        workflow::GatewayJob {\n"
            "            job_id: \"J-100\", study_uid: \"1.2.3\", patient_id: \"PAT-1\",\n"
            "            order_version: 1, job_version: 9, state: workflow::GatewayState::Sending,\n"
            "            redecide_flagged: false, has_initiation_marker: true,\n"
            "        },\n"
            "        workflow::GatewayEvent::ResultSuccess, workflow::GatewayState::Registered));\n"
            "    io::println(workflow::gateway_state_name(j5_chk.state));\n"
            "    let pa = workflow::GatewayJob {\n"
            "        job_id: \"J-101\", study_uid: \"1.2.4\", patient_id: \"PAT-2\",\n"
            "        order_version: 1, job_version: 0, state: workflow::GatewayState::PendingAudit,\n"
            "        redecide_flagged: false, has_initiation_marker: false,\n"
            "    };\n"
            "    let rec = must_step(workflow::gateway_step(pa, workflow::GatewayEvent::AuditRecovery, workflow::GatewayState::PendingReceipt));\n"
            "    io::println(workflow::gateway_state_name(rec.state));\n"
            "    let j_closed = must_step(workflow::gateway_step(\n"
            "        workflow::GatewayJob {\n"
            "            job_id: \"J-100\", study_uid: \"1.2.3\", patient_id: \"PAT-1\",\n"
            "            order_version: 1, job_version: 7, state: workflow::GatewayState::Registered,\n"
            "            redecide_flagged: false, has_initiation_marker: true,\n"
            "        },\n"
            "        workflow::GatewayEvent::CorrectionClosed, workflow::GatewayState::Registered));\n"
            "    io::println(j_closed.job_version);\n"
            "}\n"
        )
        expected = (
            "12\n"
            "DeadLetterQueue\n"
            "true\n"
            "true\n"
            "false\n"
            "true\n"
            "false\n"
            "true\n"
            "true\n"
            "redecide flag requires routing to PendingReceipt\n"
            "false\n"
            "8\n"
            "disallowed gateway state transition\n"
            "Registered\n"
            "PendingReceipt\n"
            "7\n"
        )
        self.assert_three_engines(src, expected)


if __name__ == "__main__":
    unittest.main()
