#!/usr/bin/env python3
"""영상 게이트웨이 전이 규칙의 소형 모델(설계 검토용 사전 점검).

docs/05 5.8의 규칙을 옮겨 작은 범위에서 상태 공간을 너비 우선으로 탐색한다.
  old: v0.1.2의 규칙(검사 반영 기록 없음, 불확실을 실패로 처리, 정정 과업 잠금 없음)
  new: v0.1.6의 규칙(09 §9.14의 M-1~M-3, Z 지적, §9.15의 본 보관소 내용 충돌과 A-5, §9.16의 알 수 없는 보관 내용,
       §9.17의 조회의 분류와 원본이 남은 철회됨의 폐기 반영)
범위: 검사 하나, 작업 둘(도착 순서 고정, 헤더 환자 1·2), 오더 하나. 사건의 횟수는 옵션으로 묶는다.
외부 효과의 응답: 성공, 실패(반영 안 됨), 불확실(반영됨·안 됨·늦게 도착), 본 보관소의 내용 충돌 가운데 아무것이나 고른다.
--foreign=N이면 다른 시스템이 같은 UID의 객체(FOREIGN)를 본 보관소의 빈 자리에 쓰는 사건이 N번까지 일어난다.
§9.14 판(커밋 0a49604)에서 바뀐 점은 09 §9.15·§9.16에 있다.

검사하는 성질(spec/gateway-transitions.md 6절)
  P-1 자동 처리는 바깥(본 보관소, FHIR)에서 한 검사를 다른 생존 환자와 새로 잇지 않는다
  P-2 바깥의 실제 상태와 늦게 반영될 수 있는 요청의 결과는 검사 반영 기록의 가능한 상태에 든다.
      본 보관소에서 '없음'이 가능하면 미확인 외부 객체도 있을 수 있다. 확인한 뒤에는 그 내용으로 확정한다(new만).
  P-3 이전 판으로 착수하지 않는다
  P-4 정정 과업이 열린 검사에서는 그 과업의 정정 결정만 착수한다(new만)
  P-5 연결·등록 대기·등록됨의 결정은 오더의 현재 판이다. 진행 중이면서 판이 다르면 다시 결정할 표시가 있다
  P-6a 정정 결정이 효력을 가진 동안, 시스템이 더 할 일이 없는데 과업이 닫히지 않은 막다른 상태가 없다(P-6의 일부, new만)
  P-7 사람이 폐기하지 않은 영상은 격리 저장소의 원본으로, 또는 본 보관소의 그 원본에서 나온 내용으로 적어도 한 곳에 있다(new만)
  P-8 정정 과업이 닫힐 때 FHIR 기록은 정정 결정의 결과와 같다(new만)
  P-9 본 보관소 기록에 알 수 없는 내용이 든 작업은 보관을 착수하지 않는다(new만, §9.17)
  P-10 철회됨·보관 불가로 끝난 작업에 원본이 남았으면, 사람이 그 원본을 폐기할 수 있다(new만, §9.17)
사용: python3 -I gwmodel.py old|new [--merge] [--oc=N --rs=N --hm=N --dl=N --infl=N --fu=N --foreign=N] [--mut=규칙] [--cap=N]
"""
import sys
from collections import namedtuple, deque

MODE = sys.argv[1] if len(sys.argv) > 1 else 'new'
NEW = MODE == 'new'
MERGE = '--merge' in sys.argv


def _opt(name, default):
    for a in sys.argv:
        if a.startswith('--' + name + '='):
            return int(a.split('=', 1)[1])
    return default


MUT = set(a.split('=', 1)[1] for a in sys.argv if a.startswith('--mut='))
NJOBS = 2
MAX_INFL = _opt('infl', 1)
OC, RS, HM, DLB = _opt('oc', 1), _opt('rs', 1), _opt('hm', 1), _opt('dl', 1)
FU = _opt('fu', 2)
FW = _opt('foreign', 0)
FOREIGN = 9      # 게이트웨이가 보낸 적 없는 내용(같은 UID의 다른 객체)
CAP = _opt('cap', 3000000)

N, R, Q, L, AR, RP, SD, RG, NC, WD, DL, END, FX = (
    'N', 'R', 'Q', 'L', 'AR', 'RP', 'SD', 'RG', 'NC', 'WD', 'DL', 'END', 'FX')
DECIDED = (L, AR, RP, SD, RG)

# st: 상태, h: 헤더의 환자, drev/dpat/dorg: 결정(판, 생존 환자, A 자동·H 사람·W 철회),
# mark: 다시 결정할 표시, started: 착수 표지, archived: 본 보관소에 있음이 확정된 작업(보관 완료, 충돌·조회로 확인),
# qr: 격리 사유(C 검사, O 그 밖), resp: 보관 응답, apre: 착수 전의 본 보관소 기록(되돌리기용),
# dlf: 사장 큐에서 재처리할 때 돌아갈 상태, cep: 착수할 때의 정정 과업 번호, did: 결정 ID, hp: 사람이 정한 환자,
# sto: 이번 보관 착수가 쓰는 내용(내용 ID = 헤더에 담기는 환자), orig: 격리 저장소에 원본이 있음
Job = namedtuple('Job', 'st h drev dpat dorg mark started archived qr resp apre dlf cep did hp sto orig fx')
# larch: 작업마다 (가능한 본 보관소 상태의 집합(0 없음, p 내용 p로 있음), 받아들인 환자(0 없음, -1 철회로 받아들임))
# lfhir: FHIR에 가능한 값의 집합, fpre: 착수 전의 lfhir,
# batch: (작업 비트, 종류, 환자, 출처, 응답, 착수할 때의 과업 번호, 결정 ID, 조건 버전, 성공한 버전)
# task: 정정 과업 (묶인 작업 비트, 결정 종류 또는 None, 환자), tep: 과업 번호
# earch: 바깥 본 보관소 (있음, 저장된 내용 ID), efhir: 바깥 FHIR (상태, 환자, 버전, 출처, 결정 ID)
# infl: 늦게 도착할 요청, lreq: 보낸 FHIR 시도와 조건 버전, fu: 남은 FHIR 불확실 응답 횟수
St = namedtuple('St', 'orev opat merged jobs larch lfhir fpre batch task earch efhir infl oc rs hm mg dl tep dseq lreq fu fw')


