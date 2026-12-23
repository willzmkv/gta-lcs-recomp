#!/usr/bin/env python3
"""Checks this PC and this folder: space, memory, processor, compiler, the player's game files, the built game.
Changes nothing. Standard library only.

    python tools/doctor.py          readable
    python tools/doctor.py --json   for the launcher
"""
import argparse
import json
import os
import platform
import shutil
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build as builder  # noqa: E402
import common as c  # noqa: E402
from common import tr  # noqa: E402

NEED_BUILD = 2 * c.GB   # the compiler's files (681 MB with Visual Studio 2022) and the program
NEED_FILES = 4 * c.GB   # the game's files copied from the .apk and the .ipa (3.2 GB)
NEED_RAM = 8 * c.GB
MAX_PATH_LENGTH = 130   # of this folder: the deepest build file is 121 characters below it, Windows stops at 260

LIBS = os.path.join(c.ROOT, "gtalcs", "gamefiles", "android-libs")
WADS = os.path.join(c.ROOT, "gtalcs", "gamefiles", "assets")
IPAD = os.path.join(c.ROOT, "assets", "ipad")


def writable(path):
    """Can files be made in this folder? Tried for real; folders made for the test are removed."""
    made = []
    probe = os.path.abspath(path)
    while not os.path.exists(probe):
        made.append(probe)
        probe = os.path.dirname(probe)
    try:
        os.makedirs(path, exist_ok=True)
        test = os.path.join(path, ".lcs-write-test")
        with open(test, "w", encoding="utf-8") as f:
            f.write("x")
        os.remove(test)
        return True
    except OSError:
        return False
    finally:
        for folder in made:
            try:
                os.rmdir(folder)
            except OSError:
                pass


def place_warnings(path):
    """What makes a folder a poor place for the game or its build: [{code, message}]."""
    warnings = []

    def warn(code, message):
        warnings.append({"code": code, "message": message})

    low = os.path.abspath(path).lower()
    for var in ("ProgramFiles", "ProgramFiles(x86)", "ProgramW6432"):
        base = os.environ.get(var)
        if base and low.startswith(base.lower().rstrip("\\") + "\\"):
            warn("program_files", tr("A pasta fica em Arquivos de Programas, onde o Windows não deixa gravar. Mova-a, por exemplo "
                                     "para C:\\Games\\LCS.", "The folder is in Program Files, where Windows doesn't let it write. "
                                     "Move it, for example to C:\\Games\\LCS."))
            break
    synced = [os.environ.get(v) for v in ("OneDrive", "OneDriveConsumer", "OneDriveCommercial")]
    if any(s and low.startswith(s.lower().rstrip("\\") + "\\") for s in synced) or any(
            "\\" + name + "\\" in low + "\\" for name in ("onedrive", "dropbox", "google drive", "icloud drive", "iclouddrive")):
        warn("synced", tr("A pasta é sincronizada com a nuvem (OneDrive, Dropbox...): são gigabytes de arquivos, e a sincronização "
                          "pode travar a compilação. Mova-a, por exemplo para C:\\Games\\LCS.",
                          "The folder is synced to the cloud (OneDrive, Dropbox...): it holds gigabytes, and syncing can lock files "
                          "during the build. Move it, for example to C:\\Games\\LCS."))
    if c.IS_WINDOWS:
        import ctypes
        if low.startswith("\\\\") or ctypes.windll.kernel32.GetDriveTypeW(os.path.splitdrive(low)[0] + "\\") == 4:
            warn("network", tr("A pasta fica na rede: use um disco deste PC.", "The folder is on the network: use a drive of this PC."))
        if len(os.path.abspath(path)) > MAX_PATH_LENGTH:
            warn("long_path", tr("O caminho da pasta tem %d letras, e o Windows limita o total a 260. Use um mais curto, por exemplo "
                                 "C:\\Games\\LCS.", "The folder's path is %d characters long, and Windows stops at 260 in all. Use a "
                                 "shorter one, for example C:\\Games\\LCS.") % len(os.path.abspath(path)))
    if not writable(path):
        warn("read_only", tr("Não é permitido gravar nesta pasta. Mova-a, por exemplo para C:\\Games\\LCS.",
                             "This folder can't be written to. Move it, for example to C:\\Games\\LCS."))
    return warnings


