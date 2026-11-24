"""M2 A01 계약을 공개 명령을 통해 독립적으로 검사한다."""
import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "review/m2-equivalence/compare.py"
SAMPLES = TOOL.parent / "examples"


def invoke(*paths):
    return subprocess.run([sys.executable, "-B", str(TOOL), *map(str, paths)],
                          text=True, capture_output=True, timeout=10)


class A01Equivalence(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.addCleanup(self.scratch.cleanup)
        self.work = Path(self.scratch.name)
        self.base = json.loads((SAMPLES / "reference.json").read_text(encoding="utf-8"))

    def report(self, left, right, status, differences=()):
        code = {"equivalent": 0, "different": 1, "incomparable": 2}[status]
        result = invoke(left, right)
        self.assertEqual(result.returncode, code, (result.stdout, result.stderr))
        data = json.loads(result.stdout)
        self.assertEqual(data["status"], status, data)
        if status == "incomparable":
            self.assertRegex(data["reason"], r"^[a-z][a-z0-9_-]*$")
        else:
            self.assertEqual(data["differences"], list(differences))
        for secret in ("SYNTH", "PRIVATE-SENTINEL", str(self.work)):
            self.assertNotIn(secret, result.stdout + result.stderr)
        return data

    def pair(self, left, right, status, differences=()):
        paths = []
        for name, observation in (("left", left), ("right", right)):
            path = self.work / (name + ".json")
            path.write_text(json.dumps(observation), encoding="utf-8")
            paths.append(path)
        return self.report(*paths, status, differences)

    def test_published_captures_match_in_both_directions(self):
        left, right = (SAMPLES / name for name in ("reference.json", "candidate.json"))
        self.report(left, right, "equivalent")
        self.report(right, left, "equivalent")

    def test_all_changed_sections_in_fixed_order(self):
        other = copy.deepcopy(self.base)
        other["acks"][0]["MSA-1"] = "AE"
        other["patients"]["case-a"]["identifier"][0]["value"] = "PRIVATE-SENTINEL"
        other["audit"][0]["body"]["outcome"] = "PRIVATE-SENTINEL"
        for a, b in ((self.base, other), (other, self.base)):
            self.pair(a, b, "different", ["acks", "patients", "audit"])

    def test_ack_echo_extra_fields_and_message_order(self):
        left = copy.deepcopy(self.base)
        left["acks"].append(dict(left["acks"][0], **{"MSH-10": "ACK-20", "MSA-2": "IN-02"}))
        for key, value in (("MSA-2", "OTHER"), ("MSH-11", "D"), ("ERR", "101")):
            with self.subTest(key=key):
                right = copy.deepcopy(left)
                right["acks"][0][key] = value
                self.pair(left, right, "different", ["acks"])
        right = copy.deepcopy(left)
        right["acks"].reverse()
        self.pair(left, right, "different", ["acks"])

    def test_ack_generated_id_reuse_is_observable(self):
        left = copy.deepcopy(self.base)
        left["acks"] *= 2
        right = copy.deepcopy(self.base)
        right["acks"] = [dict(right["acks"][0], **{"MSH-10": "other"}) for _ in range(2)]
        self.pair(left, right, "equivalent")
        right["acks"][1]["MSH-10"] = "third"
        self.pair(left, right, "different", ["acks"])

    # 서버가 생성한 것으로 허용한 필드만 비교에서 정규화한다. 다른 환자 정보까지 제거하면 의미 있는 차이를 놓친다.
    def test_only_listed_patient_fields_are_normalized(self):
        left = copy.deepcopy(self.base)
        patient = left["patients"]["case-a"]
        patient["birthDate"] = "1999-01-01"
        patient["meta"]["security"] = [{"code": "R"}]
        patient["extension"] = [{"url": "urn:test", "valueString": "p-71"}]
        for path, value in ((("birthDate",), "1999-02-01"), (("meta", "security"), []),
                            (("meta", "tag"), []), (("extension",), [])):
            with self.subTest(path=path):
                right = copy.deepcopy(left)
                parent = right["patients"]["case-a"]
                for key in path[:-1]:
                    parent = parent[key]
                parent[path[-1]] = value
                self.pair(left, right, "different", ["patients"])
        for field in ("versionId", "lastUpdated"):
            right = copy.deepcopy(left)
            del right["patients"]["case-a"]["meta"][field]
            self.pair(left, right, "different", ["patients"])

    def test_references_resolve_to_the_same_fixture_patient(self):
        left, right = [copy.deepcopy(self.base) for _ in range(2)]
        for obs, new_id in ((left, "p-81"), (right, "p-96")):
            obs["patients"]["case-b"] = {"resourceType": "Patient", "id": new_id}
            obs["patients"]["case-a"]["link"] = [{"other": {"reference": "Patient/" + new_id},
                                                   "type": "seealso"}]
        self.pair(left, right, "equivalent")
        right["patients"]["case-a"]["link"][0]["other"]["reference"] = "Patient/p-71"
        right["audit"][0]["body"]["subject"]["reference"] = "Patient/p-96"
        self.pair(left, right, "different", ["patients", "audit"])

    def test_plain_strings_and_other_references_stay_literal(self):
        left = copy.deepcopy(self.base)
        left["audit"][0]["body"]["display"] = "Patient/p-71"
        for key, value in (("display", "case-a"), ("subject", {"reference": "case-a"}),
                           ("subject", {"reference": "Organization/p-71"})):
            right = copy.deepcopy(left)
            right["audit"][0]["body"][key] = value
            self.pair(left, right, "different", ["audit"])

    def test_reused_raw_ids_still_identify_the_correct_fixture_patient(self):
        left, right = [copy.deepcopy(self.base) for _ in range(2)]
        for capture, first_id, second_id in ((left, "id-1", "id-2"), (right, "id-2", "id-1")):
            capture["patients"]["case-a"]["id"] = first_id
            capture["patients"]["case-b"] = {"resourceType": "Patient", "id": second_id}
            capture["audit"][0]["body"]["subject"]["reference"] = "Patient/" + first_id
        self.pair(left, right, "equivalent")
        right["audit"][0]["body"]["subject"]["reference"] = "Patient/id-1"
        self.pair(left, right, "different", ["audit"])

    def test_invalid_local_references_or_duplicate_resource_ids(self):
        for ref in ("Patient/unknown", "Patient/p-71/_history/1", "Patient/"):
            data = copy.deepcopy(self.base)
            data["audit"][0]["body"]["subject"]["reference"] = ref
            self.pair(data, data, "incomparable")
        data = copy.deepcopy(self.base)
        data["patients"]["case-b"] = copy.deepcopy(data["patients"]["case-a"])
        self.pair(data, data, "incomparable")

    def test_retries_keep_unique_record_count_and_first_delivery_order(self):
        left = copy.deepcopy(self.base)
        first = left["audit"][0]
        second = copy.deepcopy(first)
        second["record_id"] = "second"
        second["body"]["event"] = "ack-sent"
        left["audit"] = [first, second, first]
        right = copy.deepcopy(left)
        right["audit"] = right["audit"][:2]
        self.pair(left, right, "equivalent")
        right["audit"].reverse()
        self.pair(left, right, "different", ["audit"])
        extra = copy.deepcopy(self.base)
        extra["audit"].append(dict(extra["audit"][0], record_id="second"))
        self.pair(self.base, extra, "different", ["audit"])

    # 같은 제어 ID의 내용이 충돌하면 관측 자체가 비교 불가능하다. 양쪽 자료에 같은 충돌을 넣어도 통과해서는 안 된다.
    def test_conflicting_retries_are_incomparable_even_to_themselves(self):
        for field, value in (("recorded_at", "2026-11-18T08:01:00Z"), ("body", {"count": 1})):
            data = copy.deepcopy(self.base)
            record = data["audit"][0]
            record["body"] = {"count": True}
            data["audit"].append(dict(record, **{field: value}))
            self.pair(data, data, "incomparable")

    def test_completion_queues_and_in_flight_counts_are_required(self):
        for parent, field, val in ((None, "input_closed", False), (None, "in_flight", 1),
                                   (None, "in_flight", False), (None, "in_flight", 0.0),
                                   ("pending", "work", 2), ("pending", "fhir", False),
                                   ("pending", "audit", 1), ("pending", "unknown", 0)):
            data = copy.deepcopy(self.base)
            where = data["boundary"] if parent is None else data["boundary"][parent]
            where[field] = val
            self.pair(data, data, "incomparable")
        data = copy.deepcopy(self.base)
        del data["boundary"]["pending"]["audit"]
        self.pair(data, data, "incomparable")

    def test_scenario_and_exact_ordered_inputs_must_match(self):
        for field, value in (("scenario", "other"), ("inputs", ["other input"])):
            right = copy.deepcopy(self.base)
            right[field] = value
            self.pair(self.base, right, "incomparable")
        left = copy.deepcopy(self.base)
        left["inputs"] = ["one", "two"]
        self.pair(left, dict(left, inputs=["two", "one"]), "incomparable")
        msg = self.base["inputs"][0].replace("\r", "\n")
        self.pair(self.base, dict(self.base, inputs=[msg]), "incomparable")

    def test_generated_fields_and_capture_shape_are_validated(self):
        for path, value in ((("format",), "v2"), (("inputs",), []), (("inputs",), [""]), (("scenario",), ""),
                            (("acks", 0, "MSH-7"), "2026-02-30T12:00:00Z"),
                            (("acks", 0, "MSH-10"), ""), (("acks", 0, "MSA-1"), "???"),
                            (("patients", "case-a", "id"), "bad/id"),
                            (("patients", "case-a", "resourceType"), "Other"),
                            (("patients", "case-a", "meta", "lastUpdated"), "now"),
                            (("patients", "case-a", "meta", "versionId"), ""),
                            (("audit", 0, "body"), []), (("audit", 0, "recorded_at"), "now"),
                            (("unknown",), True), (("audit", 0, "unknown"), None)):
            with self.subTest(path=path):
                data = copy.deepcopy(self.base)
                parent = data
                for key in path[:-1]:
                    parent = parent[key]
                parent[path[-1]] = value
                self.pair(data, data, "incomparable")

    def test_json_numbers_are_exact_and_boolean_is_distinct(self):
        data = copy.deepcopy(self.base)
        data["patients"]["case-a"]["extension"] = [{"valueDecimal": "NUMBER"}]
        source = json.dumps(data)
        left, right = self.work / "a", self.work / "b"
        for x, y, status in (("1", "1.0", "equivalent"), ("true", "1", "different"),
                             ("1.000000000000000000000000000001",
                              "1.000000000000000000000000000002", "different")):
            left.write_text(source.replace('"NUMBER"', x), encoding="utf-8")
            right.write_text(source.replace('"NUMBER"', y), encoding="utf-8")
            self.report(left, right, status, ["patients"] if status == "different" else [])

    def test_root_and_nested_payload_extensions_share_reference_rules(self):
        left, right = [json.loads((SAMPLES / n).read_text(encoding="utf-8"))
                       for n in ("reference.json", "candidate.json")]
        for capture in (left, right):
            resource = capture["patients"]["case-a"]
            resource["reference"] = "Patient/" + resource["id"]
            resource["meta"]["reference"] = resource["reference"]
        self.pair(left, right, "equivalent")
        right["patients"]["case-a"]["meta"]["reference"] = "Patient/unknown"
        self.pair(left, right, "incomparable")

    def test_invalid_json_and_missing_files_have_stable_exit_codes(self):
        valid = SAMPLES / "reference.json"
        path = self.work / "input"
        raw = valid.read_bytes()
        for invalid in (b"{", b"\xff", raw.replace(b'"active": true', b'"active": true, "active": false'),
                        raw.replace(b'"active": true', b'"active": NaN'),
                        raw.replace(b'"active": true', b'"active": 1e99999999999999999999')):
            path.write_bytes(invalid)
            self.report(valid, path, "incomparable")
        self.report(valid, self.work / "missing", "incomparable")
        self.assertEqual(invoke().returncode, 2)


if __name__ == "__main__":
    unittest.main()
