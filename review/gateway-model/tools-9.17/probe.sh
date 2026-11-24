#!/bin/zsh
# 전체 실행 전의 탐침. 고친 모델과 새 변형을 작은 범위에서 돌린다. 출력은 $1 디렉터리에 남긴다(기록용이 아니다)
cd "$(dirname "$0")/.."
# 기본 조건과 외부 쓰기 조건을 분리해 저장한다. 같은 UID라도 외부 객체가 개입한 결과를 따로 읽기 위해서다.
OUT=$1
mkdir -p $OUT
F=(--oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2 --foreign=1)
B=(--oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2)
python3 -I gwmodel.py new $F --cap=9000000 > $OUT/fixed-foreign.txt 2>&1 &
python3 -I gwmodel.py new $B --cap=9000000 > $OUT/fixed-base.txt 2>&1 &
python3 -I gwmodel.py new $F --mut=noqfx --cap=9000000 > $OUT/noqfx.txt 2>&1 &
python3 -I gwmodel.py new $B --mut=nowddiscard --cap=9000000 > $OUT/nowddiscard.txt 2>&1 &
python3 -I gwmodel.py new $F --mut=nofxlose --cap=9000000 > $OUT/nofxlose.txt 2>&1 &
wait
grep -h -v '^  \.\.\.' $OUT/*.txt
