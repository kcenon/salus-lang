"""G1 소유권 후보의 실제 처리계 진단과 공개·비공개 채점을 검토한다."""

import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "prototype-pilot"))
import bench
from pilot import evaluate, is_correct, mentions_code


def check_case(toolchain, case, language):
    entry = case[language]
    for stage in ("public", "hidden"):
        starter = evaluate(bench, toolchain, case, language, entry["source"], stage)
        reference = evaluate(bench, toolchain, case, language, entry["reference"], stage)
        incorrect = evaluate(bench, toolchain, case, language, entry["incorrect"], stage)
        context = f"{case['id']} {language} {stage}"
        if starter.kind != "compile_error" or not mentions_code(starter, entry["codes"]):
            raise RuntimeError(f"{context}: 시작 코드가 예상 이동 오류를 내지 않았다\n{starter.stderr}")
        if not is_correct(bench, case, stage, reference):
            raise RuntimeError(f"{context}: 참조 수정이 기대 동작과 다르다\n{reference.stdout}{reference.stderr}")
        if (incorrect.kind != "ok" or incorrect.stderr or
                is_correct(bench, case, stage, incorrect) != (stage == "public")):
            raise RuntimeError(f"{context}: 오수정이 공개 통과·비공개 불일치 조건을 충족하지 않는다\n"
                               f"{incorrect.stdout}{incorrect.stderr}")
        if stage == "public":
            print(f"{case['id']} {language}")
            diagnostic = starter.stderr or starter.stdout
            lines = diagnostic.splitlines()
            print(next(line for line in lines if any(code in line for code in entry["codes"])))
            location = next((line for line in lines if line.lstrip().startswith("--> ")), "")
            if location:
                print(location)
    print("  참조 수정은 공개·비공개 통과, 오수정은 공개 통과·비공개 불일치")


def main():
    cases = json.loads((HERE / "candidates.json").read_text(encoding="utf-8"))
    if [case["id"] for case in cases] != ["A4", "B4"]:
        raise RuntimeError("A4와 B4 후보가 순서대로 필요하다")
    toolchain = bench.prepare()
    for case in cases:
        for language in ("salus", "rust"):
            check_case(toolchain, case, language)


if __name__ == "__main__":
    main()
