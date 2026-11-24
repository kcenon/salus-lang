"""고정 PS3.6 DocBook의 네 요소 레지스트리에서 로컬 JSON 사전을 생성한다."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import sys
from xml.etree import ElementTree


EDITION = "2026d"
SOURCE_SHA256 = "fa9f0f8d67eba692dcf95cfeae0a8f4e071beeb7844215a860bc4b9d5dfaad25"
SOURCE_URL = f"https://dicom.nema.org/medical/dicom/{EDITION}/source/docbook/part06/part06.xml"
RIGHTS_URL = "https://dicom.nema.org/dicom/geninfo/procedures.pdf"
DOCBOOK = "{http://docbook.org/ns/docbook}"
XML_ID = "{http://www.w3.org/XML/1998/namespace}id"
TABLES = {"data_elements": "6-1", "file_meta": "7-1", "directory": "8-1", "rtp": "9-1"}
HEADERS = ("Tag", "Name", "Keyword", "VR", "VM", "")
TAG = re.compile(r"\(([0-9A-Fx]{4}),([0-9A-Fx]{4})\)")
VM = re.compile(r"([1-9][0-9]*)(?:-([1-9][0-9]*|[1-9][0-9]*n|n))?")
RETIRED = re.compile(r"RET(?: \(([0-9]{4}[a-z]?)\))?(?: - (See Note))?")


def text(element):
    # 출판용 줄바꿈 위치(U+200B)와 XML의 들여쓰기를 식별자의 일부로 삼지 않는다.
    return " ".join("".join(element.itertext()).replace("\u200b", "").split())


def representations(cell):
    if not cell:
        return {"kind": "unspecified"}
    if cell == "See Note":
        return {"kind": "see_note"}
    values = cell.split(" or ")
    if any(re.fullmatch(r"[A-Z]{2}", value) is None for value in values):
        raise ValueError(f"unsupported VR {cell!r}")
    return {"kind": "listed", "values": values}


def multiplicities(cell):
    if not cell:
        return None
    ranges = []
    for alternative in cell.split(" or "):
        match = VM.fullmatch(alternative)
        if match is None:
            raise ValueError(f"unsupported VM {cell!r}")
        lower = int(match[1])
        upper, multiple = lower, 1
        if match[2] is not None:
            if match[2].endswith("n"):
                upper = None
                multiple = int(match[2][:-1] or "1")
            else:
                upper = int(match[2])
                if upper < lower:
                    raise ValueError(f"reversed VM range {alternative!r}")
        ranges.append({"min": lower, "max": upper, "multiple": multiple})
    return ranges


def registration_status(cell):
    result = {"retired": False, "last_edition": None, "profile": None, "note": False}
    retired = RETIRED.fullmatch(cell)
    if retired:
        result.update(retired=True, last_edition=retired[1], note=bool(retired[2]))
    elif cell in ("DICOS", "DICONDE"):
        result["profile"] = cell
    elif cell == "See Note":
        result["note"] = True
    elif cell:
        raise ValueError(f"unsupported registration status {cell!r}")
    return result


def entry(row):
    fields = [text(cell) for cell in row.findall(DOCBOOK + "td")]
    if len(fields) != len(HEADERS):
        raise ValueError(f"expected {len(HEADERS)} registry columns, found {len(fields)}")
    tag, _name, keyword, vr, vm, status = fields
    match = TAG.fullmatch(tag)
    if match is None:
        raise ValueError(f"unsupported tag pattern {tag!r}")
    pattern = "".join(match.groups())
    return {
        "tag": pattern,
        "tag_value": pattern.replace("x", "0"),
        "tag_mask": "".join("0" if digit == "x" else "F" for digit in pattern),
        "keyword": keyword or None,
        "vr": representations(vr),
        "vm_expression": vm or None,
        "vm": multiplicities(vm),
        "status": registration_status(status),
    }


# Keep PS3.6 registry provenance with each generated table. Sort by literal tag
# pattern so XML row order does not affect the derived dictionary.
def generate(data):
    if sha256(data).hexdigest() != SOURCE_SHA256:
        raise ValueError(f"PS3.6 XML SHA-256 does not match the pinned {EDITION} edition")
    root = ElementTree.fromstring(data)
    if (root.tag != DOCBOOK + "book" or root.get("label") != "PS3.6"
            or root.findtext(DOCBOOK + "subtitle") != f"DICOM PS3.6 {EDITION} - Data Dictionary"):
        raise ValueError(f"expected the PS3.6 {EDITION} edition")
    registries, tags = {}, set()
    for registry, number in TABLES.items():
        table_id = f"table_{number}"
        tables = [table for table in root.iter(DOCBOOK + "table") if table.get(XML_ID) == table_id]
        if len(tables) != 1:
            raise ValueError(f"expected exactly one {table_id}")
        table, = tables
        header = tuple(text(cell) for cell in table.findall(f"{DOCBOOK}thead/{DOCBOOK}tr/{DOCBOOK}th"))
        if header != HEADERS:
            raise ValueError(f"unexpected header in {table_id}")
        rows = [entry(row) for row in table.findall(f"{DOCBOOK}tbody/{DOCBOOK}tr")]
        if not rows:
            raise ValueError(f"empty {table_id}")
        for record in rows:
            tag = record["tag"]
            if tag in tags:
                raise ValueError(f"duplicate tag pattern {tag} in {table_id}")
            tags.add(tag)
        registries[registry] = sorted(rows, key=lambda record: record["tag"])
    return {
        "schema_version": 1,
        "source": {
            "part": "PS3.6", "edition": EDITION, "sha256": SOURCE_SHA256, "url": SOURCE_URL,
            "publisher": "NEMA", "rights": RIGHTS_URL, "tables": dict(TABLES),
        },
        "registries": registries,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xml", type=Path, help="unaltered pinned PS3.6 Part 6 DocBook XML")
    args = parser.parse_args(argv)
    try:
        rendered = json.dumps(generate(args.xml.read_bytes()), separators=(",", ":"))
    except (OSError, ElementTree.ParseError, ValueError) as error:
        print(f"DICOM dictionary: {error}", file=sys.stderr)
        return 2
    print(rendered)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
