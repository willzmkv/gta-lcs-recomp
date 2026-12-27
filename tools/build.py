#!/usr/bin/env python3
"""Builds lcs.exe (the game's port) or LCSLauncher.exe on this PC. Standard library only.

    python tools/build.py                          the game, with link-time optimisation (the one to play)
    python tools/build.py --quick                  without it: builds faster, for changing code (= --opt quick)
    python tools/build.py --opt lto|quick|debug
    python tools/build.py --launcher               the launcher
    python tools/build.py --build-dir DIR          build in DIR this time (tools/build_dir.py keeps one)
    python tools/build.py --clean                  delete the build's files (build logs and settings stay)
    python tools/build.py --check-deps             Linux: the missing packages and the command that installs them
                                                   (with --launcher: those of the launcher too)
    python tools/build.py --install-deps           Linux: install them (the desktop's password prompt)

Windows: Visual Studio 2022 or newer, or its Build Tools, with the C++ tools (tools/setup_vs.py installs them). Its own
CMake is used. Everything else the build needs is in third_party/. The game goes to the project folder.
The log of the last build is logs/build.log in the build folder.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as c  # noqa: E402
from common import tr  # noqa: E402

SOURCES = ("src", "CMakeLists.txt", "VERSION")


def source_hash():
    """What the game is built from: this port's code, and which third-party versions (their VENDORED.md notes)."""
    paths = []
    for name in SOURCES:
        top = os.path.join(c.ROOT, name)
        if os.path.isdir(top):
            paths += [os.path.join(d, f) for d, _, files in os.walk(top) for f in files]
        elif os.path.isfile(top):
            paths.append(top)
    vendored = os.path.join(c.ROOT, "third_party")
    for name in os.listdir(vendored) if os.path.isdir(vendored) else []:
        note = os.path.join(vendored, name, "VENDORED.md")
        if os.path.isfile(note):
            paths.append(note)
    digest = hashlib.sha256()
    for path in sorted(paths):
        with open(path, "rb") as f:
            data = f.read().replace(b"\r\n", b"\n")
        digest.update(os.path.relpath(path, c.ROOT).replace(os.sep, "/").encode() + b"\0" + hashlib.sha256(data).digest())
    return digest.hexdigest()


def info_path(build_dir):
    return os.path.join(build_dir, "build_info.json")


