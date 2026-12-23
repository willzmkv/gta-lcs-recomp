#!/usr/bin/env python3
"""Updates a release folder from the project's releases on GitHub. Standard library only.

    python tools/update.py check                the newest release against this one; changes nothing
    python tools/update.py apply [--zip FILE]   puts the newest release (or FILE) in place
    python tools/update.py install --from DIR --to DIR   the release in one folder into another (a Linux AppImage's files)

The new release's files replace the old release's, and those it no longer has are removed (RELEASE.json lists them).
Everything else stays: the game's files, saves, settings, mods, the build folder. The game is then built again, which
only compiles what changed. Started from an AppImage, apply replaces the AppImage's own file instead: the new one puts
its files in place when it opens (install). Only the request for the release's page is sent. A git clone updates with git pull.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import sys
import time
import urllib.error
import urllib.request
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as c  # noqa: E402
from common import tr  # noqa: E402

RELEASE = "RELEASE.json"


def appimage():
    """The AppImage file this runs from ("" for none). Only the port's: any AppImage's terminal sets APPIMAGE."""
    image = os.environ.get("APPIMAGE", "")
    payload = os.path.join(os.environ.get("APPDIR", ""), "usr", "share", "lcs-recomp", "release", RELEASE)
    return image if image and os.path.isfile(image) and os.path.isfile(payload) else ""


ASSET = re.compile(r"-windows\.zip$" if c.IS_WINDOWS else r"-x86_64\.AppImage$" if appimage() else r"-linux\.zip$")


def read_release(text):
    data = json.loads(text)
    if not isinstance(data.get("files"), list) or not data.get("version"):
        raise ValueError("not a release list")
    return data


def this_release(folder=c.ROOT):
    try:
        with open(os.path.join(folder, RELEASE), encoding="utf-8") as f:
            return read_release(f.read())
    except (OSError, ValueError):
        return None


def version_key(text):
    """0.1.0-alpha < 0.1.0-beta2 < 0.1.0 < 0.1.1"""
    m = re.match(r"v?(\d+)\.(\d+)(?:\.(\d+))?(?:-?([a-z]+)\.?(\d*))?", text.strip().lower())
    if not m:
        return (0, 0, 0, "", 0)
    return (int(m.group(1)), int(m.group(2)), int(m.group(3) or 0), m.group(4) or "~", int(m.group(5) or 0))


def newest(repository):
    """The newest published release; pre-releases count (the port is one). None when there is none."""
    request = urllib.request.Request("https://api.github.com/repos/%s/releases?per_page=20" % repository,
                                     headers={"Accept": "application/vnd.github+json", "User-Agent": "lcs-recomp"})
    try:
        with urllib.request.urlopen(request, timeout=30) as r:
            releases = json.load(r)
    except urllib.error.HTTPError as e:
        if e.code == 404:
            return None
        c.fail("GitHub: %d" % e.code, "network")
    except (OSError, ValueError) as e:
        c.fail(tr("Não foi possível falar com o GitHub: ", "GitHub couldn't be reached: ") + str(e), "network")
    found = []
    for release in releases:
        assets = {a["name"]: a["browser_download_url"] for a in release.get("assets", [])}
        name = next((n for n in assets if ASSET.search(n)), None)
        if name and not release.get("draft"):
            found.append({"version": release["tag_name"].lstrip("v"), "url": release["html_url"], "zip": assets[name],
                          "sha256": assets.get(name + ".sha256", "")})
    return max(found, key=lambda r: version_key(r["version"]), default=None)


def check():
    mine = this_release()
    message, newer, found = "", False, None
    if not mine:
        message = tr("Esta pasta é um clone do git: atualize com git pull.", "This folder is a git clone: update it with git pull.")
    else:
        found = newest(mine["repository"])
        newer = bool(found) and version_key(found["version"]) > version_key(mine["version"])
        if not newer:
            message = tr("Você já tem a versão mais nova (%s).", "You have the latest version (%s).") % mine["version"]
    print("[update] " + (message or "%s -> %s" % (mine["version"], found["version"])))
    c.event(result="ok", newer=newer, message=message, current=mine["version"] if mine else "",
            latest=found["version"] if found else "", url=found["url"] if found else "")


def download(found):
    if not found["sha256"]:
        c.fail(tr("A versão publicada não traz a soma de verificação.", "The published release has no checksum."), "network")
    out = os.path.join(c.ROOT, "update", os.path.basename(found["zip"]))
    c.stage("download", tr("Baixando a versão %s", "Downloading version %s") % found["version"])
    progress = c.Throttle(1, "MB")

    def on_chunk(done, total):
        progress.total = total >> 20
        progress.update(done >> 20)
    try:
        c.download(found["sha256"], out + ".sha256")
        c.download(found["zip"], out, on_chunk)
        with open(out + ".sha256", encoding="utf-8") as f:
            want = f.read().split()[0].lower()
        with open(out, "rb") as f:
            got = hashlib.sha256(f.read()).hexdigest()
    except (OSError, IndexError) as e:
        c.fail(tr("A atualização não pôde ser baixada: ", "The update couldn't be downloaded: ") + str(e), "network")
    if got != want:
        os.remove(out)
        c.fail(tr("O arquivo baixado está danificado: tente de novo.", "The download is damaged: try again."), "network")
    return out


def put(data, target):
    """Writes one file. One that is running (this Python, the launcher) can't be replaced, but it can be renamed."""
    os.makedirs(os.path.dirname(target), exist_ok=True)
    with open(target + ".new", "wb") as f:
        f.write(data)
    if not c.IS_WINDOWS and data.startswith((b"\x7fELF", b"#!")):
        os.chmod(target + ".new", 0o755)
    for attempt in range(6):
        try:
            os.replace(target + ".new", target)
            return
        except PermissionError:
            try:
                old = target + ".old"
                if os.path.exists(old):
                    os.remove(old)
                os.rename(target, old)
            except OSError:
                time.sleep(0.5)  # an antivirus reading it lets go
    os.remove(target + ".new")
    raise PermissionError(target)


