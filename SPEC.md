# Faultline: a distributed database you can try to break

"Faultline" is a working name. This file is the source of truth for the project. If you are a coding agent, read all of it before writing code.

## 1. Summary

Build a replicated, strongly consistent key-value database in C++20, with Python for tooling. It must run in two ways from the same core code:

1. **In a deterministic simulator**, where a whole cluster runs in one thread with a fake clock, network and disk. Any run can be replayed exactly from its seed and fault script.
2. **In the browser**, with that simulator compiled to WebAssembly. Visitors kill nodes, cut the network and damage disks, then scrub back through time to see how the cluster recovered.

A third mode, real servers over TCP, comes later.

**One-line pitch:** "Here's a link. Try to make it lose data."

### Goals
- Linearizable reads and writes on a cluster of 3 or 5 nodes.
- No acknowledged write is lost while faults stay within the guarantee in section 3.
- Every failure is reproducible with one command.
- The browser demo makes sense to a visitor within 30 seconds, without knowing what Raft is.

### Non-goals for v1
- SQL, sharding, multi-key transactions, authentication, or tolerance of malicious nodes.
- Beating production databases on speed.
- Using an existing Raft, consensus or storage-engine library. Building those is the point.

## 2. Architecture

```
faultline/
  src/
    raft/      Consensus as a pure state machine. No I/O, clock or threads.
    storage/   Write-ahead log, superblock and snapshots, over a Disk trait.
    kv/        Key-value state machine and client sessions.
    node/      Combines raft + storage + kv. Still no real I/O.
    sim/       Event queue, fake clock/network/disk, fault injection, CLI.
    checker/   Invariants and linearizability checker.
    wasm/      Emscripten wrapper around sim.
    server/    Later: real TCP, files and clock.
  tools/       Python: lints and the check runner.
  web/         TypeScript, React, Vite. Canvas for the cluster view.
  seeds/       Regression cases: every bug ever found.
  BUGS.md      Log of the bugs the simulator caught.
  DESIGN.md    Decisions and trade-offs.
```

### The key rule: the core does no I/O
A node is a function of its state and one input:

```cpp
std::vector<Output> step(SimTime now, const Input& input);

using Input = std::variant<Tick, Receive, ClientRequest, DiskComplete>;
using Output = std::variant<Envelope, DiskOp, ClientReply, SetTimer>;
```

Treat these types as a starting point. The simulator, browser and real server all drive this same code.

### Determinism rules
In `raft`, `storage`, `kv`, `node`, `sim` and `checker`:
- No system time, threads, async runtime, environment variables or OS randomness.
- All randomness comes from one seeded generator whose algorithm is pinned.
- No `std::unordered_map` or `std::unordered_set`. Use `std::map` and `std::set`.
- No standard library random engines, distributions or shuffles: results differ between compilers.
- No floating point in simulation logic. Simulated time is an integer number of microseconds.
- Fixed-width integers in anything serialized or hashed. Never `size_t`, because WebAssembly is 32-bit.
- Events are ordered by `(time, sequence_number)`, so ties always break the same way.

Each run produces a hash of its event trace. The same inputs must give the same hash twice in a row, and the same hash natively and in WebAssembly. Test both in CI.

## 3. What the database guarantees

**Safety (always, within the fault model):**
- Operations on each key are linearizable.
- A write acknowledged to a client is never lost.
- Retrying a request never applies it twice.

**Liveness (only when conditions allow):** if a majority of nodes are healthy and can talk to each other for long enough, the cluster elects a leader and accepts writes.

**Fault model:**

| Fault | Expected behaviour |
|---|---|
| Any number of nodes crash and restart | Safe. Unavailable while there is no majority. |
| Messages dropped, delayed, duplicated or reordered | Safe |
| Network partitions, including one-way partitions | Safe. Only a majority side can make progress. |
| Clock drift between nodes | Safe. Safety must never depend on clocks. |
| Crash during a disk write | Safe. Unsynced data may vanish or be partly written. |
| Disk corruption or wipe on a minority of nodes | Safe. Damaged nodes are quarantined. |
| Disk corruption or wipe on a majority | **Outside the guarantee.** Data may be lost. |

The fault budget counts all nodes damaged since they last held good data, not only those damaged at once. The UI must say clearly when a visitor has gone beyond the guarantee. Never claim the database is unbreakable.

## 4. Consensus (Raft)

Implement from the Raft paper, "In Search of an Understandable Consensus Algorithm (Extended Version)" by Ongaro and Ousterhout.

Required:
- Leader election with randomized timeouts, plus PreVote so an isolated node does not disrupt the cluster when it returns.
- Log replication with fast backtracking on conflicts.
- Snapshots, log compaction and InstallSnapshot.
- Linearizable reads through ReadIndex. Do not use leader leases, because they depend on clocks.