def read_info(build_dir):
    try:
        with open(info_path(build_dir), encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


# ---- Linux packages ------------------------------------------------------------------------------------------------
# label, what is looked for (a program, or pc: pkg-config modules), the packages of apt, dnf, pacman

LINUX_DEPS = [
    ("C++", "c++", ("g++", "gcc-c++", "gcc")),
    ("CMake", "cmake", ("cmake", "cmake", "cmake")),
    ("Ninja", "ninja", ("ninja-build", "ninja-build", "ninja")),
    ("pkg-config", "pkg-config", ("pkg-config", "pkgconf-pkg-config", "pkgconf")),
    ("FFmpeg", "ffmpeg", ("ffmpeg", "ffmpeg-free", "ffmpeg")),  # plays the intro video
    ("X11", "pc:x11 xext xrandr xcursor xi xfixes xscrnsaver xtst",
     ("libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev libxtst-dev",
      "libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXi-devel libXfixes-devel libXScrnSaver-devel "
      "libXtst-devel", "libx11 libxext libxrandr libxcursor libxi libxfixes libxss libxtst")),
    ("Wayland", "pc:wayland-client wayland-protocols xkbcommon egl",
     ("libwayland-dev wayland-protocols libxkbcommon-dev libdecor-0-dev libegl-dev",
      "wayland-devel wayland-protocols-devel libxkbcommon-devel libdecor-devel mesa-libEGL-devel",
      "wayland wayland-protocols libxkbcommon libdecor mesa")),
    ("audio", "pc:libpipewire-0.3 libpulse alsa",
     ("libpipewire-0.3-dev libpulse-dev libasound2-dev", "pipewire-devel pulseaudio-libs-devel alsa-lib-devel",
      "pipewire libpulse alsa-lib")),
    ("gamepads", "pc:libudev dbus-1", ("libudev-dev libdbus-1-dev", "systemd-devel dbus-devel", "systemd-libs dbus")),
]
# only to compile the launcher itself (--launcher): a release brings it compiled
LAUNCHER_DEPS = [("fonts", "pc:freetype2 fontconfig", ("libfreetype-dev libfontconfig-dev", "freetype-devel fontconfig-devel",
                                                       "freetype2 fontconfig")),
                 ("shaders", "glslangValidator", ("glslang-tools", "glslang", "glslang"))]


def linux_missing(launcher=False):
    from linux_packages import family
    which = family()
    missing = []
    for label, check, packages in LINUX_DEPS + (LAUNCHER_DEPS if launcher else []):
        if check.startswith("pc:"):
            ok = bool(shutil.which("pkg-config")) and subprocess.run(
                ["pkg-config", "--exists"] + check[3:].split()).returncode == 0
        else:
            ok = bool(shutil.which(check))
        if not ok:
            missing.append((label, packages[which]))
    return missing


def packages_command(missing, elevate):
    python = shutil.which("python3") or sys.executable
    return [elevate, python, "-I", os.path.join(c.ROOT, "tools", "linux_packages.py"), "install"] + \
        " ".join(p for _, p in missing).split()


def check_deps(launcher=False):
    missing = [] if c.IS_WINDOWS else linux_missing(launcher)
    for label, packages in missing:
        print("[deps] missing: %s (%s)" % (label, packages))
    print("[deps] " + ("install them with:\n    " + " ".join(packages_command(missing, "sudo")) if missing else "nothing missing"))
    return not missing


def install_deps(launcher=False):
    if c.IS_WINDOWS:
        c.fail("--install-deps is for Linux (Windows: tools/setup_vs.py install)", "install_failed")
    c.stage("packages", tr("Instalando os pacotes da compilação", "Installing the packages the build needs"))
    missing = linux_missing(launcher)
    if missing:
        terminal = " ".join(packages_command(missing, "sudo"))
        if not shutil.which("pkexec"):
            c.fail("pkexec isn't installed: run this in a terminal, then check again:\n    " + terminal, "no_polkit")
        code = subprocess.call(packages_command(missing, "pkexec"))
        if code == 126:
            c.fail(tr("O pedido de senha foi cancelado; nada foi instalado.",
                      "The password prompt was cancelled; nothing was installed."), "elevation_denied")
        if code == 127:
            c.fail("no password prompt could be shown: run this in a terminal, then check again:\n    " + terminal, "no_polkit")
        still = linux_missing(launcher)
        if code != 0 or still:
            c.fail("the package manager ended with code %d; missing: %s" % (code, ", ".join(m[0] for m in still) or "-"),
                   "install_failed")
    c.event(result="ok")


# ---- the build -----------------------------------------------------------------------------------------------------

def build_environment():
    """The environment CMake and the compiler get: nothing of the player's that changes what is built (compiler flags,
    another project's toolchain), and MSBuild in one language so that its errors can be read."""
    env = dict(os.environ)
    for name in ("CL", "_CL_", "LINK", "_LINK_", "CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS", "CMAKE_GENERATOR",
                 "CMAKE_GENERATOR_PLATFORM", "CMAKE_GENERATOR_TOOLSET", "CMAKE_GENERATOR_INSTANCE", "CMAKE_TOOLCHAIN_FILE",
                 "CMAKE_PREFIX_PATH", "VCPKG_ROOT", "Platform", "PLATFORM"):
        if c.IS_WINDOWS:
            env.pop(name, None)
    env["VSLANG"] = "1033"
    env["PYTHONUTF8"] = "1"
    return env


def cached(build_dir):
    """The CMake cache's values that decide whether a build folder can be used again."""
    values = {}
    try:
        with open(os.path.join(build_dir, "CMakeCache.txt"), encoding="utf-8", errors="replace") as f:
            for line in f:
                m = re.match(r"(CMAKE_GENERATOR|CMAKE_GENERATOR_INSTANCE|CMAKE_HOME_DIRECTORY):\w+=(.*)", line)
                if m:
                    values[m.group(1)] = m.group(2).strip()
    except OSError:
        pass
    return values


def forget_cache(build_dir):
    if os.path.isfile(os.path.join(build_dir, "CMakeCache.txt")):
        os.remove(os.path.join(build_dir, "CMakeCache.txt"))
    shutil.rmtree(os.path.join(build_dir, "CMakeFiles"), ignore_errors=True)


def failure(lines, build_dir):
    """The error code and message for a build that stopped, from its log's lines."""
    text = "\n".join(lines[-4000:])
    first = next((line.strip() for line in lines if re.search(r"\b(fatal )?error( [A-Z]+\d+)?\s*:|CMake Error", line)), "")
    if shutil.disk_usage(c.existing(build_dir)).free < (200 << 20) or re.search(r"No space left|not enough space|LNK1180|C1085", text):
        return "disk_full", tr("O disco ficou cheio.", "The drive is full.")
    if re.search(r"C1060|C1002|LNK1102|out of heap space|out of memory|Killed signal", text):
        return "out_of_memory", tr("A memória do PC acabou.", "The PC ran out of memory.")
    if re.search(r"path is too long|exceeds the OS max path limit|MSB3491.*260|FTK1011|fully qualified file name must be less", text):
        return "path_too_long", tr("O caminho da pasta é longo demais para o Windows.", "The folder's path is too long for Windows.")
    if re.search(r"LNK1104|LNK1168|being used by another process|Permission denied|Access to the path .* is denied|MSB3073.*copy_if_different", text):
        return "file_locked", first or tr("Um arquivo estava em uso.", "A file was in use.")
    return "build_failed", first or tr("A compilação parou.", "The build stopped.")


def compile_units(build_dir, target):
    """How many files the target compiles, its libraries included (Visual Studio's projects)."""
    seen, queue, count = set(), [os.path.join(build_dir, target + ".vcxproj")], 0
    while queue:
        path = os.path.normcase(os.path.abspath(queue.pop()))
        if path in seen or not os.path.isfile(path):
            continue
        seen.add(path)
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
        count += len(re.findall(r"<ClCompile Include=", text))
        queue += [os.path.join(os.path.dirname(path), p) for p in re.findall(r'<ProjectReference Include="([^"]+)"', text)]
    return count


def run(cmd, log, env, units=0):
    """Runs cmd with its output on the console and in the log; its lines when it fails (None when it worked)."""
    print("[build] " + subprocess.list2cmdline(cmd), flush=True)
    log.write("> " + subprocess.list2cmdline(cmd) + "\n")
    lines, done, linking = [], 0, False
    progress = c.Throttle(units, "files")
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, cwd=c.ROOT,
                         encoding="utf-8", errors="replace")
    for line in p.stdout:
        line = line.rstrip()
        lines.append(line)
        log.write(line + "\n")
        print(line, flush=True)
        ninja = re.match(r"\[(\d+)/(\d+)\]", line)
        if ninja:
            progress.total = int(ninja.group(2))
            progress.update(int(ninja.group(1)))
        elif units and re.match(r"\s+[\w.+-]+\.(c|cc|cpp|cxx)$", line):
            done += 1
            progress.update(min(done, units))
        if done >= units > 0 and not linking:
            linking = True
            c.stage("link", tr("Otimizando e juntando o jogo (alguns minutos)", "Optimising and linking the game (a few minutes)"))
    log.flush()
    return None if p.wait() == 0 else lines


