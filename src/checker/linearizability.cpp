#include "checker/linearizability.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <tuple>

namespace faultline {

namespace {

// The search of Wing and Gong, with Lowe's memory of visited states, as in Porcupine. A state is
// the set of operations that have taken effect, plus the value they left behind.
class KeySearch {
  public:
    KeySearch(std::vector<const Operation*> ops, uint64_t budget)
        : ops_(std::move(ops)), done_(ops_.size(), false), budget_(budget) {
        for (const Operation* op : ops_) unfinished_ += op->finished ? 1 : 0;
    }

    Verdict run() {
        std::vector<Frame> stack;
        stack.push_back({0, value_});
        while (unfinished_ > 0) {
            if (budget_-- == 0) return Verdict::Inconclusive;
            Frame& top = stack.back();
            const std::optional<size_t> next = candidate(top.next);
            if (next) {
                top.next = *next + 1;
                std::optional<std::string> value = value_;
                const Operation& op = *ops_[*next];
                const Result result = apply_op(op.op, value);
                if (op.finished && result != op.result) continue;
                mark(*next, true);
                if (!visited_.insert(state(value)).second) {
                    mark(*next, false);
                    continue;
                }
                stack.push_back({0, value_, *next});
                value_ = std::move(value);
            } else {
                if (stack.size() == 1) return Verdict::NotLinearizable;
                value_ = std::move(top.value_before);
                mark(top.applied, false);
                stack.pop_back();
            }
        }
        return Verdict::Linearizable;
    }

  private:
    struct Frame {
        size_t next;  // The next operation to try from this state.
        std::optional<std::string> value_before;
        size_t applied = 0;
    };

    // The first operation from `from` on that may take effect next: it is still open, and it
    // started before every other open operation finished.
    std::optional<size_t> candidate(size_t from) const {
        uint64_t limit = std::numeric_limits<uint64_t>::max();
        for (size_t i = first_open_; i < ops_.size() && ops_[i]->started < limit; ++i) {
            const std::optional<uint64_t>& finished = ops_[i]->finished;
            if (!done_[i] && finished) limit = std::min(limit, *finished);
        }
        for (size_t i = std::max(from, first_open_); i < ops_.size(); ++i) {
            if (ops_[i]->started > limit) break;
            if (!done_[i]) return i;
        }
        return std::nullopt;
    }

    void mark(size_t i, bool done) {
        done_[i] = done;
        if (ops_[i]->finished) unfinished_ = done ? unfinished_ - 1 : unfinished_ + 1;
        if (done) {
            while (first_open_ < done_.size() && done_[first_open_]) ++first_open_;
        } else {
            first_open_ = std::min(first_open_, i);
        }
    }

    using State = std::tuple<size_t, std::vector<bool>, std::optional<std::string>>;
    State state(const std::optional<std::string>& value) const {
        auto begin = done_.begin() + static_cast<std::ptrdiff_t>(first_open_);
        auto end = done_.end();
        while (end != begin && !*(end - 1)) --end;
        return {first_open_, std::vector<bool>(begin, end), value};
    }

    std::vector<const Operation*> ops_;  // By start.
    std::vector<bool> done_;
    size_t first_open_ = 0;
    size_t unfinished_ = 0;  // Finished operations not yet placed. The rest may never happen.
    std::optional<std::string> value_;
    std::set<State> visited_;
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
