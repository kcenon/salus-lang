#!/bin/sh
# 09에 9.15를 붙이고, 09를 뺀 파일들의 SHA-256을 기록한다. 실행 전에 적은 모델 해시가 지금 파일과 같아야 한다
# 모델 해시를 당시 기록과 맞춘 뒤 계산한 표를 붙인다. 실행 중인 모델이 바뀌면 다른 판의 결과를 기록하게 된다.
set -e
cd "$(dirname "$0")/../../.."
T=review/gateway-model/tools-9.15
R=review/gateway-model/run-9.15
grep -q '^## 9.15' docs/09-conservative-review.md && { echo "9.15가 이미 있다"; exit 1; }
(cd review/gateway-model && shasum -a 256 -c run-9.15/sha256.txt)
python3 -I $T/fill915.py $R $T/s915.md "$TMPDIR/s915.filled.md" > /dev/null
shasum -a 256 README.md docs/0[1-8]*.md spec/*.md spec/grammar.ebnf examples/*.sal \
  review/gateway-model/gwmodel.py review/gateway-model/replay.py review/gateway-model/run-9.15.sh | sed 's#  # #' > "$TMPDIR/h915.txt"
test "$(wc -l < "$TMPDIR/h915.txt")" -eq 18
awk -v f="$TMPDIR/h915.txt" '/^@@HASHES@@$/ { while ((getline line < f) > 0) print line; next } { print }' "$TMPDIR/s915.filled.md" > "$TMPDIR/s915.final.md"
if grep -q '@@' "$TMPDIR/s915.final.md"; then echo "자리표시가 남았다"; grep -n '@@' "$TMPDIR/s915.final.md"; exit 1; fi
cat "$TMPDIR/s915.final.md" >> docs/09-conservative-review.md
grep -n '^## 9\.1[0-5]' docs/09-conservative-review.md
wc -l docs/09-conservative-review.md
