#!/usr/bin/env python3
"""Rehearse G1 score and interval arithmetic on invented participants only."""

import math
import random
from statistics import mean, median

TIME_LIMIT = 900
SEED = 20261124


def summarize(tasks, *, salus):
    assert len(tasks) == 4
    time, correct, misfix = [], [], []
    for status, seconds in tasks:
        if status == 'unknown':
            status, seconds = ('misfix', None) if salus else ('correct', 1)
        correct.append(int(status == 'correct'))
        misfix.append(int(status == 'misfix'))
        time.append(max(1, seconds) if status == 'correct' else TIME_LIMIT)
    return median(time), mean(correct), mean(misfix)


def contrasts(rows):
    return (median(s[0] for s, _ in rows) / median(r[0] for _, r in rows),
            mean(s[1] - r[1] for s, r in rows),
            mean(s[2] - r[2] for s, r in rows),
            mean(s[2] for s, _ in rows))


# Resample pairs within each order cell. A degenerate time interval is
# inconclusive; a degenerate accuracy interval uses the conservative paired bound.
def bootstrap(cells, draws=10_000):
    generator = random.Random(SEED)
    time, accuracy = [], []
    for _ in range(draws):
        cohort = [generator.choice(cell) for cell in cells for _ in cell]
        ratio, correct, _, _ = contrasts(cohort)
        time.append(ratio)
        accuracy.append(correct)
    time.sort()
    accuracy.sort()
    lower, upper_rank = math.ceil(0.025 * draws) - 1, math.ceil(0.975 * draws) - 1
    time_interval = (time[lower], time[upper_rank])
    accuracy_interval = (accuracy[lower], accuracy[upper_rank])
    if time_interval[0] == time_interval[1]:
        time_interval = None
    if accuracy_interval[0] == accuracy_interval[1]:
        accuracy_interval = paired_interval([s[1] - r[1] for cell in cells for s, r in cell])
    return time_interval, accuracy_interval


def upper(observed, size, tail=0.025):
    if observed == 0:
        return -math.expm1(math.log(tail) / size)
    if observed == 1:
        return 1.0
    low, high = observed, 1.0
    for _ in range(60):
        candidate = (low + high) / 2
        if candidate in (low, high):
            break
        divergence = (observed * math.log(observed / candidate)
                      + (1 - observed) * math.log((1 - observed) / (1 - candidate)))
        if size * divergence >= -math.log(tail):
            high = candidate
        else:
            low = candidate
    return high


def paired_interval(differences):
    n = len(differences)
    return (-upper(mean(max(-difference, 0) for difference in differences), n),
            upper(mean(max(difference, 0) for difference in differences), n))


def main():
    salus = [('correct', 120), ('misfix', None), ('timeout', None), ('unknown', None)]
    rust = [('correct', 100), ('compile_failure', None), ('gave_up', None), ('unknown', None)]
    assert summarize(salus, salus=True) == (900, 0.25, 0.50)
    assert summarize(rust, salus=False) == (500, 0.50, 0)
    print('worst-case four-task summaries:', summarize(salus, salus=True), summarize(rust, salus=False))

    cells = [
        [((210, 1.00, 0.00), (310, 1.00, 0.00)), ((240, 0.75, 0.25), (355, 1.00, 0.00))],
        [((260, 1.00, 0.00), (345, 0.75, 0.00)), ((230, 1.00, 0.00), (320, 1.00, 0.00))],
        [((220, 0.75, 0.00), (260, 1.00, 0.00)), ((270, 1.00, 0.00), (390, 1.00, 0.00))],
        [((300, 1.00, 0.00), (430, 1.00, 0.00)), ((170, 1.00, 0.00), (275, 0.75, 0.25))],
    ]
    rows = [row for cell in cells for row in cell]
    ratio, accuracy, difference, absolute = contrasts(rows)
    time_ci, accuracy_ci = bootstrap(cells)
    misfix_ci = paired_interval([s[2] - r[2] for s, r in rows])
    salus_ci = (1 - upper(1 - absolute, len(rows)), upper(absolute, len(rows)))
    print(f'time ratio {ratio:.4f}; bootstrap 95% {time_ci[0]:.4f} to {time_ci[1]:.4f}')
    print(f'accuracy difference {accuracy:+.2%}; bootstrap 95% {accuracy_ci[0]:+.2%} to {accuracy_ci[1]:+.2%}')
    print(f'misfix difference {difference:+.2%}; conservative 95% {misfix_ci[0]:+.2%} to {misfix_ci[1]:+.2%}')
    print(f'Salus misfix {absolute:.2%}; conservative 95% {salus_ci[0]:.2%} to {salus_ci[1]:.2%}')

    repeated = [[((200, 1, 0), (400, 1, 0))] * 2 for _ in range(4)]
    repeated_time, repeated_accuracy = bootstrap(repeated, draws=100)
    assert repeated_time is None and repeated_accuracy == paired_interval([0] * 8)
    print('degenerate bootstrap: time undetermined; accuracy uses the conservative interval')

    for size in (8, 68, 72):
        assert paired_interval([0] * size)[1] == upper(0, size) > 0
        print(f'zero observed misfixes, n={size}: 97.5% upper {upper(0, size):.3%}')
    assert upper(0, 68) > 0.05 >= upper(0, 72)
    assert upper(0.25 / 72, 72) > 0.05
    print(f'one harmful task among 72 participants: upper {upper(0.25 / 72, 72):.3%}')


if __name__ == '__main__':
    main()
