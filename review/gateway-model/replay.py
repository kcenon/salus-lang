#!/usr/bin/env python3
"""모델에서 전이 이름의 나열을 그대로 따라가며, 걸음마다 성질 검사 결과를 보인다.
사용: python3 -I replay.py <gwmodel.py가 받는 인자> -- 전이1 전이2 ... [끝 표지]
예: python3 -I replay.py new --oc=1 -- arrive0-h1 decide-link claimA
"""
import os
import sys

argv = sys.argv[1:]
# 구분자 앞은 모델 실행 조건이고 뒤는 적용할 전이 이름이다. 저장했던 조건과 같은 초기 상태에서만 경로를 검증할 수 있다.
cut = argv.index('--')
sys.argv = [sys.argv[0]] + argv[:cut]
steps = argv[cut + 1:]
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gwmodel as g  # noqa: E402

s = g.initial()
succ = g.successors(s)
checks = g.check_successors(s, succ)
# 마지막 표지가 있으면 전이를 따라가는 데 더해 해당 상태에서 요청한 위반까지 실제로 성립해야 한다.
expected_tail = steps.pop() if steps and steps[-1] in checks else None
for i, lab in enumerate(steps, 1):
    nxt = [(ns, v) for (l, ns, v) in succ if l == lab]
    if not nxt:
        print('%2d %-18s 이 상태에서 할 수 없는 전이' % (i, lab))
        print('   가능한 전이:', sorted(set(l for (l, _, _) in succ)))
        sys.exit(1)
    if len(nxt) > 1:
        print('%2d %-18s 같은 이름의 전이가 %d개다. 첫 번째를 따른다' % (i, lab, len(nxt)))
    s, v = nxt[0]
    succ = g.successors(s)
    checks = g.check_successors(s, succ)
    findings = (v or g.check_state(s), *checks.values())
    verdict = ' / '.join(filter(None, findings)) or '위반 없음'
    print('%2d %-18s %s' % (i, lab, verdict))
if expected_tail and not checks[expected_tail]:
    sys.exit('끝 상태가 경로의 %s 표지와 일치하지 않는다' % expected_tail)
print('끝 상태:')
for k in ('larch', 'earch', 'lfhir', 'efhir', 'task'):
    print('  %s = %r' % (k, getattr(s, k)))
for j, jb in enumerate(s.jobs):
    print('  job%d: st=%s h=%s dpat=%s dorg=%s archived=%s orig=%s fx=%s' % (
        j, jb.st, jb.h, jb.dpat, jb.dorg, jb.archived, jb.orig, jb.fx))
print('  폐기 전이:', [l for (l, _, _) in succ if l.startswith('discard')] or '없음')
