#include "checker/invariants.h"

#include <algorithm>

namespace faultline {

const char* name(ViolationKind kind) {
    switch (kind) {
        case ViolationKind::TwoLeaders:
            return "two-leaders";
        case ViolationKind::TermWentBackwards:
            return "term-went-backwards";
        case ViolationKind::NoLeader:
            return "no-leader";
    }
    return "unknown";
}

std::optional<Violation> Invariants::observe(NodeId node, Role role, Term term) {
    Term& min = min_term_[node];
    if (term < min) {
        return Violation{ViolationKind::TermWentBackwards,
                         "node " + std::to_string(node) + " went from term " + std::to_string(min) +
                             " to " + std::to_string(term)};
    }
    min = term;
    if (role != Role::Leader) return std::nullopt;
    const NodeId first = leaders_.try_emplace(term, node).first->second;
    if (first == node) return std::nullopt;
    return Violation{ViolationKind::TwoLeaders, "nodes " + std::to_string(first) + " and " +
                                                    std::to_string(node) + " both led term " +
                                                    std::to_string(term)};
}

void Invariants::persisted(NodeId node, Term term) {
    Term& durable = durable_term_[node];
    durable = std::max(durable, term);
}

void Invariants::crashed(NodeId node) { min_term_[node] = durable_term_[node]; }

}  // namespace faultline