def surv(s, p):
    return 3 if (s.merged and p == 1) else p


def set_job(s, j, jb):
    jobs = list(s.jobs)
    jobs[j] = jb
    return s._replace(jobs=tuple(jobs))


def set_larch(s, j, v):
    la = list(s.larch)
    la[j] = v
    return s._replace(larch=tuple(la))


def set_earch(s, j, v):
    ea = list(s.earch)
    ea[j] = v
    return s._replace(earch=tuple(ea))


def fhir_value(s):
    st, p, _ver, _org, did = s.efhir
    if st == 'none':
        return ('none', 0, 0)
    return (st, p, did)


def conn(s, v):
    """FHIR 값의 연결(상태와 생존 환자). 결정 ID는 연결이 아니다."""
    if v[0] == 'yes':
        return ('yes', surv(s, v[1]))
    return (v[0], 0)


def stored_of(jb):
    """보관할 내용. 사람의 결정이 헤더와 다른 환자이면 속성을 강제한 내용(05 5.8)이고, 그 밖에는 헤더 그대로다."""
    if jb.dorg == 'H' and jb.dpat != jb.h and 'nocoerce' not in MUT:
        return jb.dpat
    return jb.h


def arch_confirmed(s, j):
    poss, _acc = s.larch[j]
    return len(poss) == 1


def arch_present_confirmed(s, j):
    """본 보관소에 그 원본에서 나온 내용이 있음이 확정되었다. 알 수 없는 내용은 들지 않는다(§9.16)."""
    poss, _acc = s.larch[j]
    if FOREIGN in poss and 'noknown' not in MUT:
        return False
    return len(poss) == 1 and 0 not in poss


def ext_assocs(s, exclude_j=None, include_fhir=True):
    """바깥에서 이 검사와 이어진 생존 환자. 사람이 받아들인 인스턴스는 받아들인 환자로 본다."""
    a = set()
    for j, (pres, c) in enumerate(s.earch):
        if pres and j != exclude_j:
            acc = s.larch[j][1]
            if acc == -1 or c == FOREIGN:
                continue      # 외부 내용은 게이트웨이가 만든 연결이 아니다
            a.add(surv(s, acc if acc else c))
    if include_fhir and s.efhir[0] == 'yes':
        a.add(surv(s, s.efhir[1]))
    return a


def ledger_assocs(s):
    a = set()
    wd = False
    for (poss, acc) in s.larch:
        for c in poss:
            if c == 0 or acc == -2:
                continue      # -2: 사람이 보관 불가로 다룬 알 수 없는 내용
            if acc == -1:
                wd = True
                continue
            a.add(surv(s, acc if acc else c))
    for v in s.lfhir:
        if v[0] == 'yes':
            a.add(surv(s, v[1]))
        elif v[0] == 'wd':
            wd = True
    return a, wd


def exempt(s, cep):
    """정정 과업이 열리기 전에 착수했고 지금 과업이 열려 있으면, 그 반영은 사람이 정정 항목에서 본다."""
    return s.task is not None and cep < s.tep


def is_task_decision(s, j):
    if s.task is None:
        return False
    listed, kind, _p = s.task
    jb = s.jobs[j]
    return kind is not None and (listed >> j) & 1 == 1 and jb.dorg in ('H', 'W')


# 검사 단위로 이미 반영했거나 반영했을 수 있는 연결을 대조한다. 새 작업 한 건의 상태만 보고 다른 환자에게 연결하는 경로를 막는 조건이다.
def study_check(s, j, d):
    """결정·착수 트랜잭션의 검사 단위 비교(new). 'ok' | 'corr' | 'conf'"""
    if s.task is not None and 'nolock' not in MUT:
        if not is_task_decision(s, j):
            return 'corr'
        if 'noexempt' not in MUT:
            return 'ok'      # 정정 결정을 따르는 작업은 검사 반영 기록과 비교하지 않는다(Z-01). 'noexempt'는 그 규칙을 뺀다
    a, wd = ledger_assocs(s) if 'noledger' not in MUT else (set(), False)
    if wd:
        return 'conf'
    sd = surv(s, d)
    if any(x != sd for x in a):
        return 'conf'
    for k, jb in enumerate(s.jobs):
        if k != j and jb.st in DECIDED and jb.dorg in ('A', 'H') and surv(s, jb.dpat) != sd:
            return 'conf'
    return 'ok'


def hold(s, j, reason):
    jb = s.jobs[j]
    if jb.started:
        s = set_job(s, j, jb._replace(st=NC, qr='', resp=None, mark=False))
        if s.task is None:
            s = s._replace(task=(0, None, 0), tep=s.tep + 1)
    else:
        s = set_job(s, j, jb._replace(st=Q, qr=reason, resp=None, mark=False))
    return s


def t_decide(s, j):
    jb = s.jobs[j]
    eff = jb.hp if (jb.hp and 'nohp' not in MUT) else jb.h
    if s.opat == 0 or surv(s, eff) != surv(s, s.opat):
        return [('decide-mismatch', hold(s, j, 'O'), None)]
    d = surv(s, s.opat)
    if NEW:
        c = study_check(s, j, d)
        if c != 'ok':
            return [('decide-study-' + c, hold(s, j, 'C'), None)]
    s = s._replace(dseq=s.dseq + 1)
    return [('decide-link', set_job(s, j, jb._replace(
        st=L, drev=s.orev, dpat=d, dorg='A', qr='', mark=False, did=s.dseq)), None)]


