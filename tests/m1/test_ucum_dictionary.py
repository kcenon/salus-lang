"""독립 오라클 없이 UCUM 사전 생성기의 데이터 계약을 시험한다."""

from contextlib import redirect_stderr, redirect_stdout
from hashlib import sha256
from importlib.util import module_from_spec, spec_from_file_location
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "review/m1-units/generate_dictionary.py"
spec = spec_from_file_location("salus_ucum_dictionary", SCRIPT)
generator = module_from_spec(spec)
sys.modules[spec.name] = generator
spec.loader.exec_module(generator)

# 이 문서는 직접 조립한 픽스처다. 일부 배율·스케일을 실제 UCUM과 달리해
# 생성기가 오라클 상수 또는 하드코딩한 완성 표를 반환하면 검출한다.
SYNTHETIC = b'''<root xmlns="http://unitsofmeasure.org/ucum-essence" version="2.2" revision-date="2024-06-17">
  <prefix Code="u"><value value="1e-4"/></prefix>
  <prefix Code="k"><value value="1e2"/></prefix>
  <prefix Code="m"><value value="1e-2"/></prefix>
  <prefix Code="c"><value value="1e-1"/></prefix>
  <prefix Code="d"><value value="1e-1"/></prefix>
  <prefix Code="h"><value value="1e2"/></prefix>
  <base-unit Code="g" dim="M"/>
  <base-unit Code="s" dim="T"/>
  <base-unit Code="m" dim="L"/>
  <base-unit Code="K" dim="C"/>
  <unit Code="10*"><value Unit="1" value="10"/></unit>
  <unit Code="%"><value Unit="10*-1" value="1"/></unit>
  <unit Code="min"><value Unit="s" value="3"/></unit>
  <unit Code="h"><value Unit="min" value="7"/></unit>
  <unit Code="d"><value Unit="h" value="2"/></unit>
  <unit Code="u"><value Unit="g" value="17"/></unit>
  <unit Code="l" isMetric="yes"><value Unit="dm3" value="1"/></unit>
  <unit Code="L" isMetric="yes"><value Unit="l" value="2"/></unit>
  <unit Code="[degR]"><value Unit="K/7" value="3"/></unit>
  <unit Code="Cel" isSpecial="yes"><value><function name="Cel" value="1" Unit="K"/></value></unit>
  <unit Code="[degF]" isSpecial="yes"><value><function name="degF" value="3" Unit="K/7"/></value></unit>
</root>'''

MASS = [1, 0, 0, 0]
TIME = [0, 1, 0, 0]
LENGTH = [0, 0, 1, 0]
VOLUME = [0, 0, 3, 0]
TEMPERATURE = [0, 0, 0, 1]
DIMENSIONLESS = [0, 0, 0, 0]


class Dictionary(unittest.TestCase):
    def invoke(self, data, *, synthetic=False):
        with tempfile.TemporaryDirectory() as scratch:
            source = Path(scratch) / "input.xml"
            source.write_bytes(data)
            output, errors = io.StringIO(), io.StringIO()
            digest = sha256(data).hexdigest() if synthetic else generator.SOURCE_SHA256
            with patch.object(generator, "SOURCE_SHA256", digest), redirect_stdout(output), redirect_stderr(errors):
                status = generator.main([str(source)])
            self.assertEqual(source.read_bytes(), data)
            return status, output.getvalue(), errors.getvalue()

    def table(self):
        status, data, errors = self.invoke(SYNTHETIC, synthetic=True)
        self.assertEqual((status, errors), (0, ""))
        return json.loads(data)

    def test_all_selected_spelling_dimensions_and_exact_scales(self):
        payload = self.table()
        self.assertEqual(payload["dimension_order"], ["mass", "time", "length", "temperature"])
        self.assertEqual(payload["base_units"], ["g", "s", "m", "K"])
        expected = {
            "1": (DIMENSIONLESS, [1, 1]), "%": (DIMENSIONLESS, [1, 10]),
            "g": (MASS, [1, 1]), "ug": (MASS, [1, 10000]), "mg": (MASS, [1, 100]),
            "kg": (MASS, [100, 1]), "s": (TIME, [1, 1]), "ms": (TIME, [1, 100]),
            "min": (TIME, [3, 1]), "h": (TIME, [21, 1]),
            "m": (LENGTH, [1, 1]), "mm": (LENGTH, [1, 100]), "cm": (LENGTH, [1, 10]),
            "L": (VOLUME, [1, 500]), "mL": (VOLUME, [1, 50000]),
            "K": (TEMPERATURE, [1, 1]), "[degR]": (TEMPERATURE, [3, 7]),
            "Cel": (TEMPERATURE, [1, 1]), "[degF]": (TEMPERATURE, [3, 7]),
        }
        records = payload["units"]
        self.assertCountEqual([record["code"] for record in records], expected.keys())
        for record in records:
            with self.subTest(code=record["code"]):
                self.assertEqual((record["dimension"], record["transform"]["scale"]), expected[record["code"]])

    def test_temperature_offsets_are_inverse_to_the_named_scales(self):
        units = {row["code"]: row["transform"] for row in self.table()["units"]}
        self.assertEqual(units["K"], {"kind": "linear", "scale": [1, 1]})
        self.assertEqual(units["[degR]"], {"kind": "linear", "scale": [3, 7]})
        self.assertEqual(units["Cel"], {"kind": "affine", "scale": [1, 1], "offset": [5463, 20]})
        self.assertEqual(units["[degF]"], {"kind": "affine", "scale": [3, 7], "offset": [137901, 700]})

    def test_stable_output_contains_source_provenance(self):
        rendered = self.invoke(SYNTHETIC, synthetic=True)
        self.assertEqual(rendered, self.invoke(SYNTHETIC, synthetic=True))
        payload = json.loads(rendered[1])
        self.assertEqual(payload["schema_version"], 1)
        self.assertEqual(payload["source"]["sha256"], sha256(SYNTHETIC).hexdigest())
        self.assertEqual(payload["source"]["version"], "2.2")
        self.assertEqual(payload["source"]["revision_date"], "2024-06-17")
        self.assertTrue(payload["source"]["license"].endswith("/LICENSE.md"))
        self.assertNotIn("<root", rendered[1])

    def test_changed_source_is_rejected_before_parsing(self):
        status, out, err = self.invoke(b"not XML")
        self.assertEqual((status, out), (2, ""))
        self.assertIn("SHA-256", err)

    def test_matched_bytes_still_require_expected_source_version(self):
        status, out, err = self.invoke(SYNTHETIC.replace(b'version="2.2"', b'version="9.9"'), synthetic=True)
        self.assertEqual((status, out), (2, ""))
        self.assertIn("version", err)

    def test_missing_selected_dependency_reports_without_partial_json(self):
        data = SYNTHETIC.replace(b'Code="min"', b'Code="other"')
        status, out, err = self.invoke(data, synthetic=True)
        self.assertEqual((status, out), (2, ""))
        self.assertIn("min", err)


if __name__ == "__main__":
    unittest.main()
