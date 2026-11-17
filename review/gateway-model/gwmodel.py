#!/usr/bin/env python3
"""영상 게이트웨이 전이 규칙의 소형 모델(설계 검토용, 저장소 밖).

docs/05 5.8의 규칙을 옮겨 작은 범위에서 상태 공간을 너비 우선으로 전수 탐색한다.
  old: v0.1.2의 규칙(검사 반영 기록 없음, 불확실을 실패로 처리, 정정 과업 잠금 없음)
  new: v0.1.3의 규칙(09 §9.14의 M-1~M-3과 Z 지적 반영 포함)
범위: 검사 하나, 작업 둘(도착 순서 고정, 헤더 환자 1·2), 오더 하나. 사건의 횟수는 옵션으로 묶는다.
외부 효과의 응답: 성공, 실패(반영 안 됨), 불확실(반영됨·안 됨·늦게 도착) 가운데 아무것이나 고른다.
이 파일은 스크래치패드가 지워진 뒤 대화 기록의 원본과 패치들을 합쳐 다시 만든 것이다.

안전 성질(spec/gateway-transitions.md 6절의 P-1~P-5. P-6·P-7은 다루지 않는다)
  P-1 자동 처리는 바깥(본 보관소, FHIR)에서 한 검사를 다른 생존 환자와 새로 잇지 않는다
  P-2 검사 반영 기록이 확정이면 바깥의 연결도 그렇고, 늦게 도착할 요청이 그 연결을 바꿀 수 없다(new만)
  P-3 이전 판으로 착수하지 않는다
  P-4 정정 과업이 열린 검사에서는 그 과업의 정정 결정만 착수한다(new만)
  P-5 연결·등록 대기·등록됨의 결정은 오더의 현재 판이다. 진행 중이면서 판이 다르면 다시 결정할 표시가 있다
사용: python3 -I gwmodel.py old|new [--merge] [--oc=N --rs=N --hm=N --dl=N --infl=N --fu=N] [--mut=규칙] [--cap=N]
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
CAP = _opt('cap', 3000000)

N, R, Q, L, AR, RP, SD, RG, NC, WD, DL, END = (
    'N', 'R', 'Q', 'L', 'AR', 'RP', 'SD', 'RG', 'NC', 'WD', 'DL', 'END')
DECIDED = (L, AR, RP, SD, RG)

# st: 상태, h: 헤더의 환자, drev/dpat/dorg: 결정(판, 생존 환자, A 자동·H 사람·W 철회),
# mark: 다시 결정할 표시, started: 착수 표지, archived: 보관 완료 표지, qr: 격리 사유(C 검사, O 그 밖),
# resp: 보관 응답, apre: 착수 전의 반영 기록(되돌리기용), dlf: 사장 큐에서 재처리할 때 돌아갈 상태,
# cep: 착수할 때의 정정 과업 번호, did: 결정 ID, hp: 사람이 정한 환자
Job = namedtuple('Job', 'st h drev dpat dorg mark started archived qr resp apre dlf cep did hp')
# larch: 작업마다 (가능한 바깥 상태 비트: 1 없음, 2 있음, 연결 환자, 받아들인 환자(-1 철회로 받아들임))
# lfhir: FHIR에 가능한 값의 집합, fpre: 착수 전의 lfhir,
# batch: (작업 비트, 종류, 환자, 출처, 응답, 착수할 때의 과업 번호, 결정 ID, 조건 버전, 성공한 버전)
# task: 정정 과업 (묶인 작업 비트, 결정 종류 또는 None, 환자), tep: 과업 번호
# earch: 바깥 본 보관소 (있음, 헤더 환자), efhir: 바깥 FHIR (상태, 환자, 버전, 출처, 결정 ID)
# infl: 늦게 도착할 요청, lreq: 보낸 FHIR 시도와 조건 버전, fu: 남은 FHIR 불확실 응답 횟수
St = namedtuple('St', 'orev opat merged jobs larch lfhir fpre batch task earch efhir infl oc rs hm mg dl tep dseq lreq fu')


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


def ext_assocs(s, exclude_j=None, include_fhir=True):
    """바깥에서 이 검사와 이어진 생존 환자. 사람이 받아들인 인스턴스는 받아들인 환자로 본다."""
    a = set()
    for j, (pres, h) in enumerate(s.earch):
        if pres and j != exclude_j:
            acc = s.larch[j][2]
            if acc == -1:
                continue
            a.add(surv(s, acc if acc else h))
    if include_fhir and s.efhir[0] == 'yes':
        a.add(surv(s, s.efhir[1]))
    return a


def ledger_assocs(s):
    a = set()
    wd = False
    for (m, h, acc) in s.larch:
        if m & 2:
            if acc == -1:
                wd = True
                continue
            a.add(surv(s, acc if acc else h))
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


def study_check(s, j, d):
    """결정·착수 트랜잭션의 검사 단위 비교(new). 'ok' | 'corr' | 'conf'"""
    if s.task is not None and 'nolock' not in MUT:
        return 'ok' if is_task_decision(s, j) else 'corr'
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
    v = None
    if NEW and s.task is not None and not is_task_decision(s, j):
        v = 'P-4: 정정 과업이 열린 검사에서 자동 착수(보관)'
    m, _h, acc = s.larch[j]
    apre = s.larch[j]
    if not jb.archived:
        s = set_larch(s, j, (m | 2, jb.dpat, acc))
    s = set_job(s, j, jb._replace(st=AR, started=True, resp=None, apre=apre, cep=s.tep))
    return [('claimA', s, v)]


def land_archive(s, j, h, org, cep):
    pres, _hh = s.earch[j]
    if pres:
        return s, None
    v = None
    if org == 'A' and '--no-archive-p1' not in sys.argv and not exempt(s, cep) and s.larch[j][2] == 0:
        a = ext_assocs(s, exclude_j=j)
        if a and surv(s, h) not in a:
            v = 'P-1: 자동 보관이 검사에 다른 생존 환자를 더했다'
    return set_earch(s, j, (True, h)), v


def t_send_archive(s, j):
    jb = s.jobs[j]
    out = []
    if jb.archived:   # 보관을 마친 작업: 있는지만 확인한다
        for r in ('S', 'F', 'U'):
            out.append(('sendA-ensure-' + r, set_job(s, j, jb._replace(resp=r)), None))
        return out
    s_ap, v = land_archive(s, j, jb.dpat, jb.dorg, jb.cep)
    out.append(('sendA-S', set_job(s_ap, j, jb._replace(resp='S')), v))
    out.append(('sendA-F', set_job(s, j, jb._replace(resp='F')), None))
    out.append(('sendA-U-applied', set_job(s_ap, j, jb._replace(resp='U')), v))
    out.append(('sendA-U-lost', set_job(s, j, jb._replace(resp='U')), None))
    if len(s.infl) < MAX_INFL:
        s_if = s._replace(infl=s.infl + (('A', j, jb.dpat, jb.dorg, jb.cep),))
        out.append(('sendA-U-inflight', set_job(s_if, j, jb._replace(resp='U')), None))
    return out


def t_result_archive(s, j):
    jb = s.jobs[j]
    r = jb.resp
    back = R if jb.mark else L
    out = []
    if r == 'S':
        m, h, acc = s.larch[j]
        s2 = s if jb.archived else set_larch(s, j, (2, h, acc))
        s2 = set_job(s2, j, jb._replace(st=(R if jb.mark else RP), archived=True, mark=False, resp=None,
                                        dorg=(jb.dorg if not jb.mark else '')))
        return [('resA-S', s2, None)]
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
        _, j, h, org, cep = req
        s1, v = land_archive(s0, j, h, org, cep)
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
    for k, (m, h, acc) in enumerate(s.larch):
        if m == 3 and s.earch[k][0] and s.jobs[k].st != AR:
            out.append(('queryA', set_larch(s, k, (2, h, acc)), None))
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
        if any((listed >> k) & 1 and s.jobs[k].st in (L, AR, RP, SD, RG) for k in range(NJOBS)):
            task = (0, None, 0)      # 정정 결정이 효력을 잃는다. 과업은 다시 사람을 기다린다
    return s._replace(jobs=tuple(jobs), orev=s.orev + 1, task=task)


def t_order_change(s, p):
    return [('order->%d' % p, bump(s._replace(opat=p, oc=s.oc - 1)), None)]


def t_merge(s):
    s2 = s._replace(merged=True, mg=s.mg - 1)
    if s.opat == 1:
        s2 = bump(s2)
    return [('merge1->3', s2, None)]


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
    for k, jb in enumerate(s.jobs):
        if jb.st in (N, END):
            continue
        listed |= 1 << k
        if kind == 'Y':
            s2 = set_job(s2, k, jb._replace(st=L, drev=s.orev, dpat=p, dorg='H', mark=False, qr='', resp=None, did=did, hp=p))
        elif jb.archived or (s.larch[k][0] & 2):
            s2 = set_job(s2, k, jb._replace(st=RP, drev=s.orev, dpat=0, dorg='W', mark=False, qr='', resp=None, did=did))
        else:
            s2 = set_job(s2, k, jb._replace(st=END))
    return [('human-%s%d' % (kind, p), s2._replace(task=(listed, kind, p), hm=s.hm - 1), None)]


def normalize(s):
    """정정 과업이 닫힐 조건이면 닫는다(같은 트랜잭션)."""
    if s.task is None or s.task[1] is None or s.batch is not None:
        return s
    listed, kind, p = s.task
    for k in range(NJOBS):
        if (listed >> k) & 1 and s.jobs[k].st not in (RG, WD, END):
            return s
    if NEW:
        if len(set(conn(s, v) for v in s.lfhir)) != 1:
            return s
        if any((listed >> k) & 1 and s.larch[k][0] == 3 for k in range(NJOBS)):
            return s
    s2 = s._replace(task=None)
    for k, jb in enumerate(s2.jobs):
        if jb.st == Q and jb.qr == 'C':
            s2 = set_job(s2, k, jb._replace(st=R, qr=''))
        if (listed >> k) & 1:
            m, h, _acc = s2.larch[k]
            if m == 2:
                s2 = set_larch(s2, k, (m, h, p if kind == 'Y' else -1))
    return s2


def check_state(s):
    for jb in s.jobs:
        if jb.st in (L, RP, RG) and jb.drev != s.orev:
            return 'P-5: 연결·등록 대기·등록됨인데 결정의 판이 오더의 판과 다르다'
        if jb.st in (AR, SD) and jb.drev != s.orev and not jb.mark:
            return 'P-5: 진행 중이고 판이 다른데 다시 결정할 표시가 없다'
    if NEW:
        conns = set(conn(s, v) for v in s.lfhir)
        if len(conns) == 1:
            (c,) = tuple(conns)
            if conn(s, fhir_value(s)) != c:
                return 'P-2: 검사 반영 기록(FHIR)이 확정인데 바깥의 연결과 다르다'
            for req in s.infl:
                if req[0] == 'F' and req[3] == s.efhir[2] and conn(s, req[1]) != c:
                    return 'P-2: 확정된 FHIR 연결을 바꿀 수 있는 요청이 남아 있다'
        for k, (m, _h, _acc) in enumerate(s.larch):
            pres = s.earch[k][0]
            if m == 1 and pres:
                return 'P-2: 검사 반영 기록(본 보관소)이 없음인데 바깥에 있다'
            if m == 2 and not pres:
                return 'P-2: 검사 반영 기록(본 보관소)이 반영됨인데 바깥에 없다'
            if m == 1 and any(r[0] == 'A' and r[1] == k for r in s.infl):
                return 'P-2: 없음으로 확정했는데 늦게 도착할 보관 요청이 있다'
    return None


def successors(s):
    out = []
    for k, jb in enumerate(s.jobs):
        if jb.st == N:
            for h in (1, 2):
                out.append(('arrive%d-h%d' % (k, h), set_job(s, k, jb._replace(st=R, h=h)), None))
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
    if (s.task is not None and s.task[1] is None and s.hm > 0 and s.batch is None
            and not any(jb.st in (AR, SD) for jb in s.jobs)):
        for p in ((1, 2, 3) if s.merged else (1, 2)):
            out += t_human(s, 'Y', p)
        out += t_human(s, 'W', 0)
    return [(lab, normalize(ns), v) for (lab, ns, v) in out]


def initial():
    job = Job(N, 0, -1, 0, '', False, False, False, '', None, None, None, 0, 0, 0)
    return St(orev=0, opat=1, merged=False, jobs=(job,) * NJOBS, larch=((1, 0, 0),) * NJOBS,
              lfhir=frozenset([('none', 0, 0)]), fpre=None, batch=None, task=None,
              earch=((False, 0),) * NJOBS, efhir=('none', 0, 0, '', 0), infl=(),
              oc=OC, rs=RS, hm=HM, mg=(1 if MERGE else 0), dl=DLB, tep=0, dseq=0, lreq=(), fu=FU)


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
        for lab, ns, v in successors(s):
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
        MODE, MERGE, OC, RS, HM, DLB, MAX_INFL, FU, len(parent), ' (상한에서 멈춤)' if capped else ' (전수)'))
    if not found:
        print('위반 없음')
    for v, path in found.items():
        print('위반:', v)
        print('  최단 경로(%d걸음): %s' % (len(path), ' → '.join(path)))


if __name__ == '__main__':
    main()
