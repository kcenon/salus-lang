"""게이트웨이 사전 점검 도구의 회귀 검사."""
import re
import subprocess
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

import gwmodel as model


HERE = Path(__file__).resolve().parent


def replay(options, steps):
    return subprocess.run([sys.executable, '-IB', str(HERE / 'replay.py'), *options, '--', *steps],
                          capture_output=True, text=True)


class GatewayModelTests(unittest.TestCase):
    @patch.object(model, 'NEW', True)
    def test_foreign_archive_before_and_after_observation(self):
        state = model.initial()._replace(fw=1)
        for step in ('arrive0-h1', 'foreign0'):
            state, = (ns for label, ns, _ in model.successors(state) if label == step)
        self.assertEqual(state.larch[0][0], {0})
        self.assertEqual(state.earch[0], (True, model.FOREIGN))
        self.assertIsNone(model.check_state(state))

        own_only = model.set_larch(state, 0, (frozenset([1]), 0))
        self.assertRegex(model.check_state(own_only), '^P-2:')
        for step in ('decide-link', 'claimA', 'sendA-conflict-lost', 'resA-U', 'queryA'):
            state, = (ns for label, ns, _ in model.successors(state) if label == step)
        self.assertEqual(state.larch[0][0], {model.FOREIGN})
        self.assertIsNone(model.check_state(state))
        lost_observation = model.set_larch(state, 0, (frozenset([0]), 0))
        self.assertRegex(model.check_state(lost_observation), '^P-2:')

    # 기록한 경로를 하나씩 실제 모델에 적용해 마지막 사건과 기대한 위반이 일치하는지 확인한다.
    def test_recorded_traces(self):
        count = 0
        for name in ('base.txt', 'foreign-mut.txt', 'new-mut.txt'):
            log = (HERE / 'run-9.17' / name).read_text(encoding='utf-8')
            for run in log.split('### ')[1:]:
                options = run.splitlines()[0].split()
                for verdict, path in re.findall(r'^위반: (.+)\n  최단 경로\(\d+걸음\): (.+)$', run, re.M):
                    count += 1
                    steps = path.split(' → ')
                    paths = [steps]
                    if steps[-1].startswith('('):
                        paths.append(steps[:-1])
                    for trace in paths:
                        with self.subTest(options=options, trace=trace):
                            result = replay(options, trace)
                            self.assertEqual(result.returncode, 0, result.stderr or result.stdout)
                            last_step = result.stdout.partition('끝 상태:')[0].splitlines()[-1]
                            self.assertIn(verdict, last_step)
        self.assertEqual(count, 27)

    def test_tail_requires_its_violation(self):
        for marker in ('(막힘)', '(폐기할 수 없음)'):
            with self.subTest(marker=marker):
                result = replay(['new'], ['arrive0-h1', marker])
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(marker, result.stderr)
