"""run-9.17의 원시 출력으로 9.17 초안의 표와 집계 문장을 채운다. 집계는 원시 출력에서만 센다.
같은 범위의 9.16 상태 수(run-9.16)를 나란히 보인다. 변형도 전수 완료와 상한 중단을 나눠 센다(09 §9.17의 U4).
attrib-9.17(수정을 묶음별로 되돌린 상태 수)로 상태 수가 달라진 원인의 표도 채운다.
사용: python3 -I fill917.py <run-9.17 디렉터리> <run-9.16 디렉터리> <attrib-9.17 디렉터리> <s917.md> <출력 파일>"""
import re
import sys

rundir, prevdir, attdir, draft, out = sys.argv[1:6]


def parse(path, stop=None):
    cur = None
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
        elif ln.startswith('가지치기하거나 지나친 위반: '):
            cur['pruned'] = ln.split(': ', 1)[1]
        elif ln.startswith('  최단 경로('):
            cur['viol'][-1][1] = int(re.search(r'\((\d+)걸음\)', ln).group(1))
        elif ln.startswith('elapsed='):
            cur['sec'] = int(ln[8:-1])
    groups.append(group)
    for g in groups:
        for r in g:
            assert r['states'] is not None and r['sec'] is not None, r['args']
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


(base,) = parse(rundir + '/base.txt')
foreign, muts = parse(rundir + '/foreign-mut.txt', stop='FOREIGN-DONE')
(newmuts,) = parse(rundir + '/new-mut.txt')
(pbase,) = parse(prevdir + '/base.txt')
pforeign, pmuts = parse(prevdir + '/foreign-mut.txt', stop='FOREIGN-DONE')
prev = {r['args']: r for r in pbase + pforeign + pmuts}
same, diff, nocmp = [], [], []


# 이전 실험의 대응 행을 찾아 현재 상태 수와 비교한다. 조건이 다른 실행을 같은 표의 전후 수치로 취급하지 않게 한다.
def prev_cell(r):
    p = prev.get(r['args'])
    if p is None:
        return '—'
    if not (p['full'] and r['full']):
        nocmp.append(r['args'])       # 한쪽이라도 상한에서 멈췄으면 상태 수를 비교하지 않는다
    else:
        (same if p['states'] == r['states'] else diff).append(r['args'])
    return '{:,}'.format(p['states']) + ('' if p['full'] else '(상한)')


def table(runs):
    t = ['| 범위 | 상태 수 | 탐색 | 9.16의 상태 수 | 결과 | 시간 |', '|---|---|---|---|---|---|']
    for r in runs:
        t.append('| %s | %s | %s | %s | %d초 |' % (bounds(r['args']), states(r), prev_cell(r), result(r), r['sec']))
    return '\n'.join(t)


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
    'noqfx': ('조회가 알 수 없는 내용을 분류함(9.16처럼 분류하지 않음)', 'U1, R-26'),
    'nofxlose': ('알 수 없는 내용으로 붙잡을 때 정정 결정이 효력을 잃음', 'A-11, R-29'),
    'nowddiscard': ('원본이 남은 철회됨의 폐기(9.16의 조건으로 되돌림)', 'U2·A-10, R-27·R-28'),
}
allmuts = muts + newmuts
t3 = ['| 뺀 규칙 | 범위 | 상태 수 | 탐색 | 9.16의 상태 수 | 결과 | 해당하는 반례 |', '|---|---|---|---|---|---|---|']
for r in allmuts:
    m = re.search(r'--mut=(\w+)', r['args']).group(1)
    name, ref = label[m]
    t3.append('| %s | %s | %s | %s | %s | %s |' % (name, bounds(r['args']), states(r), prev_cell(r), result(r), ref))
    assert r['viol'], '변형 %s에서 위반이 나오지 않았다' % m

base_t, foreign_t = table(base), table(foreign)
new_runs = [r for r in base + foreign if not r['args'].startswith('old')]
old_runs = [r for r in base if r['args'].startswith('old')]
new_full = sum(1 for r in new_runs if r['full'])
new_viol = sum(1 for r in new_runs if r['viol'])
mut_full = sum(1 for r in allmuts if r['full'])
mut_viol = sum(1 for r in allmuts if r['viol'])
tally = ('집계: 새 규칙의 실행은 %d개다(외부 쓰기 없음 %d개, 있음 %d개). 그 가운데 전수 완료가 %d개, 상한 중단이 %d개이고, 위반이 나온 실행은 %d개다. '
         '옛 규칙의 실행 %d개는 기대대로 반례를 냈다. 규칙이나 검사를 뺀 변형의 실행은 %d개(9.16까지의 변형 %d개, 이 절에서 더한 변형 %d개)이고, '
         '그 가운데 전수 완료가 %d개, 상한 중단이 %d개다. 위반을 낸 변형은 %d개다.'
         % (len(new_runs), len([r for r in base if not r['args'].startswith('old')]), len(foreign),
            new_full, len(new_runs) - new_full, new_viol, len(old_runs),
            len(allmuts), len(muts), len(newmuts), mut_full, len(allmuts) - mut_full, mut_viol))
