#include "node/node.h"

#include <algorithm>
#include <utility>

namespace faultline {

static HardState recover(HardState durable) {
#ifdef FAULTLINE_BUG_FORGET_VOTE
    durable.voted_for.reset();
#endif
    return durable;
}

Node::Node(RaftConfig cfg, HardState durable, const Rng& rng, SimTime now)
    : raft_(std::move(cfg), recover(durable), rng, now) {}

std::vector<Output> Node::step(SimTime now, const Input& input) {
    std::vector<Output> out;
    if (std::holds_alternative<Tick>(input)) {
        timer_.reset();
        handle(raft_.tick(now), out);
    } else if (const auto* received = std::get_if<Receive>(&input)) {
        handle(raft_.receive(now, received->from, received->msg), out);
    } else if (const auto* done = std::get_if<DiskComplete>(&input)) {
        last_durable_ = std::max(last_durable_, done->op);
        while (!held_.empty() && held_.front().needs <= last_durable_) {
            out.emplace_back(held_.front().envelope);
            held_.pop_front();
        }
    }
    const SimTime deadline = raft_.deadline();
    if (timer_ != deadline) {
        timer_ = deadline;
        out.emplace_back(SetTimer{deadline});
    }
    return out;
}

void Node::handle(Ready ready, std::vector<Output>& out) {
    if (ready.persist) out.emplace_back(Persist{++last_issued_, *ready.persist});
    // Conservative: wait for everything issued so far, not only what this message needs.
#ifdef FAULTLINE_BUG_ACK_BEFORE_SYNC
    const DiskOpId needs = 0;
#else
    const DiskOpId needs = last_issued_;
#endif
    for (const Envelope& envelope : ready.messages) {
        if (needs <= last_durable_) {
            out.emplace_back(envelope);
        } else {
            held_.push_back({needs, envelope});
        }
    }
}

}  // namespace faultline
