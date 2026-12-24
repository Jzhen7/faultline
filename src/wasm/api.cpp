// The browser's view of the simulator: a handful of C functions that take numbers and return JSON.
#include <emscripten.h>

#include <memory>
#include <sstream>

#include "sim/sim.h"

using namespace faultline;

namespace {

std::unique_ptr<Simulation> sim;
std::string reply;  // Keeps the last returned string alive until the next call.

const char* role_name(const Raft* raft) {
    if (raft == nullptr) return "down";
    switch (raft->role()) {
        case Role::Leader:
            return "leader";
        case Role::Candidate:
        case Role::PreCandidate:
            return "candidate";
        case Role::Follower:
            break;
    }
    return "follower";
}

const char* kind_name(MsgType type) {
    switch (type) {
        case MsgType::Append:
        case MsgType::AppendReply:
        case MsgType::InstallSnapshot:
            return "heartbeat";
        default:
            return "vote";
    }
}

const char* answer(const std::ostringstream& out) {
    reply = out.str();
    return reply.c_str();
}

}  // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE void fl_start(uint32_t seed, uint32_t nodes) {
    RunSpec spec;
    spec.seed = seed;
    spec.config.nodes = nodes == 3 ? 3 : 5;
    spec.config.duration = 3'600'000'000;
    sim = std::make_unique<Simulation>(spec);
}

EMSCRIPTEN_KEEPALIVE void fl_advance(uint32_t microseconds) {
    if (sim) sim->advance_to(sim->now() + microseconds);
}

EMSCRIPTEN_KEEPALIVE int fl_set_running(uint32_t node, int running) {
    return sim && sim->inject({0, running != 0 ? FaultKind::Restart : FaultKind::Crash, node}) ? 1
                                                                                               : 0;
}

EMSCRIPTEN_KEEPALIVE const char* fl_state() {
    std::ostringstream out;
    if (!sim) return "null";
    out << "{\"now\":" << sim->now() << ",\"nodes\":[";
    for (NodeId id = 0; id < sim->spec().config.nodes; ++id) {
        const Raft* raft = sim->raft(id);
        out << (id == 0 ? "" : ",") << "{\"role\":\"" << role_name(raft)
            << "\",\"term\":" << (raft != nullptr ? raft->term() : 0) << ",\"leader\":";
        if (raft != nullptr && raft->leader()) {
            out << *raft->leader();
        } else {
            out << "null";
        }
        out << "}";
    }
    out << "],\"messages\":[";
    bool first = true;
    for (const Simulation::InFlight& m : sim->in_flight()) {
        out << (first ? "" : ",") << "{\"from\":" << m.from << ",\"to\":" << m.to << ",\"kind\":\""
            << kind_name(m.msg->type) << "\",\"sent\":" << m.sent << ",\"arrives\":" << m.arrives
            << "}";
        first = false;
    }
    out << "],\"violation\":" << (sim->result().violation ? "true" : "false") << "}";
    return answer(out);
}

// The same output as `faultline-sim hashes`, to compare the two builds.
EMSCRIPTEN_KEEPALIVE const char* fl_hashes(uint32_t runs) {
    std::ostringstream out;
    for (uint32_t seed = 0; seed < runs; ++seed) out << hash_line(seed) << "\n";
    return answer(out);
}

}  // extern "C"
