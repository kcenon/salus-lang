#!/usr/bin/env python3
"""프로토타입의 UCUM 부분집합에 대한 독립적인 정확한 기준 구현이다.

사용한 사실(UCUM v2.2): 기본 단위 gram (g), second (s), meter (m), kelvin (K);
접두어 k=1000, d=1/10, c=1/100, m=1/1000, u=1/1000000;
min = 60 s, h = 60 min, L = 1 dm^3, mL = 1/1000 L, % = 1/100, '1' = 단위 1.

섭씨도와 화씨도는 영점이 서로 다르다. 1 랭킨도는
5/9 K이다. 수학적 변환은 양방향 모두 가능하다.

사용법: python3 oracle.py VALUE FROM TO

VALUE는 정수, 소수(선택적으로 과학 표기, 예: 1.5e3) 또는
정수 비(예: 1/3)이다. CLI 입력 방어: 절댓값이 10000을 넘는 과학 표기 지수는
invalid_input으로 거부한다. 인터프리터가 정확한 값을 문자열로 변환할 수 없는
결과(예: 정수-문자열 변환 자릿수 한도 때문)도
invalid_input(종료 코드 2)으로 보고한다.
"""
import json
import re
import sys
from fractions import Fraction


class DimensionError(ValueError):
    """두 단위 모두 유효하지만 차원이 다르다."""


# 접두어 배율이다.
KILO = Fraction(1000)
DECI = Fraction(1, 10)
CENTI = Fraction(1, 100)
MILLI = Fraction(1, 1000)
MICRO = Fraction(1, 1000000)

# 차원 벡터: (질량, 시간, 길이, 온도).
NONE = (0, 0, 0, 0)
MASS = (1, 0, 0, 0)
TIME = (0, 1, 0, 0)
LENGTH = (0, 0, 1, 0)
VOLUME = (0, 0, 3, 0)
TEMPERATURE = (0, 0, 0, 1)
PRESSURE = (1, -2, -1, 0)

SECOND = Fraction(1)
MINUTE = 60 * SECOND
HOUR = 60 * MINUTE
LITRE = DECI ** 3  # 1 세제곱 데시미터, (1/10 m)^3, m^3 단위
RANKINE = Fraction(5, 9)
ORIGINS_K = {"Cel": Fraction("273.15"), "[degF]": Fraction("459.67") * RANKINE}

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
    "K": (Fraction(1), TEMPERATURE),
    "[degR]": (RANKINE, TEMPERATURE),
    "Cel": (Fraction(1), TEMPERATURE),
    "[degF]": (RANKINE, TEMPERATURE),
    # UCUM 2.2 §44에서 m[Hg] = 133.3220 kPa. Pa = kg/(m·s²).
    "mm[Hg]": (MILLI * Fraction("133.3220") * KILO * KILO, PRESSURE),
}

# 토큰: 연산자 하나, 또는 연산자·공백·탭이 아닌 문자의 최대 연속열이다.
# ASCII 공백/탭만 토큰을 구분한다. 그 밖의 문자(줄바꿈, 유니코드 공백 등)는
# 연속열에 남았다가 알 수 없는 원자로 거부된다.
# 공백/탭으로만 구분된 인접 원자는 연속된 원자 토큰이 되어
# 파서가 거부한다.
_TOKEN = re.compile(r"[./]|[^./ \t]+")


def parse_unit(text):
    """단위 표현식에 대해 (scale, dims)를 반환한다. 잘못되면 ValueError를 발생시킨다."""
    if not isinstance(text, str):
        raise ValueError("unit must be a string")
    tokens = _TOKEN.findall(text)
    if not tokens:
        raise ValueError("empty unit")
    if tokens[0] == "/":  # 맨 앞의 '/'는 '1/'을 뜻한다
        tokens.insert(0, "1")
    scale, dims = Fraction(1), NONE
    op = "."
    expect_atom = True
    for tok in tokens:
        if expect_atom:
            if tok not in ATOMS:
                raise ValueError("unknown atom or misplaced operator: %r" % tok)
            if tok in ORIGINS_K and len(tokens) != 1:
                raise ValueError("a point unit must stand alone")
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


# 단위의 배율과 온도 원점 차이를 유리수로 구한다. 비교 대상 실행기의 부동소수점 연산을 그대로 기대값으로 사용하지 않는다.
def coefficients(source, target):
    """대상 좌표에서 y = c*x + d를 만족하는 정확한 c, d를 반환한다."""
    src_scale, src_dims = parse_unit(source)
    dst_scale, dst_dims = parse_unit(target)
    if src_dims != dst_dims:
        raise DimensionError("incompatible dimensions")
    displacement = ORIGINS_K.get(source.strip(" \t"), 0) - ORIGINS_K.get(target.strip(" \t"), 0)
    return src_scale / dst_scale, displacement / dst_scale


# 입력의 단위 차원이 맞는지 확인하고 정확한 환산값을 계산한다. 숫자 0이어도 서로 다른 차원의 변환은 성립하지 않는다.
def convert(value, source, target):
    """정확한 `value`를 단위 `source`에서 단위 `target`으로 변환한다."""
    if isinstance(value, bool) or not isinstance(value, (Fraction, int)):
        raise ValueError("value must be a Fraction")
    scale, offset = coefficients(source, target)
    return value * scale + offset


_RATIO = re.compile(r"[+-]?[0-9]+/[0-9]+")
_DECIMAL = re.compile(r"[+-]?([0-9]+\.?[0-9]*|\.[0-9]+)([eE]([+-]?[0-9]+))?")
_MAX_EXPONENT = 10000  # 텍스트 CLI에서 과학 표기법의 전개를 제한한다.


def parse_number(text):
    """정수, 소수/과학 표기, 정수 비 텍스트를 정확하게 파싱한다."""
    if _RATIO.fullmatch(text):
        num, den = text.split("/")
        if int(den) == 0:
            raise ValueError("zero denominator")
        return Fraction(int(num), int(den))
    match = _DECIMAL.fullmatch(text)
    if match:
        if match.group(3) is not None and abs(int(match.group(3))) > _MAX_EXPONENT:
            raise ValueError("exponent too large")
        return Fraction(text)  # 이진 부동소수점 없이 정확한 십진 파싱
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
        # 인터프리터의 정수-문자열 변환 자릿수 한도를 넘으면 str()이 ValueError를
        # 발생시킬 수 있다. 이것(과 JSON 생성)을 처리된 상태로 유지한다.
        output = json.dumps({"value": str(result), "unit": argv[2]})
    except DimensionError:
        return _emit({"error": "incompatible_dimensions"}, 1)
    except ValueError:
        return _emit({"error": "invalid_input"}, 2)
    print(output)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