def apply(path):
    mine = this_release()
    if not mine:
        c.fail(tr("Esta pasta é um clone do git: atualize com git pull.", "This folder is a git clone: update it with git pull."),
               "git_checkout")
    if c.game_running():
        c.fail(tr("O jogo está aberto: feche-o antes de atualizar.", "The game is running: quit it first."), "game_running")
    downloaded = not path
    if not path:
        found = newest(mine["repository"])
        if not found or version_key(found["version"]) <= version_key(mine["version"]):
            c.event(result="ok", version=mine["version"], restart=False)
            print("[update] already the newest: " + mine["version"])
            return
        path = download(found)
        if image := appimage():
            replace_image(path, image)
            c.event(result="ok", version=found["version"], restart=True)
            return
    c.stage("apply", tr("Trocando os arquivos", "Replacing the files"))
    with zipfile.ZipFile(path) as z:
        top = os.path.commonprefix([n for n in z.namelist()]).split("/")[0] + "/"
        new = put_release(c.ROOT, mine, lambda rel: z.read(top + rel), path)
    if downloaded:
        shutil.rmtree(os.path.join(c.ROOT, "update"), ignore_errors=True)
    print("[update] %s -> %s" % (mine["version"], new["version"]))
    c.event(result="ok", version=new["version"], restart=True)


def replace_image(new, image):
    """The running image stays mounted from the old file until the launcher ends."""
    c.stage("apply", tr("Trocando o AppImage", "Replacing the AppImage"))
    try:
        shutil.copyfile(new, image + ".new")
        os.chmod(image + ".new", 0o755)
        os.replace(image + ".new", image)
    except OSError as e:
        c.fail(tr("O AppImage não pôde ser trocado: ", "The AppImage couldn't be replaced: ") + str(e), "update_incomplete")
    shutil.rmtree(os.path.dirname(new), ignore_errors=True)


def install(source, folder):
    """A release's folder into the folder the game is built in: a new one, or one with another version's files."""
    if c.game_running():
        c.fail(tr("O jogo está aberto: feche-o antes de atualizar.", "The game is running: quit it first."), "game_running")
    c.stage("install", tr("Copiando os arquivos do port", "Copying the port's files"))

    def read(rel):
        with open(os.path.join(source, *rel.split("/")), "rb") as f:
            return f.read()
    if os.path.isdir(os.path.join(folder, ".git")):
        c.fail(tr("Essa pasta é um clone do git: escolha outra.", "That folder is a git clone: choose another."), "git_checkout")
    new = put_release(folder, this_release(folder) or {"files": []}, read, source)
    print("[update] %s in %s" % (new["version"], folder))
    c.event(result="ok", version=new["version"])


def put_release(folder, mine, read, name):
    """Puts a release's files (read(path) gives each one's bytes) in the folder, over the release `mine`; returns its list."""
    failed = []
    try:
        new = read_release(read(RELEASE))
    except (KeyError, OSError, ValueError):
        c.fail("not a release: " + name, "damaged_file")
    root = os.path.abspath(folder) + os.sep
    # the list of files last: with the old one still there, an update that stopped is offered again
    names = sorted(new["files"], key=lambda n: n in (RELEASE, "VERSION"))
    progress = c.Throttle(len(names), "files")
    for i, rel in enumerate(names, 1):
        target = os.path.abspath(os.path.join(folder, *rel.split("/")))
        if not target.startswith(root) or (failed and rel in (RELEASE, "VERSION")):
            continue
        data = read(rel)
        try:
            with open(target, "rb") as f:
                if f.read() == data:
                    continue  # unchanged: its date stays, and nothing is compiled again for it
        except OSError:
            pass
        try:
            put(data, target)
        except OSError:
            failed.append(rel)
        progress.update(i)
    if failed:
        c.fail(tr("%d arquivos estavam em uso (%s). Feche o jogo e tente de novo.",
                  "%d files were in use (%s). Close the game and try again.") % (len(failed), ", ".join(failed[:3])), "update_incomplete")
    for rel in sorted(set(mine["files"]) - set(new["files"])):
        target = os.path.abspath(os.path.join(folder, *rel.split("/")))
        if target.startswith(root) and os.path.isfile(target):
            try:
                os.remove(target)
            except OSError:
                pass  # an old file left behind does no harm
    return new


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("check", "apply", "install"))
    ap.add_argument("--zip")
    ap.add_argument("--from", dest="source")
    ap.add_argument("--to", dest="folder")
    a = ap.parse_args()
    if a.command == "install":
        if not a.source or not a.folder:
            ap.error("install needs --from and --to")
        install(os.path.abspath(a.source), os.path.abspath(a.folder))
    elif a.command == "apply":
        apply(a.zip)
    else:
        check()


if __name__ == "__main__":
    main()
