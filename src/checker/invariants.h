#pragma once
#include <map>
#include <optional>
#include <string>

#include "raft/raft.h"

// Safety invariants, checked after every simulated event.
namespace faultline {

enum class ViolationKind : uint8_t {
    TwoLeaders,
    TermWentBackwards,
    NoLeader,  // Not a safety failure: healthy nodes failed to elect a leader in time.
};

struct Violation {
    ViolationKind kind;
    std::string detail;
};

const char* name(ViolationKind kind);

class Invariants {
  public:
    // Call after every event that touched a running node.
    std::optional<Violation> observe(NodeId node, Role role, Term term);
    // The disk confirmed this term to the node.
    void persisted(NodeId node, Term term);
    // A crash may lose a term that never became durable, so only the confirmed one still binds.
    void crashed(NodeId node);

    uint64_t terms_with_leader() const { return leaders_.size(); }

  private:
    std::map<Term, NodeId> leaders_;
    std::map<NodeId, Term> min_term_;  // The lowest term each node may report from now on.
    std::map<NodeId, Term> durable_term_;
};

}  // namespace faultline