def toolchain():
    tools = c.toolchain()
    if not tools["ok"]:
        c.fail(tools["message"], tools["code"])
    print("[build] %s; CMake: %s" % (tools["message"], tools["cmake"]), flush=True)
    return tools


def cmake_build(source, build_dir, target, config, defines, stage_title):
    tools, env = toolchain(), build_environment()
    try:
        os.makedirs(os.path.join(build_dir, "logs"), exist_ok=True)
    except OSError as e:
        c.fail(tr("Não dá para gravar na pasta da compilação: ", "The build folder can't be written to: ") + str(e), "build_dir_refused")
    configure = [tools["cmake"], "-S", source, "-B", build_dir, "-DCMAKE_BUILD_TYPE=" + config] + defines
    generator = instance = ""
    if c.IS_WINDOWS:
        generator, instance = c.GENERATORS[tools["vs"]["major"]], tools["vs"]["path"]
        configure += ["-G", generator, "-A", "x64", "-DCMAKE_GENERATOR_INSTANCE=" + instance.replace("\\", "/")]
    elif shutil.which("ninja"):
        generator = "Ninja"
        configure += ["-G", generator]
    before = cached(build_dir)
    if before and (not c.same_path(before.get("CMAKE_HOME_DIRECTORY", source), source)
                   or (generator and before.get("CMAKE_GENERATOR") != generator)
                   or (instance and not c.same_path(before.get("CMAKE_GENERATOR_INSTANCE") or instance, instance))):
        print("[build] the build folder was made by another compiler or folder: configured again", flush=True)
        forget_cache(build_dir)
    log_path = os.path.join(build_dir, "logs", "build.log" if target == "lcs" else "build_%s.log" % target)
    with open(log_path, "w", encoding="utf-8") as log:
        c.stage("configure", tr("Preparando a compilação", "Setting up the build"))
        failed = run(configure, log, env)
        if failed is not None:
            code, message = failure(failed, build_dir)
            c.fail(message, "configure_failed" if code == "build_failed" else code, log_path)
        c.stage("compile", stage_title)
        units = compile_units(build_dir, target) if c.IS_WINDOWS else 0
        command = [tools["cmake"], "--build", build_dir, "--config", config, "--target", target, "--parallel", str(c.compile_jobs())]
        if c.IS_WINDOWS:  # MSBuild compiles one file at a time in each project unless told otherwise
            command += ["--", "/nologo", "/p:UseMultiToolTask=true", "/p:EnforceProcessCountAcrossBuilds=true",
                        "/p:MultiProcMaxCount=%d" % c.compile_jobs()]
        failed = run(command, log, env, units)
        if failed is not None:
            code, message = failure(failed, build_dir)
            c.fail(message, code, log_path)
    return tools


