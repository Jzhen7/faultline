# Faultline

**[Try the demo](https://jzhen7.github.io/faultline/)**: switch off the leader and watch the others replace it.

A replicated key-value database, built to be broken. The whole cluster runs inside a deterministic
simulator, so any failure can be replayed exactly from its seed.

**Status: milestone 3 of 6.** A replicated key-value store with linearizable reads and writes works in
the simulator, under crashes, pauses, partitions (including one-way), message loss, duplication,
reordering and clock drift. The disk is still a simple stand-in with no corruption, and the browser
demo shows only leader election.

See [SPEC.md](SPEC.md) for the plan and [DESIGN.md](DESIGN.md) for the decisions.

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

## Measured results
100,000 random runs of milestone 3 (60,000 with 3 nodes from seed 1,000,000 and 40,000 with 5 nodes
from seed 2,000,000): 0 failures and 0 inconclusive. They covered 281 simulated hours, 870,607 crashes
and 37.5 million answered client operations, in 145 seconds with 8 jobs on a 12-thread Windows PC.
