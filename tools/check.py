"""Runs every check that CI runs: python tools/check.py [--runs N] [--jobs N]

On Windows it uses the toolchain in .tools/ if there is one.
"""

import argparse
import concurrent.futures
import os
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
EXE = ".exe" if os.name == "nt" else ""
GOLDEN = ROOT / "tests" / "golden_hashes.txt"


def environment() -> dict[str, str]:
    env = dict(os.environ)
    extra = [str(p) for p in (ROOT / ".tools").glob("llvm/*/bin")]
    extra += [str(p) for p in (ROOT / ".tools").glob("py/Scripts")]
    env["PATH"] = os.pathsep.join([*extra, env["PATH"]])
    return env


ENV = environment()


def call(*command: object) -> str:
    args = [str(c) for c in command]
    # On Windows, look the program up on our PATH rather than on the parent's.
    args[0] = shutil.which(args[0], path=ENV["PATH"]) or args[0]
    done = subprocess.run(args, cwd=ROOT, env=ENV, text=True, capture_output=True)
    output = done.stdout + done.stderr
    if done.returncode != 0:
        raise RuntimeError(f"{' '.join(args[:4])} ... exited with {done.returncode}\n{output}")
    return output


def last_line(text: str) -> str:
    return text.strip().splitlines()[-1] if text.strip() else "ok"


def build(directory: str, jobs: int, options: list[str] | None = None,
          compiler: str | None = "clang++") -> str:
    chosen = [f"-DCMAKE_CXX_COMPILER={compiler}"] if compiler else []
    call("cmake", "-S", ".", "-B", directory, "-G", "Ninja", *chosen, *(options or []))
    call("cmake", "--build", directory, "-j", jobs)
    return "built"


def ctest(directory: str, jobs: int) -> str:
    output = call("ctest", "--test-dir", directory, "-j", jobs, "--output-on-failure")
    return next(line for line in output.splitlines() if "tests passed" in line)


def tidy(source: pathlib.Path) -> str:
    call("clang-tidy", "--quiet", "-p", "build", source)
    return "ok"


def golden(sim: pathlib.Path) -> str:
    """The same hashes on every platform. Regenerate only for an intended protocol change."""
    if call(sim, "hashes").split() != GOLDEN.read_text("utf-8").split():
        raise RuntimeError("trace hashes differ from tests/golden_hashes.txt")
    return "hashes match on this platform"


def regressions(sim: pathlib.Path) -> str:
    files = sorted((ROOT / "seeds").glob("*.run"))
    for file in files:
        call(sim, "replay", file)
    return f"{len(files)} regression seeds pass"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--runs", type=int, default=10_000)
    parser.add_argument("--start", type=int, default=0)
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) * 2 // 3))
    args = parser.parse_args()
    half = max(1, args.jobs // 2)
    sources = [p.relative_to(ROOT) for d in ("src", "tests") for p in (ROOT / d).rglob("*")
               if p.suffix in {".h", ".cpp"}]
    sim = ROOT / "build" / f"faultline-sim{EXE}"
    checked = ROOT / "build-sanitize" / f"faultline-sim{EXE}"
    fuzz = ["--start", args.start, "--jobs", half]
    # src/wasm needs the Emscripten headers, so build_web.py checks it instead.
    cpp = [p for p in sources
           if p.suffix == ".cpp" and p.parts[0] == "src" and p.parts[1] != "wasm"]

    # Steps within a stage do not depend on each other, so they run at the same time.
    stages = [
        {
            "format": lambda: last_line(call("clang-format", "--dry-run", "-Werror", *sources)),
            "determinism": lambda: last_line(call(sys.executable, "tools/check_determinism.py")),
            "build": lambda: build("build", half),
            "build (sanitizers)": lambda: build("build-sanitize", half, ["-DFAULTLINE_SANITIZE=ON"]),
        },
        {
            **{f"clang-tidy {p.name}": lambda p=p: tidy(p) for p in cpp},
            "tests": lambda: ctest("build", half),
            "tests (sanitizers)": lambda: ctest("build-sanitize", half),
            "golden hashes": lambda: golden(sim),
            "golden hashes (sanitizers)": lambda: golden(checked),
            "regression seeds": lambda: regressions(sim),
        },
        {"fuzz, 3 nodes": lambda: last_line(call(sim, "fuzz", "--runs", args.runs, *fuzz)),
         "fuzz, 5 nodes": lambda: last_line(
             call(sim, "fuzz", "--runs", args.runs, "--nodes", 5, *fuzz)),
         "fuzz (sanitizers)": lambda: last_line(
             call(checked, "fuzz", "--runs", max(1, args.runs // 20), *fuzz))},
    ]
    for stage in stages:
        failed = False
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            futures = {name: pool.submit(step) for name, step in stage.items()}
            for name, future in futures.items():
                try:
                    print(f"ok    {name}: {future.result()}", flush=True)
                except Exception as error:  # Report every failure in the stage.
                    failed = True
                    print(f"FAIL  {name}: {error}", flush=True)
        if failed:
            return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
