#!/usr/bin/env python3
"""Installs Linux packages for the build: the one part of the setup that runs as root. Standard library only, and it
imports nothing of the project, so what runs as root is short enough to read.

    sudo python3 tools/linux_packages.py install PACKAGE...

tools/build.py --install-deps runs it through pkexec (the desktop's password prompt). The package manager is the
distribution's: apt, dnf or pacman.
"""
import os
import re
import subprocess
import sys


def family():
    """0 Debian / Ubuntu (apt), 1 Fedora (dnf), 2 Arch (pacman)."""
    try:
        with open("/etc/os-release", encoding="utf-8") as f:
            text = f.read().lower()
    except OSError:
        return 0
    like = " ".join(re.findall(r"^(?:id|id_like)=\"?([^\"\n]*)", text, re.M))
    if any(w in like for w in ("fedora", "rhel", "centos")):
        return 1
    if any(w in like for w in ("arch", "manjaro", "endeavouros", "cachyos")):
        return 2
    return 0


def main():
    packages = sys.argv[2:]
    if len(sys.argv) < 3 or sys.argv[1] != "install":
        sys.exit(__doc__)
    if os.geteuid() != 0:
        sys.exit("[packages] run as root (sudo / pkexec)")
    for p in packages:
        if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.+_:-]*", p):
            sys.exit("[packages] not a package name: %r" % p)
    cmd = (["apt-get", "install", "-y", "--no-install-recommends"], ["dnf", "install", "-y"],
           ["pacman", "-S", "--needed", "--noconfirm"])[family()] + packages
    print("[packages] " + " ".join(cmd), flush=True)
    sys.exit(subprocess.call(cmd, env=dict(os.environ, DEBIAN_FRONTEND="noninteractive")))


if __name__ == "__main__":
    main()
