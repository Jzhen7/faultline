#include "check.h"
#include "checker/invariants.h"
#include "checker/linearizability.h"

using namespace faultline;

namespace {

using MaybeValue = std::optional<std::string>;

Raft node(NodeId id, Term term, std::vector<Entry> log = {}) {
    RaftConfig cfg;
    cfg.id = id;
    cfg.members = {0, 1, 2};
    return Raft(cfg, {term, std::nullopt}, std::move(log), Rng(1), 0);
}

Raft leader(NodeId id, Term term, std::vector<Entry> log = {}) {
    Raft r = node(id, term - 1, std::move(log));
    const SimTime now = r.deadline();
    const NodeId other = id == 0 ? 1 : 0;
    r.tick(now);
    r.receive(now, other, {MsgType::PreVoteReply, term, true});
    r.receive(now, other, {MsgType::VoteReply, term, true});
    CHECK(r.role() == Role::Leader && r.term() == term);
    return r;
}

Raft committed(NodeId id, Term term, const std::vector<Entry>& log) {
    Raft r = node(id, term, log);
    Message m{MsgType::Append, term};
    m.index = log.size();
    m.log_term = log.back().term;
    m.commit = log.size();
    r.receive(1, id == 0 ? 1 : 0, m);
    CHECK(r.commit() == log.size());
    return r;
}

bool is(const std::optional<Violation>& v, ViolationKind kind) { return v && v->kind == kind; }

void term_rules() {
    Invariants two;  // Caught even if the two never overlap in time.
    CHECK(!two.log_changed(0, 1, {{3, ""}}) && !two.observe(leader(0, 3)));
    CHECK(!two.observe(node(0, 4)));
    CHECK(is(two.observe(leader(1, 3)), ViolationKind::TwoLeaders));

    Invariants terms;  // A crash may lose only an unconfirmed term.
    terms.persisted(0, 2);
    CHECK(!terms.observe(node(0, 3)));
    CHECK(is(terms.observe(node(0, 2)), ViolationKind::TermWentBackwards));
    terms.crashed(0);
    CHECK(!terms.observe(node(0, 2)));
    terms.crashed(0);
    CHECK(is(terms.observe(node(0, 1)), ViolationKind::TermWentBackwards));
}

void log_rules() {
    const std::vector<Entry> a = {{1, "a"}, {2, "x"}};
    const std::vector<Entry> b = {{1, "b"}, {2, "x"}};
    Invariants match;
    CHECK(!match.log_changed(0, 1, a) && !match.log_changed(1, 1, a));
    CHECK(is(match.log_changed(2, 1, b), ViolationKind::LogMismatch));

    const std::vector<Entry> c = {{1, "a"}, {3, "y"}};
    Invariants changed;
    CHECK(!changed.log_changed(0, 1, a) && !changed.log_changed(1, 1, c));
    CHECK(!changed.observe(committed(0, 3, a)));
    CHECK(is(changed.observe(committed(1, 3, c)), ViolationKind::CommittedChanged));

    Invariants incomplete;
    CHECK(!incomplete.log_changed(0, 1, a) && !incomplete.observe(committed(0, 2, a)));
    CHECK(!incomplete.log_changed(1, 1, {{1, "a"}}));
    CHECK(is(incomplete.observe(leader(1, 3, {{1, "a"}})), ViolationKind::LeaderIncomplete));
}

Operation done(uint64_t from, uint64_t to, Op op, Result result) {
    return {1, std::move(op), from, to, std::move(result)};
}
Operation unknown(uint64_t from, Op op) { return {1, std::move(op), from, std::nullopt, {}}; }
Op put(const char* v) { return {OpType::Put, "k", v, {}}; }
Op swap(const char* from, const char* to) { return {OpType::CompareAndSwap, "k", to, from}; }
Operation get(uint64_t from, uint64_t to, MaybeValue v) {
    return done(from, to, {OpType::Get, "k", "", {}}, {true, std::move(v)});
}

void linearizability() {
    const auto check = [](const std::vector<Operation>& h, uint64_t budget = 100'000) {
        return check_linearizable(h, budget).verdict;
    };
    using enum Verdict;
    CHECK(check({}) == Linearizable);
    CHECK(check({done(1, 2, put("a"), {}), get(3, 4, "a")}) == Linearizable);
    CHECK(check({done(1, 2, put("a"), {}), get(3, 4, {})}) == NotLinearizable);  // Lost write.
    // While a write is in flight, a read may see either value, but never go back.
    CHECK(check({done(1, 9, put("a"), {}), get(2, 3, {}), get(4, 5, "a")}) == Linearizable);
    CHECK(check({done(1, 9, put("a"), {}), get(2, 3, "a"), get(4, 5, {})}) == NotLinearizable);
    // An unknown write may happen late, or never, but not before it started.
    CHECK(check({unknown(1, put("a")), get(2, 3, {}), get(4, 5, "a")}) == Linearizable);
    CHECK(check({unknown(1, put("a")), get(2, 3, {})}) == Linearizable);
    CHECK(check({get(1, 2, "a"), unknown(3, put("a"))}) == NotLinearizable);
    // Applied twice: "a" cannot come back by itself.
    CHECK(check({done(1, 2, put("a"), {}), done(3, 4, put("b"), {}), get(5, 6, "b"),
                 get(7, 8, "a")}) == NotLinearizable);
    // Only one of two swaps from the same value can win.
    CHECK(check({done(1, 2, put("a"), {}), done(3, 9, swap("a", "b"), {}),
                 done(4, 8, swap("a", "c"), {})}) == NotLinearizable);
    CHECK(check({done(1, 2, put("a"), {}), done(3, 9, swap("a", "b"), {}),
                 done(4, 8, swap("a", "c"), {false, {}})}) == Linearizable);
    CHECK(check({done(1, 2, put("a"), {}), get(3, 4, "a")}, 1) == Inconclusive);
    // Keys are independent.
    Operation other = get(3, 4, {});
    other.op.key = "z";
    CHECK(check({done(1, 2, put("a"), {}), other}) == Linearizable);
}

// Tries every order, with no cleverness at all.
bool brute_force(const std::vector<Operation>& h, std::vector<bool>& used,
                 const MaybeValue& value) {
    bool all_known_used = true;
    for (size_t i = 0; i < h.size(); ++i) all_known_used &= used[i] || !h[i].finished;
    if (all_known_used) return true;
    for (size_t i = 0; i < h.size(); ++i) {
        if (used[i]) continue;
        bool allowed = true;
        for (size_t j = 0; j < h.size(); ++j) {
            if (!used[j] && h[j].finished && *h[j].finished < h[i].started) allowed = false;
        }
        MaybeValue next = value;
        const Result result = apply_op(h[i].op, next);
        if (!allowed || (h[i].finished && result != h[i].result)) continue;
        used[i] = true;
        const bool works = brute_force(h, used, next);
        used[i] = false;
        if (works) return true;
    }
    return false;
}

void agrees_with_brute_force() {
    Rng rng(5);
    int good = 0;
    int bad = 0;
    for (int round = 0; round < 20'000; ++round) {
        std::vector<Operation> h;
        std::set<uint64_t> moments;
        const uint64_t count = rng.range(1, 6);
        while (moments.size() < 2 * count) moments.insert(rng.range(1, 1'000));
        std::vector<uint64_t> at(moments.begin(), moments.end());
        for (size_t i = at.size() - 1; i > 0; --i) {
            std::swap(at[i], at[static_cast<size_t>(rng.range(0, i))]);
        }
        for (size_t i = 0; i < count; ++i) {
            const auto value = [&] { return std::string(1, "ab"[rng.range(0, 1)]); };
            Operation o;
            o.op.key = "k";
            o.op.type = static_cast<OpType>(rng.range(0, 3));
            if (o.op.type == OpType::Put || o.op.type == OpType::CompareAndSwap) {
                o.op.value = value();
            }
            if (o.op.type == OpType::CompareAndSwap && rng.chance(700'000)) o.op.expected = value();
            o.started = std::min(at[2 * i], at[2 * i + 1]);
            if (rng.chance(700'000)) {
                o.finished = std::max(at[2 * i], at[2 * i + 1]);
                if (o.op.type == OpType::Get && rng.chance(700'000)) o.result.value = value();
                if (o.op.type == OpType::Delete || o.op.type == OpType::CompareAndSwap) {
                    o.result.ok = rng.chance(500'000);
                }
            }
            h.push_back(o);
        }
        std::vector<bool> used(h.size(), false);
        const bool expected = brute_force(h, used, {});
        CHECK(check_linearizable(h, 1'000'000).verdict ==
              (expected ? Verdict::Linearizable : Verdict::NotLinearizable));
        ++(expected ? good : bad);
    }
    CHECK(good > 2'000 && bad > 2'000);
}

}  // namespace

int main() {
    agrees_with_brute_force();
    term_rules();
    log_rules();
    linearizability();
}
