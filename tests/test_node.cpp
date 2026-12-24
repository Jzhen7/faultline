#include "check.h"
#include "node/node.h"

using namespace faultline;

namespace {

Node make() {
    RaftConfig cfg;
    cfg.members = {0, 1, 2};
    return Node(cfg, {}, Rng(1), 0);
}

std::vector<NodeId> sent_to(const std::vector<Output>& out) {
    std::vector<NodeId> to;
    for (const Output& o : out) {
        if (const auto* e = std::get_if<Envelope>(&o)) to.push_back(e->to);
    }
    return to;
}

// Messages wait for the disk, and one write completing does not release messages that need a
// later one.
void replies_wait_for_their_own_write() {
    Node n = make();
    const auto first = n.step(1, Receive{1, {MsgType::Vote, 1}});
    CHECK(sent_to(first).empty());
    const auto* write = std::get_if<Persist>(first.data());
    CHECK(write != nullptr && write->op == 1 && (write->write.hard == HardState{1, 1}));
    CHECK(sent_to(n.step(2, Receive{2, {MsgType::Vote, 2}})).empty());
    // The second change waited for the first write, and now gets its own.
    const auto second = n.step(3, DiskComplete{1});
    CHECK(sent_to(second) == std::vector<NodeId>{1});
    CHECK(std::get_if<Persist>(&second.at(1)) != nullptr);
    CHECK(sent_to(n.step(4, DiskComplete{2})) == std::vector<NodeId>{2});
}

}  // namespace

int main() { replies_wait_for_their_own_write(); }
