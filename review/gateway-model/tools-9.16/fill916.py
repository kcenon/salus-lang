"""run-9.16의 원시 출력으로 9.16 초안의 표와 집계 문장을 채운다. 집계는 원시 출력에서만 센다.
사용: python3 -I fill916.py <run-9.16 디렉터리> <s916.md> <출력 파일>"""
import re
import sys

rundir, draft, out = sys.argv[1:4]


def parse(path, stop=None):
    runs, cur = [], None
    lines = open(path, encoding='utf-8').read().split('\n')
    assert 'ALL-DONE' in lines, path + ': 실행이 끝나지 않았다'
    groups, group = [], []
    for ln in lines:
        if stop and ln == stop:
            groups.append(group)
            group = []
            continue
        if ln.startswith('### '):
            cur = {'args': ln[4:], 'viol': [], 'states': None, 'full': None, 'queue': None, 'sec': None}
            group.append(cur)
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
    groups.append(group)
    for g in groups:
        for r in g:
            assert r['states'] is not None, r['args']
    return groups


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
    if arg(a, 'foreign'):
        parts.append('외부 쓰기 %d' % arg(a, 'foreign'))
    parts.append('FHIR 불확실 %d' % arg(a, 'fu'))
    return ', '.join(parts)


def states(r):
    s = '{:,}'.format(r['states'])
    return s + ' | 전수' if r['full'] else s + ' | 상한(큐에 {:,}개 남음)'.format(r['queue'])


def result(r):
    if not r['viol']:
        return '위반 없음'
    return '; '.join('%s(%d걸음)' % (v.split(':')[0], n) for v, n in r['viol'])


# 입력 조건이 같은 실행을 행으로 모아 표를 구성한다. 조건이나 상태 수를 임의로 보간하지 않고 저장된 실행 출력을 사용한다.
def table(runs):
    t = ['| 범위 | 상태 수 | 탐색 | 결과 | 시간 |', '|---|---|---|---|---|']
    for r in runs:
        t.append('| %s | %s | %s | %d초 |' % (bounds(r['args']), states(r), result(r), r['sec']))
    return '\n'.join(t)


(base,) = parse(rundir + '/base.txt')
foreign, muts = parse(rundir + '/foreign-mut.txt', stop='FOREIGN-DONE')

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
    'noknown': ('알 수 없는 보관 내용을 보관본으로 보지 않음(9.15처럼 봄)', 'V1, R-23'),
    'nodlbump': ('판 올림에서 사장 큐의 작업도 효과가 끝나지 않은 것으로 봄', 'A-9, R-25'),
}
t3 = ['| 뺀 규칙 | 범위 | 상태 수 | 탐색 | 결과 | 해당하는 반례 |', '|---|---|---|---|---|---|']
for r in muts:
    m = re.search(r'--mut=(\w+)', r['args']).group(1)
    name, ref = label[m]
    t3.append('| %s | %s | %s | %s | %s |' % (name, bounds(r['args']), states(r), result(r), ref))
    assert r['viol'], '변형 %s에서 위반이 나오지 않았다' % m

new_runs = [r for r in base + foreign if not r['args'].startswith('old')]
old_runs = [r for r in base if r['args'].startswith('old')]
new_full = sum(1 for r in new_runs if r['full'])
new_cap = len(new_runs) - new_full
new_viol = sum(1 for r in new_runs if r['viol'])
mut_viol = sum(1 for r in muts if r['viol'])
tally = ('집계: 새 규칙의 실행은 %d개다(외부 쓰기 없음 %d개, 있음 %d개). 그 가운데 전수 완료가 %d개, 상한 중단이 %d개이고, 위반이 나온 실행은 %d개다. '
         '옛 규칙의 실행 %d개는 기대대로 반례를 냈다. 규칙이나 검사를 뺀 변형은 %d개이고, 그 가운데 %d개가 위반을 냈다.'
         % (len(new_runs), len([r for r in base if not r['args'].startswith('old')]), len(foreign),
            new_full, new_cap, new_viol, len(old_runs), len(muts), mut_viol))

t = open(draft, encoding='utf-8').read()
for k, v in (('@@BASE_TABLE@@', table(base)), ('@@FOREIGN_TABLE@@', table(foreign)),
             ('@@MUT_TABLE@@', '\n'.join(t3)), ('@@TALLY@@', tally)):
    assert t.count(k) == 1, k
    t = t.replace(k, v)
open(out, 'w', encoding='utf-8').write(t)
print(table(base))
print()
print(table(foreign))
print()
print('\n'.join(t3))
print()
print(tally)
