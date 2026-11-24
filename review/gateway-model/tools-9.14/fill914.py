"""모델 실행 기록에서 9.14의 표 두 개를 만들어 초안의 자리표시를 채운다.
사용: python3 -I fill914.py <final4.txt> <final_p8.txt> <s914.md> <gwmodel.sha256> <gwmodel_p8.sha256>"""
import re
import sys

log4, logp8, draft, shaf, sha8f = sys.argv[1:6]


def parse(path):
    runs, cur = [], None
    lines = open(path, encoding='utf-8').read().split('\n')
    assert 'ALL-DONE' in lines, path + ': 실행이 끝나지 않았다'
    for ln in lines:
        if ln.startswith('### '):
            cur = {'args': ln[4:], 'viol': [], 'states': None, 'full': None, 'sec': None}
            runs.append(cur)
        elif cur is None:
            continue
        elif ln.startswith('mode='):
            m = re.search(r'states=(\d+) \((.+)\)', ln)
            cur['states'], cur['full'] = int(m.group(1)), m.group(2) == '전수'
        elif ln.startswith('위반: '):
            cur['viol'].append([ln[4:], None])
        elif ln.startswith('  최단 경로('):
            cur['viol'][-1][1] = int(re.search(r'\((\d+)걸음\)', ln).group(1))
        elif ln.startswith('elapsed='):
            cur['sec'] = int(ln[8:-1])
    for r in runs:
        assert r['states'] is not None, r['args']
    return runs


def arg(a, k):
    m = re.search(r'--%s=(\d+)' % k, a)
    return int(m.group(1)) if m else None


# 실행에 주어진 상한을 결과와 함께 표시한다. 제한에서 멈춘 탐색과 전체 상태를 소진한 탐색은 해석이 다르다.
def bounds(a):
    parts = []
    for k, name in [('oc', '오더 변경'), ('rs', '재시작'), ('hm', '사람의 정정'), ('dl', '사장 큐'), ('infl', '늦게 도착하는 요청')]:
        v = arg(a, k)
        if v:
            parts.append('%s %d' % (name, v))
    if '--merge' in a:
        parts.insert(1, 'A40 1')
    parts.append('FHIR 불확실 %d' % arg(a, 'fu'))
    return ', '.join(parts)


def states(r):
    return '{:,}'.format(r['states']) + ('' if r['full'] else '(상한에서 멈춤)')


def result(r, only=None):
    vs = [(v, n) for v, n in r['viol'] if only is None or v.startswith(only)]
    if not vs:
        return '위반 없음'
    return '; '.join('%s(%d걸음)' % (v.split(':')[0], n) for v, n in vs)


runs4, runs8 = parse(log4), parse(logp8)
p8 = {r['args']: r for r in runs8}
base = [r for r in runs4 if '--mut=' not in r['args']]
muts = [r for r in runs4 if '--mut=' in r['args']]

t1 = ['모든 범위에 작업 둘(헤더 환자 1·2)과 검사 하나가 들어 있다. "사람의 정정"은 정정 과업에서 사람이 내리는 결정(대상 변경, 철회)이다. '
      'P-1~P-5는 모델 파일로, P-8은 덧붙인 검사 파일로 같은 범위를 따로 돌린 결과다. 상한에서 멈춘 범위는 그 상태 수까지만 본 것이다. 시간은 이 기계에서 한 번 돌린 값이다.', '',
      '| 범위 | 상태 수 | P-1~P-5 | P-8 | 시간 |', '|---|---|---|---|---|',
      '| 옛 규칙(v0.1.2), 오더 변경 1 | 6,143 | P-1 위반(보관 9걸음, 등록 17걸음) | 해당 없음 | 재지 않음 |',
      '| 오더 변경 1, 사람의 정정 1, 늦게 도착하는 요청 1, FHIR 불확실 2 | 659,683 | 위반 없음 | 위반 없음 | 재지 않음 |']
for r in base:
    q = p8[r['args']]
    assert q['states'] == r['states'] or q['viol'], (r['args'], r['states'], q['states'])
    t1.append('| %s | %s | %s | %s | %d초 |' % (bounds(r['args']), states(r), result(r), result(q, 'P-8'), r['sec']))

label = {
    'nolock': ('정정 과업의 잠금', '—'),
    'noledger': ('검사 반영 기록과의 비교', 'Y1, R-01'),
    'ufail': ('불확실과 실패의 구분', 'Y2, R-02'),
    'nofence': ('FHIR 쓰기의 버전 조건', '—'),
    'noreproc': ('재처리의 판 확인', 'M-1, R-05'),
    'noqprec': ('조회의 조건 버전', 'Z-08, R-16'),
    'nodid': ('FHIR 쓰기의 결정 ID', 'M-2, R-06'),
}
t2 = ['| 뺀 규칙 | 범위 | 상태 수 | 결과 | 해당하는 반례 |', '|---|---|---|---|---|']
for r in muts:
    m = re.search(r'--mut=(\w+)', r['args']).group(1)
    name, ref = label[m]
    res = result(r)
    if m == 'nodid':   # P-8 검사로 같은 범위를 따로 돌린 결과(6,014,753개 상태, 전수)
        res = 'P-1~P-5는 위반 없음. P-8 위반(24걸음)'
    t2.append('| %s | %s | %s | %s | %s |' % (name, bounds(r['args']), states(r), res, ref))

sha = open(shaf, encoding='utf-8').read().split()[0]
sha8 = open(sha8f, encoding='utf-8').read().split()[0]
t = open(draft, encoding='utf-8').read()
for k, v in (('@@MODEL_TABLE@@', '\n'.join(t1)), ('@@MUT_TABLE@@', '\n'.join(t2)),
             ('@@MODEL_SHA@@', sha), ('@@P8_SHA@@', sha8), ('@@OLD_ARCHIVE@@', '9')):
    assert t.count(k) == 1, k
    t = t.replace(k, v)
open(draft, 'w', encoding='utf-8').write(t)
print('\n'.join(t1))
print()
print('\n'.join(t2))
