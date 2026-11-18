#!/usr/bin/env python3
"""Independent reference oracle for a closed, scale-only UCUM subset.

Facts used (UCUM v2.2): base units gram (g), second (s), meter (m);
prefixes k=1000, d=1/10, c=1/100, m=1/1000, u=1/1000000;
min = 60 s, h = 60 min, L = 1 dm^3, mL = 1/1000 L, % = 1/100, '1' = unity.

A unit is represented as (scale, dims) where scale is an exact Fraction
relative to the base units and dims = (mass, time, length) exponents.

Usage: python3 oracle.py VALUE FROM TO

VALUE is an integer, a decimal (optionally scientific, e.g. 1.5e3), or an
integer ratio (e.g. 1/3). CLI input guard: scientific exponents with
absolute value above 10000 are rejected as invalid_input. Results whose
exact value the interpreter cannot convert to a string (e.g. because of its
integer-to-string digit limit) are also reported as invalid_input (exit 2).
"""
import json
import re
import sys
from fractions import Fraction


class DimensionError(ValueError):
    """Both units are valid but have different dimensions."""


# Prefix factors.
KILO = Fraction(1000)
DECI = Fraction(1, 10)
CENTI = Fraction(1, 100)
MILLI = Fraction(1, 1000)
MICRO = Fraction(1, 1000000)

# Dimension vectors: (mass, time, length).
NONE = (0, 0, 0)
MASS = (1, 0, 0)
TIME = (0, 1, 0)
LENGTH = (0, 0, 1)
VOLUME = (0, 0, 3)

SECOND = Fraction(1)
MINUTE = 60 * SECOND
HOUR = 60 * MINUTE
LITRE = DECI ** 3  # one cubic decimetre, (1/10 m)^3, in m^3

ATOMS = {
    "1": (Fraction(1), NONE),
    "%": (Fraction(1, 100), NONE),
    "ug": (MICRO, MASS),
    "mg": (MILLI, MASS),
    "g": (Fraction(1), MASS),
    "kg": (KILO, MASS),
    "ms": (MILLI * SECOND, TIME),
    "s": (SECOND, TIME),
    "min": (MINUTE, TIME),
    "h": (HOUR, TIME),
    "mm": (MILLI, LENGTH),
    "cm": (CENTI, LENGTH),
    "m": (Fraction(1), LENGTH),
    "L": (LITRE, VOLUME),
    "mL": (MILLI * LITRE, VOLUME),
}

# Tokens: an operator, or a maximal run of characters that are not
# operators, spaces, or tabs. Only ASCII space/tab separate tokens; any other
# character (newline, Unicode whitespace, ...) stays in a run and is then
# rejected as an unknown atom. Adjacent atoms separated only by space/tab
# become consecutive atom tokens and are rejected by the parser.
_TOKEN = re.compile(r"[./]|[^./ \t]+")


def parse_unit(text):
    """Return (scale, dims) for a unit expression; raise ValueError if bad."""
    if not isinstance(text, str):
        raise ValueError("unit must be a string")
    tokens = _TOKEN.findall(text)
    if not tokens:
        raise ValueError("empty unit")
    if tokens[0] == "/":  # leading '/' means '1/'
        tokens.insert(0, "1")
    scale, dims = Fraction(1), NONE
    op = "."
    expect_atom = True
    for tok in tokens:
        if expect_atom:
            if tok not in ATOMS:
                raise ValueError("unknown atom or misplaced operator: %r" % tok)
            a_scale, a_dims = ATOMS[tok]
            if op == ".":
                scale *= a_scale
                dims = tuple(d + e for d, e in zip(dims, a_dims))
            else:
                scale /= a_scale
                dims = tuple(d - e for d, e in zip(dims, a_dims))
        else:
            if tok not in (".", "/"):
                raise ValueError("expected operator, got %r" % tok)
            op = tok
        expect_atom = not expect_atom
    if expect_atom:
        raise ValueError("trailing operator")
    return scale, dims


def convert(value, source, target):
    """Convert exact `value` from unit `source` to unit `target`."""
    if isinstance(value, bool) or not isinstance(value, (Fraction, int)):
        raise ValueError("value must be a Fraction")
    src_scale, src_dims = parse_unit(source)
    dst_scale, dst_dims = parse_unit(target)
    if src_dims != dst_dims:
        raise DimensionError("incompatible dimensions")
    return Fraction(value) * src_scale / dst_scale


_RATIO = re.compile(r"[+-]?[0-9]+/[0-9]+")
_DECIMAL = re.compile(r"[+-]?([0-9]+\.?[0-9]*|\.[0-9]+)([eE]([+-]?[0-9]+))?")
_MAX_EXPONENT = 10000  # Bound expansion of scientific notation in the text CLI.


def parse_number(text):
    """Parse integer, decimal/scientific, or integer-ratio text exactly."""
    if _RATIO.fullmatch(text):
        num, den = text.split("/")
        if int(den) == 0:
            raise ValueError("zero denominator")
        return Fraction(int(num), int(den))
    match = _DECIMAL.fullmatch(text)
    if match:
        if match.group(3) is not None and abs(int(match.group(3))) > _MAX_EXPONENT:
            raise ValueError("exponent too large")
        return Fraction(text)  # exact decimal parsing, no binary float
    raise ValueError("malformed number: %r" % text)


def _emit(obj, code):
    print(json.dumps(obj))
    return code


def main(argv):
    if len(argv) == 1 and argv[0] in ("-h", "--help"):
        print(__doc__.strip())
        return 0
    if len(argv) != 3:
        return _emit({"error": "invalid_input"}, 2)
    try:
        result = convert(parse_number(argv[0]), argv[1], argv[2])
        # str() may raise ValueError when the interpreter's integer-to-string
        # digit limit is exceeded; keep it (and JSON construction) handled.
        output = json.dumps({"value": str(result), "unit": argv[2]})
    except DimensionError:
        return _emit({"error": "incompatible_dimensions"}, 1)
    except ValueError:
        return _emit({"error": "invalid_input"}, 2)
    print(output)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
