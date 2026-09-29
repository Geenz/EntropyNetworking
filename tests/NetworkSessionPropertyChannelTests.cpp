/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#include <gtest/gtest.h>

#include <atomic>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <chrono>
#include <thread>

#include "../src/Networking/Protocol/MessageSerializer.h"
#include "../src/Networking/Session/NetworkSession.h"
#include "../src/Networking/Transport/NetworkConnection.h"
#include <Networking/Protocol/entropy.capnp.h>

using namespace EntropyEngine::Networking;

namespace
{

// Minimal NetworkConnection double that records which channel each send used and
// discards the bytes. NetworkSession only needs the pure-virtual surface plus the
// base class's own send/state callback plumbing.
class ChannelRecordingConnection : public NetworkConnection
{
public:
    Result<void> connect() override {
        _state = ConnectionState::Connected;
        return Result<void>::ok();
    }

    Result<void> disconnect() override {
        _state = ConnectionState::Disconnected;
        return Result<void>::ok();
    }

    bool isConnected() const override {
        return _state == ConnectionState::Connected;
    }

    Result<void> send(const std::vector<uint8_t>& data) override {
        reliableSends.fetch_add(1, std::memory_order_relaxed);
        lastReliablePayload = data;
        return Result<void>::ok();
    }

    Result<void> sendUnreliable(const std::vector<uint8_t>& data) override {
        unreliableSends.fetch_add(1, std::memory_order_relaxed);
        lastUnreliablePayload = data;
        return Result<void>::ok();
    }

    ConnectionState getState() const override {
        return _state;
    }

    ConnectionType getType() const override {
        return ConnectionType::Local;
    }

    ConnectionStats getStats() const override {
        return ConnectionStats{};
    }

    // Feeds a raw capnp-serialized message into whatever callback NetworkSession
    // registered, exactly as a real backend's receive thread would.
    void deliver(const std::vector<uint8_t>& data) {
        onMessageReceived(data);
    }

    std::atomic<int> reliableSends{0};
    std::atomic<int> unreliableSends{0};
    std::vector<uint8_t> lastReliablePayload;
    std::vector<uint8_t> lastUnreliablePayload;

private:
    ConnectionState _state{ConnectionState::Disconnected};
};

// Completes the client-side handshake by injecting a HANDSHAKE_RESPONSE
// directly, without a real peer: NetworkSession::handleReceivedMessage marks
// _handshakeComplete on receipt of this message regardless of which channel
// carried it in.
void completeHandshakeClientSide(NetworkSession& session, ChannelRecordingConnection& connection) {
    capnp::MallocMessageBuilder builder;
    auto message = builder.initRoot<Protocol::Message>();
    auto response = message.initHandshakeResponse();
    response.setSuccess(true);
    response.setServerId("test-server");
    response.setErrorMessage("");

    auto serialized = serialize(builder);
    ASSERT_TRUE(serialized.success());
    connection.deliver(serialized.value);

    for (int i = 0; i < 200 && !session.isHandshakeComplete(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_TRUE(session.isHandshakeComplete());
}

}  // namespace

// A single property update sent while batching is disabled goes on the unreliable channel.
TEST(NetworkSessionPropertyChannelTests, SinglePropertyUpdateUsesUnreliableChannel) {
    ChannelRecordingConnection connection;
    NetworkSession session(&connection);

    connection.connect();
    session.setupCallbacks();
    completeHandshakeClientSide(session, connection);

    ASSERT_FALSE(session.isBatchingEnabled());

    PropertyHash hash{0x1111111111111111ULL, 0x2222222222222222ULL};
    PropertyMetadata metadata;
    metadata.hash = hash;
    metadata.entityId = 1;
    metadata.propertyName = "value";
    metadata.type = PropertyType::Float32;
    ASSERT_TRUE(session.getPropertyRegistry().registerProperty(metadata).success());

    auto result = session.sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{1.5f});
    EXPECT_TRUE(result.success()) << result.errorMessage;

    EXPECT_EQ(connection.reliableSends.load(), 0)
        << "sendPropertyUpdate must not use the reliable channel while batching is disabled";
    EXPECT_EQ(connection.unreliableSends.load(), 1);
}

// Multiple single-shot updates each go out individually on the unreliable channel; none of
// them takes the reliable path.
TEST(NetworkSessionPropertyChannelTests, RepeatedPropertyUpdatesStayOnUnreliableChannel) {
    ChannelRecordingConnection connection;
    NetworkSession session(&connection);

    connection.connect();
    session.setupCallbacks();
    completeHandshakeClientSide(session, connection);

    for (int i = 0; i < 5; ++i) {
        PropertyHash hash{static_cast<uint64_t>(i) + 1, static_cast<uint64_t>(i) + 2};
        PropertyMetadata metadata;
        metadata.hash = hash;
        metadata.entityId = static_cast<uint64_t>(i);
        metadata.propertyName = "value" + std::to_string(i);
        metadata.type = PropertyType::Int32;
        ASSERT_TRUE(session.getPropertyRegistry().registerProperty(metadata).success());

        auto result = session.sendPropertyUpdate(hash, PropertyType::Int32, PropertyValue{static_cast<int32_t>(i)});
        EXPECT_TRUE(result.success());
    }

    EXPECT_EQ(connection.reliableSends.load(), 0);
    EXPECT_EQ(connection.unreliableSends.load(), 5);
}
