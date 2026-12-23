#!/usr/bin/env python3
"""
Package GTA: Liberty City Stories Native PC Port (LCSLauncher + lcs) into a
distributable Linux x86_64 AppImage.

Never includes proprietary game files (gtalcs/gamefiles, assets/ipad, etc.).
Pure Python 3 standard library.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import stat
import subprocess
import sys
from pathlib import Path

# Libraries that must come from the host distro/driver (AppImage excludelist + GPU/audio/display).
SYSTEM_LIB_PREFIXES = (
    "linux-vdso",
    "ld-linux",
    "libc.so",
    "libm.so",
    "libdl.so",
    "librt.so",
    "libpthread.so",
    "libresolv.so",
    "libnsl.so",
    "libutil.so",
    "libstdc++.so",
    "libgcc_s.so",
    "libvulkan.so",
    "libGL",
    "libEGL",
    "libgbm.so",
    "libdrm",
    "libX11",
    "libXext",
    "libXrender",
    "libXfixes",
    "libXcursor",
    "libXrandr",
    "libXau",
    "libXdmcp",
    "libxcb",
    "libwayland-",
    "libxkbcommon",
    "libfreetype",
    "libfontconfig",
    "libdbus-1",
    "libsystemd",
    "libpipewire",
    "libpulse",
    "libasound",
    "libz.so",
    "libbz2.so",
    "libpng16.so",
    "libexpat.so",
    "libffi.so",
    "libbrotli",
)

APPRUN_SCRIPT = r"""#!/usr/bin/env bash
set -euo pipefail

APPDIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SHARE_DIR="$APPDIR/usr/share/gta-lcs-recomp"

export LD_LIBRARY_PATH="$APPDIR/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

# Determine writable game root directory:
#  1. Explicit LCS_ROOT_DIR override
#  2. Portable mode: folder next to the .AppImage (or $OWD) if it already has gamefiles
#  3. Standard XDG data folder: ~/.local/share/gta-lcs-recomp
if [[ -n "${LCS_ROOT_DIR:-}" ]]; then
    DATA_DIR="$LCS_ROOT_DIR"
elif [[ -n "${APPIMAGE:-}" && -f "$(dirname "$APPIMAGE")/gtalcs/gamefiles/android-libs/libGame.so" ]]; then
    DATA_DIR="$(dirname "$APPIMAGE")"
elif [[ -n "${OWD:-}" && -f "$OWD/gtalcs/gamefiles/android-libs/libGame.so" ]]; then
    DATA_DIR="$OWD"
else
    DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/gta-lcs-recomp"
fi

mkdir -p "$DATA_DIR"

# Safe symlink helper: creates/updates symlink only if target doesn't exist or is already a symlink
# (so running the AppImage inside a git checkout never overwrites real source folders).
link_if_managed() {
    local src="$1"
    local dst="$2"
    if [[ ! -e "$dst" || -L "$dst" ]]; then
        mkdir -p "$(dirname "$dst")"
        ln -sfn "$src" "$dst"
    fi
}

link_if_managed "$APPDIR/usr/bin/lcs" "$DATA_DIR/lcs"
link_if_managed "$SHARE_DIR/tools" "$DATA_DIR/tools"
link_if_managed "$SHARE_DIR/VERSION" "$DATA_DIR/VERSION"
if [[ -d "$SHARE_DIR/launcher/assets" ]]; then
    link_if_managed "$SHARE_DIR/launcher/assets" "$DATA_DIR/launcher/assets"
fi
if [[ -f "$SHARE_DIR/launcher/launcher.png" ]]; then
    link_if_managed "$SHARE_DIR/launcher/launcher.png" "$DATA_DIR/launcher/launcher.png"
fi
if [[ -d "$SHARE_DIR/assets/lang" ]]; then
    link_if_managed "$SHARE_DIR/assets/lang" "$DATA_DIR/assets/lang"
fi

export LCS_ROOT_DIR="$DATA_DIR"
cd "$DATA_DIR"

if [[ "${1:-}" == "--game" ]]; then
    shift
    exec "$APPDIR/usr/bin/lcs" "$@"
