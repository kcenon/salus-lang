#!/usr/bin/env python3
"""9.16과 9.17의 상태 수 차이를 원인별로 나눠 보려고, 9.17의 수정을 묶음별로 되돌린 모델의 상태 수를 센다(분석용).
gwmodel.py를 고치지 않고 import한다. 탐색은 main()과 같다. 다만 P-9 위반은 가지치기하지 않고 계속 펼친다.
되돌린 모델이 9.16처럼 펼쳐지게 하려는 것이다. P-9는 check_state의 마지막 검사이므로 다른 위반을 가리지 않는다.
P-10과 P-6a는 main()에서도 가지치기하지 않는다. 그 밖의 위반은 main()처럼 가지치기한다.
수정의 묶음:
  ㄱ 조회의 분류와 결정의 효력 상실(U1, A-11): --mut=noqfx,nofxlose 로 되돌린다
  ㄴ 폐기의 확대(U2, A-10): --mut=nowddiscard 로 되돌린다
사용: python3 -I attrib.py <gwmodel.py가 받는 인자>"""
import os
import sys
from collections import deque

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import gwmodel as g  # noqa: E402

# 각 규칙 묶음을 바꾼 경우에도 같은 초기 상태에서 탐색해야 방문 상태 수의 차이를 그 묶음과 연결할 수 있다.
init = g.initial()
seen = {init}
q = deque([init])
found = set()
capped = False
while q:
    s = q.popleft()
    for lab, ns, v in g.successors(s):
        if v is None:
            v = g.check_state(ns)
        if v and v.startswith('P-9'):
            found.add('P-9')
            v = None
        if v:
            found.add(v.split(':')[0])
            continue
        if ns not in seen:
            seen.add(ns)
            q.append(ns)
    if len(seen) >= g.CAP:
        capped = True
        break
print('mut=%s' % (','.join(sorted(g.MUT)) or '-'))
print('mode=%s states=%d %s' % (g.MODE, len(seen), '(상한에서 멈춤, 큐에 %d개 남음)' % len(q) if capped else '(전수)'))
print('가지치기하거나 지나친 위반: %s' % (', '.join(sorted(found)) or '없음'))
