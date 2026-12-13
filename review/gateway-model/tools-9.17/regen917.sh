#!/bin/sh
# 원시 출력과 초안(s917.md)으로 §9.17을 다시 만들고 09의 §9.17과 바이트 단위로 비교한다. 저장소 파일은 바꾸지 않는다.
# 해시 목록은 지금 파일로 다시 센다. 그래서 목록의 18개 파일이 3df2563 뒤에 바뀌면 이 비교는 그 자리에서 달라진다
# 저장된 원시 출력과 당시 파일 지문으로 본문을 재구성한 뒤 바이트를 대조한다. 인계 문서에 지정된 기준 커밋에서 재현한다.
set -e
cd "$(dirname "$0")/../../.."
T=review/gateway-model/tools-9.17
G=review/gateway-model
python3 -I $T/fill917.py $G/run-9.17 $G/run-9.16 $G/attrib-9.17 $T/s917.md "$TMPDIR/r917.filled.md" > /dev/null
shasum -a 256 README.md docs/0[1-8]*.md spec/*.md spec/grammar.ebnf examples/*.sal \
  $G/gwmodel.py $G/replay.py $G/run-9.17.sh | sed 's#  # #' > "$TMPDIR/r917.h.txt"
test "$(wc -l < "$TMPDIR/r917.h.txt")" -eq 18
awk -v f="$TMPDIR/r917.h.txt" '/^@@HASHES@@$/ { while ((getline line < f) > 0) print line; next } { print }' \
  "$TMPDIR/r917.filled.md" > "$TMPDIR/r917.md"
{ echo; sed -n '/^## 9\.17 /,$p' docs/09-conservative-review.md; } > "$TMPDIR/r917.doc.md"
cmp "$TMPDIR/r917.md" "$TMPDIR/r917.doc.md"
echo "§9.17 재생성 일치"