Easy to get wrong, so test each one:
- Persist term, vote and log entries **before** sending any message that depends on them.
- A leader only commits by counting replicas for entries from **its own term**. Older entries commit indirectly.
- A new leader appends a no-op entry on election, and serves no reads until an entry from its term is committed.
- Reset the election timer only when granting a vote or hearing from a valid current leader.
- Ignore stale and duplicate replies.
- An AppendEntries request must not truncate entries that already match.

Suggested defaults, all configurable: 1-20 ms message latency, 50 ms heartbeat, 150-300 ms election timeout.

Cluster membership is fixed in v1.

## 5. Storage

Everything goes through a `Disk` trait: read, write, sync. Written data is not durable until sync completes.

**Write-ahead log:** append-only records with length, type, term, index, payload and CRC32C checksum.

**Superblock:** holds a generation number, current term, vote, durable log length, snapshot reference and checksum. Keep two copies, A and B.

**Write order:**
1. Append log records, then sync.
2. Write the new superblock to copy A, then sync.
3. Write it to copy B, then sync.
4. Only now send messages or acknowledgements that depend on this data.

Batch entries so that one pass through these steps covers many writes. When the durable log is truncated because of a leader conflict, crash safety must hold at every step. Document the chosen method in DESIGN.md and test a crash at every point.

**Recovery:**
- Use the valid superblock copy with the highest generation, then repair the other copy.
- If both copies are invalid, quarantine the node.
- Bad data **past** the durable length is an unfinished write that was never acknowledged. Discard it.
- Bad data **before** the durable length is corruption. Quarantine the node. Never silently truncate it.
- Apply the same rule to a snapshot that fails its checksum.

This design assumes at most one superblock copy is damaged at a time, and that corruption does not hit the good copy while the other is being rewritten.

**Quarantine:** the node stops voting, acknowledging and serving. It must not rejoin under its old identity with missing state, because it could vote twice or forget an acknowledged entry. Replacing it needs membership changes, which are a stretch goal.

**Snapshots:** write to a new location, sync, then switch the superblock reference. Never overwrite the live snapshot.

## 6. Key-value layer

Operations: `Get(key)`, `Put(key, value)`, `Delete(key)`, `CompareAndSwap(key, expected, new)`.

- Each client has an ID and an increasing request number, with one request in flight at a time. The state machine stores the latest number and result for each client, so retries are safe. This table is part of the snapshot.
- Non-leaders reply with a redirect hint.
- A timed-out request has an **unknown** outcome, not a failed one. Clients and the checker must treat it that way.

## 7. Simulator

- One priority queue of events. Pop the next event, advance time, step the node, schedule its outputs.
- Simulated clients generate a seeded workload with a small key space, so operations conflict often.
- Faults come from a random schedule based on the seed, or from an explicit script. Browser clicks become script entries.
- A run is fully described by `(code version, config, seed, fault script)`.

**Faults to support:** crash, restart, pause and resume, partition, one-way partition, message loss, delay, duplication, reordering, clock drift, slow disk, partial write on crash, corruption, wipe.

Vary fault rates between runs. Some runs should be calm and some brutal, because constant maximum chaos hides bugs that need progress.

**CLI:**
```
faultline-sim run --seed 42 --nodes 5 --duration 60s
faultline-sim fuzz --runs 100000 --jobs 8
faultline-sim replay seeds/0007.run --trace
faultline-sim shrink seeds/0007.run
```

`fuzz` may run many independent simulations in parallel, but each simulation is single-threaded. `shrink` removes faults, clients and time while the failure still happens, to give the smallest reproduction.

## 8. Correctness checks

**After every event:**
- At most one leader per term.
- If two logs share an entry with the same index and term, they match up to that point.
- Committed entries never change or disappear, and appear in every later leader's log.
- All nodes apply the same command at each index.
- Term and commit index never go backwards on a running node, and term never goes backwards across a restart.

Expensive checks may run every N events in long fuzz runs, but always at the end.

**At the end of each run:**
- Check that client history is linearizable, one key at a time, using a Wing and Gong style search as in Porcupine. Operations with unknown outcomes may have taken effect at any time after they started, or never.
- Heal all faults that can be healed. If a majority is healthy, a new write must succeed within a configured amount of simulated time.
- If the checker runs out of budget, report "inconclusive", never "pass".

**Test the tests.** Put deliberate bugs behind test-only compile definitions, and prove that the simulator catches each one:
1. Acknowledge before syncing to disk.
2. Forget the vote after a restart.
3. Commit an older-term entry by counting replicas.
4. Serve reads from a leader without confirming leadership.
5. Skip duplicate-request detection.
6. Truncate a corrupted log instead of quarantining.
7. Leave the client table out of snapshots.

A simulator that cannot find these bugs is not finished.

## 9. Browser demo