def t_claim_archive(s, j):
    jb = s.jobs[j]
    if jb.drev != s.orev:
        return [('claimA-stale', set_job(s, j, jb._replace(st=R, dorg='')), None)]
    if NEW:
        c = study_check(s, j, jb.dpat)
        if c != 'ok':
            return [('claimA-study-' + c, hold(s, j, 'C'), None)]
    if NEW and jb.fx and 'noknown' not in MUT:
        # 알 수 없는 내용과 충돌한 작업은 어느 결정으로도 보관하지 않는다. 정정 결정을 따르던 작업을 붙잡으면
        # 그 결정이 효력을 잃는다(보관 내용 충돌과 같다, 09 §9.17). 'nofxlose'는 그것을 빼는 변형이다
        s2 = s
        if is_task_decision(s, j) and 'nofxlose' not in MUT:
            s2 = s._replace(task=(0, None, 0))
        return [('claimA-foreign', hold(s2, j, 'F'), None)]
    v = None
    if NEW and s.task is not None and not is_task_decision(s, j):
        v = 'P-4: 정정 과업이 열린 검사에서 자동 착수(보관)'
    poss, acc = s.larch[j]
    apre = s.larch[j]
    # 본 보관소에 있음이 확정된 작업은 있는지만 확인한다(보관 완료 표지만이 아니라 충돌·조회로 확인한 경우도)
    archived = jb.archived or (NEW and 'noconfirmed' not in MUT and arch_present_confirmed(s, j))
    sto = stored_of(jb)
    if not archived:
        if 'overwrite' in MUT:
            # §9.14 판의 동작: "없을 수 있음"은 남기고, 있을 수 있는 내용은 이번 내용으로 바꿔 적는다
            s = set_larch(s, j, (frozenset([c for c in poss if c == 0] + [sto]), acc))
        else:
            s = set_larch(s, j, (poss | frozenset([sto]), acc))   # 더하기만 한다. 이미 있는 가능한 상태를 바꾸지 않는다
    s = set_job(s, j, jb._replace(st=AR, started=True, resp=None, apre=apre, cep=s.tep, archived=archived, sto=sto))
    return [('claimA', s, v)]


# 보관소에 실제로 반영되는 사건과 작업자가 성공 응답을 관찰하는 사건을 분리한다. 응답 유실 사이의 상태도 탐색 대상에 남는다.
def land_archive(s, j, c, org, cep):
    """본 보관소에 내용 c를 쓴다. 같은 인스턴스가 이미 있으면 덮어쓰지 않는다."""
    pres, _cur = s.earch[j]
    if pres:
        return s, None
    v = None
    if org == 'A' and '--no-archive-p1' not in sys.argv and not exempt(s, cep) and s.larch[j][1] == 0:
        a = ext_assocs(s, exclude_j=j)
        if a and surv(s, c) not in a:
            v = 'P-1: 자동 보관이 검사에 다른 생존 환자를 더했다'
    return set_earch(s, j, (True, c)), v


def t_send_archive(s, j):
    jb = s.jobs[j]
    out = []
    if jb.archived:   # 있는지만 확인한다
        for r in ('S', 'F', 'U'):
            out.append(('sendA-ensure-' + r, set_job(s, j, jb._replace(resp=r)), None))
        return out
    pres, cur = s.earch[j]
    if pres:
        if cur == jb.sto or 'noconflict' in MUT:
            # 같은 내용이 이미 있다(멱등). 'noconflict'는 §9.14 판처럼 내용을 보지 않는 변형이다
            for r in ('S', 'F', 'U'):
                out.append(('sendA-S' if r == 'S' else 'sendA-same-' + r, set_job(s, j, jb._replace(resp=r)), None))
            return out
        # 다른 내용이 있다. 덮어쓰지 않고 내용 충돌을 돌려준다. 그 응답도 사라질 수 있다
        out.append(('sendA-conflict', set_job(s, j, jb._replace(resp='C')), None))
        out.append(('sendA-conflict-lost', set_job(s, j, jb._replace(resp='U')), None))
        out.append(('sendA-F', set_job(s, j, jb._replace(resp='F')), None))
        return out
    s_ap, v = land_archive(s, j, jb.sto, jb.dorg, jb.cep)
    out.append(('sendA-S', set_job(s_ap, j, jb._replace(resp='S')), v))
    out.append(('sendA-F', set_job(s, j, jb._replace(resp='F')), None))
    out.append(('sendA-U-applied', set_job(s_ap, j, jb._replace(resp='U')), v))
    out.append(('sendA-U-lost', set_job(s, j, jb._replace(resp='U')), None))
    if len(s.infl) < MAX_INFL:
        s_if = s._replace(infl=s.infl + (('A', j, jb.sto, jb.dorg, jb.cep),))
        out.append(('sendA-U-inflight', set_job(s_if, j, jb._replace(resp='U')), None))
    return out


