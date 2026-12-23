"""What the tools share: the folders, the progress and error lines the launcher reads, downloads, Visual Studio.
Standard library only.

The launcher runs the tools with LCS_PROGRESS=json and reads the lines that start with "@lcs " (JSON):
stage/title, progress/total/eta/note, error/message/log, result. LCS_LANG=pt makes the titles Portuguese.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import time

IS_WINDOWS = sys.platform == "win32"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BUILD = os.path.join(ROOT, "build")
BUILD_POINTER = os.path.join(ROOT, ".lcs-build-dir")
GAME_EXE = "lcs.exe" if IS_WINDOWS else "lcs"
GB = 1 << 30
PORTUGUESE = os.environ.get("LCS_LANG", "").lower().startswith("pt")
JSON_PROGRESS = os.environ.get("LCS_PROGRESS", "") == "json"

# the one version of the game this port works with: Android 2.4.379, arm64-v8a
LIBGAME_VERSION = "2.4.379"
LIBGAME_SHA256 = "d581f68eaa8c6831c3796e241e11deea2be32f442b4e587f85dc34bd2cd856ab"

for _stream in (sys.stdout, sys.stderr):
    if hasattr(_stream, "reconfigure"):
        _stream.reconfigure(encoding="utf-8", errors="replace")


def read_build_dir():
    """LCS_BUILD_DIR, else the folder kept in .lcs-build-dir (tools/build_dir.py), else build/."""
    chosen = os.environ.get("LCS_BUILD_DIR", "").strip()
    if not chosen:
        try:
            with open(BUILD_POINTER, encoding="utf-8") as f:
                chosen = f.read().strip()
        except OSError:
            pass
    return os.path.abspath(chosen) if chosen else DEFAULT_BUILD


BUILD = read_build_dir()


def tr(pt, en):
    return pt if PORTUGUESE else en


def event(**fields):
    if JSON_PROGRESS:
        print("@lcs " + json.dumps(fields, ensure_ascii=False), flush=True)


def stage(stage_id, title):
    if JSON_PROGRESS:
        event(stage=stage_id, title=title)
    else:
        print("[%s] %s" % (stage_id, title), flush=True)


def fail(message, code="error", log=None):
    """Tells the launcher and the console what stopped the tool, and ends it."""
    fields = {"error": code, "message": message}
    if log:
        fields["log"] = log
    event(**fields)
    print("ERROR: " + message, file=sys.stderr, flush=True)
    sys.exit(1)


class Throttle:
    """Progress events, at most ten a second (the last one always)."""

    def __init__(self, total, note=""):
        self.total, self.note, self.last, self.start = total, note, 0.0, time.time()

    def update(self, done, note=None):
        now = time.time()
        if now - self.last < 0.1 and done < self.total:
            return
        self.last = now
        eta = None
        if 0 < done < self.total and now - self.start > 5:
            eta = int((now - self.start) * (self.total - done) / done)
        event(progress=int(done), total=int(self.total), eta=eta, note=self.note if note is None else note)


def existing(path):
    """The path, or its nearest parent that exists."""
    path = os.path.abspath(path)
    while not os.path.exists(path):
        parent = os.path.dirname(path)
        if parent == path:
            break
        path = parent
    return path


def same_path(a, b):
    return os.path.normcase(os.path.abspath(a)) == os.path.normcase(os.path.abspath(b))


def version_text():
    try:
        with open(os.path.join(ROOT, "VERSION"), encoding="utf-8") as f:
            return f.read().strip()
    except OSError:
        return "0.0.0"


def built_game():
    """The game's executable: deployed to the project folder, else in the build folder ("" when not built)."""
    for path in (os.path.join(ROOT, GAME_EXE), os.path.join(BUILD, "bin", "Release", GAME_EXE),
                 os.path.join(BUILD, "bin", GAME_EXE)):
        if os.path.isfile(path):
            return path
    return ""


