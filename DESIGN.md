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
| A wiped disk looks like a new node | Disks are formatted once at cluster creation. A blank disk at restart means quarantine |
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
- An operation with an unknown outcome never has to have happened. So the search skips a state if it has
  seen the same one with fewer of them, and never uses one that is overwritten unseen. A unit test
  compares the result with brute force on 20,000 small histories.
- Snapshots of the same position must be byte for byte the same on every node.

## Persistence
**When messages wait.** Raft reports what must be durable, and `Node` holds a message back until the
batches it depends on are saved. Votes and refusals wait for the term and vote. Accepting entries also
waits for those entries. A leader's own messages do not wait: its term was durable before it could win,
and it counts itself towards a majority only once its own copy is durable. One batch is saved at a time,
and changes made meanwhile share the next one.

**Files.** `super.a` and `super.b` are the superblock copies. `log.N` and `snapshot.N` are named by the
superblock generation that created them. All integers are 64-bit little-endian.

- Superblock: magic, generation, term, vote (node + 1, or 0), log file, durable log length, snapshot
  file (or 0), snapshot index, term, size and CRC32C, then a CRC32C of all of it.
- Log record: payload length, type, term, index, payload, CRC32C of all of it.

**Saving a batch.** (1) Append records and sync. (2) Write superblock A and sync. (3) Write superblock B
and sync. The batch is durable after step 3.

**Truncation.** The log is append-only. A record for a position that is already filled replaces that
entry and everything after it when the log is replayed. So replacing conflicting entries is an ordinary
append, and no durable byte is overwritten. Space is reclaimed at the next snapshot.

**Snapshots.** Step 1 writes the snapshot and a new log, holding only later entries, to new files. The
superblock then switches both references together. The old files are removed with the next batch, when
neither superblock copy refers to them. A crash can leave unused files behind; recovery removes them.

**Recovery.** Use the valid superblock with the higher generation. Bytes past the durable length are
ignored. Any damage before it, or in the snapshot, or in both superblocks, or a blank disk, means
quarantine. Before the node says anything, it makes both superblock copies equal: until then, a single
damaged copy could take back something it had promised.

**Tests.** `test_storage` cuts every operation short at every byte, with every combination for operations
that write two files, and damages every byte of every file.

**Limit.** A running node does not notice damage to its disk. It keeps working correctly from memory, and
refuses to start after its next crash. A snapshot rewrites everything, so it can repair such damage.

## Simulator
- Events run in `(time, sequence number)` order.
- The random fault schedule is written out as an explicit script before the run starts, so a fuzz
  failure can be saved, replayed and shrunk like any other run.
- Faults are numbered by their place in the script, below all other events. A fault injected by a
  click therefore gets the same place in the order when the saved script is replayed.
- There are five kinds of run: calm, rough, brutal, musical chairs and election storm. The last two
  exist because deliberate bugs 3 and 2 survived without them (see BUGS.md).
- Random runs damage disks only on a minority of nodes, chosen once per run.
- Damage uses its own random stream for each fault, so shrinking the script does not change it.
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
