"""09 §9.16의 A-9: 정정 결정을 따르는 작업이 사장 큐에 있을 때 판이 바뀌어도 그 결정이 효력을 잃게 한다.
사용: python3 -I edit_a9.py <저장소 루트>"""
import os
import sys

root = sys.argv[1]


def edit(rel, pairs):
    p = os.path.join(root, rel)
    t = open(p, encoding='utf-8').read()
    for a, b in pairs:
        n = t.count(a)
        if n != 1:
            print('%s: 찾지 못함(%d): %s' % (rel, n, a[:60]))
            sys.exit(1)
        t = t.replace(a, b)
    open(p, 'w', encoding='utf-8').write(t)
    print('ok', rel, len(pairs))


edit('docs/05-network-hl7.md', [
    ("  - 정정 결정을 실행한 뒤 그 효과가 끝나기 전에 판이 바뀌면, 그 정정 결정은 효력을 잃는다. 정정 과업은 다시 사람의 결정을 기다린다.",
     "  - 정정 결정을 실행한 뒤 그 효과가 끝나기 전에 판이 바뀌면, 그 정정 결정은 효력을 잃는다. 정정 과업은 다시 사람의 결정을 기다린다. 그 결정을 따르는 작업이 사장 큐에 있을 때도 그렇다(사장 큐는 끝이 아니다). 그러지 않으면 재처리가 판이 바뀐 것을 보고 그 작업을 다시 결정해 붙잡은 뒤, 효력을 가진 채 남은 결정 때문에 과업이 닫히지도 다시 결정되지도 않는다(09 §9.16의 A-9)."),
])

p = os.path.join(root, 'spec/gateway-transitions.md')
t = open(p, encoding='utf-8').read()
a = "정정 결정을 실행한 뒤 그 효과가 끝나기 전에 판이 바뀌면(E5), 그 정정 결정은 효력을 잃는다."
assert t.count(a) == 1
t = t.replace(a, "정정 결정을 실행한 뒤 그 효과가 끝나기 전에 판이 바뀌면(E5), 그 정정 결정은 효력을 잃는다. 그 결정을 따르는 작업이 사장 큐에 있을 때도 그렇다.")
r25 = ("| R-25 | 작성자의 모델 점검(09 §9.16의 A-9) | 정정 과업이 열리고 사람이 P1로 재배정한다 → 그 결정을 따르는 작업이 보관에 실패해 사장 큐로 간다 → 오더가 P2로 바뀐다 → 재처리한다 "
       "| 오더가 바뀌는 순간 정정 결정이 효력을 잃고 과업은 다시 사람을 기다린다. 재처리는 판이 바뀐 것을 보고 다시 결정하며, 맞지 않으면 정정 필요로 간다. 사람이 다시 결정하면 과업이 닫힌다. 사장 큐의 작업을 빼고 판단하면, 효력을 가진 채 남은 결정 때문에 과업이 닫히지 않는다(15걸음) "
       "| G3b ③, 모델(09 §9.16) |")
anchor = '\n\n## 6. '
i = t.index(anchor)
t = t[:i] + '\n' + r25 + t[i:]
open(p, 'w', encoding='utf-8').write(t)
print('ok R-25')