def game_running():
    if not IS_WINDOWS:
        return bool(shutil.which("pgrep")) and subprocess.run(["pgrep", "-x", GAME_EXE], capture_output=True).returncode == 0
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq " + GAME_EXE, "/NH"], capture_output=True, text=True,
                         errors="replace").stdout
    return GAME_EXE in out.lower()


# ---- downloads -----------------------------------------------------------------------------------------------------

def download(url, dest, on_chunk=None, timeout=60):
    """url to dest (written as dest.part, renamed when complete). Falls back to Windows' own curl.exe when Python
    can't verify the certificate (a root certificate Windows hasn't fetched yet, an antivirus that reads HTTPS):
    curl checks it with Windows' store. The certificate is always checked by one of the two."""
    import ssl
    import urllib.error
    import urllib.request
    os.makedirs(os.path.dirname(os.path.abspath(dest)), exist_ok=True)
    part = dest + ".part"
    try:
        request = urllib.request.Request(url, headers={"User-Agent": "lcs-recomp"})
        with urllib.request.urlopen(request, timeout=timeout) as r, open(part, "wb") as f:
            total = int(r.headers.get("Content-Length") or 0)
            done = 0
            while True:
                block = r.read(1 << 18)
                if not block:
                    break
                f.write(block)
                done += len(block)
                if on_chunk:
                    on_chunk(done, total)
            if total and done != total:
                raise OSError("the connection ended early (%d of %d bytes)" % (done, total))
    except OSError as e:
        reason = getattr(e, "reason", e)
        curl = os.path.expandvars(r"%SystemRoot%\System32\curl.exe") if IS_WINDOWS else ""
        if not isinstance(reason, ssl.SSLError) or not os.path.isfile(curl):
            raise
        result = subprocess.run([curl, "-fsSL", "-o", part, url])
        if result.returncode != 0:
            raise OSError("curl ended with code %d" % result.returncode)
    os.replace(part, dest)


# ---- Visual Studio -------------------------------------------------------------------------------------------------

VC_TOOLS = "Microsoft.VisualStudio.Component.VC.Tools.x86.x64"
# CMake generator per Visual Studio major version
GENERATORS = {17: "Visual Studio 17 2022", 18: "Visual Studio 18 2026"}


def installer_dir():
    return os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"), "Microsoft Visual Studio", "Installer")


def _vswhere(*args):
    exe = os.path.join(installer_dir(), "vswhere.exe")
    if not os.path.isfile(exe):
        return []
    try:
        out = subprocess.run([exe, "-products", "*", "-format", "json", "-utf8"] + list(args), capture_output=True, timeout=60)
        return json.loads(out.stdout.decode("utf-8", "replace") or "[]")
    except (OSError, ValueError, subprocess.SubprocessError):
        return []


def windows_sdk():
    """The newest Windows SDK with its headers and x64 libraries ("" when none)."""
    base = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"), "Windows Kits", "10")
    try:
        import winreg
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Windows Kits\Installed Roots", 0,
                            winreg.KEY_READ | winreg.KEY_WOW64_32KEY) as key:
            base = winreg.QueryValueEx(key, "KitsRoot10")[0]
    except OSError:
        pass
    found = []
    include = os.path.join(base, "Include")
    for name in os.listdir(include) if os.path.isdir(include) else []:
        if (os.path.isfile(os.path.join(include, name, "um", "d3d12.h"))
                and os.path.isfile(os.path.join(include, name, "ucrt", "stdio.h"))
                and os.path.isfile(os.path.join(base, "Lib", name, "um", "x64", "d3d12.lib"))):
            found.append(name)
    return max(found, key=lambda v: [int(x) for x in re.findall(r"\d+", v)], default="")