def t_result_archive(s, j):
    jb = s.jobs[j]
    r = jb.resp
    back = R if jb.mark else L
    out = []
    poss, acc = s.larch[j]
    if r == 'S':
        s2 = s if jb.archived else set_larch(s, j, (frozenset([jb.sto]), acc))
        # 성공을 커밋한 뒤 원본을 지운다
        s2 = set_job(s2, j, jb._replace(st=(R if jb.mark else RP), archived=True, mark=False, resp=None, orig=False,
                                        dorg=(jb.dorg if not jb.mark else '')))
        return [('resA-S', s2, None)]
    if r == 'C':
        # 내용 충돌: 이번 쓰기는 반영되지 않았고, 있는 내용이 확인되었다. 기록은 그 내용으로 확정된다
        _pres, cur = s.earch[j]
        s2 = set_larch(s, j, (frozenset([cur]), acc))
        if cur == FOREIGN and 'noknown' not in MUT:
            s2 = set_job(s2, j, jb._replace(fx=True, resp=None))   # 알 수 없는 내용: 이 원본의 보관본이 아니다
        else:
            s2 = set_job(s2, j, jb._replace(archived=True, resp=None))
        if jb.mark:
            s2 = set_job(s2, j, s2.jobs[j]._replace(st=R, mark=False, dorg=''))
            return [('resA-conflict', s2, None)]
        if jb.dorg in ('H', 'W') and s2.task is not None:
            s2 = s2._replace(task=(0, None, 0))   # 정정 결정이 효력을 잃는다. 과업은 다시 사람을 기다린다
        return [('resA-conflict', hold(s2, j, 'C'), None)]
    if r == 'F' or not NEW or 'ufail' in MUT:   # old는 불확실도 실패로 처리했다
        s2 = set_larch(s, j, jb.apre)
    else:                     # new: 불확실은 반영 기록에 남는다
        s2 = s
    out.append(('resA-' + r, set_job(s2, j, jb._replace(st=back, mark=False, resp=None,
                                                         dorg=(jb.dorg if back == L else ''))), None))
    if s.dl > 0 and not jb.mark:
        s3 = set_job(s2, j, jb._replace(st=DL, mark=False, resp=None, dlf=L))
        out.append(('resA-' + r + '-DL', s3._replace(dl=s.dl - 1), None))
    return out


def t_reprocess(s, j):
    """사장 큐의 재처리. 결정의 판이 지금 판이 아니면 다시 결정으로 돌린다(재처리 트랜잭션의 판 확인)."""
    jb = s.jobs[j]
    if jb.drev != s.orev and 'noreproc' not in MUT:
        return [('reprocess-stale', set_job(s, j, jb._replace(st=R, dorg='')), None)]
    return [('reprocess', set_job(s, j, jb._replace(st=jb.dlf)), None)]


def t_claim_fhir(s):
    if s.batch is not None:
        return []
    rp = [k for k, jb in enumerate(s.jobs) if jb.st == RP]
    if not rp:
        return []
    if any(jb.st in (R, L, AR) for jb in s.jobs):
        return []          # 결정이 진행 중인 작업이 있으면 검사를 보류한다
    if NEW and s.task is not None:
        rp = [k for k in rp if is_task_decision(s, k)]
        if not rp:
            return []
    stale = [k for k in rp if s.jobs[k].drev != s.orev]
    if stale:
        s2 = s
        for k in stale:
            s2 = set_job(s2, k, s2.jobs[k]._replace(st=R, dorg=''))
        return [('claimF-stale', s2, None)]
    decided = [k for k, jb in enumerate(s.jobs) if jb.st in (RP, SD, RG)]
    if NEW and s.task is not None:
        decided = [k for k in decided if is_task_decision(s, k)]
    pats = set(surv(s, s.jobs[k].dpat) for k in decided if s.jobs[k].dorg != 'W')
    kinds = set(s.jobs[k].dorg == 'W' for k in rp)
    if len(pats) > 1 or len(kinds) > 1:
        s2 = s
        for k in decided:
            s2 = hold(s2, k, 'C')
        return [('claimF-split', s2, None)]
    j0 = rp[0]
    kind = 'W' if s.jobs[j0].dorg == 'W' else 'Y'
    pat = s.jobs[j0].dpat
    org = s.jobs[j0].dorg
    if NEW and s.task is None and 'noledger' not in MUT:
        a, wd = ledger_assocs(s)
        if wd or any(x != surv(s, pat) for x in a):
            s2 = s
            for k in rp:
                s2 = hold(s2, k, 'C')
            return [('claimF-ledger-conflict', s2, None)]
    v = None
    if NEW and s.task is not None and not all(is_task_decision(s, k) for k in rp):
        v = 'P-4: 정정 과업이 열린 검사에서 자동 착수(등록)'
    for k in rp:
        if s.jobs[k].drev != s.orev:
            v = 'P-3: 이전 판으로 착수'
    mask = 0
    s2 = s
    for k in rp:
        mask |= 1 << k
        s2 = set_job(s2, k, s2.jobs[k]._replace(st=SD, started=True))
    did = max(s.jobs[k].did for k in rp) if 'nodid' not in MUT else 0
    content = ('wd', 0, did) if kind == 'W' else ('yes', pat, did)
    nl = (s.lfhir | frozenset([content])) if NEW else s.lfhir
    s2 = s2._replace(batch=(mask, kind, pat, org, None, s.tep, did, None, None), fpre=s.lfhir, lfhir=nl)
    return [('claimF', s2, v)]


def land_fhir(s, content, org, precond, cep):
    st, p, ver, _eorg, _did = s.efhir
    if precond is not None and ver != precond and 'nofence' not in MUT:
        return s, None, False       # 조건(버전)이 맞지 않아 반영되지 않는다
    if fhir_value(s) == content:
        return s, None, True        # 서버는 같은 내용의 갱신을 건너뛴다(버전을 올리지 않는다)
    v = None
    if org == 'A' and not exempt(s, cep):
        if st == 'yes' and content[0] == 'yes' and surv(s, p) != surv(s, content[1]):
            v = 'P-1: 자동 쓰기가 FHIR 대상을 다른 생존 환자로 바꿨다'
        elif st == 'wd':
            v = 'P-1: 자동 쓰기가 철회된 검사를 되살렸다'
        elif content[0] == 'yes':
            a = ext_assocs(s, include_fhir=False)
            if a and surv(s, content[1]) not in a:
                v = 'P-1: 자동 등록이 본 보관소의 연결과 다른 생존 환자로 등록했다'
    return s._replace(efhir=(content[0], content[1], ver + 1, org, content[2])), v, True


