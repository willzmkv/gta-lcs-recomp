#!/usr/bin/env python3
"""Packs a release into an AppImage: one file that opens the launcher on any recent Linux.

    python3 tools/build_appimage.py [the options of tools/release.py]

Like every release it has the launcher and this port's source, never lcs or a file of the game: the launcher copies the
source to ~/.local/share/LCSRecomp/install (tools/update.py install) and builds the game there. tools/release.py makes
the files and calls pack(). appimagetool and the AppImage runtime are downloaded from their official releases, by
SHA-256, to build/dist/cache. Standard library only; Linux only.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as c  # noqa: E402

APPIMAGETOOL = ("https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage",
                "ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0")
RUNTIME = ("https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64",
           "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d")
PAYLOAD = os.path.join("usr", "share", "lcs-recomp", "release")  # launcher/model/tasks.cpp and tools/update.py look here
NEWEST_GLIBC = (2, 39)      # Ubuntu 24.04
NEWEST_GLIBCXX = (3, 4, 33)

APPRUN = """#!/bin/sh
here="$(dirname "$(readlink -f "$0")")"
exec "$here/usr/bin/LCSLauncher" "$@"
"""
DESKTOP = """[Desktop Entry]
Type=Application
Name=GTA: Liberty City Stories
Comment=Builds and plays the native port of the game from your own copy
Comment[pt_BR]=Compila e abre o port nativo do jogo a partir da sua cópia
Exec=LCSLauncher
Icon=lcs-recomp
Categories=Game;ActionGame;
Terminal=false
StartupWMClass=LCSLauncher
"""


def fetch(source, cache):
    url, sha256 = source
    path = os.path.join(cache, sha256[:12] + "-" + url.rsplit("/", 1)[1])
    if not os.path.isfile(path):
        print("[appimage] downloading " + url)
        c.download(url, path)
    with open(path, "rb") as f:
        got = hashlib.sha256(f.read()).hexdigest()
    if got != sha256:
        os.remove(path)
        c.fail("%s: SHA-256 %s, expected %s" % (url, got, sha256))
    os.chmod(path, 0o755)
    return path


def check_age(program):
    """Refuses a launcher that needs a newer system library than NEWEST_*: it wouldn't open on older systems."""
    with open(program, "rb") as f:
        data = f.read()
    for name, limit in ((b"GLIBC", NEWEST_GLIBC), (b"GLIBCXX", NEWEST_GLIBCXX)):
        versions = {tuple(int(n) for n in v.split(b".")) for v in re.findall(rb"\0" + name + rb"_(\d+(?:\.\d+)+)(?=\0)", data)}
        newest = max(versions, default=(0,))
        text = ".".join(map(str, newest))
        if newest > limit:
            c.fail("the launcher needs %s %s; the limit is %s" % (name.decode(), text, ".".join(map(str, limit))))
        print("[appimage] the launcher needs %s %s" % (name.decode(), text))


def pack(stage, out, cache):
    """`stage`: a release's folder (tools/release.py), with RELEASE.json. Writes `out`, the AppImage."""
    launcher = os.path.join(stage, "LCSLauncher")
    check_age(launcher)
    appdir = os.path.join(os.path.dirname(stage), "AppDir")
    shutil.rmtree(appdir, ignore_errors=True)
    shutil.copytree(stage, os.path.join(appdir, PAYLOAD))
    os.makedirs(os.path.join(appdir, "usr", "bin"))
    shutil.copy2(launcher, os.path.join(appdir, "usr", "bin", "LCSLauncher"))  # the image stores the same bytes once
    for name, text in (("AppRun", APPRUN), ("lcs-recomp.desktop", DESKTOP)):
        with open(os.path.join(appdir, name), "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    os.chmod(os.path.join(appdir, "AppRun"), 0o755)
    for name in ("lcs-recomp.png", ".DirIcon"):
        shutil.copyfile(os.path.join(stage, "launcher", "launcher.png"), os.path.join(appdir, name))
    # without FUSE on the build machine the tool extracts itself first
    env = dict(os.environ, ARCH="x86_64", APPIMAGE_EXTRACT_AND_RUN="1")
    done = subprocess.run([fetch(APPIMAGETOOL, cache), "--no-appstream", "--runtime-file", fetch(RUNTIME, cache), appdir, out],
                          env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if done.returncode != 0 or not os.path.isfile(out):
        c.fail("appimagetool failed:\n" + done.stdout[-3000:])
    os.chmod(out, 0o755)
    shutil.rmtree(appdir)


if __name__ == "__main__":
    if c.IS_WINDOWS:
        c.fail("an AppImage is made on Linux")
    import release
    release.main()
