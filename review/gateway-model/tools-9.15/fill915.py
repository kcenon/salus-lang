"""run-9.15의 원시 출력으로 9.15 초안의 표를 채운다.
사용: python3 -I fill915.py <run-9.15 디렉터리> <s915.md> <출력 파일>"""
import re
import sys

rundir, draft, out = sys.argv[1:4]


# 원시 실행 블록에서 모드·상태 수·위반을 읽는다. 출력에 남은 상한 도달 여부도 표를 만들 때 함께 보존한다.
def parse(path):
    runs, cur = [], None
    lines = open(path, encoding='utf-8').read().split('\n')
    assert 'ALL-DONE' in lines, path + ': 실행이 끝나지 않았다'
    for ln in lines:
        if ln.startswith('### '):
            cur = {'args': ln[4:], 'viol': [], 'states': None, 'full': None, 'queue': None, 'sec': None}
            runs.append(cur)
        elif cur is None:
            continue
        elif ln.startswith('mode='):
            m = re.search(r'states=(\d+) \((.+)\)', ln)
            cur['states'], cur['full'] = int(m.group(1)), m.group(2) == '전수'
            q = re.search(r'큐에 (\d+)개', m.group(2))
            cur['queue'] = int(q.group(1)) if q else None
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


def bounds(a):
    if a.startswith('old'):
        return '옛 규칙(v0.1.2), 오더 변경 1'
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
    s = '{:,}'.format(r['states'])
    return s + ' | 전수' if r['full'] else s + ' | 상한(큐에 {:,}개 남음)'.format(r['queue'])


def result(r):
    if not r['viol']:
        return '위반 없음'
    return '; '.join('%s(%d걸음)' % (v.split(':')[0], n) for v, n in r['viol'])


base = parse(rundir + '/base.txt')
muts = parse(rundir + '/mut.txt')
t1 = ['| 범위 | 상태 수 | 탐색 | 결과 | 시간 |', '|---|---|---|---|---|']
for r in base:
    t1.append('| %s | %s | %s | %d초 |' % (bounds(r['args']), states(r), result(r), r['sec']))

label = {
    'nolock': ('정정 과업의 잠금', '—'),
    'noledger': ('검사 반영 기록과의 비교', 'Y1, R-01'),
    'ufail': ('불확실과 실패의 구분', 'Y2, R-02'),
    'nofence': ('FHIR 쓰기의 버전 조건', '—'),
    'noreproc': ('재처리의 판 확인', 'M-1, R-05'),
    'noqprec': ('조회의 조건 버전', 'Z-08, R-16'),
    'noconflict': ('본 보관소의 내용 충돌(9.14처럼 내용을 보지 않음)', 'W1, R-20'),
    'overwrite': ('착수가 기록을 덮어쓰지 않음(9.14처럼 덮어씀)', 'W1, R-20'),
    'noexempt': ('정정 결정의 비교 면제', 'Z-01, R-11'),
    'nodid': ('FHIR 쓰기의 결정 ID', 'M-2, R-06'),
    'noa5': ('철회가 FHIR의 불확실을 나름', 'A-5, R-22'),
}
t2 = ['| 뺀 규칙 | 상태 수 | 탐색 | 결과 | 해당하는 반례 |', '|---|---|---|---|---|']
for r in muts:
    m = re.search(r'--mut=(\w+)', r['args']).group(1)
    name, ref = label[m]
    t2.append('| %s | %s | %s | %s |' % (name, states(r), result(r), ref))
    assert r['viol'], '변형 %s에서 위반이 나오지 않았다' % m

t = open(draft, encoding='utf-8').read()
for k, v in (('@@BASE_TABLE@@', '\n'.join(t1)), ('@@MUT_TABLE@@', '\n'.join(t2))):
    assert t.count(k) == 1, k
    t = t.replace(k, v)
open(out, 'w', encoding='utf-8').write(t)
print('\n'.join(t1))
print()
print('\n'.join(t2))
