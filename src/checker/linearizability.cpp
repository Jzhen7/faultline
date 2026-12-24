#include "checker/linearizability.h"

#include <algorithm>
#include <limits>
#include <map>
#include <tuple>

namespace faultline {

namespace {

// The search of Wing and Gong, with Lowe's memory of visited states, as in Porcupine. A state is
// the set of operations that have taken effect, plus the value they left behind.
//
// Operations with unknown outcomes are kept apart, because they never have to happen. Two states
// that differ only in those are comparable: whatever can follow the one that used more of them can
// also follow the one that used fewer. So a state is skipped if a visited one used a subset.
//
// For the same reason, an unknown write that is overwritten before anything depends on it is never
// tried: leaving it out gives the same result.
class KeySearch {
  public:
    KeySearch(const std::vector<const Operation*>& ops, uint64_t budget) : budget_(budget) {
        for (const Operation* op : ops) (op->finished ? known_ : unknown_).push_back(op);
        known_done_.resize(known_.size(), false);
        unknown_done_.resize(unknown_.size(), false);
    }

    Verdict run() {
        std::vector<Frame> stack;
        stack.push_back({0, value_});
        while (first_open_ < known_.size()) {
            if (budget_-- == 0) return Verdict::Inconclusive;
            Frame& top = stack.back();
            const std::optional<size_t> next = candidate(top.next);
            if (!next) {
                if (stack.size() == 1) return Verdict::NotLinearizable;
                value_ = std::move(top.value_before);
                mark(top.applied, false);
                stack.pop_back();
                continue;
            }
            top.next = *next + 1;
            const Operation& op = operation(*next);
            const bool after_unknown = stack.size() > 1 && top.applied >= known_.size();
            if (after_unknown && ignores_value(op)) continue;
            std::optional<std::string> value = value_;
            const Result result = apply_op(op.op, value);
            if (op.finished ? result != op.result : value == value_) continue;
            mark(*next, true);
            if (!remember(value)) {
                mark(*next, false);
                continue;
            }
            stack.push_back({0, value_, *next});
            value_ = std::move(value);
        }
        return Verdict::Linearizable;
    }

  private:
    struct Frame {
        size_t next;  // The next operation to try from this state.
        std::optional<std::string> value_before;
        size_t applied = 0;
    };

    // True if neither the effect nor the answer depends on the value before.
    static bool ignores_value(const Operation& op) {
        return op.op.type == OpType::Put || (op.op.type == OpType::Delete && !op.finished);
    }

    // Operations are numbered with the known ones first, so those are tried first.
    const Operation& operation(size_t i) const {
        return i < known_.size() ? *known_[i] : *unknown_[i - known_.size()];
    }

    // The first operation from `from` on that may take effect next: it is still open, and it
    // started before every other open operation finished.
    std::optional<size_t> candidate(size_t from) const {
        uint64_t limit = std::numeric_limits<uint64_t>::max();
        for (size_t i = first_open_; i < known_.size() && known_[i]->started < limit; ++i) {
            const std::optional<uint64_t>& finished = known_[i]->finished;
            if (!known_done_[i] && finished) limit = std::min(limit, *finished);
        }
        for (size_t i = std::max(from, first_open_); i < known_.size(); ++i) {
            if (known_[i]->started > limit) break;
            if (!known_done_[i]) return i;
        }
        for (size_t i = std::max(from, known_.size()) - known_.size(); i < unknown_.size(); ++i) {
            if (unknown_[i]->started > limit) break;
            if (!unknown_done_[i]) return known_.size() + i;
        }
        return std::nullopt;
    }

    void mark(size_t i, bool done) {
        if (i >= known_.size()) {
            unknown_done_[i - known_.size()] = done;
            return;
        }
        known_done_[i] = done;
        if (!done) first_open_ = std::min(first_open_, i);
        while (first_open_ < known_.size() && known_done_[first_open_]) ++first_open_;
    }

    // Returns false if this state need not be explored.
    bool remember(const std::optional<std::string>& value) {
        auto begin = known_done_.begin() + static_cast<std::ptrdiff_t>(first_open_);
        auto end = known_done_.end();
        while (end != begin && !*(end - 1)) --end;
        std::vector<std::vector<bool>>& used =
            visited_[{first_open_, std::vector<bool>(begin, end), value}];
        for (const std::vector<bool>& fewer : used) {
            bool subset = true;
            for (size_t i = 0; subset && i < fewer.size(); ++i) {
                subset = !fewer[i] || unknown_done_[i];
            }
            if (subset) return false;
        }
        used.push_back(unknown_done_);
        return true;
    }

    std::vector<const Operation*> known_;    // By start. All must take effect.
    std::vector<const Operation*> unknown_;  // By start. Each may.
    std::vector<bool> known_done_;
    std::vector<bool> unknown_done_;
    size_t first_open_ = 0;  // The first known operation that has not taken effect.
    std::optional<std::string> value_;
    using State = std::tuple<size_t, std::vector<bool>, std::optional<std::string>>;
    std::map<State, std::vector<std::vector<bool>>> visited_;
    uint64_t budget_;
};

}  // namespace

LinearizabilityResult check_linearizable(const std::vector<Operation>& history, uint64_t budget) {
    std::map<std::string, std::vector<const Operation*>> by_key;
    for (const Operation& op : history) {
        // A read with an unknown outcome says nothing.
        if (op.op.type != OpType::Get || op.finished) by_key[op.op.key].push_back(&op);
    }
    LinearizabilityResult worst;
    for (auto& [key, ops] : by_key) {
        std::stable_sort(ops.begin(), ops.end(), [](const Operation* a, const Operation* b) {
            return a->started < b->started;
        });
        const Verdict verdict = KeySearch(ops, budget).run();
        if (verdict == Verdict::NotLinearizable) return {verdict, key};
        if (verdict == Verdict::Inconclusive && worst.verdict == Verdict::Linearizable) {
            worst = {verdict, key};
        }
    }
    return worst;
}

}  // namespace faultline
