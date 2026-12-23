#!/usr/bin/env python3
"""Backs up and restores the saved games. Standard library only.

    python tools/backup.py create [--name NAME]   the saves into backups/saves-<date>.zip
    python tools/backup.py list                   the backups, newest first
    python tools/backup.py restore NAME           the saves replaced by a backup's (the current ones are backed up
                                                  first); refused while the game runs

The saves are the .b files and gta_lcs.set in gtalcs/userdata/, and their pictures in thumbs/.
"""
import argparse
import datetime
import json
import os
import re
import sys
import time
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as c  # noqa: E402
from common import tr  # noqa: E402

BACKUPS = os.path.join(c.ROOT, "backups")
MANIFEST = "backup.json"
# what a backup holds and a restore may write: nothing else in a backup file is touched
SAVE = re.compile(r"gtalcs/userdata/(?!tmp_)[^/\\:]+\.(b|set)|thumbs/slot_\d+\.bmp", re.I)


def save_files():
    found = []
    for folder in ("gtalcs/userdata", "thumbs"):
        path = os.path.join(c.ROOT, *folder.split("/"))
        for name in sorted(os.listdir(path)) if os.path.isdir(path) else []:
            rel = folder + "/" + name
            if SAVE.fullmatch(rel) and os.path.isfile(os.path.join(path, name)):
                found.append(rel)
    return found


def full(rel):
    return os.path.join(c.ROOT, *rel.split("/"))


def slots(names):
    return sum(1 for n in names if n.lower().endswith(".b"))


def create(name=None, quiet=False):
    files = save_files()
    if not slots(files):
        c.fail(tr("Ainda não há jogos salvos.", "There are no saved games yet."), "no_saves")
    name = name or "saves-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    if not re.fullmatch(r"[\w .-]+", name):
        c.fail("not a usable name: " + name)
    os.makedirs(BACKUPS, exist_ok=True)
    out = os.path.join(BACKUPS, name + ".zip")
    with zipfile.ZipFile(out + ".part", "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr(MANIFEST, json.dumps({"created": int(time.time()), "files": {f: os.path.getmtime(full(f)) for f in files}}))
        for f in files:
            z.write(full(f), f)
    os.replace(out + ".part", out)
    print("[backup] %s: %d saved games" % (out, slots(files)))
    if not quiet:
        c.event(result="ok", path=out, name=name, saves=slots(files))
    return out


def listing():
    found = []
    for f in os.listdir(BACKUPS) if os.path.isdir(BACKUPS) else []:
        path = os.path.join(BACKUPS, f)
        if not f.endswith(".zip"):
            continue
        try:
            with zipfile.ZipFile(path) as z:
                manifest = json.loads(z.read(MANIFEST))
            count = slots(manifest["files"])
            found.append({"name": f[:-4], "path": path, "time": manifest["created"], "size": os.path.getsize(path),
                          "saves": tr("jogos salvos: %d", "saves: %d") % count})
        except (OSError, KeyError, ValueError, TypeError, zipfile.BadZipFile):
            continue
    found.sort(key=lambda b: b["time"], reverse=True)
    for b in found:
        print("%-32s %s  %s" % (b["name"], datetime.datetime.fromtimestamp(b["time"]).strftime("%Y-%m-%d %H:%M"), b["saves"]))
    c.event(result="ok", backups=found)


def restore(name):
    path = os.path.join(BACKUPS, os.path.basename(name if name.endswith(".zip") else name + ".zip"))
    if not os.path.isfile(path):
        c.fail(tr("Backup não encontrado: ", "No such backup: ") + path, "no_backup")
    if c.game_running():
        c.fail(tr("O jogo está aberto: feche-o antes de restaurar.", "The game is running: quit it first."), "game_running")
    try:
        with zipfile.ZipFile(path) as z:
            times = json.loads(z.read(MANIFEST))["files"]
            data = {n: z.read(n) for n in z.namelist() if SAVE.fullmatch(n)}  # read (and checked) before anything changes
    except (OSError, KeyError, ValueError, zipfile.BadZipFile) as e:
        c.fail(tr("O backup está danificado: ", "The backup is damaged: ") + str(e), "damaged_file")
    if not slots(data):
        c.fail(tr("Este backup não tem jogos salvos.", "This backup holds no saved games."), "no_backup")
    current = save_files()
    if slots(current):
        create("before-restore-" + datetime.datetime.now().strftime("%Y%m%d-%H%M%S"), quiet=True)
    for rel, content in data.items():
        os.makedirs(os.path.dirname(full(rel)), exist_ok=True)
        with open(full(rel) + ".part", "wb") as f:
            f.write(content)
        os.replace(full(rel) + ".part", full(rel))
        if rel in times:
            os.utime(full(rel), (times[rel], times[rel]))
    for rel in current:  # saves the backup doesn't have (they are in the backup made above)
        if rel not in data:
            os.remove(full(rel))
    print("[backup] restored %s: %d saved games" % (os.path.basename(path), slots(data)))
    c.event(result="ok", name=name, saves=slots(data))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("create").add_argument("--name")
    sub.add_parser("list")
    sub.add_parser("restore").add_argument("name")
    a = ap.parse_args()
    if a.cmd == "create":
        create(a.name)
    elif a.cmd == "list":
        listing()
    else:
        restore(a.name)


if __name__ == "__main__":
    main()
