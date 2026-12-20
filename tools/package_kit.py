#!/usr/bin/env python3
"""Builds the Windows package: SM64DS-Recomp.exe, dsd, the sm64ds-decomp configuration, the runtime
sources (the launcher compiles them with the generated code on the user's PC), a readme and the licenses,
as dist/SM64DS-Recomp-<version>-windows.zip. Contains no ROM data.

    python3 tools/package_kit.py        (needs MinGW-w64, CMake, Ninja, git, network)
"""

import pathlib
import shutil
import subprocess
import sys
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fetch_dsd  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
VERSION = "0.5"
BUILD = ROOT / "build-win"
DIST = ROOT / "dist"
DECOMP_URL = "https://github.com/tangOS-decomps/sm64ds-decomp"
DECOMP_COMMIT = "9e2d3a961e9f6394dd092c3be3a9a0ab26ab7815"
DSD_LICENSE_URL = "https://github.com/AetiasHax/ds-decomp"


def run(cmd, **kw):
    subprocess.run(cmd, check=True, **kw)


def build_exe():
    if not (BUILD / "build.ninja").exists():
        run(["cmake", "-S", str(ROOT), "-B", str(BUILD), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             f"-DCMAKE_TOOLCHAIN_FILE={ROOT / 'cmake/mingw-w64.cmake'}"])
    run(["cmake", "--build", str(BUILD), "--target", "launcher"])
    run(["x86_64-w64-mingw32-strip", str(BUILD / "SM64DS-Recomp.exe")])
    return BUILD / "SM64DS-Recomp.exe"


def fetch_decomp():
    """The configuration of the decomp project at a fixed commit (only config/arm9 and the license)."""
    repo = ROOT / "build" / "sm64ds-decomp"
    if not (repo / ".git").exists():
        repo.mkdir(parents=True, exist_ok=True)
        run(["git", "init", "-q"], cwd=repo)
        run(["git", "remote", "add", "origin", DECOMP_URL], cwd=repo)
    run(["git", "fetch", "-q", "--depth", "1", "origin", DECOMP_COMMIT], cwd=repo)
    run(["git", "checkout", "-q", DECOMP_COMMIT], cwd=repo)
    return repo


def dsd_license():
    repo = ROOT / "build" / "ds-decomp"
    if not (repo / ".git").exists():
        run(["git", "clone", "-q", "--depth", "1", "--branch", fetch_dsd.VERSION, DSD_LICENSE_URL, str(repo)])
    return repo / "LICENSE"


def build_game_release():
    """The llvm-mingw release name pinned in tools/launcher/build_game.cpp (for the readme)."""
    import re
    text = (ROOT / "tools/launcher/build_game.cpp").read_text(encoding="utf-8")
    return re.search(r'"(llvm-mingw-[0-9]+-ucrt-x86_64)"', text).group(1)


def main():
    exe = build_exe()
    dsd = fetch_dsd.fetch("windows")
    decomp = fetch_decomp()

    name = f"SM64DS-Recomp-{VERSION}-windows"
    stage = DIST / name / "SM64DS-Recomp"
    if stage.parent.exists():
        shutil.rmtree(stage.parent)
    (stage / "tools").mkdir(parents=True)
    (stage / "licenses").mkdir()
    shutil.copy(exe, stage / "SM64DS-Recomp.exe")
    shutil.copy(dsd, stage / "tools/dsd.exe")
    shutil.copy(ROOT / "config/overrides.txt", stage / "overrides.txt")
    shutil.copytree(decomp / "config/arm9", stage / "decomp/config/arm9")
    for sub_dir, pattern in (("include/recomp", "*.hpp"), ("src", "*.cpp"), ("src", "*.hpp")):
        (stage / "runtime" / sub_dir).mkdir(parents=True, exist_ok=True)
        for f in sorted((ROOT / "runtime" / sub_dir).glob(pattern)):
            shutil.copy(f, stage / "runtime" / sub_dir / f.name)
    shutil.copy(decomp / "LICENSE", stage / "licenses/sm64ds-decomp-LICENSE.txt")
    shutil.copy(dsd_license(), stage / "licenses/dsd-LICENSE.txt")
    readme = (ROOT / "tools/package/LIESMICH.txt").read_text(encoding="utf-8")
    readme = readme.replace("{VERSION}", VERSION).replace("{DSD_VERSION}", fetch_dsd.VERSION)
    readme = readme.replace("{DECOMP_COMMIT}", DECOMP_COMMIT[:7])
    readme = readme.replace("{LLVM_MINGW}", build_game_release())
    (stage / "LIESMICH.txt").write_bytes(readme.replace("\n", "\r\n").encode("utf-8"))

    archive = DIST / f"{name}.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for path in sorted(stage.rglob("*")):
            if path.is_file():
                z.write(path, path.relative_to(stage.parent))
    print(archive, f"{archive.stat().st_size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
