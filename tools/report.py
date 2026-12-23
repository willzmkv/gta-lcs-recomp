#!/usr/bin/env python3
"""A zip to attach to a bug report: logs, crash reports, settings and what this PC is. Standard library only.

    python tools/report.py [OUT.zip]        default: reports/report-<date>.zip

Holds the build logs, the newest logs of the game and its crash reports (.txt), lcs.ini, lcs.conf, controls.ini,
tools/doctor.py's checks, and the Windows, processor and graphics card names. Never the game's files, the saves or the
memory dumps (.dmp). The user's name and home folder are taken out of every file; nothing is sent anywhere.
"""
import datetime
import glob
import json
import os
import platform
import re
import subprocess
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as c  # noqa: E402
from common import tr  # noqa: E402

KEEP = 2 << 20  # the end of each log


def scrub(text):
    home = os.path.expanduser("~")
    user = os.environ.get("USERNAME") or os.environ.get("USER") or ""
    for spelling in (home.replace("\\", "\\\\"), home, home.replace("\\", "/")):
        if len(spelling) > 3:
            text = re.sub(re.escape(spelling), "~", text, flags=re.I)
    text = re.sub(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)+", "<email>", text)
    if len(user) >= 3:
        text = re.sub(r"(?<![A-Za-z0-9])" + re.escape(user) + r"(?![A-Za-z0-9])", "<user>", text, flags=re.I)
    return text


def tail(path):
    with open(path, "rb") as f:
        f.seek(0, os.SEEK_END)
        size = f.tell()
        f.seek(max(0, size - KEEP))
        text = f.read().decode("utf-8", "replace")
    return ("[... %d bytes cut ...]\n" % (size - KEEP) if size > KEEP else "") + text


def newest(pattern, count):
    return sorted(glob.glob(pattern), key=os.path.getmtime, reverse=True)[:count]


def system_info():
    info = {"system": platform.platform(), "machine": platform.machine(), "processors": os.cpu_count()}
    if c.IS_WINDOWS:
        command = ["powershell", "-NoProfile", "-NonInteractive", "-Command",
                   "Get-CimInstance Win32_VideoController | ForEach-Object { $_.Name + ' | ' + $_.DriverVersion }; "
                   "Get-CimInstance Win32_Processor | ForEach-Object { $_.Name }"]
    else:
        command = ["sh", "-c", "lspci | grep -iE 'vga|3d|display'; grep -m1 'model name' /proc/cpuinfo"]
    try:
        info["hardware"] = subprocess.run(command, capture_output=True, text=True, errors="replace", timeout=60).stdout.strip().splitlines()
    except (OSError, subprocess.SubprocessError):
        info["hardware"] = []
    return info


def main():
    c.stage("collect", tr("Juntando os registros", "Collecting the logs"))
    out = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(
        c.ROOT, "reports", "report-%s.zip" % datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    files = {}
    for path in newest(os.path.join(c.BUILD, "logs", "*.log"), 4) + newest(os.path.join(c.BUILD, "run", "*.log"), 4):
        files["build/" + os.path.relpath(path, c.BUILD).replace(os.sep, "/")] = path
    for path in newest(os.path.join(c.ROOT, "logs", "*.txt"), 6) + newest(os.path.join(c.ROOT, "logs", "*.log"), 4):
        files["logs/" + os.path.basename(path)] = path
    for name in ("lcs.ini", "launcher.ini", "gtalcs/lcs.conf", "gtalcs/controls.ini", "VERSION"):
        path = os.path.join(c.ROOT, *name.split("/"))
        if os.path.isfile(path):
            files[name] = path
    if os.path.isfile(os.path.join(c.BUILD, "build_info.json")):
        files["build/build_info.json"] = os.path.join(c.BUILD, "build_info.json")
    doctor = subprocess.run([sys.executable, "-I", os.path.join(c.ROOT, "tools", "doctor.py"), "--json"],
                            capture_output=True, encoding="utf-8", errors="replace")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name, path in files.items():
            z.writestr(name, scrub(tail(path)))
        z.writestr("doctor.json", scrub(doctor.stdout or doctor.stderr))
        z.writestr("system.json", scrub(json.dumps(system_info(), indent=1)))
    print("[report] %s (%d files): attach it to your bug report" % (out, len(files) + 2))
    c.event(result="ok", path=out)


if __name__ == "__main__":
    main()
