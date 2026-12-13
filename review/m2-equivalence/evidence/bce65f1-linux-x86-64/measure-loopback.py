#!/usr/bin/env python3
"""Run the fixed ACK timing rehearsal and keep every report, including failures."""

import argparse
import json
import subprocess
import sys

sys.path.insert(0, 'tests/m2')
from test_network import Fixture


def measure(case, repeat):
    fixture = Fixture()
    command = [sys.executable, '-IB', 'review/m2-equivalence/rehearse.py', '--engine', 'all',
               '--case', case, '--fhir-base', fixture.base, '--timeout', '15', '--ack-deadline-ms', '250']
    row = {'repeat': repeat, 'case': case}
    try:
        run = subprocess.run(command, capture_output=True, text=True, timeout=150)
        row['exit_code'] = run.returncode
        if run.stderr:
            row['stderr'] = run.stderr
        try:
            row['report'] = json.loads(run.stdout)
        except json.JSONDecodeError:
            row['stdout'] = run.stdout
    except subprocess.TimeoutExpired as exc:
        row.update({'exit_code': None, 'harness_error': 'launcher_timeout',
                    'stdout': (exc.stdout or b'').decode(errors='replace'),
                    'stderr': (exc.stderr or b'').decode(errors='replace')})
    except OSError as exc:
        row.update({'exit_code': None, 'harness_error': 'launcher_oserror', 'stderr': str(exc)})
    finally:
        fixture.close()
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repeats', type=int, default=10)
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error('--repeats must be positive')
    for repeat in range(1, args.repeats + 1):
        for case in ('training-admission', 'retry-and-rejection'):
            row = measure(case, repeat)
            print(json.dumps(row), flush=True)


if __name__ == '__main__':
    main()