def deploy(candidates, name):
    built = next((p for p in candidates if os.path.isfile(p)), "")
    if not built:
        c.fail("the build ended but %s is missing" % name, "build_failed")
    target = os.path.join(c.ROOT, name)
    if c.same_path(built, target):
        return target
    try:
        shutil.copy2(built, target + ".new")
        os.replace(target + ".new", target)
    except OSError as e:
        c.fail(tr("Não foi possível trocar %s (ele está aberto?): %s", "Could not replace %s (is it running?): %s") % (name, e),
               "file_locked")
    print("[build] ok: " + target, flush=True)
    return target


def build_game(opt, build_dir):
    if c.game_running():
        c.fail(tr("O jogo está aberto: feche-o antes de compilar.", "The game is running: quit it before building."), "game_running")
    config = "Debug" if opt == "debug" else "Release"
    started = time.time()
    hashed = source_hash()  # before the build: a file changed meanwhile is seen as newer
    tools = cmake_build(c.ROOT, build_dir, "lcs", config, ["-DENABLE_LTO=" + ("ON" if opt == "lto" else "OFF")],
                        tr("Compilando o jogo", "Compiling the game"))
    exe = deploy([os.path.join(build_dir, "bin", config, c.GAME_EXE), os.path.join(build_dir, "bin", c.GAME_EXE)], c.GAME_EXE)
    with open(info_path(build_dir), "w", encoding="utf-8") as f:
        json.dump({"version": c.version_text(), "source": hashed, "opt": opt, "time": int(time.time()),
                   "seconds": int(time.time() - started), "compiler": tools["message"]}, f, indent=1)
    c.event(result="ok", exe=exe, opt=opt)


def build_launcher(config):
    name = "LCSLauncher.exe" if c.IS_WINDOWS else "LCSLauncher"
    build_dir = os.path.join(c.BUILD, "launcher")
    cmake_build(os.path.join(c.ROOT, "launcher"), build_dir, "LCSLauncher", config,
                ["-DPython3_EXECUTABLE=" + sys.executable.replace("\\", "/")],
                tr("Compilando o launcher", "Compiling the launcher"))
    deploy([os.path.join(c.ROOT, config, name), os.path.join(build_dir, config, name), os.path.join(build_dir, name),
            os.path.join(c.ROOT, name)], name)
    c.event(result="ok")


# what --clean deletes in the build folder: CMake's and the compiler's files, by name - never the folder itself, which
# may be one the player chose, with the launcher's settings, reports and logs in it
def clean(build_dir):
    if not os.path.isfile(os.path.join(build_dir, "CMakeCache.txt")):
        print("[build] nothing to clean in " + build_dir)
        return
    for name in sorted(os.listdir(build_dir)):
        path = os.path.join(build_dir, name)
        if os.path.isdir(path) and (name in ("CMakeFiles", "bin", "lib", "x64", "third_party", "launcher", "tests", "Release", "Debug")
                                    or name.endswith(".dir")):
            shutil.rmtree(path, ignore_errors=True)
        elif os.path.isfile(path) and (name in ("CMakeCache.txt", "cmake_install.cmake", "CTestTestfile.cmake", "build.ninja",
                                                ".ninja_deps", ".ninja_log", "Makefile", "build_info.json")
                                       or name.endswith((".vcxproj", ".filters", ".sln", ".slnx", ".user"))):
            os.remove(path)
    print("[build] cleaned " + build_dir)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--launcher", action="store_true")
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--opt", choices=("lto", "quick", "debug"), default="lto")
    ap.add_argument("--build-dir")
    ap.add_argument("--clean", action="store_true")
    ap.add_argument("--check-deps", action="store_true")
    ap.add_argument("--install-deps", action="store_true")
    a = ap.parse_args()
    opt = "quick" if a.quick else a.opt
    build_dir = os.path.abspath(a.build_dir) if a.build_dir else c.BUILD
    if a.check_deps:
        sys.exit(0 if check_deps(a.launcher) else 1)
    if a.install_deps:
        install_deps(a.launcher)
    elif a.clean:
        clean(build_dir)
    elif a.launcher:
        build_launcher("Debug" if opt == "debug" else "Release")
    else:
        build_game(opt, build_dir)


if __name__ == "__main__":
    main()