fi

exec "$APPDIR/usr/bin/LCSLauncher" "$@"
"""

DESKTOP_FILE = """[Desktop Entry]
Type=Application
Name=GTA: Liberty City Stories
Comment=Native PC Port of Grand Theft Auto: Liberty City Stories (Vulkan 1.4)
Exec=LCSLauncher
Icon=gta-lcs-recomp
Categories=Game;ActionGame;
Terminal=false
StartupWMClass=LCSLauncher
"""


def is_system_lib(soname: str) -> bool:
    base = os.path.basename(soname)
    return any(base.startswith(prefix) for prefix in SYSTEM_LIB_PREFIXES)


def collect_non_system_libs(binaries: list[Path]) -> dict[str, Path]:
    """Resolve non-system shared libraries needed by binaries via ldd."""
    collected: dict[str, Path] = {}
    queue = list(binaries)
    seen: set[Path] = set()

    while queue:
        target = queue.pop()
        if target in seen or not target.exists():
            continue
        seen.add(target)

        out = subprocess.check_output(["ldd", str(target)], text=True, stderr=subprocess.DEVNULL)
        for line in out.splitlines():
            m = re.match(r"^\s*(\S+)\s+=>\s+(\S+)\s+\(0x", line)
            if not m:
                continue
            soname, lib_path_str = m.group(1), m.group(2)
            if is_system_lib(soname):
                continue
            lib_path = Path(lib_path_str)
            if lib_path.exists() and soname not in collected:
                collected[soname] = lib_path.resolve()
                queue.append(lib_path.resolve())
    return collected


def find_appimagetool(repo_root: Path) -> list[str]:
    found = shutil.which("appimagetool")
    if found:
        return [found]
    local = repo_root / "scratch" / "tools" / "appimagetool-x86_64.AppImage"
    if local.is_file():
        return [str(local), "--appimage-extract-and-run"]
    raise RuntimeError(
        "appimagetool not found. Install appimagetool or download it to "
        f"{local}"
    )


def read_version(repo_root: Path) -> str:
    vf = repo_root / "VERSION"
    if vf.is_file():
        ver = vf.read_text(encoding="utf-8").strip().splitlines()[0].strip()
        if ver:
            return ver
    return "0.1.0"


def copy_tree_clean(src: Path, dst: Path) -> None:
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(
        src,
        dst,
        ignore=shutil.ignore_patterns(
            "__pycache__", "*.pyc", "*.pyo", ".DS_Store",
            "characters_orig",
        ),
    )


def main() -> None:
    parser = argparse.ArgumentParser(description="Build Linux x86_64 AppImage for GTA: LCS Native PC Port.")
    parser.add_argument(
        "--lcs-bin",
        type=Path,
        default=None,
        help="Path to the portable lcs binary (defaults to build_portable/bin/lcs, then ./lcs).",
    )
    parser.add_argument(
        "--launcher-bin",
        type=Path,
        default=None,
        help="Path to the LCSLauncher binary (defaults to ./LCSLauncher).",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=None,
        help="Output directory for the generated .AppImage (defaults to ./dist).",
    )
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parent.parent
    version = read_version(repo_root)

    lcs_bin = args.lcs_bin
    if lcs_bin is None:
        cand = repo_root / "build_portable" / "bin" / "lcs"
        lcs_bin = cand if cand.is_file() else (repo_root / "lcs")
    launcher_bin = args.launcher_bin or (repo_root / "LCSLauncher")
    out_dir = args.out_dir or (repo_root / "dist")

    if not lcs_bin.is_file():
        sys.exit(f"ERROR: lcs binary not found at {lcs_bin}")
    if not launcher_bin.is_file():
        sys.exit(f"ERROR: LCSLauncher binary not found at {launcher_bin}")

    appdir = repo_root / "scratch" / "AppDir"
    if appdir.exists():
        shutil.rmtree(appdir)

    usr_bin = appdir / "usr" / "bin"
    usr_lib = appdir / "usr" / "lib"
    share_dir = appdir / "usr" / "share" / "gta-lcs-recomp"
    usr_bin.mkdir(parents=True)
    usr_lib.mkdir(parents=True)
    share_dir.mkdir(parents=True)

    print(f"[AppImage] Staging binaries:\n  lcs:         {lcs_bin}\n  LCSLauncher: {launcher_bin}")
    shutil.copy2(lcs_bin, usr_bin / "lcs")
    shutil.copy2(launcher_bin, usr_bin / "LCSLauncher")

    # Strip copied binaries if strip is available to reduce AppImage size.
    strip_bin = shutil.which("strip")
    if strip_bin:
        for b in (usr_bin / "lcs", usr_bin / "LCSLauncher"):
            subprocess.run([strip_bin, "--strip-unneeded", str(b)], check=False)

    # Bundle non-system shared libraries (e.g. libshaderc_shared, SPIRV-Tools, glslang).
    libs = collect_non_system_libs([usr_bin / "lcs", usr_bin / "LCSLauncher"])
    for soname, real_path in sorted(libs.items()):
        dst = usr_lib / soname
        shutil.copy2(real_path, dst)
        print(f"  + lib: {soname} ({real_path.stat().st_size / (1024 * 1024):.1f} MB)")

    # Copy open-source runtime tools & launcher artwork (NEVER proprietary game assets!).
    if (repo_root / "VERSION").is_file():
        shutil.copy2(repo_root / "VERSION", share_dir / "VERSION")
    copy_tree_clean(repo_root / "tools", share_dir / "tools")
    if (repo_root / "launcher" / "assets").is_dir():
        copy_tree_clean(repo_root / "launcher" / "assets", share_dir / "launcher" / "assets")
    if (repo_root / "assets" / "lang").is_dir():
        copy_tree_clean(repo_root / "assets" / "lang", share_dir / "assets" / "lang")

    # Desktop entry, icon, and AppRun.
    (appdir / "gta-lcs-recomp.desktop").write_text(DESKTOP_FILE, encoding="utf-8")
    icon_src = repo_root / "launcher" / "launcher.png"
    if icon_src.is_file():
        shutil.copy2(icon_src, appdir / "gta-lcs-recomp.png")
        shutil.copy2(icon_src, appdir / ".DirIcon")
        hicolor = appdir / "usr" / "share" / "icons" / "hicolor" / "256x256" / "apps"
        hicolor.mkdir(parents=True, exist_ok=True)
        shutil.copy2(icon_src, hicolor / "gta-lcs-recomp.png")
        (share_dir / "launcher").mkdir(parents=True, exist_ok=True)
        shutil.copy2(icon_src, share_dir / "launcher" / "launcher.png")

    apprun_path = appdir / "AppRun"
    apprun_path.write_text(APPRUN_SCRIPT, encoding="utf-8")

    # Normalize permissions across AppDir so every user can read/execute cleanly (zero appimagetool warnings).
    for root, dirs, files in os.walk(appdir):
        os.chmod(root, 0o755)
        for d in dirs:
            os.chmod(Path(root) / d, 0o755)
        for f in files:
            fp = Path(root) / f
            if fp.is_symlink():
                continue
            cur = fp.stat().st_mode
            is_exec = bool(cur & stat.S_IXUSR) or fp.parent == usr_bin or fp == apprun_path
            os.chmod(fp, 0o755 if is_exec else 0o644)

    out_dir.mkdir(parents=True, exist_ok=True)
    out_appimage = out_dir / f"GTA-LCS-Native-{version}-x86_64.AppImage"
    if out_appimage.exists():
        out_appimage.unlink()

    tool_cmd = find_appimagetool(repo_root)
    env = os.environ.copy()
    env["ARCH"] = "x86_64"
    print(f"[AppImage] Packing {out_appimage} ...")
    subprocess.check_call(tool_cmd + [str(appdir), str(out_appimage)], env=env)

    size_mb = out_appimage.stat().st_size / (1024 * 1024)
    print(f"[AppImage] SUCCESS: {out_appimage} ({size_mb:.1f} MB)")


if __name__ == "__main__":
    main()
