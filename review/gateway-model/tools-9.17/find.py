#!/usr/bin/env python3
"""모델(gwmodel.py)의 상태 공간을 너비 우선으로 돌며, 조건을 만족하는 첫 상태까지의 최단 경로를 보인다.
모델을 고치지 않고 import만 한다. 위반이 난 상태는 main()처럼 더 펼치지 않는다.
사용: python3 -I find.py <조건> <gwmodel.py가 받는 인자>
조건:
  wd-orig-nofx      철회됨으로 끝나 과업이 닫혔고 원본이 남았는데 보관 불가 표지가 없고, 기록은 알 수 없는 내용으로 확정됨(5차 지적 1)
  claim-on-foreign  기록이 알 수 없는 내용으로 확정된 작업이 보관을 착수함(전이 조건, 5차 지적 1의 재배정)
  wd-fx-discard     철회됨, 원본이 남음, 보관 불가 표지 있음, 폐기 전이가 있음(5차 지적 2)
  wd-orig-none      철회됨으로 끝나 과업이 닫혔고 원본이 남았는데 본 보관소 기록은 확정된 없음(작성자가 의심한 경우)
  wd-orig-own       철회됨으로 끝나 과업이 닫혔고 원본이 남았는데 기록은 이 원본의 내용으로 확정됨(작성자가 의심한 경우)
"""
import os
import sys
from collections import deque

COND = sys.argv[1]
sys.argv = [sys.argv[0]] + sys.argv[2:]
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import gwmodel as g  # noqa: E402


def closed_wd(s, k):
    jb = s.jobs[k]
    return s.task is None and jb.st == g.WD and jb.orig


def state_match(s, succ):
    for k, jb in enumerate(s.jobs):
        poss = s.larch[k][0]
        if COND == 'wd-orig-nofx' and closed_wd(s, k) and not jb.fx and poss == frozenset([g.FOREIGN]):
            return k
        if COND == 'wd-fx-discard' and jb.st == g.WD and jb.orig and jb.fx and \
                any(lab == 'discard%d' % k for (lab, _n, _v) in succ):
            return k
        if COND == 'wd-orig-none' and closed_wd(s, k) and poss == frozenset([0]):
            return k
        if COND == 'wd-orig-own' and closed_wd(s, k) and len(poss) == 1 and 0 not in poss and g.FOREIGN not in poss:
            return k
    return None


# 어떤 관측은 상태 하나로 구분되지 않는다. 전이 전후 상태와 전이 이름을 함께 보아 찾는 사건을 식별한다.
def trans_match(s, lab, ns):
    if COND != 'claim-on-foreign' or not lab.startswith('claimA'):
        return None
    for k in range(g.NJOBS):
        if s.jobs[k].st == g.L and ns.jobs[k].st == g.AR and s.larch[k][0] == frozenset([g.FOREIGN]):
            return k
    return None


def trace(parent, s):
    path = []
    while parent[s] is not None:
        s, lab = parent[s]
        path.append(lab)
    return list(reversed(path))


def show(s, k):
    jb = s.jobs[k]
    print('  job%d: st=%s orig=%s fx=%s archived=%s dorg=%s larch=%r earch=%r' % (
        k, jb.st, jb.orig, jb.fx, jb.archived, jb.dorg, s.larch[k], s.earch[k]))
    print('  task=%r lfhir=%r efhir=%r' % (s.task, s.lfhir, s.efhir))
    print('  폐기 전이:', [lab for (lab, _n, _v) in g.successors(s) if lab.startswith('discard')] or '없음')


init = g.initial()
parent = {init: None}
q = deque([init])
while q:
    s = q.popleft()
    succ = g.successors(s)
    k = state_match(s, succ)
    if k is not None:
        p = trace(parent, s)
        print('찾음(%d걸음, 상태 %d개 탐색): %s' % (len(p), len(parent), ' '.join(p)))
        show(s, k)
        sys.exit(0)
    for lab, ns, v in succ:
        k = trans_match(s, lab, ns)
        if k is not None:
            p = trace(parent, s) + [lab]
            print('찾음(%d걸음, 상태 %d개 탐색): %s' % (len(p), len(parent), ' '.join(p)))
            show(ns, k)
            sys.exit(0)
        if v is None:
            v = g.check_state(ns)
        if v or ns in parent:
            continue
        parent[ns] = (s, lab)
        q.append(ns)
print('없음(상태 %d개 전수)' % len(parent))
