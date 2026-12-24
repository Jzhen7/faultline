"""Enforces the determinism rules in SPEC.md section 2 on the C++ core.

Comments and string literals are ignored. src/sim/main.cpp, the command line, is exempt from the
thread and clock rules, because it runs many independent simulations at once.
"""

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CLI = "src/sim/main.cpp"

ALWAYS = {
    r"\bunordered_\w+": "iteration order is unspecified; use std::map or std::set",
    r"\b(?:float|double)\b|\b\d+\.\d*|\.\d+\b": "no floating point in simulation logic",
    r"<random>|\b(?:random_device|mt19937\w*|s?rand)\b|\w+_distribution\b|\bshuffle\b":
        "use Rng: the standard ones differ between compilers",
    r"\bstd::hash\b|\breinterpret_cast\b|\buintptr_t\b": "addresses and std::hash vary between runs",
    r"\bgetenv\b": "runs may depend only on version, config, seed and script",
    r"\b(?:long|unsigned|short)\b(?!\s+__int128)": "use fixed-width integers",
    r"\b(?:priority_queue|push_heap|nth_element)\b|\bstd::sort\b":
        "ties may break differently between standard libraries; use std::map or std::stable_sort",
}
CORE_ONLY = {
    r"<(?:thread|mutex|atomic|future|condition_variable|chrono|ctime|fstream|filesystem)>":
        "no threads, clocks or files in the core",
    r"\b(?:time|clock)\s*\(\s*(?:\)|0|NULL|nullptr)": "use simulated time",
}
# The command line passes `unsigned long long` to printf.
CLI_ALLOWED = {r"\b(?:long|unsigned|short)\b(?!\s+__int128)"}

NOISE = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"', re.S)


def problems(path: str, text: str) -> list[str]:
    text = re.sub(r"(?<=\d)'(?=\d)", "", text)  # Digit separators: 1'000.
    text = NOISE.sub(lambda m: "\n" * m.group().count("\n"), text)
    if path == CLI:
        rules = {k: v for k, v in ALWAYS.items() if k not in CLI_ALLOWED}
    else:
        rules = ALWAYS | CORE_ONLY
    return [
        f"{path}:{number}: '{match.group()}': {why}"
        for number, line in enumerate(text.splitlines(), 1)
        for pattern, why in rules.items()
        for match in re.finditer(pattern, line)
    ]


def self_test() -> None:
    bad = ["std::unordered_map<int, int> m;", "double x;", "x = 0.5;", "#include <random>",
           "#include <chrono>", "std::shuffle(a, b, g);", "long x;", "time(nullptr);",
           "std::sort(a, b);"]
    good = ["// a double", 'puts("long");', "x = 1'000'000;", "unsigned __int128 x;",
            "Term term(0);"]
    for line in bad:
        assert problems("src/x.cpp", line), f"lint missed: {line}"
    for line in good:
        assert not problems("src/x.cpp", line), f"lint wrongly flagged: {line}"


def main() -> int:
    self_test()
    found = []
    files = sorted(p for p in (ROOT / "src").rglob("*") if p.suffix in {".h", ".cpp"})
    for file in files:
        found += problems(file.relative_to(ROOT).as_posix(), file.read_text("utf-8"))
    print("\n".join(found) or f"determinism lint: {len(files)} files ok")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
