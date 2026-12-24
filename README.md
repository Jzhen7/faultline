# Faultline

A replicated key-value database, built to be broken. The whole cluster runs inside a deterministic
simulator, so any failure can be replayed exactly from its seed.

**Status: milestone 1 of 6.** Leader election works in the simulator, under crashes, message loss,
duplication, reordering and clock drift. There is no log replication, key-value store or browser
demo yet. See [SPEC.md](SPEC.md) for the plan and [DESIGN.md](DESIGN.md) for the decisions.

## Build and check
Needs Clang, CMake, Ninja, clang-format, clang-tidy and Python 3.

```
python tools/check.py
```

## Use
```
build/faultline-sim run --seed 42 --nodes 5 --duration 60s --trace
build/faultline-sim fuzz --runs 10000 --jobs 8
build/faultline-sim replay FILE --trace
build/faultline-sim shrink FILE
```
