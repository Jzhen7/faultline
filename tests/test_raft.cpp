#include <utility>

#include "check.h"
#include "raft/raft.h"

using namespace faultline;
using enum MsgType;

namespace {

constexpr NodeId A = 0, B = 1, C = 2;

Raft make(HardState hard = {}, uint32_t nodes = 3, std::vector<Entry> log = {}) {
    RaftConfig cfg;
    for (NodeId n = 0; n < nodes; ++n) cfg.members.insert(n);
    return Raft(cfg, hard, std::move(log), Rng(7), 0);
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
    CHECK(r.role() == Role::PreCandidate && r.term() == 0 && !ready.write);
    CHECK((ready.messages == std::vector<Envelope>{{B, {PreVote, 1}}, {C, {PreVote, 1}}}));
}

void election_persists_term_and_own_vote() {
    Raft r = make();
    const SimTime now = r.deadline();
    r.tick(now);
    const Ready ready = r.receive(now, B, {PreVoteReply, 1, true});
    CHECK((ready.write->hard == HardState{1, A}));
    CHECK((ready.messages == std::vector<Envelope>{{B, {Vote, 1}}, {C, {Vote, 1}}}));
}

void votes_once_per_term() {
    Raft r = make();
    const Ready first = r.receive(1, B, {Vote, 4});
    CHECK((first.write->hard == HardState{4, B}));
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
    r.receive(1'000, B, {Append, 1});
    CHECK(only_reply(r.receive(100'000, C, {PreVote, 2}), C, {PreVoteReply, 1, false}));
    CHECK(only_reply(r.receive(151'000, C, {PreVote, 2}), C, {PreVoteReply, 2, true}));
    CHECK(r.term() == 1);
}

void election_timer_resets_only_when_it_should() {
    Raft r = make({5, B});
    const SimTime start = r.deadline();
    r.receive(100'000, C, {Vote, 5});         // Refused.
    r.receive(100'000, C, {Append, 4});       // Stale leader.
    r.receive(100'000, C, {PreVote, 6});      // Not a vote.
    r.receive(100'000, C, {AppendReply, 6});  // Newer term.
    CHECK(r.deadline() == start && r.term() == 6);
    r.receive(100'000, C, {Vote, 6});
    const SimTime after_vote = r.deadline();
    CHECK(after_vote != start);
    r.receive(140'000, C, {Append, 6});
    CHECK(r.deadline() != after_vote);
}

void leader_steps_down_for_newer_term() {
    Raft r = make();
    const SimTime now = make_leader(r);
    const Ready ready = r.receive(now, C, {AppendReply, 9});
    CHECK(r.role() == Role::Follower);
    CHECK((ready.write->hard == HardState{9, std::nullopt}));
}

void leader_steps_down_without_a_majority() {
    Raft r = make();
    const SimTime start = make_leader(r);
    r.receive(start, B, {AppendReply, 1});
    tick_until(r, start + 300'000);
    CHECK(r.role() == Role::Leader);
    tick_until(r, start + 600'000);
    CHECK(r.role() == Role::Follower);
}

// Fakes a leader's append, with entries whose terms are given.
Message append_msg(Term term, Index prev, Term prev_term, const std::vector<Term>& terms,
                   Index commit = 0) {
    Message m{Append, term};
    m.index = prev;
    m.log_term = prev_term;
    m.commit = commit;
    for (Term t : terms) m.entries.push_back({t, "x"});
    return m;
}

std::vector<Entry> log_of(const std::vector<Term>& terms) {
    std::vector<Entry> log;
    for (Term t : terms) log.push_back({t, "x"});
    return log;
}

Message accepted(Term term, Index index, uint64_t round = 0) {
    Message m{AppendReply, term, true, index};
    m.read_round = round;
    return m;
}

void finish_writes(Raft& r, int count) {
    for (int i = 0; i < count; ++i) r.persisted();
}

void votes_only_for_complete_logs() {
    Raft r = make({3, std::nullopt}, 3, log_of({1, 3}));
    CHECK(!r.receive(1, B, {Vote, 4, false, 1, 3}).messages[0].msg.granted);
    CHECK(!r.receive(1, B, {Vote, 5, false, 9, 2}).messages[0].msg.granted);
    CHECK(!r.receive(1, B, {PreVote, 6, false, 9, 2}).messages[0].msg.granted);
    CHECK(r.receive(1, B, {Vote, 6, false, 2, 3}).messages[0].msg.granted);
}

void old_append_does_not_truncate_matching_entries() {
    Raft r = make({1, std::nullopt});
    r.receive(1, B, append_msg(1, 0, 0, {1, 1, 1}));
    const Ready again = r.receive(2, B, append_msg(1, 0, 0, {1}));
    CHECK(r.last_index() == 3 && !again.write);
    CHECK(again.messages[0].msg.granted && again.messages[0].msg.index == 1);
}

void conflicting_entries_are_replaced() {
    Raft r = make({2, std::nullopt}, 3, log_of({1, 1, 2, 2}));
    const Ready refused = r.receive(1, B, append_msg(3, 4, 3, {}));
    const Message& hint = refused.messages[0].msg;
    CHECK(!hint.granted && hint.conflict_term == 2 && hint.conflict_index == 3);
    const Ready ready = r.receive(1, B, append_msg(3, 2, 1, {3}, 3));
    CHECK(r.last_index() == 3 && r.entry(3).term == 3 && r.commit() == 3);
    CHECK(ready.write && ready.write->first == 3 && ready.write->entries.size() == 1);
}

void commit_does_not_run_past_what_was_checked() {
    Raft r = make({1, std::nullopt}, 3, log_of({1, 1, 1}));
    r.receive(1, B, append_msg(2, 1, 1, {}, 3));  // Entries 2 and 3 may not match this leader.
    CHECK(r.commit() == 1);
}

void only_current_term_entries_commit_by_counting() {
    Raft r = make({1, std::nullopt}, 3, log_of({1}));
    make_leader(r);  // Term 2: appends a no-op at index 2.
    finish_writes(r, 2);
    r.receive(400'000, B, accepted(2, 1));
#ifndef FAULTLINE_BUG_COMMIT_OLD_TERM
    CHECK(r.commit() == 0);
#endif
    r.receive(400'000, B, accepted(2, 2));
    CHECK(r.commit() == 2);
}

void leader_counts_itself_only_once_durable() {
    Raft r = make({}, 5);
    const SimTime now = r.deadline();
    r.tick(now);
    for (NodeId n : {B, C}) r.receive(now, n, {PreVoteReply, 1, true});
    for (NodeId n : {B, C}) r.receive(now, n, {VoteReply, 1, true});
    r.receive(now, B, accepted(1, 1));
    r.receive(now, C, accepted(1, 1));
    CHECK(r.commit() == 0);
    finish_writes(r, 2);
    CHECK(r.commit() == 1);
}

void leader_backs_up_quickly() {
    Raft r = make({5, std::nullopt}, 3, log_of({1, 1, 1, 4, 5, 5, 5}));
    const SimTime now = make_leader(r);
    Message no{AppendReply, 6, false, 7};
    no.conflict_term = 2;  // We have no entries from term 2: go to where they start.
    no.conflict_index = 4;
    Ready ready = r.receive(now, B, no);
    CHECK(ready.messages.size() == 1 && ready.messages[0].msg.index == 3);
    CHECK(r.receive(now, B, no).messages.empty());  // A duplicate changes nothing.
    r.receive(now, B, accepted(6, 8));
    CHECK(r.receive(now, B, no).messages.empty());  // Nor does a stale refusal.
}

void reads_wait_for_a_commit_and_a_majority() {
    Raft r = make();
    const SimTime now = make_leader(r);
    finish_writes(r, 2);
    CHECK(r.read(now, 77).reads.empty());  // Nothing from this term has committed yet.
    const Ready round = r.receive(now, B, accepted(1, 1));
    CHECK(r.commit() == 1);
#ifndef FAULTLINE_BUG_STALE_READ
    CHECK(round.reads.empty() && round.messages.at(0).msg.read_round == 1);
    CHECK(r.receive(now, B, accepted(1, 1, 0)).reads.empty());  // Sent before the read began.
    CHECK(r.receive(now, B, accepted(1, 1, 1)).reads == std::vector<uint64_t>{77});
    CHECK(r.receive(now, C, accepted(1, 1, 1)).reads.empty());  // Served only once.
    r.read(now, 78);
    CHECK(r.receive(now, C, {AppendReply, 9}).failed_reads == std::vector<uint64_t>{78});
#endif
}

}  // namespace

int main() {
    votes_only_for_complete_logs();
    old_append_does_not_truncate_matching_entries();
    conflicting_entries_are_replaced();
    commit_does_not_run_past_what_was_checked();
    only_current_term_entries_commit_by_counting();
    leader_counts_itself_only_once_durable();
    leader_backs_up_quickly();
    reads_wait_for_a_commit_and_a_majority();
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