def check_folder(files, built):
    warnings = place_warnings(c.ROOT)
    if not c.same_path(c.BUILD, c.DEFAULT_BUILD):
        warnings += [w for w in place_warnings(c.BUILD) if w["code"] not in [x["code"] for x in warnings]]
    need_files = 0 if files["ok"] else NEED_FILES
    need_build = 0 if built else NEED_BUILD
    free = shutil.disk_usage(c.existing(c.BUILD)).free
    free_root = shutil.disk_usage(c.existing(c.ROOT)).free
    same_drive = os.path.splitdrive(c.BUILD)[0].lower() == os.path.splitdrive(c.ROOT)[0].lower()
    need = need_build + (need_files if same_drive else 0)
    ok = free >= need and free_root >= need_files
    if not ok:
        warnings.append({"code": "disk_full", "message": tr(
            "Faltam %.1f GB livres: os arquivos do jogo e a compilação precisam de cerca de %.0f GB.",
            "%.1f GB more free space is needed: the game's files and the build take about %.0f GB.")
            % (max(need - free, need_files - free_root) / c.GB, (need_files + need_build) / c.GB)})
    return {"path": c.ROOT, "build": c.BUILD, "free_gb": round(free / c.GB, 2), "free_bytes": free, "need_bytes": need,
            "ok": ok, "warnings": warnings}


def check_memory():
    total = c.memory_bytes()
    return {"total_gb": round(total / c.GB, 1), "ok": not total or total >= NEED_RAM * 0.9,  # what is left of 8 GB
            "message": "%.0f GB" % (total / c.GB) if total else "?"}


def check_cpu():
    name, ok = platform.processor() or platform.machine(), True
    if c.IS_WINDOWS:
        import ctypes
        import winreg
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DESCRIPTION\System\CentralProcessor\0") as key:
                name = winreg.QueryValueEx(key, "ProcessorNameString")[0].strip()
        except OSError:
            pass
        ok = bool(ctypes.windll.kernel32.IsProcessorFeaturePresent(38))  # PF_SSE4_2
    else:
        try:
            with open("/proc/cpuinfo", encoding="utf-8", errors="replace") as f:
                text = f.read()
            name = next((line.split(":", 1)[1].strip() for line in text.splitlines() if line.startswith("model name")), name)
            ok = "sse4_2" in text
        except OSError:
            pass
    return {"ok": ok, "message": name}


def ipad_complete():
    """tools/extract_assets.py writes this shader last, with the port's edits in it."""
    try:
        with open(os.path.join(IPAD, "WorldPs.glsl"), encoding="utf-8", errors="replace") as f:
            return "pc_color_grade" in f.read()
    except OSError:
        return False


def find_package(folder, extension, member):
    for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        path = os.path.join(folder, name)
        if name.lower().endswith(extension) and os.path.isfile(path):
            try:
                with zipfile.ZipFile(path) as z:
                    if any(n.lower().endswith(member) for n in z.namelist()):
                        return path
            except (OSError, zipfile.BadZipFile):
                pass
    return None


def check_game_files():
    main, music = os.path.join(WADS, "data_main.wad"), os.path.join(WADS, "data_music.wad")
    problems, missing = {}, []
    for name in c.ANDROID_LIBS:
        path = os.path.join(LIBS, name)
        if not os.path.isfile(path):
            missing.append(name)
            continue
        with open(path, "rb") as f:
            problem = c.android_lib_problem(name, f.read())
        if problem:
            problems[name] = problem
    files = {"libgame": os.path.join(LIBS, "libGame.so") if "libGame.so" not in missing and not problems else None,
             "data_main": main if os.path.isfile(main) else None,
             "data_music": music if os.path.isfile(music) else None,
             "ipad_extracted": IPAD if ipad_complete() else None,
             "ipa_source": find_package(c.ROOT, ".ipa", ".app/worldps.glsl"),
             "apk_source": find_package(os.path.join(c.ROOT, "gtalcs", "gamedata"), ".apk", "arm64-v8a/libgame.so")}
    android_ok = not missing and not problems and bool(files["data_main"])
    ipad_ok = bool(files["ipad_extracted"])
    return {"files": files, "android_ok": android_ok, "ipad_ok": ipad_ok, "ok": android_ok and ipad_ok,
            "problem": next(iter(problems.values()), "")}


