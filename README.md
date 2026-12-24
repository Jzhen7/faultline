# Faultline

**[Try the demo](https://jzhen7.github.io/faultline/)**: switch off the leader and watch the others replace it.

A replicated key-value database, built to be broken. The whole cluster runs inside a deterministic
simulator, so any failure can be replayed exactly from its seed.

**Status: milestone 4 of 6.** A replicated key-value store with linearizable reads and writes works in
the simulator, on a crash-safe write-ahead log with snapshots. The browser demo still shows only leader
election; the full demo is next.

## The guarantee and its limits
Within these limits, an acknowledged write is not lost, reads and writes of a key are linearizable, and
a retried request is applied once:

- any number of nodes crash and restart, even in the middle of a disk write;
- messages are lost, delayed, duplicated or reordered, and links fail in one or both directions;
- clocks drift;
- the disks of a **minority** of nodes are damaged or wiped. Those nodes are quarantined for good.

Damage to a majority of disks is outside the guarantee, and data may be lost. The count includes every
node damaged since it last held good data, not only those damaged at the same time. Without a healthy
majority that can communicate, the cluster refuses requests.

This is tested, not proven.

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
100,000 random runs of milestone 4 (60,000 with 3 nodes from seed 5,000,000 and 40,000 with 5 nodes from
seed 6,000,000): 0 failures and 0 inconclusive. They covered 283 simulated hours, 5.3 million crashes,
42,228 quarantined nodes, 2.6 million snapshots and 28.8 million answered client operations, in 129
seconds with 8 jobs on a 12-thread Windows PC.
