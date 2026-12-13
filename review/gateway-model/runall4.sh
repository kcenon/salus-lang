#!/bin/zsh
# 다시 만든 최종 모델: 범위별 전수 탐색과 규칙 제거 변형. 범위마다 걸린 시간을 적는다
cd "$(dirname "$0")"
M=gwmodel.py
# 실행 조건을 먼저 인쇄해 뒤의 상태 수·위반이 어느 경우에서 나온 결과인지 남긴다.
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
for m in nolock noledger ufail nofence noreproc noqprec; do
  run new --oc=1 --rs=1 --hm=1 --dl=1 --infl=1 --fu=1 --mut=$m
done
run new --oc=2 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1 --mut=nodid
echo ALL-DONE
