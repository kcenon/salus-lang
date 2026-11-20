"""09 §9.16 1단계: 외부 쓰기 사건과 강화한 P-7을 모델에 넣는다. 규칙은 바꾸지 않는다.
- 외부 쓰기: 게이트웨이가 보낸 적 없는 내용(FOREIGN)이 같은 SOP Instance UID로 본 보관소의 빈 자리에 들어간다
- P-7: 폐기하지 않은 영상은 격리 저장소에 원본이 있거나, 본 보관소에 그 원본에서 나온 내용이 있다
- 외부 내용은 게이트웨이가 만든 연결이 아니므로 P-1의 판단에 넣지 않고, P-2에서는 언제나 가능한 상태로 본다
사용: python3 -I patch_env.py <gwmodel.py>"""
import sys

p = sys.argv[1]
t = open(p, encoding='utf-8').read()
R = [
    ("FU = _opt('fu', 2)\n",
     "FU = _opt('fu', 2)\nFW = _opt('foreign', 0)\nFOREIGN = 9      # 게이트웨이가 보낸 적 없는 내용(같은 UID의 다른 객체)\n"),
    ("St = namedtuple('St', 'orev opat merged jobs larch lfhir fpre batch task earch efhir infl oc rs hm mg dl tep dseq lreq fu')",
     "St = namedtuple('St', 'orev opat merged jobs larch lfhir fpre batch task earch efhir infl oc rs hm mg dl tep dseq lreq fu fw')"),
    ("        if pres and j != exclude_j:\n            acc = s.larch[j][1]\n            if acc == -1:\n                continue",
     "        if pres and j != exclude_j:\n            acc = s.larch[j][1]\n            if acc == -1 or c == FOREIGN:\n                continue      # 외부 내용은 게이트웨이가 만든 연결이 아니다"),
    ("        if (cur if pres else 0) not in poss:\n",
     "        if (cur if pres else 0) not in poss and not (pres and cur == FOREIGN):\n"),
    ("        if jb.st not in (N, END) and not jb.orig and not s.earch[k][0]:\n            return 'P-7: 폐기하지 않은 영상이 본 보관소에도 격리 저장소에도 없다'",
     "        pres, cur = s.earch[k]\n"
     "        if jb.st not in (N, END) and not jb.orig and not (pres and cur != FOREIGN):\n"
     "            return 'P-7: 폐기하지 않은 영상의 원본이 격리 저장소에 없고, 본 보관소에도 그 원본에서 나온 내용이 없다'"),
    ("    if s.rs > 0:\n        out += t_restart(s)\n",
     "    if s.rs > 0:\n        out += t_restart(s)\n    if s.fw > 0:\n        out += t_foreign(s)\n"),
    ("def t_restart(s):",
     "def t_foreign(s):\n    \"\"\"다른 시스템이 같은 SOP Instance UID로 다른 객체를 본 보관소의 빈 자리에 쓴다.\"\"\"\n"
     "    out = []\n    for k, (pres, _c) in enumerate(s.earch):\n        if not pres and s.jobs[k].st != N:\n"
     "            out.append(('foreign%d' % k, set_earch(s, k, (True, FOREIGN))._replace(fw=s.fw - 1), None))\n"
     "    return out\n\n\ndef t_restart(s):"),
    ("              oc=OC, rs=RS, hm=HM, mg=(1 if MERGE else 0), dl=DLB, tep=0, dseq=0, lreq=(), fu=FU)",
     "              oc=OC, rs=RS, hm=HM, mg=(1 if MERGE else 0), dl=DLB, tep=0, dseq=0, lreq=(), fu=FU, fw=FW)"),
]
# 다른 시스템이 같은 UID의 객체를 쓰는 환경 사건을 추가한 역사적 패치다. 치환 전의 모델 조각까지 보관해 변경이 적용되는 판을 특정한다.
for a, b in R:
    n = t.count(a)
    assert n == 1, (n, a[:60])
    t = t.replace(a, b)
open(p, 'w', encoding='utf-8').write(t)
print('ok', len(R))
