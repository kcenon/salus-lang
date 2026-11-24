#!/bin/sh
# 09에 9.14를 붙이고, 09를 뺀 15개 파일의 SHA-256을 기록한다
# 이전 검토에서 작성한 표와 해시를 문서에 붙이는 보존용 절차다. 중간 단계가 실패하면 불완전한 결과를 이어 쓰지 않는다.
set -e
cd /Users/raphael/Sources/salus-lang
SP=/private/tmp/claude-501/-Users-raphael-Sources/a6105892-ea60-41d1-9993-b7cbfdf24a85/scratchpad
grep -q '^## 9.14' docs/09-conservative-review.md && { echo "9.14가 이미 있다"; exit 1; }
shasum -a 256 README.md docs/0[1-8]*.md spec/*.md spec/grammar.ebnf examples/*.sal | sed 's#  # #' > "$SP/final-hashes-914.txt"
test "$(wc -l < "$SP/final-hashes-914.txt")" -eq 15
awk -v f="$SP/final-hashes-914.txt" '/^@@HASHES@@$/ { while ((getline line < f) > 0) print line; next } { print }' "$SP/s914.md" > "$SP/s914.final.md"
if grep -q '@@' "$SP/s914.final.md"; then echo "자리표시가 남았다"; grep -n '@@' "$SP/s914.final.md"; exit 1; fi
cat "$SP/s914.final.md" >> docs/09-conservative-review.md
grep -n '^## 9\.1[0-4]' docs/09-conservative-review.md
wc -l docs/09-conservative-review.md
