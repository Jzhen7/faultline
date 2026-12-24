# Bugs the simulator caught

None yet in the real build. Each entry will give the seed, symptom, cause, fix and the check that
caught it.

## Deliberate bugs
Compiled into separate test binaries, to prove that the simulator can find them.

| # | Bug | Caught by |
|---|---|---|
| 1 | Acknowledge before syncing to disk | At most one leader per term |
| 2 | Forget the vote after a restart | At most one leader per term |

Bugs 3 to 7 need features from milestones 3 and 4.
