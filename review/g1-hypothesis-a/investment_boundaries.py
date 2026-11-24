#!/usr/bin/env python3
"""Check synthetic time and comparison boundaries of the G1 investment proposal."""

from calendar import monthrange
from datetime import date, datetime, timedelta, timezone
from fractions import Fraction
from math import isfinite

WEIGHTS = (25, 35, 25, 15)


def acceptance_end(start):
    year = start.year + 1
    last_day = monthrange(year, start.month)[1]
    return start.replace(year=year, day=min(start.day, last_day))


def score_delta(left, right):
    scale = max(left, right)
    return Fraction(left - right) / scale if scale else Fraction(0)


def score_interval(left, right):
    if any(bounds is None or not all(map(isfinite, bounds))
           or not 0 <= bounds[0] <= bounds[1] for bounds in (*left, *right)):
        return None
    low = sum(weight * score_delta(l[0], r[1])
              for weight, l, r in zip(WEIGHTS, left, right))
    high = sum(weight * score_delta(l[1], r[0])
               for weight, l, r in zip(WEIGHTS, left, right))
    return low, high


def compare(interval):
    if interval is None:
        return "insufficient"
    low, high = interval
    if low > 5:
        return "rust"
    if high < -5:
        return "salus"
    if -5 <= low and high <= 5:
        return "tie"
    return "insufficient"


def timely(initial_cutoff, grace_days, received):
    return received <= initial_cutoff + timedelta(days=grace_days)


def main():
    end = acceptance_end(date(2028, 2, 29))
    assert end == date(2029, 2, 28)
    assert date(2029, 2, 28) <= end < date(2029, 3, 1)

    reference = ((80, 80), (1, 1), (90, 90), (Fraction(1, 2), Fraction(1, 2)))
    boundary = ((100, 100), *reference[1:])
    assert score_interval(boundary, reference) == (5, 5)
    assert score_interval(reference, boundary) == (-5, -5)
    assert compare(score_interval(boundary, reference)) == "tie"
    assert compare(score_interval(reference, boundary)) == "tie"
    worse = ((101, 101), *reference[1:])
    assert compare(score_interval(worse, reference)) == "rust"
    assert compare(score_interval(reference, worse)) == "salus"
    assert compare(score_interval(((80, 101), *reference[1:]), reference)) == "insufficient"
    assert compare(score_interval((None, *reference[1:]), reference)) == "insufficient"
    assert compare(score_interval(((101, 80), *reference[1:]), reference)) == "insufficient"
    assert compare(score_interval(((0, float("inf")), *reference[1:]), reference)) == "insufficient"
    assert score_interval(((0, 0),) * 4, ((1, 1),) * 4) == (-100, -100)
    assert score_delta(0, 0) == 0 and score_delta(0, 1) == -1

    for cutoff, days, expected in (
        (datetime(2027, 3, 1, tzinfo=timezone.utc), 90, date(2027, 5, 30)),
        (datetime(2027, 6, 1, tzinfo=timezone.utc), 60, date(2027, 7, 31)),
    ):
        deadline = cutoff + timedelta(days=days)
        assert deadline.date() == expected
        assert timely(cutoff, days, deadline)
        assert not timely(cutoff, days, deadline + timedelta(seconds=1))

    print("G1/G3 investment proposal boundaries matched")


if __name__ == "__main__":
    main()
