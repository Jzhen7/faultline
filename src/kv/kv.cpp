#include "kv/kv.h"

#include <utility>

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

namespace {

void put_u64(std::string& out, uint64_t v) {
    for (uint32_t i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

void put_string(std::string& out, const std::string& s) {
    put_u64(out, s.size());
    out += s;
}

struct Reader {
    const std::string& bytes;
    size_t at = 0;
    bool ok = true;

    uint64_t u64() {
        if (bytes.size() - at < 8) {
            ok = false;
            return 0;
        }
        uint64_t v = 0;
        for (uint32_t i = 0; i < 8; ++i) {
            v |= static_cast<uint64_t>(static_cast<uint8_t>(bytes[at++])) << (8 * i);
        }
        return v;
    }
    std::string string() {
        const uint64_t size = u64();
        if (!ok || size > bytes.size() - at) {
            ok = false;
            return "";
        }
        std::string s = bytes.substr(at, static_cast<size_t>(size));
        at += static_cast<size_t>(size);
        return s;
    }
};

}  // namespace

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
    Reader in{bytes};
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
    if (!in.ok || in.at != bytes.size()) return std::nullopt;
    return request;
}

}  // namespace faultline