def t_send_fhir(s):
    mask, kind, pat, org, _resp, cep, did, _pc, _lv = s.batch
    content = ('wd', 0, did) if kind == 'W' else ('yes', pat, did)

    def with_resp(st, r, pc=None, lv=None):
        return st._replace(batch=(mask, kind, pat, org, r, cep, did, pc, lv))
    if NEW and org == 'A':          # 읽은 리소스의 대상이 다른 생존 환자이면 쓰지 않는다(내용 충돌)
        st0, p0 = s.efhir[0], s.efhir[1]
        if (st0 == 'yes' and surv(s, p0) != surv(s, pat)) or st0 == 'wd':
            return [('sendF-content-conflict', with_resp(s, 'F'), None)]
    if fhir_value(s) == content:    # 같은 결정으로 이미 등록한 내용이면 쓰지 않는다
        cur = s.efhir[2]
        return [('sendF-same-S', with_resp(s, 'S', None, cur), None), ('sendF-same-F', with_resp(s, 'F'), None)]
    precond = s.efhir[2]
    s = s._replace(lreq=tuple(sorted(s.lreq + ((content, precond),))))   # 보내기 직전에 시도마다 조건 버전을 적는다
    s_ap, v, _ok = land_fhir(s, content, org, precond, cep)
    lv = s_ap.efhir[2]
    out = [('sendF-S', with_resp(s_ap, 'S', precond, lv), v),
           ('sendF-F', with_resp(s, 'F', precond), None)]
    if s.fu > 0:
        out.append(('sendF-U-applied', with_resp(s_ap._replace(fu=s.fu - 1), 'U', precond), v))
        out.append(('sendF-U-lost', with_resp(s._replace(fu=s.fu - 1), 'U', precond), None))
        if len(s.infl) < MAX_INFL:
            s_if = s._replace(infl=s.infl + (('F', content, org, precond, cep),), fu=s.fu - 1)
            out.append(('sendF-U-inflight', with_resp(s_if, 'U', precond), None))
    return out


def t_result_fhir(s):
    mask, kind, _pat, _org, resp, _cep, did, pc, lv = s.batch
    content = ('wd', 0, did) if kind == 'W' else ('yes', _pat, did)
    mine = (content, pc) if pc is not None else None
    jobs_in = [k for k in range(NJOBS) if (mask >> k) & 1]

    def move(st_, fn):
        for k in jobs_in:
            jb = st_.jobs[k]
            tgt = fn(jb)
            st_ = set_job(st_, k, jb._replace(st=tgt, mark=False, dorg=(jb.dorg if tgt != R else '')))
        return st_
    if resp == 'S':
        s2 = move(s, lambda jb: R if jb.mark else (WD if kind == 'W' else RG))
        if kind == 'W':
            # 철회를 나르기만 한 작업(본 보관소에 아무것도 없음이 확정됨)은 폐기로 끝나고 원본을 지운다
            for k in jobs_in:
                jb = s2.jobs[k]
                if jb.st == WD and not jb.archived and s2.larch[k][0] == frozenset([0]):
                    s2 = set_job(s2, k, jb._replace(st=END, orig=False))
        rest = tuple(x for x in remove_one(s.lreq, mine) if x[1] >= lv)   # 조건이 이 버전보다 앞선 요청은 더는 반영될 수 없다
        nl = frozenset([content] + [x[0] for x in rest if x[1] == lv])
        s2 = s2._replace(batch=None, fpre=None, lfhir=nl if NEW else s2.lfhir, lreq=rest)
        return [('resF-S', s2, None)]
    lf = s.fpre if (resp == 'F' or not NEW or 'ufail' in MUT) else s.lfhir
    lq = remove_one(s.lreq, mine) if (resp == 'F' or 'ufail' in MUT) else s.lreq
    s2 = move(s, lambda jb: R if jb.mark else RP)
    out = [('resF-' + resp, s2._replace(batch=None, fpre=None, lfhir=lf if NEW else s2.lfhir, lreq=lq), None)]
    if s.dl > 0 and not any(s.jobs[k].mark for k in jobs_in):
        s3 = s
        for k in jobs_in:
            s3 = set_job(s3, k, s3.jobs[k]._replace(st=DL, mark=False, dlf=RP))
        out.append(('resF-' + resp + '-DL', s3._replace(batch=None, fpre=None,
                                                         lfhir=lf if NEW else s3.lfhir, dl=s.dl - 1, lreq=lq), None))
    return out


def t_inflight(s, i):
    req = s.infl[i]
    s0 = s._replace(infl=s.infl[:i] + s.infl[i + 1:])
    out = [('drop', s0, None)]
    if req[0] == 'A':
        _, j, c, org, cep = req
        s1, v = land_archive(s0, j, c, org, cep)
        out.append(('landA', s1, v))
    else:
        _, content, org, precond, cep = req
        s1, v, ok = land_fhir(s0, content, org, precond, cep)
        out.append(('landF' if ok else 'landF-fenced', s1, v))
    return out


def remove_one(seq, x):
    """시도 기록에서 x 하나만 지운다."""
    if x is None or x not in seq:
        return seq
    i = seq.index(x)
    return seq[:i] + seq[i + 1:]


