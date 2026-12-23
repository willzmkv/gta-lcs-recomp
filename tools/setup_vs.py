#!/usr/bin/env python3
"""Installs what the Windows build needs from Microsoft: the Build Tools for Visual Studio 2022, with the C++ compiler,
the Windows SDK and CMake. Standard library only.

    python tools/setup_vs.py status                what is there and what is missing
    python tools/setup_vs.py install [--dry-run]   install or complete it; --dry-run prints what would run

- No Visual Studio 2022 or newer: downloads Microsoft's own installer (aka.ms; it runs only when its signature is
  Microsoft's) and installs the C++ tools. About 6 GB on disk.
- A Visual Studio without some of the parts: its own installer adds them.
Windows asks for administrator rights once, and Microsoft's installer shows its own progress window.
Microsoft's licence doesn't let a project like this one ship the compiler inside its download, so each player gets it from Microsoft.
"""
import argparse
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as c  # noqa: E402
from common import tr  # noqa: E402

BOOTSTRAPPER_URL = "https://aka.ms/vs/17/release/vs_BuildTools.exe"
WORKLOAD = "Microsoft.VisualStudio.Workload.VCTools"  # the Build Tools' "Desktop development with C++"
COMPONENTS = [c.VC_TOOLS, "Microsoft.VisualStudio.Component.VC.CMake.Project",
              "Microsoft.VisualStudio.Component.Windows11SDK.26100"]
CANCELLED = (1223, 1602)       # the administrator prompt, the installer's window
REBOOT = (3010, 1641)
NEED_GB = 8                    # free space on the Windows drive: about 6 GB installed, and the downloads


def adds(components):
    return [word for name in components for word in ("--add", name)]


def run_elevated(exe, args, dry_run):
    """Runs exe as administrator and waits for it; its exit code."""
    line = subprocess.list2cmdline(args)
    print("[setup] running as administrator: %s %s" % (exe, line), flush=True)
    if dry_run:
        return 0
    import ctypes
    from ctypes import wintypes

    class ShellExecuteInfo(ctypes.Structure):
        _fields_ = [("cbSize", wintypes.DWORD), ("fMask", ctypes.c_ulong), ("hwnd", wintypes.HWND),
                    ("lpVerb", wintypes.LPCWSTR), ("lpFile", wintypes.LPCWSTR), ("lpParameters", wintypes.LPCWSTR),
                    ("lpDirectory", wintypes.LPCWSTR), ("nShow", ctypes.c_int), ("hInstApp", wintypes.HINSTANCE),
                    ("lpIDList", ctypes.c_void_p), ("lpClass", wintypes.LPCWSTR), ("hkeyClass", wintypes.HKEY),
                    ("dwHotKey", wintypes.DWORD), ("hIcon", wintypes.HANDLE), ("hProcess", wintypes.HANDLE)]

    info = ShellExecuteInfo(cbSize=ctypes.sizeof(ShellExecuteInfo), fMask=0x40, lpVerb="runas",  # NOCLOSEPROCESS
                            lpFile=exe, lpParameters=line, nShow=1)
    shell32 = ctypes.WinDLL("shell32", use_last_error=True)
    if not shell32.ShellExecuteExW(ctypes.byref(info)):
        return ctypes.get_last_error() or CANCELLED[0]
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    k32.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    k32.WaitForSingleObject(info.hProcess, 0xFFFFFFFF)
    code = wintypes.DWORD()
    k32.GetExitCodeProcess(info.hProcess, ctypes.byref(code))
    k32.CloseHandle(info.hProcess)
    return code.value


def signed_by_microsoft(path):
    script = ("$s = Get-AuthenticodeSignature -LiteralPath $env:LCS_SIGNED_FILE; "
              "if ($s.Status -eq 'Valid' -and $s.SignerCertificate.Subject -match 'O=Microsoft Corporation') { 'ok' }")
    try:
        out = subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-Command", script], capture_output=True, text=True,
                             env=dict(os.environ, LCS_SIGNED_FILE=path), timeout=120).stdout
    except (OSError, subprocess.SubprocessError):
        return False
    return out.strip() == "ok"


