#!/usr/bin/env python3
"""Makes the download players get: the launcher, this port's source and a small Python - never a file of the game.

    python tools/release.py [--ref HEAD] [--out DIR] [--no-single-exe]
    python tools/release.py --check FILE... [--game-files DIR]    compares finished packages with the game's files

The launcher builds the game on the player's PC from their own Android and iPad copies, so there is no lcs.exe in it.
Writes to build/dist/:
  LCS-Recomp-<version>-windows.zip   a folder to extract anywhere; LCSLauncher.exe is what to open
  LCS-Recomp-<version>.exe           the same in one file: it extracts itself next to where it is, and opens
  (each with its .sha256)
On Linux, with the launcher built on this system (it uses the system's Python):
  LCS-Recomp-<version>-linux.zip         the folder
  LCS-Recomp-<version>-x86_64.AppImage   the same in one file (tools/build_appimage.py)

The files come from git (--ref), not from the working folder, and only those in INCLUDE. The launcher is compiled from
them. Everything is compared with the .ipa and the .apk on this PC (--game-files: the folder that has them, or
the list of their files that --list-game-files wrote on another PC): one identical file stops the release.
GitHub's machines don't have those files (.github/workflows/build.yml): --unchecked makes the packages without the
comparison, and --check does it afterwards, on a PC that has them. Never publish a package that didn't pass it.
Standard library only.
"""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_appimage  # noqa: E402
import common as c  # noqa: E402
import doctor  # noqa: E402

DIST = os.path.join(c.DEFAULT_BUILD, "dist")
REPOSITORY = "willzmkv/gta-lcs-recomp"
LAUNCHER = "LCSLauncher.exe" if c.IS_WINDOWS else "LCSLauncher"
PAYLOAD_MAGIC = b"LCSREC_ZIP_PAYLOAD"  # launcher/main.cpp reads it

PYTHON = ("3.14.11", "52b9775fe08eb7344068fb2ea161482cd78fdccbbe921603271cd60aaaec5964")

# what a player's folder needs; everything else in git (agent notes, tests, research scripts, the handheld port) stays
INCLUDE = ["src/", "third_party/", "launcher/", "CMakeLists.txt", "VERSION", "LICENSE", "docs/JOGADOR.md", "docs/PLAYER.md",
           "docs/CONFIGURACAO.md", "modloader/README.md"] + \
          ["tools/%s.py" % name for name in ("common", "build", "doctor", "extract_assets", "ipad_shaders", "setup_vs", "backup",
                                             "report", "build_dir", "update", "ultra_violence", "linux_packages", "hlsl_dxbc", "hlsl_spirv")]
EXCLUDE = ("launcher/assets/characters_orig/",)
RENAME = {"docs/JOGADOR.md": "LEIA-ME.txt", "docs/PLAYER.md": "README.txt"}  # opened by double click
TRANSLATION = "launcher/assets/lang/portuguese.gxt"  # the community's Portuguese text, not Rockstar's
GAME_FILE = re.compile(r"\.(wad|ipa|apk|apks|apkm|xapk|obb|so|gxt|scm|img|dff|txd|pvr|ifp|raw|bnk|m4v|b|set|glsl)$", re.I)


def git(*args):
    return subprocess.run(["git", "-C", c.ROOT] + list(args), check=True, capture_output=True).stdout


def copy_source(stage, ref):
    with tarfile.open(fileobj=io.BytesIO(git("archive", "--format=tar", ref))) as tar:
        for member in tar.getmembers():
            name = member.name
            if not member.isfile() or not any(name == i or (i.endswith("/") and name.startswith(i)) for i in INCLUDE) \
                    or name.startswith(EXCLUDE):
                continue
            target = os.path.join(stage, *RENAME.get(name, name).split("/"))
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with open(target, "wb") as f:
                f.write(tar.extractfile(member).read())
            if member.mode & 0o111 and not c.IS_WINDOWS:
                os.chmod(target, 0o755)


def build_launcher(stage):
    env = dict(os.environ, LCS_BUILD_DIR=os.path.join(DIST, "launcher-build"))
    if subprocess.run([sys.executable, "-I", os.path.join(stage, "tools", "build.py"), "--launcher"], env=env).returncode != 0:
        c.fail("the launcher didn't build")
    for leftover in ("Release", "build", "logs"):
        shutil.rmtree(os.path.join(stage, leftover), ignore_errors=True)
    for d, dirs, _ in os.walk(stage):
        if "__pycache__" in dirs:
            shutil.rmtree(os.path.join(d, "__pycache__"))


def bundle_python(stage):
    version, sha256 = PYTHON
    name = "python-%s-embed-amd64.zip" % version
    cached = os.path.join(DIST, "cache", name)
    if not os.path.isfile(cached):
        print("[release] downloading " + name)
        c.download("https://www.python.org/ftp/python/%s/%s" % (version, name), cached)
    with open(cached, "rb") as f:
        got = hashlib.sha256(f.read()).hexdigest()
    if got != sha256:
        os.remove(cached)
        c.fail("%s: SHA-256 %s, expected %s" % (name, got, sha256))
    with zipfile.ZipFile(cached) as z:
        z.extractall(os.path.join(stage, "python"))