def t_queries(s):
    out = []
    for k, (poss, acc) in enumerate(s.larch):
        if len(poss) > 1 and s.jobs[k].st != AR:
            pres, cur = s.earch[k]
            if pres:
                s2 = set_larch(s, k, (frozenset([cur]), acc))
                if cur == FOREIGN and 'noknown' not in MUT and 'noqfx' not in MUT:
                    # 보관 내용 충돌과 같이 분류한다. 이 원본의 보관본이 아니다(09 §9.17의 U1). 'noqfx'는 그것을 빼는 변형이다
                    s2 = set_job(s2, k, s2.jobs[k]._replace(fx=True))
                out.append(('queryA', s2, None))
            elif not any(r[0] == 'A' and r[1] == k for r in s.infl):
                # 진행 중인 쓰기가 없음이 확인될 때만 "없음"을 확정한다(05 5.8)
                out.append(('queryA-none', set_larch(s, k, (frozenset([0]), acc)), None))
    if s.batch is None and len(s.lfhir) > 1:
        ver = s.efhir[2]
        if 'noqprec' in MUT:
            nl, nq = frozenset([fhir_value(s)]), ()
        else:
            nq = tuple(x for x in s.lreq if x[1] == ver)
            nl = frozenset([fhir_value(s)] + [x[0] for x in nq])
        if nl != s.lfhir or nq != s.lreq:
            out.append(('queryF', s._replace(lfhir=nl, lreq=nq), None))
    return out


def bump(s):
    """판 올림: 같은 트랜잭션에서 걸린 작업을 다시 결정한다."""
    jobs = list(s.jobs)
    task = s.task
    for k, jb in enumerate(jobs):
        if jb.st in (AR, SD):
            jobs[k] = jb._replace(mark=True)
        elif jb.st in (L, RP, RG):
            jobs[k] = jb._replace(st=R, dorg='')
        elif jb.st == Q:
            jobs[k] = jb._replace(st=R, qr='')
    if task is not None and task[1] is not None:
        listed = task[0]
        # 효과가 끝나지 않은 작업에는 사장 큐에 있는 작업도 든다(09 §9.16의 A-9). 'nodlbump'는 그것을 빼는 변형이다
        unfinished = (L, AR, RP, SD, RG) if 'nodlbump' in MUT else (L, AR, RP, SD, RG, DL)
        if any((listed >> k) & 1 and s.jobs[k].st in unfinished for k in range(NJOBS)):
            task = (0, None, 0)      # 정정 결정이 효력을 잃는다. 과업은 다시 사람을 기다린다
    return s._replace(jobs=tuple(jobs), orev=s.orev + 1, task=task)


def t_order_change(s, p):
    return [('order->%d' % p, bump(s._replace(opat=p, oc=s.oc - 1)), None)]


def t_merge(s):
    s2 = s._replace(merged=True, mg=s.mg - 1)
    if s.opat == 1:
        s2 = bump(s2)
    return [('merge1->3', s2, None)]


def t_discard(s):
    """사람의 명시적인 폐기. 보관 불가와 철회됨으로 끝났는데 원본이 남은 작업의 원본을 지운다(09 §9.17의 U2, A-10).
    'nowddiscard'는 §9.16 판의 조건(보관 불가와, 알 수 없는 내용과 충돌한 철회됨만)으로 되돌리는 변형이다."""
    out = []
    for k, jb in enumerate(s.jobs):
        if 'nowddiscard' in MUT:
            ok = jb.st == FX or (jb.st == WD and jb.fx)
        else:
            ok = jb.st in (FX, WD)
        if jb.orig and ok:
            out.append(('discard%d' % k, set_job(s, k, jb._replace(st=END, orig=False)), None))
    return out


def t_foreign(s):
    """다른 시스템이 같은 SOP Instance UID로 다른 객체를 본 보관소의 빈 자리에 쓴다."""
    out = []
    for k, (pres, _c) in enumerate(s.earch):
        if not pres and s.jobs[k].st != N:
            out.append(('foreign%d' % k, set_earch(s, k, (True, FOREIGN))._replace(fw=s.fw - 1), None))
    return out


# 재시작 뒤 로컬에서 알 수 있는 사실을 복원한다. 이미 외부에 보냈을 수 있는 효과는 미실행으로 단정할 수 없다.
def t_restart(s):
    jobs = list(s.jobs)
    for k, jb in enumerate(jobs):
        if jb.st == AR:
            tgt = R if jb.mark else L
            jobs[k] = jb._replace(st=tgt, mark=False, resp=None, dorg=(jb.dorg if tgt == L else ''))
        elif jb.st == SD:
            tgt = R if jb.mark else RP
            jobs[k] = jb._replace(st=tgt, mark=False, dorg=(jb.dorg if tgt == RP else ''))
    # 결과를 커밋하지 못한 효과는 불확실이다. new의 반영 기록은 그대로 남는다
    return [('restart', s._replace(jobs=tuple(jobs), batch=None, fpre=None, rs=s.rs - 1), None)]


def t_human(s, kind, p):
    listed = 0
    s2 = s._replace(dseq=s.dseq + 1)
    did = s2.dseq
    # 그 검사의 FHIR 기록이 확정된 없음이 아니면, 철회는 FHIR 쓰기로 해야 한다(09 §9.15의 A-5). 'noa5'는 그 규칙을 뺀다
    fhir_pending = any(conn(s, v) != ('none', 0) for v in s.lfhir) and 'noa5' not in MUT
    for k, jb in enumerate(s.jobs):
        if jb.st in (N, END):
            continue
        listed |= 1 << k
        poss = s.larch[k][0]
        if jb.fx and 'noknown' not in MUT and not (kind == 'W' and fhir_pending):
            # 알 수 없는 내용과 충돌한 작업은 보관 불가로 끝난다. 원본은 명시적인 폐기까지 둔다
            s2 = set_job(s2, k, jb._replace(st=FX, mark=False, qr='', resp=None, did=did))
            continue
        if kind == 'Y':
            s2 = set_job(s2, k, jb._replace(st=L, drev=s.orev, dpat=p, dorg='H', mark=False, qr='', resp=None, did=did, hp=p))
        elif jb.archived or any(c != 0 for c in poss) or fhir_pending:
            # 철회 배치에 묶는다. 본 보관소에 아무것도 없는 작업도 FHIR 철회를 나르려고 묶인다
            s2 = set_job(s2, k, jb._replace(st=RP, drev=s.orev, dpat=0, dorg='W', mark=False, qr='', resp=None, did=did))
        else:
            # 바깥(본 보관소와 FHIR)에 아무것도 남기지 않은 작업의 철회는 그 인스턴스의 폐기와 같다(원본을 지운다)
            s2 = set_job(s2, k, jb._replace(st=END, orig=False))
    return [('human-%s%d' % (kind, p), s2._replace(task=(listed, kind, p), hm=s.hm - 1), None)]