cmp_ = ('9.16과 같은 범위(변형 포함)는 %d개다. 그 가운데 두 판 모두 전수로 끝난 %d개에서, 상태 수가 9.16과 같은 것은 %d개, 다른 것은 %d개다. '
        '한쪽이라도 상한에서 멈춘 %d개는 상태 수를 비교하지 않았다.'
        % (len(same) + len(diff) + len(nocmp), len(same) + len(diff), len(same), len(diff), len(nocmp)))

# 상태 수가 달라진 원인: 9.17의 수정을 묶음별로 되돌린 상태 수(attrib-9.17)
abase, aforeign_and_base = parse(attdir + '/laneA.txt', stop='BASE-DONE')
(alaneB,) = parse(attdir + '/laneB.txt')
cur17 = {r['args']: r for r in base + foreign}
GA, GB = ' --mut=noqfx --mut=nofxlose', ' --mut=nowddiscard'


def key_of(a):
    return re.sub(r' --mut=\w+', '', a)


def cnt(r):
    return '{:,}'.format(r['states']) + ('' if r['full'] else '(상한)')


att = {}
for r in abase + aforeign_and_base + alaneB:
    assert r.get('pruned') is not None, r['args']
    k = key_of(r['args'])
    tag = ('A' if GA in r['args'] else '') + ('B' if GB in r['args'] else '')
    att.setdefault(k, {})[tag] = r
ta = ['| 범위 | 9.16 | 9.17 | ㄴ(폐기의 확대)만 되돌림 | 되돌린 값이 9.16과 같은가 |', '|---|---|---|---|---|']
tb = ['| 범위 | 9.16 | 9.17 | ㄱ만 되돌림 | ㄴ만 되돌림 | 둘 다 되돌림 | 둘 다 되돌린 값이 9.16과 같은가 | 둘 다 되돌렸을 때 지나친 위반 |',
      '|---|---|---|---|---|---|---|---|']
eq_a, eq_b, n_a, n_b = 0, 0, 0, 0
for k, d in att.items():
    p, c = prev[k], cur17[k]
    if '--foreign' not in k:
        r = d['B']
        same_ = (r['states'], r['full']) == (p['states'], p['full'])
        n_a += 1
        eq_a += same_
        ta.append('| %s | %s | %s | %s | %s |' % (bounds(k), cnt(p), cnt(c), cnt(r), '같다' if same_ else '다르다'))
    else:
        r = d['AB']
        same_ = (r['states'], r['full']) == (p['states'], p['full'])
        n_b += 1
        eq_b += same_
        tb.append('| %s | %s | %s | %s | %s | %s | %s | %s |' % (
            bounds(k), cnt(p), cnt(c), cnt(d['A']), cnt(d['B']), cnt(r), '같다' if same_ else '다르다', r['pruned']))
attrib = '외부 쓰기 없음:\n\n' + '\n'.join(ta) + '\n\n외부 쓰기 있음:\n\n' + '\n'.join(tb)
attrib_sum = ('되돌린 값이 9.16과 같은 범위: 외부 쓰기 없음 %d개 가운데 %d개, 외부 쓰기 있음 %d개 가운데 %d개.'
              % (n_a, eq_a, n_b, eq_b))

t = open(draft, encoding='utf-8').read()
for k, v in (('@@BASE_TABLE@@', base_t), ('@@FOREIGN_TABLE@@', foreign_t),
             ('@@MUT_TABLE@@', '\n'.join(t3)), ('@@TALLY@@', tally), ('@@COMPARE@@', cmp_),
             ('@@ATTRIB_TABLE@@', attrib), ('@@ATTRIB_SUM@@', attrib_sum)):
    assert t.count(k) == 1, k
    t = t.replace(k, v)
open(out, 'w', encoding='utf-8').write(t)
print(base_t, foreign_t, '\n'.join(t3), tally, cmp_, attrib, attrib_sum, sep='\n\n')
print('\n같음:', *same, sep='\n  ')
print('다름:', *diff, sep='\n  ')
print('비교 안 함:', *nocmp, sep='\n  ')
