"""고정 HL7 THO CodeSystem에서 M1이 사용하는 코드의 로컬 JSON 사전을 생성한다."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys


RELEASE = "7.5.0"
ORIGINAL = f"https://terminology.hl7.org/{RELEASE}/en"
CANONICAL = "http://terminology.hl7.org/CodeSystem"
VERSION = "3.0.0"  # 선택한 각 CodeSystem 자체의 판이다.
SOURCE_SHA256 = {
    "0003": "304862c22756ae088c83ff298b00ed4e488b74f18ec5adc87df3c0ada26183eb",
    "0008": "e31153c778e850c049c469b208dd4969ed1fde03bf4e1e4c2d43c5f193e0cd29",
    "0076": "1cae5c829cfc3a6e4d8fc02bd6bc7eba6b9ffaf712c5f426f844482cedb69699",
    "0104": "865b96f57f6924f8e56c879a4db72918d190b68d19f53dbc70ae02b9bdaf5696",
    "0119": "ebf85991fd1cf7e30dc5cb5facbee352132746c1c28f61cc88c67e1f71907f86",
    "0155": "84ca0d84cb7ed176bd66bf140f73bb5bdc015da5696d985d240bb478e5f2ef43",
    "0211": "c3eba1902575007f0a375290f495742b04eaf31c2d284b5e16e99193eb13953f",
    "0354": "5d3b2ebc200acc341d15c7a7b2a3126bf4f86af530defbab9225191c08bf35a2",
    "0357": "08bb45e95d8f6cc70c180b704ac0d2ef812d2ac00ab1eb0d6f44b96e9b577700",
}
SELECTION = {
    "0003": ("A01", "A08", "A40", "O01", "O23"),  # MSH-9.2 trigger event
    "0008": ("AA", "AE", "AR", "CA", "CE", "CR"),  # MSA-1 acknowledgment
    "0076": ("ACK", "ADT", "OMI", "ORM"),  # MSH-9.1 message type
    "0104": ("2.3.1", "2.4", "2.5.1"),  # MSH-12 wire version
    "0119": ("CA", "DC", "NW", "XO"),  # ORC-1 order control
    "0155": ("AL", "ER", "NE", "SU"),  # MSH-15/16 acknowledgment conditions
    "0211": ("ASCII", "KS X 1001", "UNICODE UTF-8"),  # MSH-18 character sets
    "0354": ("ACK", "ADT_A01", "ADT_A39", "OMI_O23", "ORM_O01"),  # MSH-9.3 structure
    "0357": ("101",),  # ERR-3 error code
}
PROPERTIES = {
    "status": ("status", "valueCode"),
    "v2-concComment": ("comment", "valueString"),
    "v2-concCommentAsPub": ("published_comment", "valueString"),
}


def concept_record(concept):
    record = {"code": concept["code"], "display": concept["display"]}
    for prop in concept.get("property", []):
        field = PROPERTIES.get(prop["code"])
        if field is None:
            continue
        key, value_type = field
        if key in record:
            raise ValueError(f"duplicate property {key} on {concept['code']}")
        record[key] = prop[value_type]
    if "status" not in record:
        raise ValueError(f"missing status on {concept['code']}")
    return record


def table_record(directory, number, selected):
    code_system = f"v2-{number}"
    filename = f"CodeSystem-{code_system}.json"
    data = (directory / filename).read_bytes()
    digest = sha256(data).hexdigest()
    if digest != SOURCE_SHA256[number]:
        raise ValueError(f"{filename}: SHA-256 does not match THO {RELEASE} English release")
    resource = json.loads(data)
    canonical = f"{CANONICAL}/{code_system}"
    if (resource["resourceType"], resource["id"], resource["url"], resource["version"]) != (
        "CodeSystem", code_system, canonical, VERSION
    ):
        raise ValueError(f"{filename}: unexpected CodeSystem identity or version")
    if resource.get("language") != "en" or resource["caseSensitive"] is not True or resource["content"] != "complete":
        raise ValueError(f"{filename}: expected the complete case-sensitive English CodeSystem")

    concepts = {}
    for concept in resource["concept"]:
        code = concept["code"]
        if code in concepts:
            raise ValueError(f"{filename}: duplicate concept {code}")
        concepts[code] = concept
    missing = [code for code in selected if code not in concepts]
    if missing:
        raise ValueError(f"{filename}: missing selected codes {', '.join(missing)}")
    return {
        "source": {
            "canonical": canonical,
            "version": VERSION,
            "download": f"{ORIGINAL}/{filename}",
            "sha256": digest,
        },
        "concepts": [concept_record(concepts[code]) for code in selected],
    }


# The reviewed selection is the output boundary. A pinned CodeSystem may contain
# more concepts, but it must not silently enlarge the supported vocabulary.
def generate(directory):
    return {
        "kind": "salus_m1_derived_vocabulary",
        "schema_version": 1,
        "terminology_release": RELEASE,
        "language": "en",
        "license": f"{ORIGINAL}/license.html",
        "tables": {number: table_record(directory, number, selected) for number, selected in SELECTION.items()},
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="directory of unaltered pinned CodeSystem JSON files")
    args = parser.parse_args(argv)
    try:
        rendered = json.dumps(generate(args.directory), indent=2)
    except (OSError, ValueError, KeyError) as error:
        print(f"HL7 dictionary: {error}", file=sys.stderr)
        return 2
    print(rendered)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
