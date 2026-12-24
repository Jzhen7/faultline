# Bugs the simulator caught

## 1. Congestion collapse on a slow disk
- **Seed:** 1736 of milestone 3 during development, shrunk to [seeds/0001.run](seeds/0001.run).
- **Symptom:** one crash and restart, and the cluster never accepted another write.
- **Caught by:** the progress check after healing.
- **Cause:** two problems fed each other. Every log change was its own disk write, so on a slow disk
  about 300 writes queued up, and every message that waited for them left seconds late. Meanwhile each
  duplicated "not the leader" reply made a simulated client send one more request.
- **Fix:** a node has at most one write in flight, and later changes share the next one. A client
  reacts to only one redirect per request.

Unit tests also found that a duplicated refusal made the leader resend its entries. It now probes one
position after a refusal, and ignores refusals of any other.

## Deliberate bugs
Compiled into separate test binaries, to prove that the simulator can find them. "Caught" is how
many of the first 12,000 three-node seeds fail.

| # | Bug | Caught by | Caught |
|---|---|---|---|
| 1 | Acknowledge before syncing to disk | Leader completeness | 368 |
| 2 | Forget the vote after a restart | One leader per term | 2 |
| 3 | Commit an older-term entry by counting replicas | Leader completeness | 47 |
| 4 | Serve reads without confirming leadership | Linearizability | 10 |
| 5 | Skip duplicate-request detection | Linearizability | 4,698 |

Bug 3 first survived 20,000 runs. The simulator got a new kind of run that isolates one node after
another while logs catch up slowly, and that finds it. Bugs 6 and 7 need milestone 4.
