#!/bin/zsh
# 09 §9.15의 실행. 두 줄(기본 범위, 규칙 제거 변형)을 나란히 돌리고 출력을 run-9.15/에 남긴다.
# 실행 전 모델의 SHA-256을 함께 적는다. 상한(900만 상태)에서 멈춘 범위는 출력에 "상한에서 멈춤"과 남은 큐가 나온다.
cd "$(dirname "$0")"
OUT=run-9.15
mkdir -p $OUT
shasum -a 256 gwmodel.py replay.py run-9.15.sh > $OUT/sha256.txt
run() {
  echo "### $*"
  local t0=$(date +%s)
  python3 -I gwmodel.py "$@" --cap=9000000 2>/dev/null | grep -v '^  \.\.\.'
  echo "elapsed=$(( $(date +%s) - t0 ))s"
}
# 기본 규칙의 실행을 모아 별도 출력에 둔다. 규칙을 하나씩 제거한 변형의 결과와 대조할 기준이다.
base() {
  run old --oc=1 --rs=0 --hm=0 --dl=0 --infl=0
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2
  run new --oc=1 --rs=1 --hm=1 --dl=1 --infl=1 --fu=1
  run new --oc=1 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1
  run new --oc=1 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1
  run new --oc=2 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=2 --fu=2
  run new --oc=1 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1 --merge
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=1 --merge
  run new --oc=2 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1
  echo ALL-DONE
}
muts() {
  for m in nolock noledger ufail nofence noreproc noqprec noconflict overwrite noexempt; do
    run new --oc=1 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1 --mut=$m
  done
  run new --oc=2 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1 --mut=nodid
  run new --oc=2 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1 --mut=noa5
  echo ALL-DONE
}
base > $OUT/base.txt 2>&1 &
muts > $OUT/mut.txt 2>&1 &
wait
echo done
