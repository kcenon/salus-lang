#!/bin/zsh
# P-8을 덧붙인 검사로 기본 범위 5개를 다시 돌린다(gwmodel.py는 그대로)
cd "$(dirname "$0")"
M=gwmodel_p8.py
run() {
  echo "### $*"
  local t0=$(date +%s)
  python3 -I $M "$@" --cap=9000000 2>/dev/null | grep -v '^  \.\.\.'
  echo "elapsed=$(( $(date +%s) - t0 ))s"
}
run new --oc=1 --rs=1 --hm=1 --dl=1 --infl=1 --fu=1
run new --oc=2 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1
run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=2 --fu=2
run new --oc=1 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1 --merge
run new --oc=2 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1
echo ALL-DONE
