#!/bin/sh
# 기계적 자체 점검: 태그와 대장의 양방향, 대장에 없는 태그, 옛 표현, 전이표 반례 번호, 08 절 참조, 09 절
cd "$(dirname "$0")/../../.." || exit 1
# 9.17에서 참조한 주장·전이표·검토 절 번호가 같은 판의 본문에 남아 있는지 확인할 문서들이다.
DOCS="README.md docs/0[1-7]*.md docs/09-conservative-review.md examples/*.sal spec/gateway-transitions.md"

echo "== 1. 선언 위치(대장) vs 태그가 있는 파일(CL-27~30) =="
for n in 27 28 29 30; do
  files=$(grep -l "\[CL-$n\]" $DOCS 2>/dev/null | tr '\n' ' ')
  decl=$(grep "^| CL-$n " spec/claims.md | awk -F'|' '{print $(NF-1)}')
  echo "CL-$n: [$files] <-> [$decl]"
done

echo "== 2. 대장에 없는 태그 =="
grep -ohE "\[CL-[0-9]+\]" $DOCS docs/08-roadmap.md | sort -u > "$TMPDIR/tags.txt"
grep -oE "^\| CL-[0-9]+" spec/claims.md | sed 's/| /[/; s/$/]/' | sort -u > "$TMPDIR/reg.txt"
comm -23 "$TMPDIR/tags.txt" "$TMPDIR/reg.txt"
echo "(끝)"

echo "== 3. 옛 표현 =="
grep -nE "외부 효과 직전|한 검사에는 결정 하나|헤더를 바꾸지 않는다|다시 읽고 같은 규칙|정정 결정의 연결이 된다|외부 효과가 모두 끝나고|fail_transient|retry_later_batch|tx\.audit\(|archived_before|human_patient|있으면 반영됨이 된다|헤더의 환자 대신 그 연결의 환자|batch\.order\(\)|batch\.accession\(\)|ensure_present|assign_group_for_test|있는지만 확인하고 넘어간다|archive_blocked_in|오더의 현재 판|오더의 지금 판|판이 오더의|그 오더의 이전 판|patient: PatientId \}" README.md docs/0[1-8]*.md spec/*.md examples/*.sal || echo "(없음)"

echo "== 4. 전이표 반례 번호 =="
grep -oE "^\| R-[0-9]+" spec/gateway-transitions.md | tr '\n' ' '; echo
grep -ohE "\bR-[0-9]{2}\b" docs/0[1-8]*.md spec/claims.md examples/*.sal | sort -u | tr '\n' ' '; echo

echo "== 5. 08이 참조하는 절 vs 정의된 절 =="
grep -oE "\b8\.[0-9]+(\.[0-9]+)?\b" docs/08-roadmap.md | sort -u -V > "$TMPDIR/ref.txt"
grep -oE "^#{2,3} 8\.[0-9]+(\.[0-9]+)?" docs/08-roadmap.md | sed 's/^#* //' | sort -u -V > "$TMPDIR/def.txt"
comm -23 "$TMPDIR/ref.txt" "$TMPDIR/def.txt"
echo "(끝)"

echo "== 6. 09를 가리키는 절 =="
grep -ohE "§9\.1[0-9]" README.md docs/0[1-8]*.md spec/*.md review/gateway-model/README.md | sort | uniq -c
grep -nE "^## 9\.1[0-9]" docs/09-conservative-review.md
