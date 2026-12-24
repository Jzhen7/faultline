#include "check.h"
#include "raft/raft.h"

using namespace faultline;
using enum MsgType;

namespace {

constexpr NodeId A = 0, B = 1, C = 2;

Raft make(HardState hard = {}, uint32_t nodes = 3) {
    RaftConfig cfg;
    for (NodeId n = 0; n < nodes; ++n) cfg.members.insert(n);
    return Raft(cfg, hard, Rng(7), 0);
}

bool only_reply(const Ready& r, NodeId to, Message msg) {
    return r.messages == std::vector<Envelope>{{to, msg}};
}

SimTime make_leader(Raft& r) {
    const SimTime now = r.deadline();
    r.tick(now);
    const Term term = r.term() + 1;
    r.receive(now, B, {PreVoteReply, term, true});
    r.receive(now, B, {VoteReply, term, true});
    CHECK(r.role() == Role::Leader);
    return now;
}

void tick_until(Raft& r, SimTime end) {
    while (r.deadline() < end) r.tick(r.deadline());
    r.tick(end);
}

void rng_is_pinned() {
    uint64_t s = 1234567;  // Published SplitMix64 vector.
    CHECK(splitmix64(s) == 6457827717110365317U);
    CHECK(splitmix64(s) == 3203168211198807973U);
    Rng r(std::array<uint64_t, 4>{1, 2, 3, 4});  // Reference xoshiro256** output.
    CHECK(r.next() == 11520);
    CHECK(r.next() == 0);
    CHECK(r.next() == 1509978240);
    CHECK(r.next() == 1215971899390074240U);
    std::set<uint64_t> seen;
    for (int i = 0; i < 200; ++i) seen.insert(r.range(3, 6));
    CHECK((seen == std::set<uint64_t>{3, 4, 5, 6}));
    CHECK(!r.chance(0) && r.chance(1'000'000));
}

void pre_vote_changes_no_durable_state() {
    Raft r = make();
    const Ready ready = r.tick(r.deadline());
    CHECK(r.role() == Role::PreCandidate && r.term() == 0 && !ready.persist);
    CHECK((ready.messages == std::vector<Envelope>{{B, {PreVote, 1}}, {C, {PreVote, 1}}}));
}

void election_persists_term_and_own_vote() {
    Raft r = make();
    const SimTime now = r.deadline();
    r.tick(now);
    const Ready ready = r.receive(now, B, {PreVoteReply, 1, true});
    CHECK((ready.persist == HardState{1, A}));
    CHECK((ready.messages == std::vector<Envelope>{{B, {Vote, 1}}, {C, {Vote, 1}}}));
}

void votes_once_per_term() {
    Raft r = make();
    const Ready first = r.receive(1, B, {Vote, 4});
    CHECK((first.persist == HardState{4, B}));
    CHECK(only_reply(first, B, {VoteReply, 4, true}));
    CHECK(only_reply(r.receive(2, C, {Vote, 4}), C, {VoteReply, 4, false}));
    CHECK(only_reply(r.receive(3, B, {Vote, 4}), B, {VoteReply, 4, true}));
    CHECK(only_reply(r.receive(4, C, {Vote, 3}), C, {VoteReply, 4, false}));
}

void vote_survives_restart() {
    Raft r = make({4, B});
    CHECK(only_reply(r.receive(1, C, {Vote, 4}), C, {VoteReply, 4, false}));
}

void ignores_stale_and_duplicate_replies() {
    Raft r = make({5, std::nullopt}, 5);
    const SimTime now = r.deadline();
    r.tick(now);
    r.receive(now, B, {PreVoteReply, 5, true});
    r.receive(now, C, {PreVoteReply, 5, true});
    for (int i = 0; i < 3; ++i) r.receive(now, B, {PreVoteReply, 6, true});
    CHECK(r.role() == Role::PreCandidate);
    r.receive(now, C, {PreVoteReply, 6, true});
    CHECK(r.role() == Role::Candidate);
    r.receive(now, B, {VoteReply, 5, true});
    r.receive(now, C, {VoteReply, 5, true});
    for (int i = 0; i < 3; ++i) r.receive(now, B, {VoteReply, 6, true});
    CHECK(r.role() == Role::Candidate);
    r.receive(now, C, {VoteReply, 6, true});
    CHECK(r.role() == Role::Leader);
}

void refuses_pre_vote_while_leader_is_alive() {
    Raft r = make();
    r.receive(1'000, B, {Heartbeat, 1});
    CHECK(only_reply(r.receive(100'000, C, {PreVote, 2}), C, {PreVoteReply, 1, false}));
    CHECK(only_reply(r.receive(151'000, C, {PreVote, 2}), C, {PreVoteReply, 2, true}));
    CHECK(r.term() == 1);
}

void election_timer_resets_only_when_it_should() {
    Raft r = make({5, B});
    const SimTime start = r.deadline();
    r.receive(100'000, C, {Vote, 5});            // Refused.
    r.receive(100'000, C, {Heartbeat, 4});       // Stale leader.
    r.receive(100'000, C, {PreVote, 6});         // Not a vote.
    r.receive(100'000, C, {HeartbeatReply, 6});  // Newer term.
    CHECK(r.deadline() == start && r.term() == 6);
    r.receive(100'000, C, {Vote, 6});
    const SimTime after_vote = r.deadline();
    CHECK(after_vote != start);
    r.receive(140'000, C, {Heartbeat, 6});
    CHECK(r.deadline() != after_vote);
}

void leader_steps_down_for_newer_term() {
    Raft r = make();
    const SimTime now = make_leader(r);
    const Ready ready = r.receive(now, C, {HeartbeatReply, 9});
    CHECK(r.role() == Role::Follower);
    CHECK((ready.persist == HardState{9, std::nullopt}));
}

void leader_steps_down_without_a_majority() {
    Raft r = make();
    const SimTime start = make_leader(r);
    r.receive(start, B, {HeartbeatReply, 1});
    tick_until(r, start + 300'000);
    CHECK(r.role() == Role::Leader);
    tick_until(r, start + 600'000);
    CHECK(r.role() == Role::Follower);
}

}  // namespace

int main() {
    rng_is_pinned();
    pre_vote_changes_no_durable_state();
    election_persists_term_and_own_vote();
    votes_once_per_term();
    vote_survives_restart();
    ignores_stale_and_duplicate_replies();
    refuses_pre_vote_while_leader_is_alive();
    election_timer_resets_only_when_it_should();
    leader_steps_down_for_newer_term();
    leader_steps_down_without_a_majority();
}