def licenses(stage):
    """THIRD_PARTY_LICENSES.txt, from the licence file of each bundled library; one without any stops the release."""
    parts = []

    def add(title, path):
        with open(path, encoding="utf-8", errors="replace") as f:
            parts.append("=" * 78 + "\n" + title + "\n" + "=" * 78 + "\n" + f.read().strip() + "\n")

    folders = [os.path.join("third_party", n) for n in sorted(os.listdir(os.path.join(stage, "third_party")))]
    externals = os.path.join("third_party", "dynarmic", "externals")
    folders += [os.path.join(externals, n) for n in sorted(os.listdir(os.path.join(stage, externals)))]
    for folder in folders:
        full = os.path.join(stage, folder)
        if not os.path.isdir(full):
            continue
        found = [n for n in sorted(os.listdir(full)) if re.match(r"(?i)(license|licence|copying|copyright|ofl)[^/]*$", n)
                 and os.path.isfile(os.path.join(full, n))]
        if os.path.basename(folder) == "stb":
            with open(os.path.join(full, "stb_image.h"), encoding="utf-8", errors="replace") as f:
                text = f.read()
            parts.append("=" * 78 + "\nstb (third_party/stb)\n" + "=" * 78 + "\n" +
                         text[text.rindex("This software is available under 2 licenses"):].replace("*/", "").strip() + "\n")
        elif not found:
            c.fail("no licence file in " + folder)
        for name in found:
            add("%s (%s)" % (os.path.basename(folder), os.path.join(folder, name).replace(os.sep, "/")), os.path.join(full, name))
    add("Button icons: Input Prompts, by Kenney (launcher/assets/prompts)",
        os.path.join(stage, "launcher", "assets", "prompts", "License.txt"))
    if os.path.isfile(os.path.join(stage, "python", "LICENSE.txt")):
        add("Python (python/LICENSE.txt)", os.path.join(stage, "python", "LICENSE.txt"))
    with open(os.path.join(stage, "THIRD_PARTY_LICENSES.txt"), "w", encoding="utf-8") as f:
        f.write("This project is under the GPL-3.0 (LICENSE). It comes with these libraries and tools, under their own "
                "licences.\n\n" + "\n".join(parts))


def stage_files(stage):
    return sorted(os.path.relpath(os.path.join(d, f), stage).replace(os.sep, "/") for d, _, files in os.walk(stage) for f in files)


def game_files(source):
    """{(size, CRC-32): name} of the files in the .ipa and the .apk of a folder, or read from a list of them."""
    if os.path.isfile(source):
        with open(source, encoding="utf-8") as f:
            return {(size, crc): name for size, crc, name in json.load(f)}
    packages = [doctor.find_package(source, ".ipa", ".app/worldps.glsl"),
                doctor.find_package(os.path.join(source, "gtalcs", "gamedata"), ".apk", "arm64-v8a/libgame.so") or
                doctor.find_package(source, ".apk", "arm64-v8a/libgame.so")]
    if not all(packages):
        c.fail("the .ipa and the .apk must be in %s (--game-files): the release is compared with them" % source)
    found = {}
    for package in packages:
        with zipfile.ZipFile(package) as z:
            found.update({(i.file_size, i.CRC): i.filename for i in z.infolist() if i.file_size > 64})
    return found


def guard(stage, source):
    """No file of the game: not by name, not a program for another processor, not the same bytes as one in the .ipa / .apk."""
    game = game_files(source) if source else {}
    if source and len(game) < 100:
        c.fail("not a list of the game's files: " + source)
    problems = []
    for rel in stage_files(stage):
        with open(os.path.join(stage, *rel.split("/")), "rb") as f:
            data = f.read()
        same = game.get((len(data), zlib.crc32(data)))
        if same:
            problems.append("%s: the same file as %s" % (rel, same))
        elif GAME_FILE.search(rel) and rel != TRANSLATION and not rel.startswith(("third_party/", "python/")):
            problems.append(rel + ": a game file's extension")
        elif data[:4] == b"\x7fELF" and data[18:20] == b"\xb7\x00":
            problems.append(rel + ": an ARM64 program")
        elif rel.lower().endswith(("/lcs.exe", "/lcs")) or rel in ("lcs.exe", "lcs"):
            problems.append(rel + ": the built game")
    if problems:
        c.fail("refused:\n  " + "\n  ".join(problems))
    print("[release] compared with %d files of the game: none in the package" % len(game) if source else
          "[release] NOT compared with the game's files: run --check on the packages before publishing them")


def check(packages, source):
    """guard() on finished packages: the .zip, the single .exe (a zip after the launcher) and the .AppImage."""
    for package in packages:
        with tempfile.TemporaryDirectory() as folder:
            if package.endswith(".AppImage"):
                image = os.path.join(folder, "package.AppImage")
                shutil.copyfile(package, image)
                os.chmod(image, 0o755)
                subprocess.run([image, "--appimage-extract"], cwd=folder, check=True, stdout=subprocess.DEVNULL)
                os.remove(image)
            else:
                with zipfile.ZipFile(package) as z:
                    z.extractall(folder)
            stage = next((d for d, _, files in os.walk(folder) if "RELEASE.json" in files), None)
            if not stage:
                c.fail("no RELEASE.json in " + package)
            print("[release] %s: %d files" % (os.path.basename(package), len(stage_files(stage))))
            guard(stage, source)


