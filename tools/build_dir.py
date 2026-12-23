#!/usr/bin/env python3
"""Where the game is compiled: build/ in this folder, or a folder of the player's choice. Standard library only.

    python tools/build_dir.py              where it is now
    python tools/build_dir.py check PATH   what choosing PATH would mean; changes nothing
    python tools/build_dir.py set PATH     compile in PATH from now on (build/ here: back to the default)

PATH may be a new or empty folder, or one used before; in a folder with other things an "LCS-build" folder is made.
The choice is kept in .lcs-build-dir. Only the compiler's files, about 1 GB, go there: the game itself always runs from this folder.
"""
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as c  # noqa: E402
import doctor  # noqa: E402
from common import tr  # noqa: E402

SUBFOLDER = "LCS-build"


def is_build_folder(path):
    return any(os.path.exists(os.path.join(path, m)) for m in ("CMakeCache.txt", "build_info.json", "launcher.ini"))


def resolve(path):
    """The folder PATH would mean, and why it can't be used ("" when it can)."""
    path = os.path.abspath(os.path.expandvars(path.strip().strip('"')))
    if c.same_path(path, c.DEFAULT_BUILD) or c.same_path(path, c.ROOT):
        return c.DEFAULT_BUILD, ""
    if os.path.normcase(path).startswith(os.path.normcase(c.ROOT) + os.sep):
        return path, tr("ela fica dentro da pasta do jogo", "it is inside the game's folder")
    if os.path.isdir(path) and os.listdir(path) and not is_build_folder(path):
        path = os.path.join(path, SUBFOLDER)
    if os.path.isfile(path):
        return path, tr("é um arquivo, não uma pasta", "it is a file, not a folder")
    if os.path.splitdrive(path)[1] in ("\\", "/", ""):
        path = os.path.join(path, SUBFOLDER)
    return path, ""


def check(path):
    target, problem = resolve(path)
    if not problem and not doctor.writable(target):
        problem = tr("não é permitido gravar nela", "it can't be written to")
    free = shutil.disk_usage(c.existing(target)).free
    warnings = [w["message"] for w in doctor.place_warnings(target) if w["code"] != "read_only"]
    if free < doctor.NEED_BUILD:
        warnings.append(tr("Só há %.1f GB livres nesse disco.", "Only %.1f GB is free on that drive.") % (free / c.GB))
    return {"path": target, "default": c.same_path(target, c.DEFAULT_BUILD), "current": c.same_path(target, c.BUILD),
            "reused": os.path.isdir(target) and is_build_folder(target), "free_bytes": free, "warnings": warnings,
            "problem": problem, "ok": not problem}


def set_dir(path):
    result = check(path)
    if not result["ok"]:
        c.fail(tr("Não dá para usar %s: %s", "Can't use %s: %s") % (result["path"], result["problem"]), "build_dir_refused")
    target = result["path"]
    os.makedirs(target, exist_ok=True)
    settings = os.path.join(c.BUILD, "launcher.ini")  # the launcher keeps its settings in the build folder
    if os.path.isfile(settings) and not os.path.exists(os.path.join(target, "launcher.ini")):
        shutil.copy2(settings, os.path.join(target, "launcher.ini"))
    if result["default"]:
        if os.path.exists(c.BUILD_POINTER):
            os.remove(c.BUILD_POINTER)
    else:
        with open(c.BUILD_POINTER, "w", encoding="utf-8") as f:
            f.write(target + "\n")
    print("[build_dir] " + target)
    c.event(result="ok", path=target, previous=c.BUILD, default=result["default"], reused=result["reused"],
            old_built=not result["current"] and os.path.isfile(os.path.join(c.BUILD, "CMakeCache.txt")))


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "check":
        result = check(sys.argv[2])
        c.event(result="ok", **result)
        print(result["path"] + (": " + result["problem"] if result["problem"] else ""))
        for w in result["warnings"]:
            print("  " + w)
        sys.exit(0 if result["ok"] else 1)
    elif len(sys.argv) == 3 and sys.argv[1] == "set":
        set_dir(sys.argv[2])
    elif len(sys.argv) == 1:
        print(c.BUILD)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
