"""09 §9.16 2단계: 알 수 없는 보관 내용의 규칙을 넣는다.
- 본 보관소에 있음이 확정된 것은 그 원본에서 나온 내용일 때뿐이다
- 알 수 없는 내용과 충돌한 작업(fx)은 어느 결정으로도 보관하지 않는다. 사람의 결정은 그 작업을 보관 불가(FX, 원본 보존)로 끝낸다
- 원본은 사람의 명시적인 폐기로만 지운다. 검사 단위의 비교에서는 사람이 다루기 전까지 어느 결정과도 다른 연결로 본다
'noknown'은 이 규칙을 빼고 §9.15처럼 다룬다.
사용: python3 -I patch_rules.py <gwmodel.py>"""
import sys

p = sys.argv[1]
t = open(p, encoding='utf-8').read()
R = [
    ("N, R, Q, L, AR, RP, SD, RG, NC, WD, DL, END = (\n    'N', 'R', 'Q', 'L', 'AR', 'RP', 'SD', 'RG', 'NC', 'WD', 'DL', 'END')",
     "N, R, Q, L, AR, RP, SD, RG, NC, WD, DL, END, FX = (\n    'N', 'R', 'Q', 'L', 'AR', 'RP', 'SD', 'RG', 'NC', 'WD', 'DL', 'END', 'FX')"),
    ("Job = namedtuple('Job', 'st h drev dpat dorg mark started archived qr resp apre dlf cep did hp sto orig')",
     "Job = namedtuple('Job', 'st h drev dpat dorg mark started archived qr resp apre dlf cep did hp sto orig fx')"),
    ("    job = Job(N, 0, -1, 0, '', False, False, False, '', None, None, None, 0, 0, 0, 0, False)",
     "    job = Job(N, 0, -1, 0, '', False, False, False, '', None, None, None, 0, 0, 0, 0, False, False)"),
    ("def arch_present_confirmed(s, j):\n    poss, _acc = s.larch[j]\n    return len(poss) == 1 and 0 not in poss",
     "def arch_present_confirmed(s, j):\n    \"\"\"본 보관소에 그 원본에서 나온 내용이 있음이 확정되었다. 알 수 없는 내용은 들지 않는다(§9.16).\"\"\"\n"
     "    poss, _acc = s.larch[j]\n    if FOREIGN in poss and 'noknown' not in MUT:\n        return False\n    return len(poss) == 1 and 0 not in poss"),
    ("        for c in poss:\n            if c == 0:\n                continue\n            if acc == -1:",
     "        for c in poss:\n            if c == 0 or acc == -2:\n                continue      # -2: 사람이 보관 불가로 다룬 알 수 없는 내용\n            if acc == -1:"),
    ("    v = None\n    if NEW and s.task is not None and not is_task_decision(s, j):\n        v = 'P-4: 정정 과업이 열린 검사에서 자동 착수(보관)'",
     "    if NEW and jb.fx and 'noknown' not in MUT:\n"
     "        return [('claimA-foreign', hold(s, j, 'F'), None)]   # 알 수 없는 내용과 충돌한 작업은 어느 결정으로도 보관하지 않는다\n"
     "    v = None\n    if NEW and s.task is not None and not is_task_decision(s, j):\n        v = 'P-4: 정정 과업이 열린 검사에서 자동 착수(보관)'"),
    ("        _pres, cur = s.earch[j]\n        s2 = set_larch(s, j, (frozenset([cur]), acc))\n        s2 = set_job(s2, j, jb._replace(archived=True, resp=None))",
     "        _pres, cur = s.earch[j]\n        s2 = set_larch(s, j, (frozenset([cur]), acc))\n"
     "        if cur == FOREIGN and 'noknown' not in MUT:\n"
     "            s2 = set_job(s2, j, jb._replace(fx=True, resp=None))   # 알 수 없는 내용: 이 원본의 보관본이 아니다\n"
     "        else:\n"
     "            s2 = set_job(s2, j, jb._replace(archived=True, resp=None))"),
    ("        poss = s.larch[k][0]\n        if kind == 'Y':\n",
     "        poss = s.larch[k][0]\n"
     "        if jb.fx and 'noknown' not in MUT and not (kind == 'W' and fhir_pending):\n"
     "            # 알 수 없는 내용과 충돌한 작업은 보관 불가로 끝난다. 원본은 명시적인 폐기까지 둔다\n"
     "            s2 = set_job(s2, k, jb._replace(st=FX, mark=False, qr='', resp=None, did=did))\n"
     "            continue\n"
     "        if kind == 'Y':\n"),
    ("    for k in range(NJOBS):\n        if (listed >> k) & 1 and s.jobs[k].st not in (RG, WD, END):\n            return s",
     "    for k in range(NJOBS):\n        if (listed >> k) & 1 and s.jobs[k].st not in (RG, WD, END, FX):\n            return s"),
    ("        if (listed >> k) & 1 and arch_present_confirmed(s2, k):\n            poss, _acc = s2.larch[k]\n            s2 = set_larch(s2, k, (poss, p if kind == 'Y' else -1))",
     "        if (listed >> k) & 1 and arch_present_confirmed(s2, k):\n            poss, _acc = s2.larch[k]\n            s2 = set_larch(s2, k, (poss, p if kind == 'Y' else -1))\n"
     "        elif (listed >> k) & 1 and FOREIGN in s2.larch[k][0] and 'noknown' not in MUT:\n"
     "            s2 = set_larch(s2, k, (s2.larch[k][0], -2))   # 사람이 다뤘다. 그 객체는 기관의 PACS 절차로 넘어간다"),
    ("def t_foreign(s):",
     "def t_discard(s):\n    \"\"\"사람의 명시적인 폐기. 보관 불가로 끝난 작업의 원본을 지운다.\"\"\"\n"
     "    out = []\n    for k, jb in enumerate(s.jobs):\n        if jb.orig and (jb.st == FX or (jb.st == WD and jb.fx)):\n"
     "            out.append(('discard%d' % k, set_job(s, k, jb._replace(st=END, orig=False)), None))\n"
     "    return out\n\n\ndef t_foreign(s):"),
    ("    if s.fw > 0:\n        out += t_foreign(s)\n",
     "    if s.fw > 0:\n        out += t_foreign(s)\n    if NEW:\n        out += t_discard(s)\n"),
]
# 보관 내용이 불명인 경우의 판정 규칙을 도입한 변경이다. 일치해야 할 이전 소스를 확인한 뒤 모델을 갱신한다.
for a, b in R:
    n = t.count(a)
    assert n == 1, (n, a[:60])
    t = t.replace(a, b)
open(p, 'w', encoding='utf-8').write(t)
print('ok', len(R))
