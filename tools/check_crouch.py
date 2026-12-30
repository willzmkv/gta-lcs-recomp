#!/usr/bin/env python3
"""Reads scratch/crouch.csv (LCS_DIAG_CROUCH=weapon:a, :b or :m) and says what is wrong with the crouching. Standard library only.

    python tools/check_crouch.py [FILE.csv] [--blade]
"""
import csv
import itertools
import sys


def problems(rows, blade=False):
    """The defects seen in the table, one line each."""
    out = []
    parts = [(name, list(group)) for name, group in itertools.groupby(rows, key=lambda r: r["part"])]
    shots = 0
    for name, g in parts:
        v = {c: [float(r[c]) for r in g] for c in ("ms", "ducking", "rounds", "pelvis", "foot", "size", "z")}
        where = "%s at %d ms: " % (name, v["ms"][0])
        if min(v["size"]) < 0.9:
            out.append(where + "the body shrinks to %.2f" % min(v["size"]))
        if min((float(r["bones"]) for r in g if "bones" in r), default=1) < 0.97:
            out.append(where + "a bone shrinks to %.2f" % min(float(r["bones"]) for r in g))
        if max((float(r["wring"]) for r in g if "wring" in r), default=0) > 0.87:  # the game's own walk backwards with a pistol has 49 degrees
            out.append(where + "the waist is wrung %.0f degrees at one joint" % (57.3 * max(float(r["wring"]) for r in g)))
        if name == "up":
            continue  # stands on purpose
        if not name:
            continue  # :w, :r and :t, standing
        if min(v["ducking"][3:] or [1]) < 1:
            out.append(where + "no longer crouched")
        if max(v["pelvis"]) > 0.9 and name != "down":
            out.append(where + "stands up, hips at %.2f m" % max(v["pelvis"]))
        z = v["z"]  # a kerb is a step of the ground, not of the pose
        # As far as a fade takes the hips in the time, not in a frame: a picture saved makes a long one, seen in the next line.
        step = [b - a for a, b in zip(v["ms"], v["ms"][1:])]
        jump = max((abs(b - a) for i, (a, b) in enumerate(zip(v["pelvis"], v["pelvis"][1:]))
                    if max(z[max(0, i - 1):i + 3]) - min(z[max(0, i - 1):i + 3]) < 0.04 and abs(b - a) > 0.03 + 0.0042 * max(step[max(0, i - 1):i + 1])), default=0)
        if jump:
            out.append(where + "the hips jump %.2f m in a frame" % jump)
        if min((float(r["legs"]) for r in g if "legs" in r), default=1) < 0.15:
            out.append(where + "one leg goes through the other (%.2f m)" % min(float(r["legs"]) for r in g))
        turns = sum(1 for a, b, c in zip(v["pelvis"][::4], v["pelvis"][4::4], v["pelvis"][8::4]) if (b - a) * (c - b) < 0 and min(abs(b - a), abs(c - b)) > 0.05)
        if turns > 2:
            out.append(where + "goes up and down %d times" % turns)
        # 0xcc, 0xcb, 0x9a: reloading, the weapon is down
        arm = [float(r["arm_ahead"]) for r in g if not {"cc", "cb", "9a"} & {a.split(":")[0] for a in r["animations"].split()}]
        if not blade and name.startswith("aimed") and min(arm, default=1) < 0.5:
            out.append(where + "the weapon does not point ahead (%.2f)" % min(arm))
        if name == "shoot":
            shots += 1
            if not blade and v["rounds"][0] <= v["rounds"][-1]:
                out.append(where + "no shot")
    if not parts:
        out.append("nothing in the table")
    return out


if __name__ == "__main__":
    names = [a for a in sys.argv[1:] if not a.startswith("--")]
    with open(names[0] if names else "scratch/crouch.csv", newline="") as f:
        found = problems(list(csv.DictReader(f)), "--blade" in sys.argv)
    print("\n".join("FAIL " + p for p in found) or "ok")
    sys.exit(bool(found))
