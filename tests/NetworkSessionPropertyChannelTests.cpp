/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

#include "../src/Networking/Protocol/MessageSerializer.h"
#include "../src/Networking/Session/NetworkSession.h"
#include "../src/Networking/Transport/NetworkConnection.h"
#include "../src/Networking/Transport/ConnectionManager.h"
#include <Networking/Protocol/PlatformMessage.h>
#include "StateTestCodec.h"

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
        onStateChanged(_state);
        return Result<void>::ok();
    }

    bool isConnected() const override {
        return _state == ConnectionState::Connected;
    }

    Result<void> send(const std::vector<uint8_t>& data) override {
        if (failReliableSend) {
            _state = ConnectionState::Disconnected;
            onStateChanged(_state);
            return Result<void>::err(NetworkError::ConnectionClosed, "Connection closed during send");
        }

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

    Result<std::array<uint8_t, 32>> contractChannelBinding(bool) const override {
        return Result<std::array<uint8_t, 32>>::ok({});
    }

    // Feeds a raw capnp-serialized message into whatever callback NetworkSession
    // registered, exactly as a real backend's receive thread would.
    void deliver(const std::vector<uint8_t>& data) {
        onMessageReceived(data);
    }

    void deliver(std::vector<uint8_t>&& data) {
        onMessageReceived(std::move(data));
    }

    std::atomic<int> reliableSends{0};
    std::atomic<int> unreliableSends{0};
    bool failReliableSend = false;
    std::vector<uint8_t> lastReliablePayload;
    std::vector<uint8_t> lastUnreliablePayload;

private:
    ConnectionState _state{ConnectionState::Disconnected};
};

