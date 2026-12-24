# Design decisions

## Language
C++20 for the core, simulator and WebAssembly build. Python for tooling. No third-party libraries
in the core. `SPEC.md` first called for Rust; it was changed before milestone 1 was finished.

## Where the spec was ambiguous
| Question | Decision |
|---|---|
| The simulator bans threads, but `fuzz` has `--jobs` | Only `src/sim/main.cpp` uses threads, to run separate simulations |
| "One seeded generator" would let one extra event shift all later randomness | One algorithm, with an independent stream per purpose, derived from the seed |
| `step` takes one `now`, but clocks drift | `now` is the node's local clock. The simulator converts, with integers |
| "Term never goes backwards across a restart", but an unsynced term can be lost | The rule covers terms the disk had confirmed |
| Run files | A strict line-based text format (`.run`), so the core needs no JSON parser |
| A wiped disk looks like a new node (milestone 4) | Disks are formatted once at cluster creation. A blank disk at restart means quarantine |
| The demo needs a "buggy build", but bugs are compile-time (milestone 5) | A second WebAssembly binary |

## Consensus
- **PreVote.** A node first asks whether it could win. Others refuse while they have heard from a
  leader within the minimum election timeout. Pre-votes change no durable state.
- **Leaders check for a majority.** A leader that hears from no majority for one maximum election
  timeout steps down. Otherwise a leader that can send but not receive would block the cluster
  forever. This uses the clock for liveness only.
- **Election timer.** Resets on granting a vote, hearing from the current leader, or starting an
  election. A leader stepping down also gets a new one, because it had none.

- **Backtracking.** A refusal names the conflicting term and where it starts, so the leader skips a
  whole term at a time. It then probes that position until something is accepted.
- **Reads.** A read starts a numbered round, which followers echo. It is served once a majority has
  answered that round or a later one, and never before an entry from the leader's term commits.
- **Client requests.** A retry may be proposed twice; the state machine applies only the first. An
  answer older than the client's latest request is dropped, because the client has moved on.

## Checking
- Each log position gets a hash of everything up to it. Comparing two hashes compares two prefixes,
  so log matching, committed entries and leader completeness are checked after every event.
- A leader is only required to hold entries committed in earlier terms. A delayed vote can elect a
  leader for an old term after a newer one has already committed entries.
- Linearizability is searched per key. Running out of budget is reported as inconclusive, which
  counts as a failure in `fuzz`.

## Persistence
Raft reports what must be durable; `Node` holds back every message until all changes made before it
are confirmed. That is stricter than necessary, and simple. At most one write is in flight, and changes
made meanwhile share the next one.

Until milestone 4, a stand-in disk applies each write atomically. On a crash, any number of
the unconfirmed writes, oldest first, may survive.

## Simulator
- Events run in `(time, sequence number)` order.
- The random fault schedule is written out as an explicit script before the run starts, so a fuzz
  failure can be saved, replayed and shrunk like any other run.
- Faults are numbered by their place in the script, below all other events. A fault injected by a
  click therefore gets the same place in the order when the saved script is replayed.
- One run in four isolates nodes one after another and sends one or two entries at a time. Without
  these runs, deliberate bug 3 survives.
- The trace hash is 64-bit FNV-1a over each event and the resulting role and term. It detects
  divergence; it is not cryptographic.
- `tests/golden_hashes.txt` pins 40 hashes, which must match on every platform and in
  WebAssembly. `tools/build_web.py` refuses to build the site if they do not.
- C++ leaves the evaluation order of function arguments open, so never draw two random numbers in
  one call.

## Browser demo
- The simulator runs in a Web Worker behind a few C functions that return JSON. The page asks for one
  step at a time, so a slow machine drops frames instead of building up a queue.
- It starts at 1/20 speed: elections take a fraction of a second, too fast to follow otherwise.
- Machines are numbered from 1 on the page and from 0 in traces.
