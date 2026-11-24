#!/bin/sh
# 09에 9.16을 붙이고, 09를 뺀 파일들의 SHA-256을 기록한다. 실행 전에 적은 모델 해시가 지금 파일과 같아야 한다
# 원시 출력에서 만든 표와 파일 지문을 9.16 검토 기록에 묶는다. 어느 단계든 실패하면 실행을 그 지점에서 끝낸다.
set -e
cd "$(dirname "$0")/../../.."
T=review/gateway-model/tools-9.16
R=review/gateway-model/run-9.16
grep -q '^## 9.16' docs/09-conservative-review.md && { echo "9.16이 이미 있다"; exit 1; }
(cd review/gateway-model && shasum -a 256 -c run-9.16/sha256.txt)
python3 -I $T/fill916.py $R $T/s916.md "$TMPDIR/s916.filled.md" > /dev/null
shasum -a 256 README.md docs/0[1-8]*.md spec/*.md spec/grammar.ebnf examples/*.sal \
  review/gateway-model/gwmodel.py review/gateway-model/replay.py review/gateway-model/run-9.16.sh | sed 's#  # #' > "$TMPDIR/h916.txt"
test "$(wc -l < "$TMPDIR/h916.txt")" -eq 18
awk -v f="$TMPDIR/h916.txt" '/^@@HASHES@@$/ { while ((getline line < f) > 0) print line; next } { print }' "$TMPDIR/s916.filled.md" > "$TMPDIR/s916.final.md"
if grep -q '@@' "$TMPDIR/s916.final.md"; then echo "자리표시가 남았다"; grep -n '@@' "$TMPDIR/s916.final.md"; exit 1; fi
cat "$TMPDIR/s916.final.md" >> docs/09-conservative-review.md
grep -n '^## 9\.1[0-6]' docs/09-conservative-review.md
wc -l docs/09-conservative-review.md
