#!/bin/sh
# 09에 9.17을 붙이고, 09를 뺀 파일들의 SHA-256을 기록한다. 실행 전에 적은 모델 해시가 지금 파일과 같아야 한다
# 원시 실행·이전 판과의 비교·원인별 집계를 모두 읽어 표를 확정한다. 입력 하나가 없으면 최종 판으로 진행하지 않는다.
set -e
cd "$(dirname "$0")/../../.."
T=review/gateway-model/tools-9.17
R=review/gateway-model/run-9.17
P=review/gateway-model/run-9.16
A=review/gateway-model/attrib-9.17
grep -q '^## 9.17' docs/09-conservative-review.md && { echo "9.17이 이미 있다"; exit 1; }
# run-9.16/sha256.txt는 9.16 판의 모델 해시이므로 지금 파일과 맞지 않는다. 9.16의 원시 출력이 그대로인지는 Git으로 따로 본다
(cd review/gateway-model && shasum -a 256 -c run-9.17/sha256.txt && shasum -a 256 -c attrib-9.17/sha256.txt)
python3 -I $T/fill917.py $R $P $A $T/s917.md "$TMPDIR/s917.filled.md" > /dev/null
shasum -a 256 README.md docs/0[1-8]*.md spec/*.md spec/grammar.ebnf examples/*.sal \
  review/gateway-model/gwmodel.py review/gateway-model/replay.py review/gateway-model/run-9.17.sh | sed 's#  # #' > "$TMPDIR/h917.txt"
test "$(wc -l < "$TMPDIR/h917.txt")" -eq 18
awk -v f="$TMPDIR/h917.txt" '/^@@HASHES@@$/ { while ((getline line < f) > 0) print line; next } { print }' "$TMPDIR/s917.filled.md" > "$TMPDIR/s917.final.md"
if grep -q '@@' "$TMPDIR/s917.final.md"; then echo "자리표시가 남았다"; grep -n '@@' "$TMPDIR/s917.final.md"; exit 1; fi
cat "$TMPDIR/s917.final.md" >> docs/09-conservative-review.md
grep -n '^## 9\.1[0-7]' docs/09-conservative-review.md
wc -l docs/09-conservative-review.md
