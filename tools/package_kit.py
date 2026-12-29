#!/usr/bin/env python3
"""Builds the Windows package: SM64DS-Recomp.exe, dsd, the sm64ds-decomp configuration, the runtime
sources (the launcher compiles them with the generated code on the user's PC), SDL3 for the window
(headers, import library, SDL3.dll from the pinned release), a readme and the licenses, as
dist/SM64DS-Recomp-<version>-windows.zip. Contains no ROM data.

    python3 tools/package_kit.py        (needs MinGW-w64, CMake, Ninja, git, network)
"""

import json
import pathlib
import re
import shutil
import subprocess
import sys
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fetch_dsd  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
VERSION = "0.27"
BUILD = ROOT / "build-win"
DIST = ROOT / "dist"
DECOMP_URL = "https://github.com/tangOS-decomps/sm64ds-decomp"
DECOMP_COMMIT = "9e2d3a961e9f6394dd092c3be3a9a0ab26ab7815"
DSD_LICENSE_URL = "https://github.com/AetiasHax/ds-decomp"
SDL3_VERSION = "3.4.22"
SDL3_URL = f"https://github.com/libsdl-org/SDL/releases/download/release-{SDL3_VERSION}/SDL3-devel-{SDL3_VERSION}-mingw.zip"
SDL3_SHA256 = "18ae5d4d6fd5ee3d2f1b1333d317f849a3e0ac4dc1c607e2d8adc20a652ad24f"


def run(cmd, **kw):
    subprocess.run(cmd, check=True, **kw)


def default_config():
    """config.json as the launcher makes it at its first start (ds::new_config_text): its keys and defaults
    from runtime/src/config_json.cpp, its note from tools/launcher/main.cpp, so that the three cannot drift
    apart. In the package, so the ROM's path can go in before the first start."""
    table = (ROOT / "runtime/src/config_json.cpp").read_text(encoding="utf-8")
    keys = re.findall(r'\{"(\w+)", ConfigType::(Text|Number|Bool), "([^"]*)", (true|false)\}', table)
    main_cpp = (ROOT / "tools/launcher/main.cpp").read_text(encoding="utf-8")
    info_src = re.search(r"kConfigInfo =\s*((?:\"(?:[^\"\\]|\\.)*\"\s*)+);", main_cpp).group(1)
    info = "".join(json.loads(s) for s in re.findall(r'"(?:[^"\\]|\\.)*"', info_src))
    lines = ["{", f'  "_info": {json.dumps(info, ensure_ascii=False)},']
    for i, (key, kind, default, game) in enumerate(keys):
        value = (("true" if default == "1" else "false") if kind == "Bool" else default if kind == "Number"
                 else json.dumps(default, ensure_ascii=False))
        if i > 0 and game == "true" and keys[i - 1][3] == "false":
            lines.append("")
        lines.append(f'  "{key}": {value}' + ("," if i + 1 < len(keys) else ""))
    lines.append("}")
    text = "\r\n".join(lines) + "\r\n"
    if len(keys) < 20 or json.loads(text)["_info"] != info:
        sys.exit("package: could not read config.json's keys from config_json.cpp")
    return text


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


def fetch_sdl3():
    """SDL3's MinGW development package at the pinned version, checked against its SHA-256. Returns its
    x86_64-w64-mingw32 folder."""
    import hashlib
    import urllib.request
    base = ROOT / "build" / "sdl3"
    archive = base / f"SDL3-devel-{SDL3_VERSION}-mingw.zip"
    if not archive.exists():
        base.mkdir(parents=True, exist_ok=True)
        tmp = archive.with_suffix(".part")
        with urllib.request.urlopen(SDL3_URL) as r, open(tmp, "wb") as f:
            shutil.copyfileobj(r, f)
        tmp.rename(archive)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    if digest != SDL3_SHA256:
        archive.unlink()
        sys.exit(f"SDL3 download has SHA-256 {digest}, expected {SDL3_SHA256}")
    out = base / f"SDL3-{SDL3_VERSION}"
    if not out.exists():
        with zipfile.ZipFile(archive) as z:
            z.extractall(base)
    return out / "x86_64-w64-mingw32"


def build_game_release():
    """The llvm-mingw release name pinned in tools/launcher/build_game.cpp (for the readme)."""
    import re
    text = (ROOT / "tools/launcher/build_game.cpp").read_text(encoding="utf-8")
    return re.search(r'"(llvm-mingw-[0-9]+-ucrt-x86_64)"', text).group(1)


def main():
    exe = build_exe()
    dsd = fetch_dsd.fetch("windows")
    decomp = fetch_decomp()
    sdl3 = fetch_sdl3()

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
    shutil.copytree(sdl3 / "include/SDL3", stage / "sdl3/include/SDL3")
    (stage / "sdl3/lib").mkdir()
    (stage / "sdl3/bin").mkdir()
    shutil.copy(sdl3 / "lib/libSDL3.dll.a", stage / "sdl3/lib/libSDL3.dll.a")
    shutil.copy(sdl3 / "bin/SDL3.dll", stage / "sdl3/bin/SDL3.dll")
    shutil.copy(ROOT / "LICENSE", stage / "LICENSE.txt")
    shutil.copy(sdl3 / "share/licenses/SDL3/LICENSE.txt", stage / "licenses/SDL3-LICENSE.txt")
    shutil.copy(decomp / "LICENSE", stage / "licenses/sm64ds-decomp-LICENSE.txt")
    shutil.copy(dsd_license(), stage / "licenses/dsd-LICENSE.txt")
    for readme_name in ("README.txt", "LIESMICH.txt"):  # English and German
        readme = (ROOT / "tools/package" / readme_name).read_text(encoding="utf-8")
        readme = readme.replace("{VERSION}", VERSION).replace("{DSD_VERSION}", fetch_dsd.VERSION)
        readme = readme.replace("{DECOMP_COMMIT}", DECOMP_COMMIT[:7])
        readme = readme.replace("{LLVM_MINGW}", build_game_release()).replace("{SDL3_VERSION}", SDL3_VERSION)
        (stage / readme_name).write_bytes(readme.replace("\n", "\r\n").encode("utf-8"))
    # Exports the textures, models and 2D graphics of the user's own ROM (data\\textures\\export).
    (stage / "Texturen-exportieren.bat").write_bytes(b'@echo off\r\n"%~dp0SM64DS-Recomp.exe" --export-textures\r\n')
    (stage / "Modelle-einbauen.bat").write_bytes(b'@echo off\r\n"%~dp0SM64DS-Recomp.exe" --models\r\n')
    (stage / "config.json").write_bytes(default_config().encode("utf-8"))

    archive = DIST / f"{name}.zip"
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for path in sorted(stage.rglob("*")):
            if path.is_file():
                z.write(path, path.relative_to(stage.parent))
    print(archive, f"{archive.stat().st_size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
