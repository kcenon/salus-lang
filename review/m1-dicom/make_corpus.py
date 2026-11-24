"""기존 Salus 합성 CT에서 문자셋과 PN을 추가한 Part 10 파일을 만든다."""

import argparse
from hashlib import sha256
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
CT_SOURCE = ROOT / "examples/dicom/ct_fixture.sal"
BASE_INSTANCE = b"2.25.251823734814795433188356063467571808540"
UTF8_INSTANCE = b"2.25.251823734814795433188356063467571808560"
LEGACY_INSTANCE = b"2.25.251823734814795433188356063467571808550"
G1_KOREAN = b"\x1b$)C"


def write_element(group, number, vr, text, explicit):
    if len(text) % 2:
        text += b"\0" if vr == b"UI" else b" "
    head = struct.pack("<HH", group, number)
    if explicit:
        head += vr + struct.pack("<H", len(text))
    else:
        head += struct.pack("<I", len(text))
    return head + text


def replace_once(data, before, after):
    if data.count(before) != 1:
        raise ValueError("the base CT element no longer matches the fixture writer")
    return data.replace(before, after, 1)


def korean_component(text):
    encoded = [symbol.encode("euc_kr") for symbol in text]
    if any(len(pair) != 2 for pair in encoded):
        raise ValueError("these components require one two-byte KS X 1001 mapping per character")
    return G1_KOREAN + b"".join(encoded)


def korean_name():
    # ^와 = 다음에 ASCII G0가 적용될 때마다 다음 한자·한글 성분 앞에 G1을 지정한다.
    ideographic = b"^".join(korean_component(part) for part in ("韓", "漢字"))
    phonetic = b"^".join(korean_component(part) for part in ("한", "가람"))
    return b"=".join((b"Han^CaseA", ideographic, phonetic))


def add_name(raw, explicit, charset, name, instance):
    # 알려진 CT writer의 결과에만 적용한다. 임의의 Part 10 파일을 다루는 파서가 아니다.
    prefix = bytes(128) + b"DICM" + bytes.fromhex("0200 0000 554c 0400")
    if len(raw) < 144 or not raw.startswith(prefix):
        raise ValueError("unexpected Part 10 File Meta header")
    meta_size, = struct.unpack_from("<I", raw, 140)
    start = 144 + meta_size
    meta, dataset = raw[:start], raw[start:]
    image_type = write_element(8, 8, b"CS", b"ORIGINAL\\PRIMARY\\AXIAL", explicit)
    if not dataset.startswith(image_type):
        raise ValueError("unexpected first data element from the CT fixture writer")
    old_name = write_element(16, 16, b"PN", b"SYNTHETIC^CT", explicit)
    new_name = write_element(16, 16, b"PN", name, explicit)
    dataset = replace_once(dataset, old_name, new_name)
    dataset = write_element(8, 5, b"CS", charset, explicit) + dataset
    # 기존 UID와 길이가 같은 합성 UID를 바꿔 File Meta의 길이 필드는 그대로 둔다.
    if len(instance) != len(BASE_INSTANCE):
        raise ValueError("the synthetic SOP Instance UIDs must have the same length")
    meta = replace_once(meta, write_element(2, 3, b"UI", BASE_INSTANCE, True),
                        write_element(2, 3, b"UI", instance, True))
    dataset = replace_once(dataset, write_element(8, 24, b"UI", BASE_INSTANCE, explicit),
                           write_element(8, 24, b"UI", instance, explicit))
    return meta + dataset


def generate(salus, directory):
    encoded = {
        "utf8": (b"ISO_IR 192", "Han^CaseU=韓^漢字=한^힣".encode("utf-8"), UTF8_INSTANCE),
        "iso2022": (b"\\ISO 2022 IR 149", korean_name(), LEGACY_INSTANCE),
    }
    outputs = {}
    with tempfile.TemporaryDirectory(prefix="salus-ct-base-") as scratch:
        for syntax in ("implicit", "explicit"):
            base = Path(scratch) / f"base-{syntax}.dcm"
            result = subprocess.run([salus, "run", CT_SOURCE], cwd=ROOT,
                                    input=f"{base}\n{syntax}\n".encode(), capture_output=True, timeout=15)
            if (result.returncode, result.stdout, result.stderr) != (0, b"fixture written\n", b""):
                raise ValueError(f"the Salus CT fixture failed for {syntax}")
            raw = base.read_bytes()
            for charset, values in encoded.items():
                outputs[f"ct-{charset}-{syntax}.dcm"] = add_name(raw, syntax == "explicit", *values)
    directory.mkdir()
    manifest = []
    for name, data in sorted(outputs.items()):
        (directory / name).write_bytes(data)
        manifest.append(f"{sha256(data).hexdigest()}  {name}\n")
    (directory / "SHA256SUMS").write_text("".join(manifest), encoding="ascii")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--salus", type=Path, required=True)
    parser.add_argument("directory", type=Path, help="new corpus directory")
    args = parser.parse_args(argv)
    try:
        generate(args.salus.resolve(strict=True), args.directory)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"DICOM corpus: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
