"""The checker of the crouch test (tools/check_crouch.py) sees what it is there for."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
from check_crouch import problems  # noqa: E402

GOOD = dict(part="shoot", ms=0, ducking=1, rounds=9, pelvis=0.5, foot=0, size=1, bones=1, wring=0.1, arm_ahead=0.99, z=15, animations="ca:1:0 ")


def table(**changes):
    rows = [dict(GOOD, ms=i * 10, rounds=9 - i // 5) for i in range(20)]
    for row in rows[8:]:
        row.update(changes)
    return rows


assert problems(table()) == []
assert any("no shot" in p for p in problems([dict(r, rounds=9) for r in table()]))
assert any("stands up" in p for p in problems(table(pelvis=0.95)))
assert any("shrinks" in p for p in problems(table(size=0.1)))
assert any("bone shrinks" in p for p in problems(table(bones=0.5, wring=0)))
assert any("wrung" in p for p in problems(table(part="", bones=1, wring=1.05)))
assert any("no longer" in p for p in problems(table(ducking=0)))
assert any("point" in p for p in problems(table(part="aimed", arm_ahead=0.2)))
assert not any("point" in p for p in problems(table(part="aimed", arm_ahead=0.2, animations="cc:1:0 ")))
assert any("jump" in p for p in problems(table(pelvis=0.7))) and not any("jump" in p for p in problems(table(pelvis=0.7, z=15.2)))
assert problems([])
