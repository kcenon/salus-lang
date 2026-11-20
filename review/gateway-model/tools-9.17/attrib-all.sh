#!/bin/zsh
# 9.16과 9.17의 상태 수 차이를 원인별로 나눈다(분석용, 09 §9.17). 출력은 attrib-9.17/에 남긴다.
#   외부 쓰기 없음: 9.16에서 전수로 끝난 새 규칙 범위마다 폐기의 확대(ㄴ)만 되돌린다
#   외부 쓰기 있음: 9.16에서 전수로 끝난 범위마다 ㄱ만, ㄴ만, 둘 다 되돌린다
# 묶음 ㄱ(조회의 분류와 결정의 효력 상실)은 --mut=noqfx --mut=nofxlose, 묶음 ㄴ(폐기의 확대)은 --mut=nowddiscard다.
# --mut=는 인자마다 하나씩 넘긴다(쉼표로 묶으면 한 이름으로 읽힌다).
unsetopt BG_NICE
cd "$(dirname "$0")/.."
OUT=attrib-9.17
mkdir -p $OUT
shasum -a 256 gwmodel.py tools-9.17/attrib.py tools-9.17/attrib-all.sh > $OUT/sha256.txt
A=(--mut=noqfx --mut=nofxlose)
B=(--mut=nowddiscard)
run() {
  echo "### $*"
  local t0=$(date +%s)
  python3 -I tools-9.17/attrib.py "$@" --cap=9000000 2>&1
  echo "elapsed=$(( $(date +%s) - t0 ))s"
}
# 규칙 조합을 바꿔가며 상태 수의 차이를 측정한다. 어떤 묶음을 되돌렸는지가 각 실행의 결과에 함께 남는다.
combos() {
  run new "$@" $A
  run new "$@" $B
  run new "$@" $A $B
}
laneA() {
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2 $B
  run new --oc=1 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1 $B
  run new --oc=1 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1 $B
  run new --oc=2 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1 $B
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=2 --fu=2 $B
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=1 --merge $B
  run new --oc=2 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1 $B
  echo BASE-DONE
  combos --oc=1 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1 --foreign=1
  echo ALL-DONE
}
laneB() {
  combos --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2 --foreign=1
  combos --oc=1 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1 --foreign=1
  combos --oc=1 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1 --foreign=1
  echo ALL-DONE
}
laneA > $OUT/laneA.txt 2>&1 &
laneB > $OUT/laneB.txt 2>&1 &
wait
echo done
