#include "check.h"
#include "kv/kv.h"

using namespace faultline;

int main() {
    KvStore kv;
    const Request put{1, 1, {OpType::Put, "k", "a", {}}};
    CHECK(kv.apply(put)->ok && kv.get("k").value == "a");
    CHECK(kv.apply({2, 1, {OpType::Put, "k", "b", {}}})->ok);
    CHECK(kv.apply(put)->ok && kv.get("k").value == "b");  // A retry is not applied again.

    const Request swap{1, 2, {OpType::CompareAndSwap, "k", "c", "b"}};
    CHECK(kv.apply(swap)->ok && kv.apply(swap)->ok && kv.get("k").value == "c");
    CHECK(!kv.apply({1, 3, {OpType::CompareAndSwap, "k", "d", "b"}})->ok);
    CHECK(!kv.apply({1, 3, {OpType::CompareAndSwap, "k", "d", "c"}})->ok);  // Same number.
    CHECK(!kv.apply(put));                                                  // Long gone.
    CHECK(kv.apply({1, 4, {OpType::Delete, "k", "", {}}})->ok && !kv.get("k").value);
    CHECK(!kv.apply({1, 5, {OpType::Delete, "k", "", {}}})->ok);
    CHECK(kv.apply({1, 6, {OpType::CompareAndSwap, "k", "e", {}}})->ok);

    for (const Request& r : {put, swap, Request{1, 6, {OpType::CompareAndSwap, "k", "e", {}}}}) {
        const std::string bytes = encode(r);
        CHECK(decode(bytes) == r);
        for (size_t n = 0; n < bytes.size(); ++n) CHECK(!decode(bytes.substr(0, n)));
        CHECK(!decode(bytes + "x"));
    }
}
