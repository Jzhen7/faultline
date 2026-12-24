#include "check.h"
#include "node/node.h"

using namespace faultline;

namespace {

// A node with its disk, which completes operations when told to.
struct Fixture {
    MemDisk disk;
    std::optional<DiskOp> writing;
    std::optional<Node> node;

    explicit Fixture(uint32_t snapshot_every = 0) {
        disk.apply(format_disk());
        restart(snapshot_every);
    }
    void restart(uint32_t snapshot_every = 0) {
        writing.reset();
        NodeConfig cfg;
        cfg.raft.members = {0, 1, 2};
        cfg.snapshot_every = snapshot_every;
        node.emplace(cfg, recover(disk), Rng(1), 0);
        collect(node->start());
    }
    std::vector<Envelope> collect(const std::vector<Output>& out) {
        std::vector<Envelope> sent;
        for (const Output& o : out) {
            if (const auto* e = std::get_if<Envelope>(&o)) sent.push_back(*e);
            if (const auto* op = std::get_if<DiskOp>(&o)) {
                CHECK(!writing);
                writing = *op;
            }
        }
        return sent;
    }
    std::vector<Envelope> receive(NodeId from, const Message& msg) {
        return collect(node->step(1, Receive{from, msg}));
    }
    std::vector<Envelope> finish_one_operation() {
        CHECK(writing);
        disk.apply(*writing);
        writing.reset();
        return collect(node->step(1, DiskComplete{}));
    }
    std::vector<Envelope> finish_all_operations() {
        std::vector<Envelope> sent;
        while (writing) {
            for (Envelope& e : finish_one_operation()) sent.push_back(std::move(e));
        }
        return sent;
    }
};

Message append(Term term, Index after, Term after_term, std::vector<Entry> entries, Index commit) {
    Message m{MsgType::Append, term};
    m.index = after;
    m.log_term = after_term;
    m.entries = std::move(entries);
    m.commit = commit;
    return m;
}

void votes_wait_for_both_superblocks() {
    Fixture f;
    CHECK(f.receive(1, {MsgType::Vote, 1}).empty());
    CHECK(f.receive(2, {MsgType::Vote, 2}).empty());  // Joins the next batch.
    CHECK(f.finish_one_operation().empty());          // Superblock A.
    const auto first = f.finish_one_operation();      // Superblock B.
    CHECK(first.size() == 1 && first[0].to == 1);
    const auto second = f.finish_all_operations();
    CHECK(second.size() == 1 && second[0].to == 2);
    CHECK((recover(f.disk).hard == HardState{2, 2}));
}

void heartbeats_do_not_wait_for_unrelated_entries() {
    Fixture f;
    f.receive(1, append(1, 0, 0, {{1, ""}}, 0));
    CHECK(f.finish_all_operations().size() == 1);
    CHECK(f.receive(1, append(1, 1, 1, {{1, ""}}, 0)).empty());  // Promises entry 2.
    CHECK(f.receive(1, append(1, 0, 0, {}, 0)).size() == 1);     // Promises nothing new.
    CHECK(f.finish_all_operations().size() == 1);
}

void state_and_sessions_survive_snapshots() {
    const Request add{7, 1, {OpType::CompareAndSwap, "k", "v", {}}};
    Fixture f(2);
    f.receive(1, append(1, 0, 0, {{1, ""}, {1, encode(add)}}, 2));
    f.finish_all_operations();
    CHECK(f.node->raft().snapshot().index == 2);
    f.restart(2);
    CHECK(f.node->kv().get("k").value == "v" && f.node->raft().commit() == 2);

    // A follower that has nothing gets the same state from the leader's snapshot.
    Message m{MsgType::InstallSnapshot, 1};
    m.index = 2;
    m.log_term = 1;
    m.data = f.node->kv().serialize();
    Fixture g;
    CHECK(g.receive(1, m).empty());
    const auto sent = g.finish_all_operations();
    CHECK(sent.size() == 1 && sent[0].msg.granted && sent[0].msg.index == 2);
    g.restart();
    CHECK(g.node->kv().serialize() == f.node->kv().serialize());

    std::optional<KvStore> kv = KvStore::deserialize(m.data);
    CHECK(kv && kv->apply(add)->ok);  // A retry gets its first answer, and is not applied again.
    CHECK(!KvStore::deserialize(m.data.substr(1)));
}

}  // namespace

int main() {
    votes_wait_for_both_superblocks();
    heartbeats_do_not_wait_for_unrelated_entries();
    state_and_sessions_survive_snapshots();
}
