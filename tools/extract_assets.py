#!/usr/bin/env python3
"""Puts the player's own copies of the game (Android and iPad) where the port reads them. Standard library only.

    python tools/extract_assets.py --file PATH       .apk, .apks/.apkm/.xapk (a bundle), .obb, .zip, .ipa, .wad, .so
    python tools/extract_assets.py --apk A --ipa B   both
    --force                                          write files again even when they are already there

Android 2.4.379, arm64-v8a:
  libGame.so, data_main.wad, data_music.wad -> gtalcs/gamefiles/
iPad:
  models, textures, map and weather data, splash screens, shaders -> assets/ipad/
  the bank of menu sounds, which the launcher plays (AUDIO/NonPedBank*) -> assets/ipad/AUDIO/
  Movies/ -> gtalcs/gamefiles/assets/Movies/
Not taken from the iPad: the rest of AUDIO/ (byte for byte what the Android .wad files hold), TEXT/ and ANIM/ (the
Android program reads its own), the program itself, icons, code signatures.

Every file is written under a temporary name and renamed when complete, so a cancelled extraction leaves nothing half
done; assets/ipad/WorldPs.glsl is written last, and having it (with this port's edits: tools/ipad_shaders.py) is what
says the iPad's files are all there.
"""
import argparse
import hashlib
import os
import shutil
import struct
import sys
import tempfile
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as c  # noqa: E402
import ipad_shaders  # noqa: E402
from common import tr  # noqa: E402

LIBS = os.path.join(c.ROOT, "gtalcs", "gamefiles", "android-libs")
WADS = os.path.join(c.ROOT, "gtalcs", "gamefiles", "assets")
IPAD = os.path.join(c.ROOT, "assets", "ipad")
LAST = "WorldPs.glsl"
IPAD_FOLDERS = ("models", "data", "textures_pvr", "textures_pvr_lod", "textures_shared", "textures_shared_pvr", "splash")
IPAD_FILES = ("audio/nonpedbank.raw", "audio/nonpedbanklut.dat")
BUNDLES = (".apks", ".apkm", ".xapk", ".zip")
CHUNK = 1 << 20


def is_arm64_elf(head):
    return len(head) >= 20 and head[:4] == b"\x7fELF" and head[4] == 2 and struct.unpack_from("<H", head, 18)[0] == 183


def check_libgame(path):
    """Stops when the program isn't Android 2.4.379's: the port patches it at fixed addresses."""
    with open(path, "rb") as f:
        data = f.read()
    if not is_arm64_elf(data):
        c.fail(tr("Este APK tem a versão de 32 bits do jogo. É preciso a de 64 bits (arm64-v8a).",
                  "This APK holds the 32-bit version of the game. The 64-bit one (arm64-v8a) is needed."), "wrong_android")
    if hashlib.sha256(data).hexdigest() != c.LIBGAME_SHA256:
        c.fail(tr("Esta não é a versão %s do jogo para Android (arm64-v8a), a única que funciona com este port.",
                  "This isn't version %s of the Android game (arm64-v8a), the only one this port works with.")
               % c.LIBGAME_VERSION, "wrong_android")


class Job:
    """The files to write, and their progress in bytes."""

    def __init__(self, force):
        self.force, self.items = force, []

    def add(self, archive, info, target, transform=None):
        self.items.append((archive, info, target, transform))

    def is_there(self, info, target):
        return not self.force and os.path.isfile(target) and os.path.getsize(target) == info.file_size

    def run(self):
        todo = [i for i in self.items if i[3] or not self.is_there(i[1], i[2])]
        need = sum(i[1].file_size for i in todo)
        free = shutil.disk_usage(c.existing(c.ROOT)).free
        if free < need + (256 << 20):
            c.fail(tr("Faltam %.1f GB livres para copiar os arquivos do jogo.",
                      "Copying the game's files needs %.1f GB more free space.") % ((need + (256 << 20) - free) / c.GB),
                   "disk_full")
        progress = c.Throttle(need >> 20, "MB")
        done = written = 0
        for archive, info, target, transform in todo:
            os.makedirs(os.path.dirname(target), exist_ok=True)
            part = target + ".part"
            if transform:
                data = transform(archive.read(info))
                done += info.file_size
                if os.path.isfile(target) and not self.force:
                    with open(target, "rb") as f:
                        if f.read() == data:
                            continue
                with open(part, "wb") as f:
                    f.write(data)
            else:
                with archive.open(info) as src, open(part, "wb") as dst:  # zipfile checks the CRC at the end
                    while True:
                        block = src.read(CHUNK)
                        if not block:
                            break
                        dst.write(block)
                        done += len(block)
                        progress.update(done >> 20)
            if os.path.basename(target) == "libGame.so":
                try:
                    check_libgame(part)
                except SystemExit:
                    os.remove(part)
                    raise
            os.replace(part, target)
            written += 1
            progress.update(done >> 20)
        return written


def android_target(name):
    low = name.lower().replace("\\", "/")
    base = low.rsplit("/", 1)[-1]
    if low == "libgame.so" or low.endswith("arm64-v8a/libgame.so"):
        return os.path.join(LIBS, "libGame.so")
    if base in ("data_main.wad", "data_music.wad"):
        return os.path.join(WADS, base)
    return None


