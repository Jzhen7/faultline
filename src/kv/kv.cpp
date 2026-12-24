#include "kv/kv.h"

#include <utility>

#include "storage/bytes.h"

namespace faultline {

Result apply_op(const Op& op, std::optional<std::string>& value) {
    switch (op.type) {
        case OpType::Get:
            return {true, value};
        case OpType::Put:
            value = op.value;
            return {};
        case OpType::Delete: {
            const bool existed = value.has_value();
            value.reset();
            return {existed, std::nullopt};
        }
        case OpType::CompareAndSwap:
            if (value != op.expected) return {false, std::nullopt};
            value = op.value;
            return {};
    }
    return {false, std::nullopt};
}

std::optional<Result> KvStore::apply(const Request& request) {
    Session& session = sessions_[request.client];
#ifndef FAULTLINE_BUG_NO_DEDUP
    if (request.number < session.number) return std::nullopt;
    if (request.number == session.number) return session.result;
#endif
    const auto it = data_.find(request.op.key);
    std::optional<std::string> value;
    if (it != data_.end()) value = it->second;
    session = {request.number, apply_op(request.op, value)};
    if (value) {
        data_[request.op.key] = *value;
    } else if (it != data_.end()) {
        data_.erase(it);
    }
    return session.result;
}

Result KvStore::get(const std::string& key) const {
    const auto it = data_.find(key);
    if (it == data_.end()) return {true, std::nullopt};
    return {true, it->second};
}

std::string encode(const Request& request) {
    std::string out;
    put_u64(out, request.client);
    put_u64(out, request.number);
    put_u64(out, static_cast<uint64_t>(request.op.type));
    put_string(out, request.op.key);
    put_string(out, request.op.value);
    put_u64(out, request.op.expected ? 1 : 0);
    if (request.op.expected) put_string(out, *request.op.expected);
    return out;
}

std::optional<Request> decode(const std::string& bytes) {
    ByteReader in(bytes);
    Request request;
    request.client = in.u64();
    request.number = in.u64();
    const uint64_t type = in.u64();
    if (type > static_cast<uint64_t>(OpType::CompareAndSwap)) return std::nullopt;
    request.op.type = static_cast<OpType>(type);
    request.op.key = in.string();
    request.op.value = in.string();
    const uint64_t has_expected = in.u64();
    if (has_expected > 1) return std::nullopt;
    if (has_expected == 1) request.op.expected = in.string();
    if (!in.ok() || !in.at_end()) return std::nullopt;
    return request;
}

std::string KvStore::serialize() const {
    std::string out;
    put_u64(out, data_.size());
    for (const auto& [key, value] : data_) {
        put_string(out, key);
        put_string(out, value);
    }
#ifdef FAULTLINE_BUG_SNAPSHOT_NO_SESSIONS
    put_u64(out, 0);
#else
    put_u64(out, sessions_.size());
    for (const auto& [client, session] : sessions_) {
        put_u64(out, client);
        put_u64(out, session.number);
        put_u64(out, session.result.ok ? 1 : 0);
    }
#endif
    return out;
}

std::optional<KvStore> KvStore::deserialize(const std::string& bytes) {
    ByteReader in(bytes);
    KvStore kv;
    for (uint64_t left = in.u64(); left > 0 && in.ok(); --left) {
        std::string key = in.string();
        kv.data_[std::move(key)] = in.string();
    }
    for (uint64_t left = in.u64(); left > 0 && in.ok(); --left) {
        Session& session = kv.sessions_[in.u64()];
        session.number = in.u64();
        // Only writes go through sessions, and their results carry no value.
        session.result.ok = in.u64() != 0;
    }
    if (!in.ok() || !in.at_end()) return std::nullopt;
    return kv;
}

}  // namespace faultline