def visual_studios():
    """Visual Studio 2022 or newer, Build Tools included: name, version, path, C++ tools, its CMake. Usable ones (C++
    tools and a generator CMake knows) first, newest first."""
    with_cpp = {i.get("instanceId") for i in _vswhere("-requires", VC_TOOLS)}
    found = []
    for i in _vswhere():
        version = i.get("installationVersion", "0")
        major = int(version.split(".")[0] or 0)
        path = i.get("installationPath", "")
        cmake = os.path.join(path, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake", "CMake", "bin", "cmake.exe")
        if major < 17 or not path:
            continue
        found.append({"name": i.get("displayName", "Visual Studio"), "version": version, "major": major, "path": path,
                      "product": i.get("productId", ""), "cpp": i.get("instanceId") in with_cpp and i.get("isComplete", True),
                      "cmake": cmake if os.path.isfile(cmake) else ""})
    found.sort(key=lambda v: (v["cpp"] and v["major"] in GENERATORS, [int(x) for x in re.findall(r"\d+", v["version"])]),
               reverse=True)
    wanted = os.environ.get("LCS_VS_PATH", "")  # one of them by its folder (tests: the Build Tools of a player's PC)
    return [v for v in found if same_path(v["path"], wanted)] if wanted else found


def cmake_version(cmake):
    try:
        out = subprocess.run([cmake, "--version"], capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.SubprocessError):
        return ()
    m = re.search(r"version (\d+)\.(\d+)", out)
    return (int(m.group(1)), int(m.group(2))) if m else ()


def windows_toolchain():
    """What the build would use, or what it lacks: code ok, no_vs, no_cpp_tools, no_sdk, no_cmake."""
    installs = visual_studios()
    result = {"toolchain": "msvc", "compiler": "Microsoft Visual C++", "installs": installs, "vs": None, "path": "",
              "cmake": "", "sdk": windows_sdk(), "ok": False}
    if not installs:
        return dict(result, code="no_vs", message=tr("As ferramentas de compilação da Microsoft não estão instaladas",
                                                     "Microsoft's build tools aren't installed"))
    vs = installs[0]
    result.update(vs=vs, path=vs["path"])
    if not vs["cpp"] or vs["major"] not in GENERATORS:
        return dict(result, code="no_cpp_tools", message=tr("%s está instalado sem as ferramentas de C++",
                                                            "%s is installed without the C++ tools") % vs["name"])
    if not result["sdk"]:
        return dict(result, code="no_sdk", message=tr("%s está sem o SDK do Windows",
                                                      "%s has no Windows SDK") % vs["name"])
    # Visual Studio's own CMake knows its generator; one on PATH may be older than it
    cmake = vs["cmake"]
    if not cmake:
        other = shutil.which("cmake") or ""
        if other and cmake_version(other) >= ((4, 2) if vs["major"] == 18 else (3, 25)):
            cmake = other
    if not cmake:
        return dict(result, code="no_cmake", message=tr("%s está sem o CMake", "%s has no CMake") % vs["name"])
    return dict(result, ok=True, code="ok", cmake=cmake, message="%s (%s), Windows SDK %s" % (vs["name"], vs["version"], result["sdk"]))


def linux_toolchain():
    compiler = shutil.which("clang++") or shutil.which("g++") or ""
    missing = []
    if not compiler:
        missing.append("g++")
    if not shutil.which("cmake") or cmake_version("cmake") < (3, 25):
        missing.append("cmake (3.25+)")
    if not shutil.which("ninja") and not shutil.which("make"):
        missing.append("ninja")
    result = {"toolchain": "gcc/clang", "compiler": os.path.basename(compiler), "path": compiler,
              "cmake": shutil.which("cmake") or "", "missing": missing, "ok": not missing}
    if missing:
        return dict(result, code="missing_packages", message=tr("Faltam pacotes: ", "Missing packages: ") + ", ".join(missing))
    return dict(result, code="ok", message=compiler)


def toolchain():
    return windows_toolchain() if IS_WINDOWS else linux_toolchain()