// Count property sends after the simulated peer completes the handshake.
void completeHandshakeClientSide(NetworkSession& session, ChannelRecordingConnection& connection) {
    ASSERT_TRUE(session.performHandshake("test", "property-client", {}).success());
    connection.reliableSends.store(0, std::memory_order_relaxed);

    capnp::MallocMessageBuilder builder;
    auto message = Protocol::PlatformMessage::init(builder);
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

void completePairedServerHandshake(NetworkSession& session, ChannelRecordingConnection& connection) {
    using Step = NetworkSession::HandshakeExchangeStep;
    const auto codec = std::make_shared<StateTestCodec>();
    const auto authenticated = std::make_shared<std::promise<void>>();
    auto admission = authenticated->get_future();
    session.setHandshakeExchangeHandler([](std::span<const uint8_t> exchange, const auto&) {
        if (exchange.front() == 1) {
            return Result<Step>::ok({{2}, false});
        }

        return Result<Step>::ok({{4}, true});
    }, codec);
    session.setHandshakeAdmissionCallback([](const auto&) {
        return Result<void>::ok();
    });
    session.setHandshakeCallback([authenticated](const auto&, const auto&, const auto&, const auto&, const auto&) {
        authenticated->set_value();
    });
    session.setupCallbacks();

    for (const uint8_t exchangeByte : {uint8_t{1}, uint8_t{3}}) {
        auto handshakeFrame = codec->encode(SessionProtocolKind::Hello, [&](capnp::AnyStruct::Builder body) {
            auto handshake = body.as<Protocol::Handshake>();
            handshake.setProtocolVersion(SESSION_PROTOCOL_VERSION);
            handshake.setClientType("sdk");
            handshake.setClientId("contract-client");
            const std::array<uint8_t, 16> launchId{};
            handshake.setLaunchId(kj::arrayPtr(launchId.data(), launchId.size()));
            handshake.setContractExchange(kj::arrayPtr(&exchangeByte, 1));
        });
        ASSERT_TRUE(handshakeFrame.success());
        connection.deliver(std::move(handshakeFrame.value));
    }

    ASSERT_EQ(admission.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_TRUE(session.isHandshakeComplete());
}

constexpr std::array<uint8_t, 8> RETAINED_TEST_PAYLOAD{0x24, 0x1e, 0xef, 0x91, 0x72, 0x03, 0x4f, 0xe0};

std::vector<uint8_t> retainedStateFrame(uint64_t operationId, size_t capacity, bool removed = false) {
    SessionStateView snapshot{};
    snapshot.operationId = operationId;
    snapshot.resource = "resource";
    snapshot.audience = "audience";
    snapshot.removed = removed;
    if (!removed) {
        snapshot.payload = RETAINED_TEST_PAYLOAD;
    }

    auto bytes = StateTestCodec().encodeState(SessionProtocolKind::StateSnapshot, snapshot).valueOrThrow();
    bytes.reserve(capacity);
    return bytes;
}

}  // namespace

TEST(ConnectionManagerReceiveTests, BufferedFramesKeepArrivalOrderAndBackingDuringSubscription) {
    ConnectionManager manager(1);
    auto backend = std::make_unique<ChannelRecordingConnection>();
    auto& producer = *backend;
    ASSERT_TRUE(producer.connect().success());
    auto handle = manager.adoptConnection(std::move(backend), ConnectionType::Local);
    ASSERT_TRUE(handle.valid());

    std::array<uintptr_t, 4> sentAddresses{};
    const auto deliver = [&](uint8_t value) {
        std::vector<uint8_t> message{value};
        sentAddresses[value - 1] = reinterpret_cast<uintptr_t>(message.data());
        producer.deliver(std::move(message));
    };
    deliver(1);
    deliver(2);

    std::mutex mutex;
    std::vector<uint8_t> received;
    std::array<uintptr_t, 4> receivedAddresses{};
    std::promise<void> firstCallback;
    auto entered = firstCallback.get_future();
    std::binary_semaphore proceed{0};
    std::jthread subscribing([&] {
        handle.setMessageCallback([&](std::vector<uint8_t> message) {
            const auto value = message.front();
            {
                const std::lock_guard lock(mutex);
                received.push_back(value);
                receivedAddresses[value - 1] = reinterpret_cast<uintptr_t>(message.data());
            }

            if (value == 1) {
                firstCallback.set_value();
                EXPECT_TRUE(proceed.try_acquire_for(std::chrono::seconds(3)));
            }
        });
    });
    ASSERT_EQ(entered.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    deliver(3);
    {
        const std::lock_guard lock(mutex);
        EXPECT_EQ(received, (std::vector<uint8_t>{1}));
    }

    proceed.release();
    subscribing.join();
    deliver(4);
    EXPECT_EQ(received, (std::vector<uint8_t>{1, 2, 3, 4}));
    EXPECT_EQ(receivedAddresses, sentAddresses);
    handle.close();
}

TEST(ConnectionManagerReceiveTests, ReentrantReceiveCannotRefillRegistrationDrainIndefinitely) {
    ConnectionManager manager(1);
    auto backend = std::make_unique<ChannelRecordingConnection>();
    auto& producer = *backend;
    ASSERT_TRUE(producer.connect().success());
    auto handle = manager.adoptConnection(std::move(backend), ConnectionType::Local);
    ASSERT_TRUE(handle.valid());

    producer.deliver(std::vector<uint8_t>{0});
    producer.deliver(std::vector<uint8_t>{1});

    std::vector<uint8_t> received;
    constexpr uint8_t REFILL_LIMIT = 100;
    uint8_t nextValue = 2;
    handle.setMessageCallback([&](const std::vector<uint8_t>& message) {
        received.push_back(message.front());
        if (nextValue < REFILL_LIMIT) {
            producer.deliver(std::vector<uint8_t>{nextValue++});
        }
    });

    std::vector<uint8_t> expected;
    for (uint8_t value = 0; value < 34; ++value) {
        expected.push_back(value);
    }

    EXPECT_EQ(received, expected);
    nextValue = REFILL_LIMIT;
    producer.deliver(std::vector<uint8_t>{REFILL_LIMIT});
    expected.push_back(REFILL_LIMIT);
    EXPECT_EQ(received, expected);
    EXPECT_TRUE(handle.close().success());
}

TEST(NetworkSessionContractSendTests, WriteFailureCanNotifyDisconnectSynchronously) {
    ChannelRecordingConnection connection;
    ASSERT_TRUE(connection.connect().success());
    NetworkSession session(&connection);
    bool disconnected = false;
    session.setDisconnectCallback([&disconnected](ConnectionState state, const std::string&) {
        EXPECT_EQ(state, ConnectionState::Disconnected);
        disconnected = true;
    });
    session.setHandshakeExchangeHandler([](std::span<const uint8_t>, const auto&) {
        ADD_FAILURE() << "Failed offer reached the handshake verifier";
        return Result<NetworkSession::HandshakeExchangeStep>::err(NetworkError::HandshakeFailed);
    }, std::make_shared<StateTestCodec>());
    session.setupCallbacks();
    connection.failReliableSend = true;
    const auto sent = session.performHandshake("test", "contract-client", std::vector<uint8_t>(16, 1), {}, {}, {1});
    EXPECT_EQ(sent.error, NetworkError::ConnectionClosed);
    EXPECT_TRUE(disconnected);
    EXPECT_FALSE(session.isHandshakeComplete());
    ASSERT_TRUE(connection.connect().success());
    EXPECT_EQ(session.performHandshake("test", "legacy-client", {}).error, NetworkError::HandshakeFailed);
}

TEST(NetworkSessionContractSendTests, StateSnapshotBacklogDropsNewestAtByteAndCountLimits) {
    using Snapshot = NetworkSession::ContractStateSnapshot;
    using Step = NetworkSession::HandshakeExchangeStep;
    const auto handshakeFrame = [](uint8_t exchangeByte) {
        return StateTestCodec().encode(SessionProtocolKind::Hello, [&](capnp::AnyStruct::Builder body) {
            auto handshake = body.as<Protocol::Handshake>();
            handshake.setProtocolVersion(SESSION_PROTOCOL_VERSION);
            handshake.setClientType("sdk");
            handshake.setClientId("contract-client");
            const std::array<uint8_t, 16> launchId{};
            handshake.setLaunchId(kj::arrayPtr(launchId.data(), launchId.size()));
            handshake.setContractExchange(kj::arrayPtr(&exchangeByte, 1));
        }).valueOrThrow();
    };
    const auto snapshotFrame = [](uint64_t operationId, size_t payloadSize) {
        const std::vector<uint8_t> payload(payloadSize);
        SessionStateView frame{};
        frame.operationId = operationId;
        frame.resource = "resource";
        frame.audience = "audience";
        frame.payload = payload;
        return StateTestCodec().encodeState(SessionProtocolKind::StateSnapshot, frame).valueOrThrow();
    };

    struct Received {
        std::binary_semaphore proceed{0};
        std::promise<void> authenticated;
        std::promise<void> entered;
        std::promise<void> accepted;
        std::promise<void> finished;
        std::mutex mutex;
        std::vector<uint64_t> operations;
    };

    for (const auto& [payloadSize, acceptedCount] : {std::pair{size_t{1024 * 1024}, uint64_t{4}},
                                                       std::pair{sizeof(capnp::word), uint64_t{32}}}) {
        const auto received = std::make_shared<Received>();
        auto authenticated = received->authenticated.get_future();
        auto entered = received->entered.get_future();
        auto accepted = received->accepted.get_future();
        auto finished = received->finished.get_future();
        ChannelRecordingConnection connection;
        ASSERT_TRUE(connection.connect().success());
        NetworkSession session(&connection);
        session.setHandshakeExchangeHandler([](std::span<const uint8_t> exchange, const auto&) {
            if (exchange.front() == 1) {
                return Result<Step>::ok({{2}, false});
            }

            return Result<Step>::ok({{4}, true});
        }, std::make_shared<StateTestCodec>());
        session.setHandshakeAdmissionCallback([](const auto&) {
            return Result<void>::ok();
        });
        session.setHandshakeCallback([received](const auto&, const auto&, const auto&, const auto&, const auto&) {
            received->authenticated.set_value();
        });
        session.setContractStateSnapshotCallback([received, acceptedCount](Snapshot snapshot) {
            if (snapshot.operationId == 0) {
                received->entered.set_value();
                EXPECT_TRUE(received->proceed.try_acquire_for(std::chrono::seconds(3)));
                return;
            }

            const std::lock_guard lock(received->mutex);
            received->operations.push_back(snapshot.operationId);

            if (snapshot.operationId == acceptedCount) {
                received->accepted.set_value();
            }

            if (snapshot.operationId == acceptedCount + 5) {
                received->finished.set_value();
            }
        });
        session.setupCallbacks();
        connection.deliver(handshakeFrame(1));
        connection.deliver(handshakeFrame(3));
        ASSERT_EQ(authenticated.wait_for(std::chrono::seconds(2)), std::future_status::ready);

        connection.deliver(snapshotFrame(0, sizeof(capnp::word)));
        ASSERT_EQ(entered.wait_for(std::chrono::seconds(2)), std::future_status::ready);
        for (uint64_t operationId = 1; operationId <= acceptedCount + 4; ++operationId) {
            connection.deliver(snapshotFrame(operationId, payloadSize));
        }

        received->proceed.release();
        ASSERT_EQ(accepted.wait_for(std::chrono::seconds(2)), std::future_status::ready);
        connection.deliver(snapshotFrame(acceptedCount + 5, sizeof(capnp::word)));
        ASSERT_EQ(finished.wait_for(std::chrono::seconds(2)), std::future_status::ready);

        const std::lock_guard lock(received->mutex);
        ASSERT_EQ(received->operations.size(), acceptedCount + 1);
        for (uint64_t operationId = 1; operationId <= acceptedCount; ++operationId) {
            EXPECT_EQ(received->operations[operationId - 1], operationId);
        }
    }
}

TEST(NetworkSessionContractSendTests, StateSnapshotsRetainStableFramesAcrossQueueReuseAndDisconnect) {
    using Snapshot = NetworkSession::ContractStateSnapshot;
    constexpr size_t MIB = 1024 * 1024;
    constexpr size_t RETAINED_LIMIT = 4 * (MIB + 68 * 1024);

    struct Received {
        std::binary_semaphore proceed{0};
        std::promise<uint64_t> heartbeat;
        std::mutex mutex;
        std::condition_variable changed;
        std::vector<Snapshot> snapshots;
    };

    const auto received = std::make_shared<Received>();
    auto heartbeatDelivery = received->heartbeat.get_future();
    ChannelRecordingConnection connection;
    ASSERT_TRUE(connection.connect().success());
    auto session = std::make_unique<NetworkSession>(&connection);
    session->setHeartbeatCallback([received](uint64_t timestamp) {
        received->heartbeat.set_value(timestamp);
    });
    session->setContractStateSnapshotCallback([received](Snapshot snapshot) {
        const auto operationId = snapshot.operationId;
        {
            const std::lock_guard lock(received->mutex);
            received->snapshots.push_back(std::move(snapshot));
        }

        received->changed.notify_one();
        if (operationId == 1) {
            EXPECT_TRUE(received->proceed.try_acquire_for(std::chrono::seconds(3)));
        }
    });
    ASSERT_NO_FATAL_FAILURE(completePairedServerHandshake(*session, connection));

    const auto payloadAddress = [&](const std::vector<uint8_t>& bytes) {
        const auto payload = std::search(bytes.begin(), bytes.end(), RETAINED_TEST_PAYLOAD.begin(), RETAINED_TEST_PAYLOAD.end());
        EXPECT_NE(payload, bytes.end());
        return reinterpret_cast<uintptr_t>(bytes.data() + (payload - bytes.begin()));
    };
    const auto waitForCount = [&](size_t count) {
        std::unique_lock lock(received->mutex);
        return received->changed.wait_for(lock, std::chrono::seconds(2), [&] {
            return received->snapshots.size() >= count;
        });
    };

    auto owned = retainedStateFrame(1, 2 * MIB);
    const auto ownedAddress = payloadAddress(owned);
    connection.deliver(std::move(owned));
    ASSERT_TRUE(waitForCount(1));

    auto reusable = retainedStateFrame(2, 0);
    const auto reusableAddress = payloadAddress(reusable);
    connection.deliver(reusable);
    std::fill(reusable.begin(), reusable.end(), 0);
    connection.deliver(retainedStateFrame(3, 3 * MIB / 2));
    connection.deliver(retainedStateFrame(4, MIB));
    connection.deliver(retainedStateFrame(5, 0));
    received->proceed.release();
    ASSERT_TRUE(waitForCount(4));

    {
        const std::lock_guard lock(received->mutex);
        ASSERT_EQ(received->snapshots.size(), 4u);
        ASSERT_EQ(received->snapshots[3].operationId, 5u);
        EXPECT_EQ(reinterpret_cast<uintptr_t>(received->snapshots[0].payload.data()), ownedAddress);
        EXPECT_NE(reinterpret_cast<uintptr_t>(received->snapshots[1].payload.data()), reusableAddress);
        EXPECT_TRUE(std::ranges::equal(received->snapshots[1].payload, RETAINED_TEST_PAYLOAD));
        received->snapshots[0].payload = {};
    }

    connection.deliver(retainedStateFrame(4, MIB));
    ASSERT_TRUE(waitForCount(5));
    {
        const std::lock_guard lock(received->mutex);
        ASSERT_EQ(received->snapshots.back().operationId, 4u);
        received->snapshots.clear();
    }

    connection.deliver(retainedStateFrame(6, RETAINED_LIMIT));
    ASSERT_TRUE(waitForCount(1));
    connection.deliver(retainedStateFrame(7, 0));
    connection.deliver(retainedStateFrame(8, 0, true));
    auto heartbeat = StateTestCodec().encode(SessionProtocolKind::Heartbeat, [](capnp::AnyStruct::Builder body) {
        body.as<Protocol::Heartbeat>().setTimestamp(42);
    });
    ASSERT_TRUE(heartbeat.success());
    connection.deliver(std::move(heartbeat.value));
    ASSERT_EQ(heartbeatDelivery.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(heartbeatDelivery.get(), 42u);
    ASSERT_TRUE(connection.disconnect().success());
    EXPECT_EQ(session->getState(), ConnectionState::Disconnected);
    connection.deliver(retainedStateFrame(9, 0, true));
    session.reset();
    const std::lock_guard lock(received->mutex);
    ASSERT_EQ(received->snapshots.size(), 2u);
    EXPECT_EQ(received->snapshots.front().operationId, 6u);
    EXPECT_TRUE(std::ranges::equal(received->snapshots.front().payload, RETAINED_TEST_PAYLOAD));
    EXPECT_EQ(received->snapshots.back().operationId, 8u);
    EXPECT_TRUE(received->snapshots.back().removed);
    EXPECT_TRUE(received->snapshots.back().payload.empty());
}

TEST(NetworkSessionContractSendTests, SharedRetainedCapacityIncludesRetiredSessionUntilConsumerReleases) {
    using Payload = NetworkSession::ContractPayload;
    using Snapshot = NetworkSession::ContractStateSnapshot;
    constexpr size_t PEER_BACKING_BYTES = 4 * 1024 * 1024;
    constexpr size_t PEER_COUNT = 8;
    constexpr uint64_t PROBE_OPERATION = PEER_COUNT + 1;
    constexpr uint64_t FENCE_OPERATION = PROBE_OPERATION + 1;

    struct Peer {
        ChannelRecordingConnection connection;
        std::unique_ptr<NetworkSession> session;
    };

    std::array<Payload, PEER_COUNT> held;
    std::array<Peer, PEER_COUNT> peers;
    for (size_t index = 0; index < peers.size(); ++index) {
        SCOPED_TRACE(index);
        auto& peer = peers[index];
        ASSERT_TRUE(peer.connection.connect().success());
        peer.session = std::make_unique<NetworkSession>(&peer.connection);
        const auto delivered = std::make_shared<std::promise<Snapshot>>();
        auto delivery = delivered->get_future();
        peer.session->setContractStateSnapshotCallback([delivered](Snapshot snapshot) {
            delivered->set_value(std::move(snapshot));
        });
        ASSERT_NO_FATAL_FAILURE(completePairedServerHandshake(*peer.session, peer.connection));

        auto frame = retainedStateFrame(index + 1, PEER_BACKING_BYTES);
        ASSERT_EQ(frame.capacity(), PEER_BACKING_BYTES);
        peer.connection.deliver(std::move(frame));
        ASSERT_EQ(delivery.wait_for(std::chrono::seconds(2)), std::future_status::ready);
        auto snapshot = delivery.get();
        EXPECT_EQ(snapshot.operationId, index + 1);
        ASSERT_TRUE(std::ranges::equal(snapshot.payload, RETAINED_TEST_PAYLOAD));
        held[index] = std::move(snapshot.payload);
    }

    ASSERT_TRUE(peers.front().connection.disconnect().success());
    peers.front().session.reset();
    auto detached = held.front().copyBytes();
    ASSERT_EQ(detached.size(), held.front().size());
    ASSERT_TRUE(std::ranges::equal(detached, RETAINED_TEST_PAYLOAD));
    detached.front() ^= 0xff;
    EXPECT_TRUE(std::ranges::equal(held.front(), RETAINED_TEST_PAYLOAD));

    struct ProbeReplies {
        std::atomic<size_t> payloadCount{0};
        std::promise<Snapshot> payload;
        std::promise<Snapshot> fence;
    };

    const auto replies = std::make_shared<ProbeReplies>();
    auto probeDelivery = replies->payload.get_future();
    auto fenceDelivery = replies->fence.get_future();
    ChannelRecordingConnection probeConnection;
    ASSERT_TRUE(probeConnection.connect().success());
    NetworkSession probeSession(&probeConnection);
    probeSession.setContractStateSnapshotCallback([replies](Snapshot snapshot) {
        if (snapshot.removed) {
            replies->fence.set_value(std::move(snapshot));
        } else if (replies->payloadCount.fetch_add(1) == 0) {
            replies->payload.set_value(std::move(snapshot));
        }
    });
    ASSERT_NO_FATAL_FAILURE(completePairedServerHandshake(probeSession, probeConnection));

    probeConnection.deliver(retainedStateFrame(PROBE_OPERATION, 0));
    probeConnection.deliver(retainedStateFrame(FENCE_OPERATION, 0, true));
    ASSERT_EQ(fenceDelivery.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    auto fence = fenceDelivery.get();
    EXPECT_EQ(fence.operationId, FENCE_OPERATION);
    EXPECT_TRUE(fence.payload.empty());
    ASSERT_EQ(replies->payloadCount.load(), 0u);

    held.front().clear();
    probeConnection.deliver(retainedStateFrame(PROBE_OPERATION, 0));
    ASSERT_EQ(probeDelivery.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    auto delivered = probeDelivery.get();
    EXPECT_EQ(delivered.operationId, PROBE_OPERATION);
    EXPECT_TRUE(std::ranges::equal(delivered.payload, RETAINED_TEST_PAYLOAD));
    EXPECT_EQ(replies->payloadCount.load(), 1u);
}

TEST(NetworkSessionContractSendTests, UnnegotiatedBacklogBoundsFramesBeforeModeIsKnown) {
    struct Received {
        std::binary_semaphore proceed{0};
        std::promise<void> entered;
        std::promise<void> accepted;
        std::promise<void> finished;
        std::atomic<size_t> count{0};
    };

    const auto received = std::make_shared<Received>();
    auto entered = received->entered.get_future();
    auto accepted = received->accepted.get_future();
    auto finished = received->finished.get_future();
    ChannelRecordingConnection connection;
    ASSERT_TRUE(connection.connect().success());
    NetworkSession session(&connection);
    session.setErrorCallback([received](NetworkError error, const std::string&) {
        EXPECT_EQ(error, NetworkError::DeserializationFailed);
        received->entered.set_value();
        EXPECT_TRUE(received->proceed.try_acquire_for(std::chrono::seconds(3)));
    });
    session.setHeartbeatCallback([received](uint64_t timestamp) {
        const auto count = received->count.fetch_add(1) + 1;

        if (timestamp == 42) {
            received->finished.set_value();
        } else if (count == 32) {
            received->accepted.set_value();
        }
    });
    session.setupCallbacks();
    connection.deliver({1});
    ASSERT_EQ(entered.wait_for(std::chrono::seconds(2)), std::future_status::ready);

    capnp::MallocMessageBuilder builder;
    auto heartbeat = Protocol::PlatformMessage::init(builder).initHeartbeat();
    heartbeat.setTimestamp(1);
    const auto frame = serialize(builder);
    ASSERT_TRUE(frame.success());
    for (size_t index = 0; index < 36; ++index) {
        connection.deliver(frame.value);
    }

    received->proceed.release();
    ASSERT_EQ(accepted.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    heartbeat.setTimestamp(42);
    const auto fence = serialize(builder);
    ASSERT_TRUE(fence.success());
    connection.deliver(fence.value);
    ASSERT_EQ(finished.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(received->count.load(), 33u);
}

TEST(NetworkSessionContractStateAccumulatorTests, ReplacesCompleteValuesWithoutMovingPendingKeys) {
    using Accumulator = NetworkSession::ContractStateAccumulator;
    using Snapshot = NetworkSession::ContractStateSnapshot;
    const Snapshot initial{42, "resource", "audience", std::vector<uint8_t>(8, 1)};
    const Snapshot latest{42, "resource", "audience", std::vector<uint8_t>(8, 2)};
    const Snapshot anotherAudience{42, "resource", "other-audience", std::vector<uint8_t>(8, 3)};
    const Snapshot anotherOperation{43, "resource", "audience", std::vector<uint8_t>(8, 4)};
    const Snapshot anotherResource{42, "other-resource", "audience", std::vector<uint8_t>(8, 5)};
    Accumulator accumulator;
    ASSERT_TRUE(accumulator.stage(initial).success());
    const auto inFlight = accumulator.pending().front();
    ASSERT_TRUE(accumulator.stage(anotherAudience).success());
    ASSERT_TRUE(accumulator.stage(anotherOperation).success());
    ASSERT_TRUE(accumulator.stage(anotherResource).success());
    ASSERT_TRUE(accumulator.stage(latest).success());
    accumulator.erase(inFlight);

    EXPECT_TRUE(accumulator.contains(initial.operationId, initial.resource, initial.audience));
    ASSERT_EQ(accumulator.pending().size(), 4u);
    EXPECT_EQ(accumulator.takeNext()->payload, latest.payload);
    EXPECT_EQ(accumulator.takeNext()->payload, anotherAudience.payload);
    EXPECT_EQ(accumulator.takeNext()->payload, anotherOperation.payload);
    EXPECT_EQ(accumulator.takeNext()->payload, anotherResource.payload);
    EXPECT_TRUE(accumulator.empty());
    EXPECT_FALSE(accumulator.takeNext());
}

TEST(NetworkSessionContractStateAccumulatorTests, BoundsDistinctKeysAndPendingPayloadBytes) {
    using Accumulator = NetworkSession::ContractStateAccumulator;
    using Snapshot = NetworkSession::ContractStateSnapshot;
    Accumulator accumulator;
    for (uint64_t operationId = 0; operationId < 32; ++operationId) {
        ASSERT_TRUE(accumulator.stage({operationId, "resource", "audience", std::vector<uint8_t>(8, 1)}).success());
    }

    EXPECT_EQ(accumulator.stage({32, "resource", "audience", std::vector<uint8_t>(8, 1)}).error,
              NetworkError::ResourceLimitExceeded);
    EXPECT_TRUE(accumulator.stage({0, "resource", "audience", std::vector<uint8_t>(8, 2)}).success());
    EXPECT_EQ(accumulator.takeNext()->payload, std::vector<uint8_t>(8, 2));
    accumulator.clear();
    EXPECT_TRUE(accumulator.empty());

    const auto fullPayload = std::vector<uint8_t>(1024 * 1024, 1);
    for (uint64_t operationId = 0; operationId < 4; ++operationId) {
        ASSERT_TRUE(accumulator.stage({operationId, "resource", "audience", fullPayload}).success());
    }

    const Snapshot overflow{4, "resource", "audience", std::vector<uint8_t>(8, 3)};
    EXPECT_EQ(accumulator.stage(overflow).error, NetworkError::ResourceLimitExceeded);
    EXPECT_TRUE(accumulator.stage({0, "resource", "audience", std::vector<uint8_t>(8, 2)}).success());
    EXPECT_TRUE(accumulator.stage(overflow).success());
}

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

    auto result = session.sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{1.5f}, 0, 0, false);
    EXPECT_TRUE(result.success()) << result.errorMessage;

    EXPECT_EQ(connection.reliableSends.load(), 0)
        << "sendPropertyUpdate must not use the reliable channel while batching is disabled";
    EXPECT_EQ(connection.unreliableSends.load(), 1);
}

TEST(NetworkSessionPropertyChannelTests, PresentationBatchUsesSeparateMetadataAndReliableChannel) {
    ChannelRecordingConnection connection;
    NetworkSession session(&connection);
    ASSERT_TRUE(connection.connect().success());
    session.setupCallbacks();
    completeHandshakeClientSide(session, connection);

    const PropertyHash hash{1, 2};
    PropertyMetadata metadata;
    metadata.hash = hash;
    metadata.entityId = 42;
    metadata.propertyName = "value";
    metadata.type = PropertyType::Float32;
    PropertyRegistry presentationRegistry;
    ASSERT_TRUE(presentationRegistry.registerProperty(metadata).success());
    const PropertyValue value{1.5f};
    const std::array<NetworkSession::PropertyUpdateView, 1> updates{{
        {hash, PropertyType::Float32, value, 1}
    }};

    EXPECT_TRUE(session.sendPropertyUpdateBatch(updates).failed());
    ASSERT_TRUE(session.sendEntityCreated(42, "app", "node", 0, {}, 0, "node").success());
    const auto entityFrame = connection.lastReliablePayload;
    ASSERT_TRUE(session.sendPropertyUpdateBatch(updates, &presentationRegistry).success());
    EXPECT_EQ(connection.reliableSends.load(), 2);
    EXPECT_EQ(connection.unreliableSends.load(), 0);
    const auto first = deserialize(entityFrame);
    const auto second = deserialize(connection.lastReliablePayload);
    ASSERT_TRUE(first.success());
    ASSERT_TRUE(second.success());
    capnp::FlatArrayMessageReader firstReader(first.value.asPtr());
    capnp::FlatArrayMessageReader secondReader(second.value.asPtr());
    EXPECT_TRUE(Protocol::PlatformMessage::read(firstReader).isEntityCreated());
    EXPECT_TRUE(Protocol::PlatformMessage::read(secondReader).isPropertyUpdateBatch());

    ASSERT_TRUE(session.getPropertyRegistry().registerProperty(metadata).success());
    ASSERT_TRUE(session.sendPropertyUpdateBatch(updates).success());
    EXPECT_EQ(connection.reliableSends.load(), 2);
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

        auto result =
            session.sendPropertyUpdate(hash, PropertyType::Int32, PropertyValue{static_cast<int32_t>(i)}, 0, 0, false);
        EXPECT_TRUE(result.success());
    }

    EXPECT_EQ(connection.reliableSends.load(), 0);
    EXPECT_EQ(connection.unreliableSends.load(), 5);
}
