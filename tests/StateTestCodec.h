/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <Networking/Protocol/MessageSerializer.h>
#include <Networking/Protocol/PlatformMessage.h>
#include <Networking/Protocol/SessionProtocolCodec.h>

using namespace EntropyEngine::Networking;

class StateTestCodec final : public SessionProtocolCodec {
public:
    Result<std::optional<SessionProtocolFrame>> decode(capnp::MessageReader& reader) const override {
        using Decoded = Result<std::optional<SessionProtocolFrame>>;
        try {
            const auto root = reader.getRoot<capnp::AnyStruct>();
            if (root.getDataSection().size() != 0) {
                const auto wire = reader.getRoot<Protocol::ContractStateStream>();
                const auto resource = wire.getResource();
                std::string_view resourceView(resource.begin(), resource.size());
                constexpr std::string_view prefix = "state-test:";
                if (!resourceView.starts_with(prefix)) {
                    return Decoded::ok(std::nullopt);
                }
                const auto audience = wire.getAudience();
                const auto payload = wire.getPayload();
                SessionProtocolFrame frame;
                frame.kind = SessionProtocolKind::StateStream;
                if (wire.getKind() >= 100) {
                    frame.kind = SessionProtocolKind::StateSnapshot;
                    frame.state.removed = wire.getKind() == 101;
                }
                frame.state.operationId = wire.getOperationId();
                frame.state.resource = resourceView.substr(prefix.size());
                frame.state.audience = {audience.begin(), audience.size()};
                frame.state.payload = {payload.begin(), payload.size()};
                frame.state.kind = wire.getKind();
                frame.state.generation = wire.getGeneration();
                frame.state.revision = wire.getRevision();
                frame.state.requestId = wire.getRequestId();
                return Decoded::ok(frame);
            }
            const auto frame = reader.getRoot<Protocol::PlatformFrame>();
            if (!frame.hasHeader() || frame.getHeader().getMagic() != TEST_SESSION_MAGIC) {
                return Decoded::ok(std::nullopt);
            }

            const auto body = frame.getBody().getAs<capnp::AnyStruct>();
            switch (frame.getHeader().getOperationId()) {
                case Protocol::PlatformMessage::HANDSHAKE:
                    return Decoded::ok(SessionProtocolFrame{SessionProtocolKind::Hello, body});
                case Protocol::PlatformMessage::HANDSHAKE_RESPONSE:
                    return Decoded::ok(SessionProtocolFrame{SessionProtocolKind::Reply, body});
                case Protocol::PlatformMessage::HEARTBEAT:
                    return Decoded::ok(SessionProtocolFrame{SessionProtocolKind::Heartbeat, body});
                case Protocol::PlatformMessage::HEARTBEAT_RESPONSE:
                    return Decoded::ok(SessionProtocolFrame{SessionProtocolKind::HeartbeatResponse, body});
                default:
                    return Decoded::err(NetworkError::InvalidMessage, "Unknown test session operation");
            }
        } catch (const std::exception&) {
            return Decoded::ok(std::nullopt);
        }
    }

    Result<std::vector<uint8_t>> encode(SessionProtocolKind kind, const Writer& write) const override {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        switch (kind) {
            case SessionProtocolKind::Hello:
                message.initHandshake();
                break;
            case SessionProtocolKind::Reply:
                message.initHandshakeResponse();
                break;
            case SessionProtocolKind::Heartbeat:
                message.initHeartbeat();
                break;
            case SessionProtocolKind::HeartbeatResponse:
                message.initHeartbeatResponse();
                break;
            default:
                return Result<std::vector<uint8_t>>::err(NetworkError::InvalidParameter, "Invalid test frame");
        }
        auto frame = builder.getRoot<Protocol::PlatformFrame>();
        frame.getHeader().setMagic(TEST_SESSION_MAGIC);
        write(frame.getBody().getAs<capnp::AnyStruct>());
        return serialize(builder);
    }

    Result<std::vector<uint8_t>> encodeState(SessionProtocolKind kind, const SessionStateView& state) const override {
        capnp::MallocMessageBuilder builder;
        auto wire = builder.initRoot<Protocol::ContractStateStream>();
        wire.setOperationId(state.operationId);
        wire.setResource(std::string("state-test:") + std::string(state.resource));
        wire.setAudience(kj::StringPtr(state.audience.data(), state.audience.size()));
        wire.setPayload(kj::arrayPtr(state.payload.data(), state.payload.size()));
        uint16_t streamKind = state.kind;
        if (kind == SessionProtocolKind::StateSnapshot) {
            streamKind = 100;
            if (state.removed) {
                streamKind = 101;
            }
        }
        wire.setKind(streamKind);
        wire.setGeneration(state.generation);
        wire.setRevision(state.revision);
        wire.setRequestId(state.requestId);
        return serialize(builder);
    }

private:
    static constexpr uint64_t TEST_SESSION_MAGIC = 0x564f4c5445535453ULL;
};


