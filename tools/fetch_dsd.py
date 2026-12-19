#!/usr/bin/env python3
"""Downloads a pinned release of dsd (https://github.com/AetiasHax/ds-decomp, MIT license) into tools/bin/
and checks its SHA-256.

    python3 tools/fetch_dsd.py [linux|windows]...      (default: the current system)
"""

import hashlib
import pathlib
import platform
import sys
import urllib.request

VERSION = "v0.12.1"
URL = "https://github.com/AetiasHax/ds-decomp/releases/download/{version}/{asset}"
BINARIES = {  # system: (release asset, local name, sha256)
    "linux": ("dsd-linux-x86_64", "dsd", "256edde804dd8e5d7bc4c0e4187f85244ee4cd1f42bb427502e01fda6af43ceb"),
    "windows": ("dsd-windows-x86_64.exe", "dsd.exe", "5917df26bffc05d4752276a2e0b1edd21bd6e920aabe1992be8a50efc9d10932"),
}
BIN = pathlib.Path(__file__).resolve().parent / "bin"


def fetch(system):
    asset, name, sha256 = BINARIES[system]
    path = BIN / name
    if path.exists() and hashlib.sha256(path.read_bytes()).hexdigest() == sha256:
        return path
    BIN.mkdir(parents=True, exist_ok=True)
    with urllib.request.urlopen(URL.format(version=VERSION, asset=asset)) as response:
        data = response.read()
    digest = hashlib.sha256(data).hexdigest()
    if digest != sha256:
        sys.exit(f"{asset}: unexpected SHA-256 {digest}")
    path.write_bytes(data)
    path.chmod(0o755)
    return path


def main():
    systems = sys.argv[1:] or ["windows" if platform.system() == "Windows" else "linux"]
    for system in systems:
        print(fetch(system))


if __name__ == "__main__":
    main()