def check_build():
    exe, info, reasons = c.built_game(), builder.read_info(c.BUILD), []
    if exe:
        if not info:
            reasons.append(tr("compilado por uma versão antiga do launcher", "built by an older launcher"))
        elif info.get("source") != builder.source_hash():
            reasons.append(tr("o código do port (compilado: %s, aqui: %s)", "the port's code (built: %s, here: %s)")
                           % (info.get("version", "?"), c.version_text()))
    return {"built": bool(exe), "current": bool(exe) and not reasons, "reasons": reasons, "exe": exe,
            "info": {"opt": info.get("opt", ""), "time": info.get("time") or (os.path.getmtime(exe) if exe else 0),
                     "version": info.get("version", ""), "compiler": info.get("compiler", "")}}


def run_doctor():
    game_files, build, compiler = check_game_files(), check_build(), c.toolchain()
    if not c.IS_WINDOWS:
        missing = builder.linux_missing()
        if missing:
            compiler.update(ok=False, code="missing_packages", missing=[m[0] for m in missing],
                            packages=[m[1] for m in missing], command=" ".join(builder.packages_command(missing, "sudo")),
                            message=tr("Faltam: ", "Missing: ") + ", ".join(m[0] for m in missing))
    # a built game needs no compiler to be played
    step = "disc" if not game_files["ok"] else "play" if build["built"] else "tools" if not compiler["ok"] else "build"
    folder = check_folder(game_files, build["built"])
    return {"folder": folder, "memory": check_memory(), "cpu": check_cpu(), "compiler": compiler,
            "downloads": {"ok": True, "bundled": True, "message": "third_party/"},
            "python": {"version": platform.python_version(),
                       "bundled": os.path.normcase(sys.executable).startswith(os.path.normcase(os.path.join(c.ROOT, "python") + os.sep))},
            "game_files": game_files, "build": build, "next": step,
            "overall_ok": folder["ok"] and game_files["ok"] and (compiler["ok"] or build["built"])}


def print_report(report):
    def line(ok, name, text):
        print("%s %-14s %s" % ("[OK]" if ok else "[!!]", name, text))

    files = report["game_files"]
    print("GTA: Liberty City Stories PC port - " + report["folder"]["path"])
    line(report["folder"]["ok"], "Free space", "%.1f GB" % report["folder"]["free_gb"])
    for w in report["folder"]["warnings"]:
        print("       " + w["message"])
    line(report["memory"]["ok"], "Memory", report["memory"]["message"])
    line(report["cpu"]["ok"], "Processor", report["cpu"]["message"])
    line(report["compiler"]["ok"], "Compiler", report["compiler"]["message"])
    line(files["android_ok"], "Android files", files["problem"] or ("version %s" % c.GAME_VERSION if files["android_ok"] else "missing"))
    line(files["files"]["data_music"], "Android music", "data_music.wad" if files["files"]["data_music"] else "missing: no radio")
    line(files["ipad_ok"], "iPad files", "complete" if files["ipad_ok"] else "missing or incomplete")
    line(report["build"]["current"], "Game", report["build"]["exe"] or "not built")
    for reason in report["build"]["reasons"]:
        print("       changed: " + reason)
    print("next: " + report["next"])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--json", action="store_true")
    report, as_json = run_doctor(), ap.parse_args().json
    print(json.dumps(report)) if as_json else print_report(report)


if __name__ == "__main__":
    main()
