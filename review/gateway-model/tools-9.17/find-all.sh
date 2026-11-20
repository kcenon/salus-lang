#!/bin/zsh
# 5차 검토의 지적과 작성자가 의심한 경우를 3571b15의 모델에서 찾는다. 출력은 $1 디렉터리에 남긴다.
cd "$(dirname "$0")"
# 탐색 조건별 경로를 지정된 출력 디렉터리에 남긴다. 한 조건의 반례가 다른 조건의 기록을 덮지 않게 한다.
OUT=$1
mkdir -p $OUT
B=(--oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2 --foreign=1)
for c in wd-orig-nofx claim-on-foreign wd-fx-discard wd-orig-none wd-orig-own; do
  python3 -I find.py $c new $B > $OUT/$c.txt 2>&1 &
done
wait
echo done
