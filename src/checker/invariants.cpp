#include "checker/invariants.h"

#include <algorithm>
#include <utility>

#include "checker/trace_hash.h"

namespace faultline {

const char* name(ViolationKind kind) {
    switch (kind) {
        case ViolationKind::TwoLeaders:
            return "two-leaders";
        case ViolationKind::TermWentBackwards:
            return "term-went-backwards";
        case ViolationKind::CommitWentBackwards:
            return "commit-went-backwards";
        case ViolationKind::LogMismatch:
            return "log-mismatch";
        case ViolationKind::CommittedChanged:
            return "committed-changed";
        case ViolationKind::StateDiverged:
            return "state-diverged";
        case ViolationKind::LeaderIncomplete:
            return "leader-incomplete";
        case ViolationKind::NotLinearizable:
            return "not-linearizable";
        case ViolationKind::NoProgress:
            return "no-progress";
    }
    return "unknown";
}

static std::string text(uint64_t v) { return std::to_string(v); }

std::optional<Violation> Invariants::log_changed(NodeId node, Index first,
                                                 const std::vector<Entry>& entries) {
    std::vector<uint64_t>& prefix = nodes_[node].prefix;
    std::vector<Term>& terms = nodes_[node].terms;
    prefix.resize(static_cast<size_t>(first - 1));
    terms.resize(prefix.size());
    for (const Entry& e : entries) {
        TraceHash hash;
        hash.add(prefix.empty() ? uint64_t{0} : prefix.back());
        hash.add(e.term);
        hash.add(e.command);
        prefix.push_back(hash.value());
        terms.push_back(e.term);
        const Index index = prefix.size();
        const auto [it, added] = prefix_of_.try_emplace({index, e.term}, hash.value());
        if (!added && it->second != hash.value()) {
            return Violation{ViolationKind::LogMismatch,
                             "node " + text(node) + " has a different history up to entry " +
                                 text(index) + " of term " + text(e.term)};
        }
    }
    return std::nullopt;
}

std::optional<Violation> Invariants::log_starts_after(NodeId node, Index index, Term term) {
    if (index > committed_.size() ||
        (index > 0 && committed_[static_cast<size_t>(index - 1)].term != term)) {
        return Violation{ViolationKind::CommittedChanged,
                         "node " + text(node) + " has a snapshot of entries up to " + text(index) +
                             " that were never committed"};
    }
    NodeView& view = nodes_[node];
    view.prefix.clear();
    view.terms.clear();
    for (size_t i = 0; i < index; ++i) {
        view.prefix.push_back(committed_[i].prefix);
        view.terms.push_back(committed_[i].term);
    }
    return std::nullopt;
}

std::optional<Violation> Invariants::snapshot(NodeId node, const Snapshot& snapshot) {
    TraceHash hash;
    hash.add(snapshot.data);
    const auto [it, added] = state_at_.try_emplace(snapshot.index, hash.value());
    if (added || it->second == hash.value()) return std::nullopt;
    return Violation{
        ViolationKind::StateDiverged,
        "node " + text(node) + " has a different state after entry " + text(snapshot.index)};
}

std::optional<Violation> Invariants::observe(const Raft& raft) {
    NodeView& node = nodes_[raft.id()];
    const std::string who = "node " + text(raft.id());
    const Term term = raft.term();
    if (term < node.min_term) {
        return Violation{ViolationKind::TermWentBackwards,
                         who + " went from term " + text(node.min_term) + " to " + text(term)};
    }
    const bool new_term = term > node.min_term;
    node.min_term = term;

    if (raft.commit() < node.commit) {
        return Violation{
            ViolationKind::CommitWentBackwards,
            who + " went from commit index " + text(node.commit) + " to " + text(raft.commit())};
    }
    while (node.commit < raft.commit()) {
        const auto at = static_cast<size_t>(node.commit++);
        const uint64_t prefix = node.prefix.at(at);
        if (at == committed_.size()) committed_.push_back({prefix, node.terms.at(at), term});
        if (committed_[at].prefix != prefix) {
            return Violation{ViolationKind::CommittedChanged,
                             who + " committed a different entry " + text(node.commit)};
        }
    }

    if (raft.role() != Role::Leader) return std::nullopt;
    const auto [it, first_seen] = leaders_.try_emplace(term, raft.id());
    if (it->second != raft.id()) {
        return Violation{ViolationKind::TwoLeaders, "nodes " + text(it->second) + " and " +
                                                        text(raft.id()) + " both led term " +
                                                        text(term)};
    }
    if (!first_seen && !new_term) return std::nullopt;
    // Entries may already have been committed in later terms that this leader cannot know about.
    size_t count = committed_.size();
    while (count > 0 && committed_[count - 1].seen_in >= term) --count;
    if (count > 0 &&
        (node.prefix.size() < count || node.prefix[count - 1] != committed_[count - 1].prefix)) {
        return Violation{
            ViolationKind::LeaderIncomplete,
            who + " leads term " + text(term) + " without committed entry " + text(count)};
    }
    return std::nullopt;
}

void Invariants::persisted(NodeId node, Term term) {
    Term& durable = nodes_[node].durable_term;
    durable = std::max(durable, term);
}

void Invariants::crashed(NodeId node) {
    NodeView& view = nodes_[node];
    view.min_term = view.durable_term;
    view.commit = 0;  // Raft relearns it after a restart.
}

}  // namespace faultline
