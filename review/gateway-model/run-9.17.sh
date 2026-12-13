#!/bin/zsh
# 09 §9.17의 실행. 두 줄을 나란히 돌리고 출력을 run-9.17/에 남긴다.
#   줄 1: 9.16과 같은 외부 쓰기 없는 범위(base.txt), 이어서 §9.17에서 더한 변형(new-mut.txt)
#   줄 2: 외부 쓰기를 넣은 범위와 9.16까지의 변형(foreign-mut.txt)
# 실행 전 모델의 SHA-256을 함께 적는다. 상한(900만 상태)에서 멈춘 범위는 출력에 "상한에서 멈춤"과 남은 큐가 나온다.
unsetopt BG_NICE
cd "$(dirname "$0")"
OUT=run-9.17
mkdir -p $OUT
shasum -a 256 gwmodel.py replay.py run-9.17.sh > $OUT/sha256.txt
run() {
  echo "### $*"
  local t0=$(date +%s)
  python3 -I gwmodel.py "$@" --cap=9000000 2>/dev/null | grep -v '^  \.\.\.'
  echo "elapsed=$(( $(date +%s) - t0 ))s"
}
lane1() {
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
  run new --oc=2 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1
  echo ALL-DONE
}
# 외부 쓰기와 규칙 제거 조건을 이 실행 묶음에서 확인한다. 기본 규칙의 결과와 섞이지 않도록 출력을 분리한다.
lane2() {
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2 --foreign=1
  run new --oc=1 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1 --foreign=1
  run new --oc=1 --rs=1 --hm=1 --dl=0 --infl=1 --fu=1 --foreign=1
  run new --oc=1 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1 --foreign=1
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=1 --merge --foreign=1
  echo FOREIGN-DONE
  for m in nolock noledger ufail nofence noreproc noqprec noconflict overwrite noexempt; do
    run new --oc=1 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1 --mut=$m
  done
  run new --oc=2 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1 --mut=nodid
  run new --oc=2 --rs=0 --hm=2 --dl=0 --infl=1 --fu=1 --mut=noa5
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2 --foreign=1 --mut=noknown
  run new --oc=2 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1 --mut=nodlbump
  run new --oc=1 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1 --foreign=1 --mut=nodlbump
  echo ALL-DONE
}
lane3() {
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2 --foreign=1 --mut=noqfx
  run new --oc=1 --rs=0 --hm=1 --dl=0 --infl=1 --fu=2 --foreign=1 --mut=nofxlose
  run new --oc=1 --rs=0 --hm=1 --dl=1 --infl=1 --fu=1 --mut=nowddiscard
  echo ALL-DONE
}
{ lane1 > $OUT/base.txt 2>&1; lane3 > $OUT/new-mut.txt 2>&1 } &
lane2 > $OUT/foreign-mut.txt 2>&1 &
wait
echo done
