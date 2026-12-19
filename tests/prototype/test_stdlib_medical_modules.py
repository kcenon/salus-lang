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
            "    let obs = fhir::FhirObservation { id: \"o1\", status: \"final\", loinc_code: \"8867-4\", display: \"HR\", value_num: 72.0, unit: \"/min\", subject_ref: \"Patient/p1\" };\n"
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
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            shim_obj = td_path / "pacs_bridge_shim.o"
            compile_shim = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(compile_shim.returncode, 0, compile_shim.stderr)

            dcm_path = td_path / "raii_out.dcm"
            src = td_path / "dicom_raii.sal"
            src.write_text(
                "module demo.dicom_raii;\n"
                "import salus.dicom;\n"
                "import salus.env;\n"
                "export fn main() -> i32 {\n"
                "    let out_path = env::arg(0);\n"
                "    match dicom::open_new() {\n"
                "        Ok(ds) => {\n"
                "            var d = ds;\n"
                "            if d.set(dicom::tag_patient_id(), \"LO\", \"SYN-PAT-99\").is_err() { return 10; }\n"
                "            if d.set(dicom::tag_modality(), \"CS\", \"CT\").is_err() { return 11; }\n"
                "            if d.set(\"00280301\", \"CS\", \"NO\").is_err() { return 11; }\n"
                "            if d.get(dicom::tag_patient_id()).unwrap_or(\"\") != \"SYN-PAT-99\" { return 12; }\n"
                "            if d.write(out_path).is_err() { return 13; }\n"
                "        },\n"
                "        Err(_) => return 14,\n"
                "    }\n"
                "    match dicom::open_part10(out_path) {\n"
                "        Ok(ds2) => {\n"
                "            var d2 = ds2;\n"
                "            if d2.get(dicom::tag_modality()).unwrap_or(\"\") != \"CT\" { return 15; }\n"
                "            if d2.deidentify().is_err() { return 16; }\n"
                "            if d2.get(dicom::tag_patient_id()).unwrap_or(\"\") == \"SYN-PAT-99\" { return 17; }\n"
                "        },\n"
                "        Err(_) => return 18,\n"
                "    }\n"
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )
            exe = td_path / "dicom_raii"
            build = subprocess.run(
                [str(SALUS), "build", "--link-arg", str(shim_obj), "-o", str(exe), str(src)],
                cwd=td_path,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe), str(dcm_path)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, f"exit={run.returncode} stderr={run.stderr}")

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


if __name__ == "__main__":
    unittest.main()