Run WebAssembly in a Web Worker so the page stays smooth. No backend: it deploys as a static site.

**Main view**
- Nodes in a ring, showing role, term, health and log progress. The leader is obvious at a glance.
- Messages animate between nodes. Partitions appear as a visible break.
- A running scoreboard: writes acknowledged, writes lost, consistency violations, current leader, time since last successful write.

**Controls**
- Click a node to crash, restart, pause, corrupt or wipe it.
- Drag between nodes to cut or restore a link.
- Sliders for message loss, latency and client load.
- "Unleash chaos" for random faults, and "Heal everything".
- Play, pause, step, and speeds from 0.1x to 10x.

**Time travel**
- A timeline marks elections, crashes, partitions and quarantines.
- Scrubbing restores the nearest saved state and replays forward from there. Save states periodically.
- Injecting a new fault in the past starts a new branch and discards the old future, after a clear warning.

**Explanations**
- One plain-English line describes what is happening, for example: "Node 3 stopped hearing from the leader, so it is asking for votes."
- When the cluster cannot accept writes, explain why. Refusing writes without a majority is correct behaviour, not a failure.
- An expandable panel shows raw messages and logs for technical visitors.

**Guided scenarios:** kill the leader, split the network, crash everything at once, corrupt a disk, and a "buggy build" with one deliberate bug, so visitors can see what data loss looks like. Label that one clearly.

**Sharing:** the URL holds the version, seed, config and fault script, so a link reproduces the same run. Validate and size-limit this data before using it. If the version no longer matches, say so.

**Quality:** usable on phones, keyboard accessible, never relies on colour alone, respects reduced motion. Aim for 60 fps with 5 nodes on an ordinary laptop. Avoid generic dashboard styling. It should feel like a control room for a disaster.

## 10. Milestones

Finish each one, with its checks passing, before starting the next.

**M1. Simulator and elections.** Event queue, fake clock and network, 3 nodes electing a leader, crash and restart, trace hashing.
*Done when:* 10,000 seeded runs pass the one-leader-per-term check, and replaying a seed gives the same hash. At this stage durable state may be a simple in-memory stand-in.

**M2. First browser demo.** WebAssembly build, ring view, kill and restart buttons, play and pause.
*Done when:* it is deployed at a public URL, and native and WebAssembly hashes match.

**M3. Replication and key-value store.** Log replication, client sessions, ReadIndex, partitions, linearizability checker.
*Done when:* 100,000 runs pass, and deliberate bugs 3, 4 and 5 are caught.

**M4. Real storage.** Log, superblock, recovery, snapshots, disk faults, quarantine.
*Done when:* 100,000 runs with disk faults pass, and all seven deliberate bugs are caught.

**M5. Full demo.** Timeline, scrubbing, sharing, guided scenarios, explanations.
*Done when:* someone unfamiliar with databases can kill the leader and explain what happened.

**M6. Real servers.** TCP, real files, Docker Compose cluster, command-line client, benchmarks.
*Done when:* it survives `kill -9` on random nodes under load, and benchmark results are recorded with hardware and method.

**Stretch goals, in order:** membership changes and node replacement; an AI saboteur that proposes fault scripts and learns from results; sharding; cross-shard transactions.

If time runs short, stop after M5. That is a complete project.

## 11. Rules for coding agents

1. Work on one milestone at a time. Post a short plan first, then keep changes small.
2. **Never make a failing check pass by weakening it.** Do not loosen invariants, skip seeds, lower fault rates or lengthen timeouts to hide a failure. Find the cause.
3. When a seed fails, shrink it, save it in `seeds/`, explain the root cause, then fix it.
4. Add an entry to `BUGS.md` for each real bug: seed, symptom, cause, fix, and which check caught it.
5. If you change the protocol or disk format, update `DESIGN.md` in the same change.
6. Do not add a dependency to the core crates without a stated reason. No `reinterpret_cast` in them; sanitizer builds must pass.
7. Never invent benchmark numbers, run counts or test results. Report only what you ran.
8. If this spec is ambiguous or looks wrong, say so and ask before building around it.
9. CI must run clang-format, clang-tidy and compiler warnings as errors, sanitizers, unit tests, all regression seeds, a short fuzz run and the native/WebAssembly hash comparison. Run a long fuzz nightly.

## 12. README must include
- The demo link and a short GIF at the top.
- The guarantee and its limits.
- An architecture diagram.
- Three interesting bugs the simulator found, with links to replay them.
- Measured results only: simulations run, simulated hours, bugs caught, benchmarks.

## 13. Kickoff prompt

> Read SPEC.md in full. Before writing code, list anything ambiguous, contradictory or incorrect. Then propose a plan for milestone M1 only: crates, main types, tests, and how you will enforce the determinism rules. Wait for my approval. Then build M1 in small steps, running the tests after each one. Do not start M2.