def finish(code):
    if code in CANCELLED:
        c.fail(tr("A instalação foi cancelada; nada mudou.", "The installation was cancelled; nothing changed."), "elevation_denied")
    if code in REBOOT:
        c.fail(tr("Instalado. Reinicie o Windows e abra o launcher de novo.",
                  "Installed. Restart Windows, then open the launcher again."), "reboot_needed")
    if code != 0:
        c.fail(tr("O instalador da Microsoft parou com o código %d.", "Microsoft's installer ended with code %d.") % code,
               "install_failed")


def install(dry_run):
    if not c.IS_WINDOWS:
        c.fail("on Linux: python3 tools/build.py --install-deps", "install_failed")
    now = c.windows_toolchain()
    print("[setup] now: " + now["message"], flush=True)
    if now["ok"]:
        c.event(result="ok", message=now["message"])
        return
    windows_drive = os.environ.get("SystemDrive", "C:") + "\\"
    import shutil
    free = shutil.disk_usage(windows_drive).free
    if free < NEED_GB * c.GB:
        c.fail(tr("As ferramentas ocupam cerca de 6 GB no disco %s, e só há %.1f GB livres.",
                  "The tools take about 6 GB on drive %s, and only %.1f GB is free.") % (windows_drive, free / c.GB), "disk_full")
    installer = os.path.join(c.installer_dir(), "setup.exe")
    vs = now["vs"]
    # a Visual Studio the build knows (2022, 2026) gets the missing parts; anything else, the Build Tools beside it
    if vs and vs["major"] in c.GENERATORS and os.path.isfile(installer):
        c.stage("install", tr("Adicionando o que falta ao Visual Studio (a janela da Microsoft mostra o progresso)",
                              "Adding the missing parts to Visual Studio (Microsoft's window shows the progress)"))
        code = run_elevated(installer, ["modify", "--installPath", vs["path"], "--passive", "--norestart"] + adds(COMPONENTS), dry_run)
    else:
        bootstrapper = os.path.join(c.BUILD, "setup", "vs_BuildTools.exe")
        c.stage("download", tr("Baixando o instalador da Microsoft", "Downloading Microsoft's installer"))
        print("[setup] " + BOOTSTRAPPER_URL, flush=True)
        try:
            c.download(BOOTSTRAPPER_URL, bootstrapper, lambda done, total: c.event(progress=done >> 10, total=total >> 10, eta=None, note="KB"))
        except OSError as e:
            c.fail(tr("Não foi possível baixar o instalador: ", "The installer couldn't be downloaded: ") + str(e), "network")
        if not signed_by_microsoft(bootstrapper):
            os.remove(bootstrapper)
            c.fail(tr("O arquivo baixado não tem a assinatura da Microsoft; não foi executado.",
                      "The downloaded file isn't signed by Microsoft; it was not run."), "install_failed")
        print("[setup] signed by Microsoft", flush=True)
        c.stage("install", tr("Instalando as ferramentas (a janela da Microsoft mostra o progresso)",
                              "Installing the tools (Microsoft's window shows the progress)"))
        code = run_elevated(bootstrapper, ["--passive", "--wait", "--norestart", "--nocache"] + adds([WORKLOAD] + COMPONENTS), dry_run)
    finish(code)
    if dry_run:
        c.event(result="ok")
        return
    for _ in range(10):  # the installer's last writes
        now = c.windows_toolchain()
        if now["ok"]:
            break
        time.sleep(2)
    if not now["ok"]:
        c.fail(tr("Depois do instalador ainda falta: ", "Still missing after the installer: ") + now["message"], "install_failed")
    print("[setup] ok: " + now["message"], flush=True)
    c.event(result="ok", message=now["message"])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("status", "install"))
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()
    if a.command == "install":
        install(a.dry_run)
        return
    now = c.toolchain()
    print(("ok: " if now["ok"] else "missing: ") + now["message"])
    for vs in now.get("installs", []):
        print("  %s %s  %s  C++: %s  CMake: %s" % (vs["name"], vs["version"], vs["path"], vs["cpp"], bool(vs["cmake"])))
    sys.exit(0 if now["ok"] else 1)


if __name__ == "__main__":
    main()