def extract_android(archive, force, nested=False):
    """The game's Android files in an open archive; how many it held. A bundle's inner .apk files are looked into."""
    job, found = Job(force), 0
    infos = archive.infolist()
    for info in infos:
        target = None if info.is_dir() else android_target(info.filename)
        if target:
            job.add(archive, info, target)
            found += 1
    if found:
        c.stage("android", tr("Copiando os arquivos do Android", "Copying the Android files"))
        print("[extract] Android: %d files, %d written" % (found, job.run()), flush=True)
    elif any(i.filename.lower().endswith("/libgame.so") for i in infos):
        c.fail(tr("Este APK só tem a versão de 32 bits do jogo. É preciso a de 64 bits (arm64-v8a).",
                  "This APK only holds the 32-bit version of the game. The 64-bit one (arm64-v8a) is needed."), "wrong_android")
    if not nested:
        for info in infos:
            if not info.filename.lower().endswith(".apk"):
                continue
            with tempfile.TemporaryDirectory(dir=c.existing(c.ROOT), prefix=".extract-") as folder:
                inner = os.path.join(folder, "inner.apk")
                with archive.open(info) as src, open(inner, "wb") as dst:
                    shutil.copyfileobj(src, dst, CHUNK)
                with zipfile.ZipFile(inner) as z:
                    found += extract_android(z, force, nested=True)
    return found


def ipad_target(rel):
    """Where a file of the .app goes, or None when the port has no use for it."""
    parts = rel.split("/")
    if ".." in parts or "" in parts or "\\" in rel or ":" in rel:
        return None
    if len(parts) == 1:
        return os.path.join(IPAD, rel) if rel.lower().endswith(".glsl") else None
    top = parts[0].lower()
    if top == "movies":
        return os.path.join(WADS, "Movies", *parts[1:])
    return os.path.join(IPAD, *parts) if top in IPAD_FOLDERS or rel.lower() in IPAD_FILES else None


def shader_transform(name):
    def run(data):
        result = ipad_shaders.patched(name, data)
        if result is None:
            c.fail(tr("Os shaders deste IPA não são os da versão conhecida (%s). Use o IPA original do jogo para iPad.",
                      "This IPA's shaders aren't the known version's (%s). Use the original iPad game.") % name, "wrong_ipad")
        return result
    return run


def extract_ipad(archive, force):
    prefix = next((n.split(".app/", 1)[0] + ".app/" for n in archive.namelist()
                   if n.startswith("Payload/") and ".app/" in n), None)
    names = {i.filename[len(prefix):]: i for i in archive.infolist() if not i.is_dir() and i.filename.startswith(prefix)} \
        if prefix else {}
    if LAST not in names or not any(n.startswith("Models/") for n in names) or \
            not any(n.startswith("Textures_PVR/") for n in names):
        c.fail(tr("Este IPA não é o GTA: Liberty City Stories completo para iPad.",
                  "This IPA isn't the complete GTA: Liberty City Stories for iPad."), "wrong_ipad")
    job = Job(force)
    for rel, info in sorted(names.items(), key=lambda n: (n[0] == LAST, n[0].endswith(".glsl"), n[0])):
        target = ipad_target(rel)
        if target:
            job.add(archive, info, target, shader_transform(rel) if rel in ipad_shaders.PATCHES else None)
    c.stage("ipad", tr("Copiando os arquivos do iPad", "Copying the iPad files"))
    # every shader is checked before anything is written: a wrong version stops here, not after a gigabyte
    for name in ipad_shaders.PATCHES:
        if name in names:
            shader_transform(name)(archive.read(names[name]))
    print("[extract] iPad: %d files, %d written" % (len(job.items), job.run()), flush=True)


def extract(path, force):
    if not os.path.isfile(path):
        c.fail(tr("Arquivo não encontrado: ", "File not found: ") + path, "disc_not_found")
    ext = os.path.splitext(path)[1].lower()
    if ext in (".so", ".wad"):  # a loose file: the same path as from an archive
        target = android_target(os.path.basename(path))
        if not target:
            c.fail(tr("Este arquivo não é do jogo: ", "This isn't one of the game's files: ") + path, "wrong_android")
        if c.same_path(path, target):
            return
        if ext == ".so":
            check_libgame(path)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        c.stage("android", tr("Copiando os arquivos do Android", "Copying the Android files"))
        shutil.copyfile(path, target + ".part")
        os.replace(target + ".part", target)
        return
    try:
        with zipfile.ZipFile(path) as z:
            if ext == ".ipa" or any(n.startswith("Payload/") for n in z.namelist()[:50]):
                extract_ipad(z, force)
            elif not extract_android(z, force):
                c.fail(tr("Este arquivo não tem o jogo (libGame.so arm64-v8a, data_main.wad ou data_music.wad).",
                          "This file doesn't hold the game (libGame.so arm64-v8a, data_main.wad or data_music.wad)."),
                       "wrong_android")
    except zipfile.BadZipFile:
        c.fail(tr("O arquivo está danificado ou incompleto (baixe ou copie de novo): ",
                  "The file is damaged or incomplete (download or copy it again): ") + path, "damaged_file")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("file", "apk", "obb", "ipa"):
        ap.add_argument("--" + name)
    ap.add_argument("--force", action="store_true")
    a = ap.parse_args()
    paths = [p for p in (a.file, a.apk, a.obb, a.ipa) if p]
    if not paths:
        ap.error("no file given")
    try:
        for p in paths:
            extract(os.path.abspath(p), a.force)
    except PermissionError as e:
        c.fail(tr("Não foi possível gravar: ", "Could not write: ") + str(e), "file_locked")
    except OSError as e:
        c.fail(str(e), "disk_full" if e.errno == 28 else "error")
    c.event(result="ok")
    print("[extract] ok", flush=True)


if __name__ == "__main__":
    main()
