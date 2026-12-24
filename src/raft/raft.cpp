#include "raft/raft.h"

#include <algorithm>
#include <cassert>
#include <utility>

namespace faultline {

Raft::Raft(RaftConfig cfg, HardState hard, std::vector<Entry> log, const Rng& rng, SimTime now,
           Snapshot snapshot)
    : cfg_(std::move(cfg)),
      rng_(rng),
      hard_(hard),
      snapshot_(std::move(snapshot)),
      log_(std::move(log)),
      commit_(snapshot_.index) {
    assert(cfg_.members.contains(cfg_.id));
    assert(0 < cfg_.election_min && cfg_.election_min <= cfg_.election_max);
    assert(cfg_.max_batch > 0);
    durable_ = last_index();
    reset_election_timer(now);
}

SimTime Raft::deadline() const {
    return role_ == Role::Leader ? std::min(heartbeat_deadline_, election_deadline_)
                                 : election_deadline_;
}

Ready Raft::tick(SimTime now) {
    const HardState before = hard_;
    if (role_ != Role::Leader) {
        if (now >= election_deadline_) start_pre_vote(now);
        return finish(before);
    }
    if (now >= election_deadline_) {
        // Without this, a leader that can send but not receive would keep the others quiet
        // forever. It affects liveness only, never safety.
        if (!is_majority(heard_.size())) {
            step_down(now);
            return finish(before);
        }
        heard_ = {cfg_.id};
        election_deadline_ = now + cfg_.election_max;
    }
    if (now >= heartbeat_deadline_) broadcast_append(now);
    return finish(before);
}

Ready Raft::receive(SimTime now, NodeId from, const Message& msg) {
    const HardState before = hard_;
    if (from != cfg_.id && cfg_.members.contains(from)) on_message(now, from, msg);
    return finish(before);
}

void DurableWrite::merge(DurableWrite later) {
    hard = later.hard;
    if (later.snapshot) {
        *this = std::move(later);
        return;
    }
    if (later.first == 0) return;
    if (first == 0 || later.first <= first) {
        first = later.first;
        entries = std::move(later.entries);
        return;
    }
    entries.resize(static_cast<size_t>(later.first - first));
    for (Entry& e : later.entries) entries.push_back(std::move(e));
}

Ready Raft::persisted(uint64_t count) {
    for (; count > 0; --count) {
        assert(!pending_writes_.empty());
        durable_ = pending_writes_.front().last;
        pending_writes_.pop_front();
    }
    // A later write may replace part of what just became durable.
    for (const PendingWrite& w : pending_writes_) {
        if (w.first != 0) durable_ = std::min(durable_, w.first - 1);
    }
    if (role_ == Role::Leader) advance_commit();
    return finish(hard_);
}

Ready Raft::propose(std::string command) {
    assert(role_ == Role::Leader && !command.empty());
    append({hard_.term, std::move(command)});
    for (const auto& [id, peer] : peers_) send_append(id);
    return finish(hard_);
}

Ready Raft::read(SimTime now, uint64_t id) {
    assert(role_ == Role::Leader);
    if (term_at(commit_) != hard_.term) {
        // Until an entry from this term commits, a new leader does not know what is committed.
        early_reads_.push_back(id);
        return finish(hard_);
    }
    start_read(id);
    if (!reads_.empty()) broadcast_append(now);
    return finish(hard_);
}

void Raft::on_message(SimTime now, NodeId from, const Message& msg) {
    switch (msg.type) {
        case MsgType::PreVote: {
            const bool leader_is_alive =
                role_ == Role::Leader ||
                (last_leader_contact_ && now < *last_leader_contact_ + cfg_.election_min);
            const bool granted = msg.term > hard_.term && !leader_is_alive && up_to_date(msg);
            out_.messages.push_back(
                {from, {MsgType::PreVoteReply, granted ? msg.term : hard_.term, granted}});
            break;
        }
        case MsgType::PreVoteReply:
            if (!msg.granted) {
                observe_term(now, msg.term);
            } else if (role_ == Role::PreCandidate && msg.term == hard_.term + 1) {
                votes_.insert(from);
                if (is_majority(votes_.size())) start_election(now);
            }
            break;
        case MsgType::Vote: {
            observe_term(now, msg.term);
            const bool granted =
                msg.term == hard_.term && hard_.voted_for.value_or(from) == from && up_to_date(msg);
            if (granted) {
                hard_.voted_for = from;
                reset_election_timer(now);
            }
            out_.messages.push_back({from, {MsgType::VoteReply, hard_.term, granted}});
            break;
        }
        case MsgType::VoteReply:
            observe_term(now, msg.term);
            if (msg.granted && role_ == Role::Candidate && msg.term == hard_.term) {
                votes_.insert(from);
                if (is_majority(votes_.size())) become_leader(now);
            }
            break;
        case MsgType::Append:
        case MsgType::InstallSnapshot:
            observe_term(now, msg.term);
            on_append(now, from, msg);
            break;
        case MsgType::AppendReply:
            observe_term(now, msg.term);
            if (role_ == Role::Leader && msg.term == hard_.term) on_append_reply(from, msg);
            break;
    }
}

// The candidate's log must be at least as complete as ours.
bool Raft::up_to_date(const Message& msg) const {
    const Term last_term = term_at(last_index());
    return msg.log_term > last_term || (msg.log_term == last_term && msg.index >= last_index());
}

void Raft::on_append(SimTime now, NodeId from, const Message& msg) {
    Message reply{MsgType::AppendReply, hard_.term};
    reply.index = msg.index;
    reply.read_round = msg.read_round;
    if (msg.term < hard_.term) {  // A stale leader learns about the newer term from this reply.
        out_.messages.push_back({from, std::move(reply)});
        return;
    }
    assert(role_ != Role::Leader);  // There is only one leader per term.
    role_ = Role::Follower;
    leader_ = from;
    last_leader_contact_ = now;
    reset_election_timer(now);

    if (msg.type == MsgType::InstallSnapshot) {
        // Up to our commit index we already have what it covers.
        if (msg.index > commit_) install(msg);
        reply.granted = true;
    } else {
        accept_entries(msg, reply);
    }
    out_.messages.push_back({from, std::move(reply)});
}

void Raft::accept_entries(const Message& msg, Message& reply) {
    if (msg.index > last_index()) {
        reply.conflict_index = last_index() + 1;
        return;
    }
    // Whatever the snapshot covers is committed, so it matches.
    if (msg.index >= snapshot_.index && term_at(msg.index) != msg.log_term) {
        // Let the leader skip the whole conflicting term at once.
        reply.conflict_term = term_at(msg.index);
        reply.conflict_index = msg.index;
        while (reply.conflict_index > snapshot_.index + 1 &&
               term_at(reply.conflict_index - 1) == reply.conflict_term) {
            --reply.conflict_index;
        }
        return;
    }
    Index at = msg.index;
    for (const Entry& e : msg.entries) {
        ++at;
        // An old, reordered request must not remove entries that already match.
        if (at <= snapshot_.index || (at <= last_index() && term_at(at) == e.term)) continue;
        if (at <= last_index()) {
            assert(at > commit_);
            log_.resize(static_cast<size_t>(at - snapshot_.index - 1));
            durable_ = std::min(durable_, at - 1);
        }
        append(e);
    }
    commit_ = std::max(commit_, std::min(msg.commit, at));
    reply.granted = true;
    reply.index = at;
}

void Raft::install(const Message& msg) {
    if (msg.index <= last_index() && term_at(msg.index) == msg.log_term) {
        drop_until(msg.index);
    } else {
        log_.clear();
        durable_ = 0;
    }
    snapshot_ = {msg.index, msg.log_term, msg.data};
    commit_ = msg.index;
    snapshot_changed_ = true;
    out_.installed = true;
}

void Raft::drop_until(Index index) {
    log_.erase(log_.begin(), log_.begin() + static_cast<std::ptrdiff_t>(index - snapshot_.index));
}

Ready Raft::compact(Index index, std::string data) {
    assert(snapshot_.index < index && index <= commit_);
    const Term term = term_at(index);
    drop_until(index);
    snapshot_ = {index, term, std::move(data)};
    snapshot_changed_ = true;
    return finish(hard_);
}

void Raft::on_append_reply(NodeId from, const Message& msg) {
    heard_.insert(from);
    Peer& peer = peers_.at(from);
    peer.read_round = std::max(peer.read_round, msg.read_round);
    confirm_reads();

    if (msg.granted) {
        peer.match = std::max(peer.match, msg.index);
        peer.next = std::max(peer.next, peer.match + 1);
        peer.probing = false;
        advance_commit();
        if (peer.next <= last_index()) send_append(from);
        return;
    }
    // Out of date if that position was accepted since, or is not the one being probed.
    if (msg.index <= peer.match || (peer.probing && msg.index != peer.next - 1)) return;
    Index next = msg.conflict_index;
    if (msg.conflict_term != 0) {
        // If we have that term too, only what follows our last entry of it can differ.
        Index at = std::min(msg.index, last_index());
        while (at > snapshot_.index && term_at(at) > msg.conflict_term) --at;
        if (at >= snapshot_.index && term_at(at) == msg.conflict_term) next = at + 1;
    }
    peer.next = std::max(std::min(next, msg.index), peer.match + 1);
    peer.probing = true;
    send_append(from);
}

// Any message from a newer term makes this node a follower in that term.
void Raft::observe_term(SimTime now, Term term) {
    if (term <= hard_.term) return;
    hard_ = {term, std::nullopt};
    step_down(now);
}

void Raft::step_down(SimTime now) {
    // A leader's deadline is its quorum check, so it needs a real election timer. Everyone else
    // keeps theirs: seeing a new term is not a reason to wait longer.
    if (role_ == Role::Leader) reset_election_timer(now);
    role_ = Role::Follower;
    leader_.reset();
    votes_.clear();
    heard_.clear();
    peers_.clear();
    for (uint64_t id : early_reads_) out_.failed_reads.push_back(id);
    for (const Read& read : reads_) out_.failed_reads.push_back(read.id);
    early_reads_.clear();
    reads_.clear();
}

void Raft::start_pre_vote(SimTime now) {
    role_ = Role::PreCandidate;
    leader_.reset();
    votes_ = {cfg_.id};
    reset_election_timer(now);
    broadcast_vote_request(MsgType::PreVote, hard_.term + 1);
}

void Raft::start_election(SimTime now) {
    role_ = Role::Candidate;
    hard_ = {hard_.term + 1, cfg_.id};
    votes_ = {cfg_.id};
    reset_election_timer(now);
    broadcast_vote_request(MsgType::Vote, hard_.term);
}

void Raft::become_leader(SimTime now) {
    role_ = Role::Leader;
    leader_ = cfg_.id;
    votes_.clear();
    heard_ = {cfg_.id};
    election_deadline_ = now + cfg_.election_max;
    for (NodeId id : cfg_.members) {
        if (id != cfg_.id) peers_[id].next = last_index() + 1;
    }
    append({hard_.term, ""});
    broadcast_append(now);
}

void Raft::reset_election_timer(SimTime now) {
    election_deadline_ = now + rng_.range(cfg_.election_min, cfg_.election_max);
}

void Raft::append(Entry entry) {
    log_.push_back(std::move(entry));
    if (changed_from_ == 0 || last_index() < changed_from_) changed_from_ = last_index();
}

void Raft::send_append(NodeId to) {
    Peer& peer = peers_.at(to);
    Message msg{MsgType::Append, hard_.term};
    if (peer.next <= snapshot_.index) {
        msg.type = MsgType::InstallSnapshot;
        msg.index = snapshot_.index;
        msg.log_term = snapshot_.term;
        msg.data = snapshot_.data;
        msg.read_round = read_round_;
        if (!peer.probing) peer.next = snapshot_.index + 1;
        out_.messages.push_back({to, std::move(msg)});
        return;
    }
    msg.index = peer.next - 1;
    msg.log_term = term_at(msg.index);
    msg.commit = commit_;
    msg.read_round = read_round_;
    // Assume it arrives. If it does not, the next message is refused and we go back.
    Index at = peer.next;
    while (msg.entries.size() < cfg_.max_batch && at <= last_index()) {
        msg.entries.push_back(entry(at++));
    }
    if (!peer.probing) peer.next = at;
    out_.messages.push_back({to, std::move(msg)});
}

void Raft::broadcast_append(SimTime now) {
    heartbeat_deadline_ = now + cfg_.heartbeat;
    for (const auto& [id, peer] : peers_) send_append(id);
}

void Raft::broadcast_vote_request(MsgType type, Term term) {
    for (NodeId to : cfg_.members) {
        if (to == cfg_.id) continue;
        out_.messages.push_back({to, {type, term, false, last_index(), term_at(last_index())}});
    }
}

void Raft::advance_commit() {
    std::vector<Index> have = {durable_};
    for (const auto& [id, peer] : peers_) have.push_back(peer.match);
    std::stable_sort(have.begin(), have.end());
    // The largest index that a majority has reached.
    const Index index = have[(have.size() - 1) / 2];
    if (index <= commit_) return;
#ifndef FAULTLINE_BUG_COMMIT_OLD_TERM
    // An older entry on a majority can still be replaced (Figure 8 in the paper). It commits
    // only underneath an entry from this term.
    if (term_at(index) != hard_.term) return;
#endif
    commit_ = index;
    if (term_at(commit_) != hard_.term || early_reads_.empty()) return;
    for (uint64_t id : std::exchange(early_reads_, {})) start_read(id);
    if (reads_.empty()) return;
    for (const auto& [id, peer] : peers_) send_append(id);
}

void Raft::start_read(uint64_t id) {
#ifdef FAULTLINE_BUG_STALE_READ
    out_.reads.push_back(id);
#else
    // The commit index only grows, so serving the read later than its arrival is safe. What is
    // needed is proof that nobody else was leading when it arrived: a round sent after now.
    reads_.push_back({id, ++read_round_});
#endif
}

void Raft::confirm_reads() {
    std::erase_if(reads_, [&](const Read& read) {
        size_t confirmed = 1;
        for (const auto& [id, peer] : peers_) {
            if (peer.read_round >= read.round) ++confirmed;
        }
        if (!is_majority(confirmed)) return false;
        out_.reads.push_back(read.id);
        return true;
    });
}

Ready Raft::finish(const HardState& before) {
    Ready ready = std::exchange(out_, {});
    Index first = std::exchange(changed_from_, 0);
    const bool compacted = std::exchange(snapshot_changed_, false);
    if (ready.installed) {
        unchecked_ = {snapshot_.index + 1, true};
    } else if (first != 0 && (unchecked_.first == 0 || first < unchecked_.first)) {
        unchecked_.first = first;
    }
    ready.hard_state_changed = hard_ != before;
    if (compacted) first = snapshot_.index + 1;
    if (hard_ != before || first != 0) {
        DurableWrite write;
        write.hard = hard_;
        if (compacted) write.snapshot = snapshot_;
        write.first = first;
        for (Index i = first; first != 0 && i <= last_index(); ++i) {
            write.entries.push_back(entry(i));
        }
        ready.write = std::move(write);
        pending_writes_.push_back({first, last_index()});
    }
    return ready;
}

}  // namespace faultline
