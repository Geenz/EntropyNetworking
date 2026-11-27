/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "../Core/ErrorCodes.h"

#include <capnp/any.h>
#include <capnp/message.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace EntropyEngine::Networking {

enum class SessionProtocolKind : uint8_t {
    Hello,
    Reply,
    Heartbeat,
    HeartbeatResponse,
    StateSnapshot,
    StateStream
};

struct SessionStateView {
    uint64_t operationId = 0;
    uint64_t generation = 0;
    uint64_t revision = 0;
    uint64_t requestId = 0;
    std::string_view resource;
    std::string_view audience;
    std::span<const uint8_t> payload;
    uint16_t kind = 0;
    bool removed = false;
};

struct SessionProtocolFrame {
    SessionProtocolKind kind = SessionProtocolKind::Hello;
    capnp::AnyStruct::Reader body;
    SessionStateView state;
};

class SessionProtocolCodec {
public:
    using Writer = std::function<void(capnp::AnyStruct::Builder)>;

    virtual ~SessionProtocolCodec() = default;

    /// An unrecognized envelope returns nullopt. An invalid session envelope returns an error.
    /// A decoded body borrows its storage from reader.
    virtual Result<std::optional<SessionProtocolFrame>> decode(capnp::MessageReader& reader) const = 0;
    virtual Result<std::vector<uint8_t>> encode(SessionProtocolKind kind, const Writer& write) const = 0;
    virtual Result<std::vector<uint8_t>> encodeState(SessionProtocolKind, const SessionStateView&) const {
        return Result<std::vector<uint8_t>>::err(NetworkError::InvalidParameter, "State encoding is unsupported");
    }
};

}  // namespace EntropyEngine::Networking