def self_test(stage):
    """The packaged launcher runs its own scripts with its own Python; what that leaves behind is removed."""
    out, before = os.path.join(DIST, "selftest.txt"), set(stage_files(stage))
    code = subprocess.run([os.path.join(stage, LAUNCHER), "--self-test", "--out", out], cwd=stage, timeout=300).returncode
    if os.path.isfile(out):
        with open(out, encoding="utf-8", errors="replace") as f:
            print("\n".join("[release]   " + line for line in f.read().splitlines()))
        os.remove(out)
    if code != 0:
        c.fail("the packaged launcher failed its self-test (code %d)" % code)
    for rel in set(stage_files(stage)) - before:
        os.remove(os.path.join(stage, *rel.split("/")))


def write_zip(out, stage, files, prefix, when):
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for rel in files:
            path = os.path.join(stage, *rel.split("/"))
            info = zipfile.ZipInfo.from_file(path, prefix + rel)
            info.date_time = when
            with open(path, "rb") as f:
                z.writestr(info, f.read(), zipfile.ZIP_DEFLATED, 9)


def checksum(path):
    with open(path, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    with open(path + ".sha256", "w", encoding="utf-8", newline="\n") as f:
        f.write("%s  %s\n" % (digest, os.path.basename(path)))
    print("[release] %s  %.1f MB  %s" % (path, os.path.getsize(path) / 1e6, digest))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ref", default="HEAD")
    ap.add_argument("--out", default=DIST)
    ap.add_argument("--no-single-exe", action="store_true")
    ap.add_argument("--game-files", default=c.ROOT, metavar="DIR_OR_LIST")
    ap.add_argument("--list-game-files", metavar="FILE", help="only writes the list for --game-files on another PC")
    ap.add_argument("--unchecked", action="store_true", help="without the game's files; --check must follow")
    ap.add_argument("--check", nargs="+", metavar="PACKAGE", help="only compares finished packages with the game's files")
    a = ap.parse_args()
    if a.check:
        check(a.check, os.path.abspath(a.game_files))
        return
    if a.list_game_files:
        with open(a.list_game_files, "w", encoding="utf-8") as f:
            json.dump([[size, crc, name] for (size, crc), name in game_files(os.path.abspath(a.game_files)).items()], f)
        return
    changed = git("status", "--porcelain").decode().strip()
    if changed and a.ref == "HEAD":
        print("[release] note: uncommitted changes are not in the release:\n" + changed)
    version = git("show", a.ref + ":VERSION").decode().strip()
    commit = git("rev-parse", a.ref).decode().strip()
    name = "LCS-Recomp-%s-%s" % (version, "windows" if c.IS_WINDOWS else "linux")
    stage = os.path.join(DIST, "stage", name)
    shutil.rmtree(os.path.join(DIST, "stage"), ignore_errors=True)
    os.makedirs(stage)
    copy_source(stage, a.ref)
    build_launcher(stage)
    if c.IS_WINDOWS:
        bundle_python(stage)
    licenses(stage)
    listed = sorted(stage_files(stage) + ["RELEASE.json"])
    with open(os.path.join(stage, "RELEASE.json"), "w", encoding="utf-8") as f:
        json.dump({"version": version, "repository": REPOSITORY, "commit": commit, "files": listed}, f, indent=0)
    guard(stage, "" if a.unchecked else os.path.abspath(a.game_files))
    self_test(stage)
    files = stage_files(stage)
    # one date for every file, a day before the commit's: in the past in every time zone, or the build would start over
    when = time.gmtime(int(git("log", "-1", "--format=%ct", a.ref)) - 86400)[:6]
    os.makedirs(a.out, exist_ok=True)
    package = os.path.join(a.out, name + ".zip")
    write_zip(package, stage, files, name + "/", when)
    checksum(package)
    if c.IS_WINDOWS and not a.no_single_exe:
        single = os.path.join(a.out, "LCS-Recomp-%s.exe" % version)
        payload = os.path.join(DIST, "payload.zip")
        write_zip(payload, stage, files, "", when)
        with open(os.path.join(stage, LAUNCHER), "rb") as f:
            launcher = f.read()
        with open(payload, "rb") as f:
            data = f.read()
        with open(single, "wb") as f:
            f.write(launcher + data + len(data).to_bytes(8, "little") + PAYLOAD_MAGIC)
        os.remove(payload)
        checksum(single)
    if not c.IS_WINDOWS:
        image = os.path.join(a.out, "LCS-Recomp-%s-x86_64.AppImage" % version)
        build_appimage.pack(stage, image, os.path.join(DIST, "cache"))
        checksum(image)
    c.event(result="ok", path=package, version=version)


if __name__ == "__main__":
    main()
