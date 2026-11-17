#!/usr/bin/env python3
"""gwmodel.py를 고치지 않고 성질 P-8을 덧붙여 돌린다.

P-8: 정정 과업이 닫힐 때, FHIR의 검사 반영 기록은 정정 결정의 결과와 같다(대상 변경·유지는 그 환자로 반영됨,
철회는 철회됨, 또는 바깥에 아무것도 없었으면 확정된 없음).
과업이 닫히는 것은 normalize가 task를 None으로 바꿀 때뿐이므로, 전이 앞뒤의 task를 비교해 닫힘을 찾는다.
사용: python3 -I gwmodel_p8.py <gwmodel.py와 같은 인자>
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # -I가 뺀 이 디렉터리(직접 만든 gwmodel.py만 있다)
import gwmodel as g  # noqa: E402

_orig = g.successors


def _decision(s, lab):
    if s.task is not None and s.task[1] is not None:
        return s.task[1], s.task[2]
    m = re.match(r'human-([YW])(\d)$', lab)   # 같은 전이에서 사람이 결정하고 곧바로 닫힌 경우
    return (m.group(1), int(m.group(2))) if m else (None, None)


def successors(s):
    out = []
    for lab, ns, v in _orig(s):
        if v is None and s.task is not None and ns.task is None:
            kind, p = _decision(s, lab)
            if kind is not None:
                # 철회 결정은 바깥에 아무것도 없으면(확정된 없음) 쓰지 않고 끝난다. 그래서 철회됨과 확정된 없음을 모두 받아들인다
                ok = [{('yes', g.surv(ns, p))}] if kind == 'Y' else [{('wd', 0)}, {('none', 0)}]
                got = set(g.conn(ns, x) for x in ns.lfhir)
                if got not in ok:
                    v = 'P-8: 정정 과업이 닫혔는데 FHIR 기록이 정정 결정과 다르다'
        out.append((lab, ns, v))
    return out


g.successors = successors
g.main()
