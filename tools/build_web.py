"""Builds the website into web/dist: python tools/build_web.py

Compiles the simulator to WebAssembly, refuses to go on unless its trace hashes match the pinned
native ones, then builds the page. Needs Emscripten: $EMSDK, or .tools/emsdk.
"""

import os
import pathlib
import shutil
import sys

from check import GOLDEN, ROOT, build, call

GENERATED = ROOT / "web" / "src" / "generated"


def main() -> int:
    emsdk = pathlib.Path(os.environ.get("EMSDK") or ROOT / ".tools" / "emsdk")
    toolchain = emsdk / "upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake"
    build("build-wasm", os.cpu_count() or 2, compiler=None,
          options=[f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}"])
    hashes = call("node", "web/scripts/hashes.mjs", "build-wasm/faultline.mjs")
    if hashes.split() != GOLDEN.read_text("utf-8").split():
        print("FAIL: WebAssembly hashes differ from the native ones")
        return 1
    print(f"WebAssembly and native agree on {len(hashes.splitlines())} hashes")
    GENERATED.mkdir(exist_ok=True)
    for name in ("faultline.mjs", "faultline.wasm"):
        shutil.copy(ROOT / "build-wasm" / name, GENERATED / name)
    call("npm", "--prefix", "web", "ci", "--no-audit", "--no-fund")
    call("npm", "--prefix", "web", "run", "build")
    print("built web/dist")
    return 0


if __name__ == "__main__":
    sys.exit(main())
