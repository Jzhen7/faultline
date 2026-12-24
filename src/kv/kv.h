#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>

// The key-value state machine and client sessions.
namespace faultline {

using ClientId = uint64_t;

enum class OpType : uint8_t { Get, Put, Delete, CompareAndSwap };

struct Op {
    OpType type = OpType::Get;
    std::string key;
    std::string value;                    // Put, CompareAndSwap: the new value.
    std::optional<std::string> expected;  // CompareAndSwap. Empty means "the key is absent".
    bool operator==(const Op&) const = default;
};

struct Result {
    bool ok = true;                    // Delete: the key existed. CompareAndSwap: it swapped.
    std::optional<std::string> value;  // Get
    bool operator==(const Result&) const = default;
};

// Each client numbers its requests from 1 and has one in flight at a time.
struct Request {
    ClientId client = 0;
    uint64_t number = 0;
    Op op;
    bool operator==(const Request&) const = default;
};

// What an operation does to one key. The linearizability checker uses the same definition.
Result apply_op(const Op& op, std::optional<std::string>& value);

class KvStore {
  public:
    // Applies a write exactly once. A repeat returns the first result again. Returns nothing for
    // a request older than the client's latest: its client has moved on.
    std::optional<Result> apply(const Request& request);
    Result get(const std::string& key) const;

    // The whole state, including client sessions: without them a retry could apply twice.
    std::string serialize() const;
    static std::optional<KvStore> deserialize(const std::string& bytes);

  private:
    struct Session {
        uint64_t number = 0;
        Result result;
    };
    std::map<std::string, std::string> data_;
    std::map<ClientId, Session> sessions_;
};

std::string encode(const Request& request);
std::optional<Request> decode(const std::string& bytes);

}  // namespace faultline
