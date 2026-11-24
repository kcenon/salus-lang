"""고정 UCUM XML을 읽어 Salus 지원 단위의 수치 사전을 표준 출력으로 쓴다."""

import argparse
from dataclasses import dataclass
from fractions import Fraction
from hashlib import sha256
import json
from pathlib import Path
import re
import sys
from typing import Optional
from xml.etree import ElementTree


RELEASE_COMMIT = "d060c6d3dfe3b0deb196c190b8024d95385e0b92"
SOURCE_SHA256 = "dfccea1b5dc284245ebae97edd1dc03c45864da4e87df55bc9851797b4fd0b61"
VERSION = "2.2"
REVISION_DATE = "2024-06-17"
ORIGINAL = f"https://raw.githubusercontent.com/ucum-org/ucum/{RELEASE_COMMIT}"
NAMESPACE = "{http://unitsofmeasure.org/ucum-essence}"
# Salus의 선택 범위다. 정의·배율은 아래 목록과 별개로 원본에서 계산한다.
CODES = (
    "1", "%", "ug", "mg", "g", "kg", "ms", "s", "min", "h", "mm", "cm", "m",
    "mL", "L", "K", "Cel", "[degF]", "[degR]",
)
DIMENSIONS = {"M": ("mass", "g"), "T": ("time", "s"), "L": ("length", "m"), "C": ("temperature", "K")}
ZERO = (0, 0, 0, 0)
TERM = re.compile(r"(\[[A-Za-z]+\]|[A-Za-z]+)([+-]?\d+)?")
POWER_OF_TEN = re.compile(r"10\*([+-]?\d+)")


@dataclass(frozen=True)
class Measure:
    scale: Fraction
    dimension: tuple[int, ...]
    offset: Optional[Fraction] = None  # offset이 있으면 비율 단위가 아닌 온도점이다.

    def multiply(self, ratio):
        if self.offset is not None:
            raise ValueError("special units cannot be scaled in this dictionary")
        return Measure(self.scale * ratio, self.dimension)

    def power(self, exponent):
        if self.offset is not None:
            raise ValueError("special units cannot be raised to a power")
        return Measure(self.scale ** exponent, tuple(power * exponent for power in self.dimension))

    def record(self, code):
        transform = {"kind": "linear", "scale": pair(self.scale)}
        if self.offset is not None:
            transform.update(kind="affine", offset=pair(self.offset))
        return {"code": code, "dimension": self.dimension, "transform": transform}


def pair(number):
    return [number.numerator, number.denominator]


def index(root, tag):
    result = {}
    for entry in root.findall(NAMESPACE + tag):
        code = entry.attrib["Code"]
        if code in result:
            raise ValueError(f"duplicate UCUM {tag} {code}")
        result[code] = entry
    return result


class Definitions:
    def __init__(self, root):
        self.bases = index(root, "base-unit")
        self.units = index(root, "unit")
        self.prefixes = index(root, "prefix")

    def expression(self, text, active):
        # 원본의 이 하위 집합에 필요한 꼴만 읽는다. Salus나 전체 UCUM의 파서가 아니다.
        term, slash, divisor = text.partition("/")
        if slash and (not divisor.isdecimal() or int(divisor) == 0):
            raise ValueError(f"unsupported UCUM divisor {divisor}")
        scalar = Fraction(1, int(divisor)) if slash else Fraction(1)
        power = POWER_OF_TEN.fullmatch(term)
        if power:
            ten = self.resolve("10*", active)
            measure = ten.power(int(power[1]))
        elif term == "1":
            measure = Measure(Fraction(1), ZERO)
        else:
            match = TERM.fullmatch(term)
            if not match:
                raise ValueError(f"unsupported UCUM definition {term}")
            measure = self.resolve(match[1], active)
            if match[2] is not None:
                measure = measure.power(int(match[2]))
        return measure.multiply(scalar)

    def special(self, code, entry, active):
        function = entry.find(f"{NAMESPACE}value/{NAMESPACE}function")
        if function is None:
            raise ValueError(f"missing special function for {code}")
        reference = self.expression(function.attrib["Unit"], active)
        reference = reference.multiply(Fraction(function.attrib["value"]))
        # UCUM 2.2 §§30, 43의 역함수 상수는 XML에 수치 필드로 들어 있지 않다.
        if (code, function.attrib["name"]) == ("Cel", "Cel"):
            offset = Fraction("273.15")
        elif (code, function.attrib["name"]) == ("[degF]", "degF"):
            offset = Fraction("459.67") * reference.scale
        else:
            raise ValueError(f"unsupported UCUM special function for {code}")
        return Measure(reference.scale, reference.dimension, offset)

    # Resolve a whole unit before considering prefixes. Among prefixes prefer the
    # longest eligible match, and follow dependencies exactly as rational scales.
    def resolve(self, code, active=frozenset()):
        if code == "1":
            return Measure(Fraction(1), ZERO)
        if code in active:
            raise ValueError(f"cyclic UCUM definition at {code}")
        active = active | {code}
        if code in self.bases:
            axis = self.bases[code].attrib["dim"]
            if axis not in DIMENSIONS:
                raise ValueError(f"unsupported UCUM base dimension {axis}")
            return Measure(Fraction(1), tuple(int(key == axis) for key in DIMENSIONS))
        if code in self.units:
            entry = self.units[code]
            if entry.get("isSpecial") == "yes":
                return self.special(code, entry, active)
            value = entry.find(NAMESPACE + "value")
            if value is None:
                raise ValueError(f"missing UCUM definition value for {code}")
            return self.expression(value.attrib["Unit"], active).multiply(Fraction(value.attrib["value"]))
        for prefix in sorted(self.prefixes, key=len, reverse=True):
            if not code.startswith(prefix):
                continue
            base = code[len(prefix):]
            unit = self.units.get(base)
            if base not in self.bases and (unit is None or unit.get("isMetric") != "yes"):
                continue
            scale = self.prefixes[prefix].find(NAMESPACE + "value")
            if scale is None:
                raise ValueError(f"missing UCUM prefix value for {prefix}")
            return self.resolve(base, active).multiply(Fraction(scale.attrib["value"]))
        raise ValueError(f"missing UCUM unit or dependency {code}")


def generate(data):
    if sha256(data).hexdigest() != SOURCE_SHA256:
        raise ValueError("UCUM XML SHA-256 does not match the pinned v2.2 release")
    root = ElementTree.fromstring(data)
    if (root.tag != NAMESPACE + "root" or root.get("version") != VERSION
            or root.get("revision-date") != REVISION_DATE):
        raise ValueError("unexpected UCUM XML namespace, version or revision-date")
    definitions = Definitions(root)
    return {
        "schema_version": 1,
        "source": {
            "version": VERSION,
            "revision_date": REVISION_DATE,
            "commit": RELEASE_COMMIT,
            "sha256": SOURCE_SHA256,
            "url": f"{ORIGINAL}/ucum-essence.xml",
            "license": f"{ORIGINAL}/LICENSE.md",
        },
        "dimension_order": [name for name, _ in DIMENSIONS.values()],
        "base_units": [code for _, code in DIMENSIONS.values()],
        "units": [definitions.resolve(code).record(code) for code in CODES],
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xml", type=Path, help="unaltered pinned ucum-essence.xml")
    args = parser.parse_args(argv)
    try:
        rendered = json.dumps(generate(args.xml.read_bytes()), indent=2)
    except (OSError, ElementTree.ParseError, ValueError, ZeroDivisionError, KeyError) as error:
        print(f"UCUM dictionary: {error}", file=sys.stderr)
        return 2
    print(rendered)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