def normalize(s):
    """정정 과업이 닫힐 조건이면 닫는다(같은 트랜잭션)."""
    if s.task is None or s.task[1] is None or s.batch is not None:
        return s
    listed, kind, p = s.task
    for k in range(NJOBS):
        if (listed >> k) & 1 and s.jobs[k].st not in (RG, WD, END, FX):
            return s
    if NEW:
        if len(set(conn(s, v) for v in s.lfhir)) != 1:
            return s
        if any((listed >> k) & 1 and not arch_confirmed(s, k) for k in range(NJOBS)):
            return s
    s2 = s._replace(task=None)
    for k, jb in enumerate(s2.jobs):
        if jb.st == Q and jb.qr == 'C':
            s2 = set_job(s2, k, jb._replace(st=R, qr=''))
        if (listed >> k) & 1 and arch_present_confirmed(s2, k):
            poss, _acc = s2.larch[k]
            s2 = set_larch(s2, k, (poss, p if kind == 'Y' else -1))
        elif (listed >> k) & 1 and FOREIGN in s2.larch[k][0] and 'noknown' not in MUT:
            s2 = set_larch(s2, k, (s2.larch[k][0], -2))   # 사람이 다뤘다. 그 객체는 기관의 PACS 절차로 넘어간다
    return s2


def check_closure(s, ns, lab):
    """P-8: 과업이 닫힐 때 FHIR 기록은 정정 결정의 결과와 같다."""
    if not NEW or s.task is None or ns.task is not None:
        return None
    if s.task[1] is not None:
        kind, p = s.task[1], s.task[2]
    elif lab.startswith('human-'):
        kind, p = lab[6], int(lab[7:])
    else:
        return None
    if kind == 'Y':
        ok = [{('yes', surv(ns, p))}]
        if not any(jb.st == RG for jb in ns.jobs):
            ok.append({('none', 0)})   # 그 결정으로 등록된 작업이 없으면(모두 보관 불가 등) 확정된 없음도 맞다(§9.16)
    else:
        ok = [{('wd', 0)}, {('none', 0)}]
    if set(conn(ns, x) for x in ns.lfhir) not in ok:
        return 'P-8: 정정 과업이 닫혔는데 FHIR 기록이 정정 결정과 다르다'
    return None


def check_state(s):
    for jb in s.jobs:
        if jb.st in (L, RP, RG) and jb.drev != s.orev:
            return 'P-5: 연결·등록 대기·등록됨인데 결정의 판이 오더의 판과 다르다'
        if jb.st in (AR, SD) and jb.drev != s.orev and not jb.mark:
            return 'P-5: 진행 중이고 판이 다른데 다시 결정할 표시가 없다'
    if not NEW:
        return None
    # P-2: FHIR 연결과 늦게 반영될 수 있는 요청은 기록의 가능한 상태에 들어야 한다.
    conns = set(conn(s, v) for v in s.lfhir)
    if conn(s, fhir_value(s)) not in conns:
        return 'P-2: FHIR의 실제 연결이 검사 반영 기록에 없다'
    for req in s.infl:
        if req[0] == 'F' and req[3] == s.efhir[2] and conn(s, req[1]) not in conns:
            return 'P-2: 늦게 도착해 반영될 수 있는 FHIR 요청의 연결이 검사 반영 기록에 없다'
    for k, (poss, _acc) in enumerate(s.larch):
        pres, cur = s.earch[k]
        actual = cur if pres else 0
        if s.jobs[k].fx and poss != {FOREIGN}:
            return 'P-2: 확인한 외부 객체가 본 보관소 기록에 확정되어 있지 않다'
        # 외부 시스템은 빈자리에만 쓴다. 충돌이나 조회로 확인할 때까지는 기록이 그 쓰기를 모른다.
        unseen_foreign = actual == FOREIGN and 0 in poss
        if actual not in poss and not unseen_foreign:
            return 'P-2: 본 보관소의 실제 상태(있는지와 내용)가 검사 반영 기록에 없다'
        if not pres and any(r[0] == 'A' and r[1] == k and r[2] not in poss for r in s.infl):
            return 'P-2: 늦게 도착해 보관될 수 있는 내용이 검사 반영 기록에 없다'
    # P-7: 원본의 수명
    for k, jb in enumerate(s.jobs):
        pres, cur = s.earch[k]
        if jb.st not in (N, END) and not jb.orig and not (pres and cur != FOREIGN):
            return 'P-7: 폐기하지 않은 영상의 원본이 격리 저장소에 없고, 본 보관소에도 그 원본에서 나온 내용이 없다'
    # P-9: 알 수 없는 내용이 기록에 든 작업은 어느 결정으로도 보관하지 않는다
    for k, jb in enumerate(s.jobs):
        if jb.st == AR and FOREIGN in s.larch[k][0]:
            return 'P-9: 본 보관소 기록에 알 수 없는 내용이 든 작업이 보관을 착수했다'
    return None


