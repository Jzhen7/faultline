#pragma once
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "raft/raft.h"

// Safety invariants, checked after every simulated event.
//
// Each log position gets a hash that covers everything up to it. Comparing two such hashes
// compares whole prefixes, so the checks are complete and still cheap enough to run every time.
namespace faultline {

enum class ViolationKind : uint8_t {
    TwoLeaders,
    TermWentBackwards,
    CommitWentBackwards,
    LogMismatch,       // Two logs share an entry but differ before it.
    CommittedChanged,  // Two nodes committed different entries at the same index.
    StateDiverged,     // Two nodes applied the same entries and got different states.
    LeaderIncomplete,  // A leader lacks an entry committed in an earlier term.
    NotLinearizable,
    NoProgress,  // Not a safety failure: a healthy cluster did not get going again in time.
};

struct Violation {
    ViolationKind kind;
    std::string detail;
};

const char* name(ViolationKind kind);

class Invariants {
  public:
    // The node replaced its log from `first` on, in memory.
    std::optional<Violation> log_changed(NodeId node, Index first,
                                         const std::vector<Entry>& entries);
    // The node's log now starts after a snapshot that covers everything up to `index`.
    std::optional<Violation> log_starts_after(NodeId node, Index index, Term term);
    // The node holds a snapshot of the state after `index`.
    std::optional<Violation> snapshot(NodeId node, const Snapshot& snapshot);
    // Call after every event that touched a running node.
    std::optional<Violation> observe(const Raft& raft);
    // The disk confirmed this term to the node.
    void persisted(NodeId node, Term term);
    // A crash may lose a term that never became durable, so only the confirmed one still binds.
    void crashed(NodeId node);

    uint64_t terms_with_leader() const { return leaders_.size(); }
    uint64_t committed() const { return committed_.size(); }

  private:
    struct NodeView {
        Term min_term = 0;  // The lowest term the node may report from now on.
        Term durable_term = 0;
        Index commit = 0;
        std::vector<Term> terms;       // Term of each log position.
        std::vector<uint64_t> prefix;  // Prefix hash of each log position.
    };
    struct Committed {
        uint64_t prefix = 0;
        Term term = 0;
        Term seen_in = 0;  // The entry was committed in this term or an earlier one.
    };
    std::map<NodeId, NodeView> nodes_;
    std::map<Term, NodeId> leaders_;
    std::map<std::pair<Index, Term>, uint64_t> prefix_of_;
    std::vector<Committed> committed_;
    std::map<Index, uint64_t> state_at_;  // Hashes of snapshots.
};

}  // namespace faultline
