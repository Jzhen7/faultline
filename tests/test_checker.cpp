#include "check.h"
#include "checker/invariants.h"

using namespace faultline;

int main() {
    {  // Two leaders are caught even if they never overlap in time.
        Invariants inv;
        CHECK(!inv.observe(0, Role::Leader, 3));
        CHECK(!inv.observe(0, Role::Follower, 4));
        const auto broken = inv.observe(1, Role::Leader, 3);
        CHECK(broken && broken->kind == ViolationKind::TwoLeaders);
    }
    {  // A crash may lose only an unconfirmed term.
        Invariants inv;
        inv.persisted(0, 2);
        CHECK(!inv.observe(0, Role::Follower, 3));
        CHECK(inv.observe(0, Role::Follower, 2));
        inv.crashed(0);
        CHECK(!inv.observe(0, Role::Follower, 2));
        inv.crashed(0);
        const auto broken = inv.observe(0, Role::Follower, 1);
        CHECK(broken && broken->kind == ViolationKind::TermWentBackwards);
    }
}