def check_orphan(s, succ):
    """P-10: 철회됨·보관 불가로 끝난 작업에 원본이 남았으면, 사람이 그 원본을 폐기할 수 있다."""
    if not NEW:
        return None
    labs = set(lab for (lab, _ns, _v) in succ)
    for k, jb in enumerate(s.jobs):
        if jb.st in (WD, FX) and jb.orig and ('discard%d' % k) not in labs:
            return 'P-10: 끝난 작업(철회됨·보관 불가)의 원본이 남았는데 폐기할 수 없다'
    return None


PROGRESS = ('decide', 'claimA', 'sendA', 'resA', 'claimF', 'sendF', 'resF', 'query', 'drop', 'landA', 'landF')


def check_stuck(s, succ):
    """P-6a: 정정 결정이 효력을 가진 동안 시스템이 더 할 일이 없는데 과업이 닫히지 않은 상태."""
    if not NEW or s.task is None or s.task[1] is None:
        return None
    if any(jb.st == DL for jb in s.jobs):
        return None          # 사장 큐는 사람의 재처리를 기다린다
    if any(lab.startswith(PROGRESS) for (lab, _ns, _v) in succ):
        return None
    return 'P-6a: 정정 결정이 효력을 가진 채 더 할 일이 없는데 과업이 닫히지 않는다'


# 개별 상태만 봐서는 판정할 수 없는 막힘·폐기 가능성은 도달 가능한 다음 전이 집합으로 확인한다.
def check_successors(s, succ):
    """가능한 다음 전이를 보고 판정하는 성질. 탐색 경로 끝의 표지를 키로 쓴다."""
    return {'(막힘)': check_stuck(s, succ),
            '(폐기할 수 없음)': check_orphan(s, succ)}


def successors(s):
    out = []
    for k, jb in enumerate(s.jobs):
        if jb.st == N:
            for h in (1, 2):
                out.append(('arrive%d-h%d' % (k, h), set_job(s, k, jb._replace(st=R, h=h, orig=True)), None))
            break
    for k, jb in enumerate(s.jobs):
        if jb.st == R:
            out += t_decide(s, k)
        elif jb.st == L:
            out += t_claim_archive(s, k)
        elif jb.st == AR:
            out += t_send_archive(s, k) if jb.resp is None else t_result_archive(s, k)
        elif jb.st == DL:
            out += t_reprocess(s, k)
    if NEW:
        out += t_queries(s)
    out += t_claim_fhir(s)
    if s.batch is not None:
        out += t_send_fhir(s) if s.batch[4] is None else t_result_fhir(s)
    for i in range(len(s.infl)):
        out += t_inflight(s, i)
    if s.oc > 0 and s.opat != 0:
        for p in (1, 2, 0):
            if p != s.opat:
                out += t_order_change(s, p)
    if s.mg > 0 and not s.merged:
        out += t_merge(s)
    if s.rs > 0:
        out += t_restart(s)
    if s.fw > 0:
        out += t_foreign(s)
    if NEW:
        out += t_discard(s)
    if (s.task is not None and s.task[1] is None and s.hm > 0 and s.batch is None
            and not any(jb.st in (AR, SD) for jb in s.jobs)):
        for p in ((1, 2, 3) if s.merged else (1, 2)):
            out += t_human(s, 'Y', p)
        out += t_human(s, 'W', 0)
    res = []
    for (lab, ns, v) in out:
        ns = normalize(ns)
        res.append((lab, ns, v or check_closure(s, ns, lab)))
    return res


def initial():
    job = Job(N, 0, -1, 0, '', False, False, False, '', None, None, None, 0, 0, 0, 0, False, False)
    return St(orev=0, opat=1, merged=False, jobs=(job,) * NJOBS, larch=((frozenset([0]), 0),) * NJOBS,
              lfhir=frozenset([('none', 0, 0)]), fpre=None, batch=None, task=None,
              earch=((False, 0),) * NJOBS, efhir=('none', 0, 0, '', 0), infl=(),
              oc=OC, rs=RS, hm=HM, mg=(1 if MERGE else 0), dl=DLB, tep=0, dseq=0, lreq=(), fu=FU, fw=FW)


# 위반 상태까지의 부모 전이를 거슬러 재생할 수 있는 사건 순서로 돌린다. 상태 수 집계와 구체적 반례를 구별할 근거다.
def trace(parent, s):
    path = []
    while parent[s] is not None:
        ps, lab = parent[s]
        path.append(lab)
        s = ps
    return list(reversed(path))


def main():
    init = initial()
    parent = {init: None}
    q = deque([init])
    found = {}
    capped = False
    while q:
        s = q.popleft()
        succ = successors(s)
        for tail, chk in check_successors(s, succ).items():
            if chk and chk not in found:
                found[chk] = trace(parent, s) + [tail]
        for lab, ns, v in succ:
            if v is None:
                v = check_state(ns)
            if v:
                if v not in found:
                    found[v] = trace(parent, s) + [lab]
                continue
            if ns not in parent:
                parent[ns] = (s, lab)
                q.append(ns)
                if len(parent) % 500000 == 0:
                    print('  ... %d states, queue %d' % (len(parent), len(q)), flush=True)
        if len(parent) >= CAP:
            capped = True
            break
    print('mut=%s' % ','.join(sorted(MUT)) if MUT else 'mut=-')
    print('mode=%s merge=%s bounds(oc=%d rs=%d hm=%d dl=%d infl=%d fu=%d) states=%d%s' % (
        MODE, MERGE, OC, RS, HM, DLB, MAX_INFL, FU, len(parent),
        ' (상한에서 멈춤, 큐에 %d개 남음)' % len(q) if capped else ' (전수)'))
    if not found:
        print('위반 없음')
    for v, path in found.items():
        print('위반:', v)
        print('  최단 경로(%d걸음): %s' % (len(path), ' → '.join(path)))


if __name__ == '__main__':
    main()
