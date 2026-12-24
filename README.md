# Faultline

**[Try the demo](https://jzhen7.github.io/faultline/)**: switch off the leader and watch the others replace it.

A replicated key-value database, built to be broken. The whole cluster runs inside a deterministic
simulator, so any failure can be replayed exactly from its seed.

**Status: milestone 2 of 6.** Leader election works in the simulator and in the browser, under crashes, message loss,
duplication, reordering and clock drift. There is no log replication or key-value
store yet, so it does not hold data. See [SPEC.md](SPEC.md) for the plan and [DESIGN.md](DESIGN.md) for the decisions.

## Build and check
Needs Clang, CMake, Ninja, clang-format, clang-tidy and Python 3.

```
python tools/check.py
```

The website also needs Node 22 and Emscripten (`$EMSDK`):

```
python tools/build_web.py
```

## Use
```
build/faultline-sim run --seed 42 --nodes 5 --duration 60s --trace
build/faultline-sim fuzz --runs 10000 --jobs 8
build/faultline-sim replay FILE --trace
build/faultline-sim shrink FILE
```
