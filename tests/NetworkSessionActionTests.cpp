/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

/**
 * @file NetworkSessionActionTests.cpp
 * @brief Round trips for the collaborative edit messages over a connected local session pair.
 */

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../src/Networking/Core/TimeUtils.h"
#include "../src/Networking/Protocol/ComponentSchemaSerializer.h"
#include "../src/Networking/Protocol/MessageSerializer.h"
#include "../src/Networking/Session/NetworkSession.h"
#include "../src/Networking/Session/SessionManager.h"
#include "../src/Networking/Transport/ConnectionHandle.h"
#include "../src/Networking/Transport/ConnectionManager.h"
#include "../src/Networking/Transport/LocalServer.h"
#include <Networking/Protocol/PlatformMessage.h>

using namespace EntropyEngine::Networking;

namespace
{

struct ReceivedPropertyUpdate
{
    PropertyHash propertyHash;
    PropertyType expectedType = PropertyType::Int32;
    float value = 0.0f;
    uint64_t revision = 0;
    uint64_t actionNumber = 0;
    bool preview = false;
};

std::vector<ReceivedPropertyUpdate> readPropertyUpdates(const std::vector<uint8_t>& data) {
    std::vector<ReceivedPropertyUpdate> received;
    auto deserialized = deserialize(data);
    EXPECT_TRUE(deserialized.success()) << deserialized.errorMessage;

    if (deserialized.failed()) {
        return received;
    }

    kj::ArrayPtr<const capnp::word> words(reinterpret_cast<const capnp::word*>(deserialized.value.begin()),
                                          deserialized.value.size());
    capnp::FlatArrayMessageReader reader(words);
    auto message = EntropyEngine::Networking::Protocol::PlatformMessage::read(reader);
    EXPECT_EQ(message.which(), Protocol::PlatformMessage::PROPERTY_UPDATE_BATCH);

    if (message.which() != Protocol::PlatformMessage::PROPERTY_UPDATE_BATCH) {
        return received;
    }

    for (auto update : message.getPropertyUpdateBatch().getUpdates()) {
        ReceivedPropertyUpdate entry;
        entry.propertyHash = PropertyHash{update.getPropertyHash().getHigh(), update.getPropertyHash().getLow()};
        entry.expectedType = fromCapnpPropertyType(static_cast<uint16_t>(update.getExpectedType()));
        entry.value = update.getValue().getFloat32();
        entry.revision = update.getRevision();
        entry.actionNumber = update.getActionNumber();
        entry.preview = update.getPreview();
        received.push_back(entry);
    }

    return received;
}

}  // namespace

class NetworkSessionAction : public ::testing::Test
{
protected:
    void SetUp() override {
        endpoint = "/tmp/entropy_action_test_" + std::to_string(getTestCounter()) + ".sock";

        serverManager = std::make_unique<ConnectionManager>(8);
        clientManager = std::make_unique<ConnectionManager>(8);

        server = createLocalServer(serverManager.get(), endpoint);
        auto listenResult = server->listen();
        ASSERT_TRUE(listenResult.success()) << "Server listen failed: " << listenResult.errorMessage;
    }

    void TearDown() override {
        if (clientSession) {
            clientSession->disconnect();
        }

        if (serverSession) {
            serverSession->disconnect();
        }

        clientSession.reset();
        serverSession.reset();

        if (clientConnectionHandle.valid()) {
            clientConnectionHandle.close();
        }

        if (serverConnectionHandle.valid()) {
            serverConnectionHandle.close();
        }

        if (server) {
            server->close();
        }

        clientManager.reset();
        serverManager.reset();
    }

    static uint64_t getTestCounter() {
        static std::atomic<uint64_t> counter{300};
        return counter.fetch_add(1, std::memory_order_relaxed);
    }

    bool connectAndHandshake() {
        std::thread serverThread([this]() {
            serverConnectionHandle = server->accept();
        });

        clientConnectionHandle = clientManager->openLocalConnection(endpoint);

        if (!clientConnectionHandle.valid()) {
            serverThread.join();
            return false;
        }

        auto connectResult = clientConnectionHandle.connect();

        if (!connectResult.success()) {
            serverThread.join();
            return false;
        }

        serverThread.join();

        if (!serverConnectionHandle.valid()) {
            return false;
        }

        for (int attempt = 0;
             attempt < 100 && (!clientConnectionHandle.isConnected() || !serverConnectionHandle.isConnected());
             ++attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        if (!clientConnectionHandle.isConnected() || !serverConnectionHandle.isConnected()) {
            return false;
        }

        auto* serverConnection = serverManager->getConnectionPointer(serverConnectionHandle);
        auto* clientConnection = clientManager->getConnectionPointer(clientConnectionHandle);

        if (!serverConnection || !clientConnection) {
            return false;
        }

        serverSession = std::make_unique<NetworkSession>(serverConnection);
        clientSession = std::make_unique<NetworkSession>(clientConnection);

        serverSession->setupCallbacks();
        clientSession->setupCallbacks();

        auto handshakeResult = clientSession->performHandshake("sdk", "test-client", std::vector<uint8_t>(16, 0x01));

        if (!handshakeResult.success()) {
            return false;
        }

        for (int attempt = 0;
             attempt < 100 && (!serverSession->isHandshakeComplete() || !clientSession->isHandshakeComplete());
             ++attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        return serverSession->isHandshakeComplete() && clientSession->isHandshakeComplete();
    }

    bool waitFor(const std::atomic<bool>& flag, int maxMilliseconds = 2000) {
        for (int attempt = 0; attempt < maxMilliseconds / 10; ++attempt) {
            if (flag.load(std::memory_order_acquire)) {
                return true;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        return flag.load(std::memory_order_acquire);
    }

    void registerFloatProperty(NetworkSession& session, const PropertyHash& hash) {
        PropertyMetadata metadata;
        metadata.hash = hash;
        metadata.entityId = 7;
        metadata.propertyName = "intensity";
        metadata.type = PropertyType::Float32;
        ASSERT_TRUE(session.getPropertyRegistry().registerProperty(metadata).success());
    }

    std::string endpoint;
    std::unique_ptr<ConnectionManager> serverManager;
    std::unique_ptr<ConnectionManager> clientManager;
    std::unique_ptr<LocalServer> server;
    ConnectionHandle serverConnectionHandle;
    ConnectionHandle clientConnectionHandle;
    std::unique_ptr<NetworkSession> serverSession;
    std::unique_ptr<NetworkSession> clientSession;
};

TEST_F(NetworkSessionAction, PropertyUpdateCarriesRevisionActionNumberAndPreview) {
    ASSERT_TRUE(connectAndHandshake());

    PropertyHash hash{0xAAAA0000AAAA0000ULL, 0x0000BBBB0000BBBBULL};
    registerFloatProperty(*clientSession, hash);

    std::atomic<bool> received{false};
    std::vector<ReceivedPropertyUpdate> updates;

    serverSession->setPropertyUpdateCallback([&](const std::vector<uint8_t>& data) {
        updates = readPropertyUpdates(data);
        received.store(true, std::memory_order_release);
    });

    auto sendResult = clientSession->sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{2.5f}, 41, 9, true);
    ASSERT_TRUE(sendResult.success()) << sendResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for PropertyUpdate";
    ASSERT_EQ(updates.size(), 1u);
    EXPECT_EQ(updates[0].propertyHash, hash);
    EXPECT_EQ(updates[0].expectedType, PropertyType::Float32);
    EXPECT_FLOAT_EQ(updates[0].value, 2.5f);
    EXPECT_EQ(updates[0].revision, 41u);
    EXPECT_EQ(updates[0].actionNumber, 9u);
    EXPECT_TRUE(updates[0].preview);
}

TEST_F(NetworkSessionAction, PropertyUpdateRejectsDeclaredTypeDifferentFromValue) {
    ASSERT_TRUE(connectAndHandshake());
    const PropertyHash hash{0x1111222233334444ULL, 0x5555666677778888ULL};
    const PropertyMetadata metadata{hash, 7, {}, "position", PropertyType::Vec3, 0};
    ASSERT_TRUE(clientSession->getPropertyRegistry().registerProperty(metadata).success());

    for (const bool batched : {false, true}) {
        SCOPED_TRACE(batched);
        clientSession->setBatchingEnabled(batched);
        const auto sent =
            clientSession->sendPropertyUpdate(hash, PropertyType::Float32, Vec3{1.0f, 2.0f, 3.0f}, 0, 0, false);
        EXPECT_EQ(sent.error, NetworkError::TypeMismatch);
        EXPECT_EQ(clientSession->getPendingPropertyUpdateCount(), 0u);
    }
}

TEST_F(NetworkSessionAction, CommittedPropertyBatchBoundsFramesAndKeepsValidUpdates) {
    ASSERT_TRUE(connectAndHandshake());
    const PropertyHash floatHash{1, 1};
    const PropertyHash assetHash{1, 2};
    const PropertyHash textHash{1, 3};
    const PropertyHash bytesHash{1, 4};
    const PropertyValue scalar{4.0f};
    AssetId assetId;
    assetId.hash.front() = 42;
    const PropertyValue assets{std::vector<AssetId>{assetId}};
    const PropertyValue text{std::string(600, 'a')};
    const PropertyValue bytes{std::vector<uint8_t>(1200, 0x42)};
    registerFloatProperty(*clientSession, floatHash);
    auto& registry = clientSession->getPropertyRegistry();
    ASSERT_TRUE(registry.registerProperty({assetHash, 7, {}, "assets", PropertyType::AssetIdArray, 0}).success());
    ASSERT_TRUE(registry.registerProperty({textHash, 7, {}, "text", PropertyType::String, 0}).success());
    ASSERT_TRUE(registry.registerProperty({bytesHash, 7, {}, "bytes", PropertyType::Bytes, 0}).success());

    struct Capture {
        std::mutex mutex;
        std::atomic<bool> complete{false};
        std::vector<std::vector<uint8_t>> frames;
    };

    constexpr size_t EXPECTED_FRAMES = 5;
    auto capture = std::make_shared<Capture>();
    serverSession->setPropertyUpdateCallback([capture](const std::vector<uint8_t>& data) {
        std::lock_guard lock(capture->mutex);
        capture->frames.push_back(data);
        if (capture->frames.size() == EXPECTED_FRAMES) {
            capture->complete.store(true, std::memory_order_release);
        }
    });

    ASSERT_TRUE(clientSession->sendPropertyUpdate(floatHash, PropertyType::Float32, scalar, 30, 0, true).success());
    const std::array<NetworkSession::PropertyUpdateView, 8> updates{{
        {floatHash, PropertyType::Float32, scalar, 31},
        {floatHash, PropertyType::Int32, scalar, 32},
        {assetHash, PropertyType::AssetIdArray, assets, 33},
        {textHash, PropertyType::String, text, 34},
        {textHash, PropertyType::String, text, 35},
        {bytesHash, PropertyType::Bytes, bytes, 36},
        {floatHash, PropertyType::Float32, scalar, 37},
        {floatHash, PropertyType::Float32, scalar, 38},
    }};

    const auto result = clientSession->sendPropertyUpdateBatch(updates);
    EXPECT_EQ(result.error, NetworkError::TypeMismatch);
    EXPECT_NE(result.errorMessage.find("1 property updates failed, 4 frames submitted"), std::string::npos);
    ASSERT_TRUE(waitFor(capture->complete));

    std::lock_guard lock(capture->mutex);
    ASSERT_EQ(capture->frames.size(), EXPECTED_FRAMES);
    const std::array<uint64_t, 8> expectedRevisions{30, 31, 33, 34, 35, 36, 37, 38};
    size_t updateIndex = 0;
    uint32_t nextSequence = 0;

    for (size_t frameIndex = 0; frameIndex < capture->frames.size(); ++frameIndex) {
        const auto& frame = capture->frames[frameIndex];
        auto deserialized = deserialize(frame);
        ASSERT_TRUE(deserialized.success()) << deserialized.errorMessage;
        capnp::FlatArrayMessageReader reader(deserialized.value.asPtr());
        const auto batch = EntropyEngine::Networking::Protocol::PlatformMessage::read(reader).getPropertyUpdateBatch();
        const auto entries = batch.getUpdates();

        if (frameIndex == 0) {
            nextSequence = batch.getSequence();
        }

        EXPECT_EQ(batch.getSequence(), nextSequence++);
        if (frame.size() > 1024) {
            ASSERT_EQ(entries.size(), 1u);
            EXPECT_EQ(entries[0].getRevision(), 36u);
        }

        for (const auto entry : entries) {
            ASSERT_LT(updateIndex, expectedRevisions.size());
            EXPECT_EQ(entry.getRevision(), expectedRevisions[updateIndex++]);
            EXPECT_EQ(entry.getPreview(), frameIndex == 0);
            EXPECT_EQ(entry.getActionNumber(), 0u);
            const auto value = deserializePropertyValue(entry.getValue());

            switch (entry.getRevision()) {
                case 33:
                    EXPECT_EQ(value, assets);
                    break;
                case 34:
                case 35:
                    EXPECT_EQ(value, text);
                    break;
                case 36:
                    EXPECT_EQ(value, bytes);
                    break;
                default:
                    EXPECT_EQ(value, scalar);
                    break;
            }
        }
    }

    EXPECT_EQ(updateIndex, expectedRevisions.size());
}

TEST_F(NetworkSessionAction, CommittedPropertyBatchRejectsUnwireableArraysAndKeepsNeighbors) {
    ASSERT_TRUE(connectAndHandshake());
    const PropertyHash floatHash{3, 1};
    const PropertyValue scalar{4.0f};
    registerFloatProperty(*clientSession, floatHash);

    const std::array<PropertyValue, 8> arrays{
        std::vector<int32_t>{1},
        std::vector<int64_t>{2},
        std::vector<float>{3.0f},
        std::vector<double>{4.0},
        std::vector<Vec2>{Vec2{1.0f}},
        std::vector<Vec3>{Vec3{2.0f}},
        std::vector<Vec4>{Vec4{3.0f}},
        std::vector<Quat>{Quat{1.0f, 0.0f, 0.0f, 0.0f}},
    };

    std::vector<NetworkSession::PropertyUpdateView> updates;
    updates.reserve(arrays.size() + 2);
    updates.push_back({floatHash, PropertyType::Float32, scalar, 10});
    auto& registry = clientSession->getPropertyRegistry();

    for (size_t index = 0; index < arrays.size(); ++index) {
        const PropertyHash hash{3, index + 2};
        const PropertyType type = getPropertyType(arrays[index]);
        const auto registered = registry.registerProperty({hash, 7, {}, "array" + std::to_string(index), type, 0});
        ASSERT_TRUE(registered.success()) << registered.errorMessage;
        ASSERT_TRUE(registry.validatePropertyValue(hash, arrays[index]).success());
        updates.push_back({hash, type, arrays[index], 11 + index});
    }

    updates.push_back({floatHash, PropertyType::Float32, scalar, 19});

    struct Capture {
        std::mutex mutex;
        std::atomic<bool> complete{false};
        std::vector<std::vector<uint8_t>> frames;
    };

    auto capture = std::make_shared<Capture>();
    serverSession->setPropertyUpdateCallback([capture](const std::vector<uint8_t>& data) {
        std::lock_guard lock(capture->mutex);
        capture->frames.push_back(data);
        capture->complete.store(true, std::memory_order_release);
    });

    const auto sent = clientSession->sendPropertyUpdateBatch(updates);
    EXPECT_EQ(sent.error, NetworkError::SerializationFailed);
    EXPECT_NE(sent.errorMessage.find("Int32Array has no property update wire representation"), std::string::npos);
    EXPECT_NE(sent.errorMessage.find("8 property updates failed, 1 frames submitted"), std::string::npos);
    ASSERT_TRUE(waitFor(capture->complete));

    std::lock_guard lock(capture->mutex);
    ASSERT_EQ(capture->frames.size(), 1u);
    const auto received = readPropertyUpdates(capture->frames.front());
    ASSERT_EQ(received.size(), 2u);
    EXPECT_EQ(received[0].propertyHash, floatHash);
    EXPECT_EQ(received[0].revision, 10u);
    EXPECT_EQ(received[1].propertyHash, floatHash);
    EXPECT_EQ(received[1].revision, 19u);
}

TEST_F(NetworkSessionAction, PropertySendModesRoundTripMatricesAndAssetArrays) {
    ASSERT_TRUE(connectAndHandshake());
    const std::array<PropertyHash, 3> hashes{{{2, 1}, {2, 2}, {2, 3}}};
    const std::array<PropertyType, 3> types{PropertyType::Mat3, PropertyType::Mat4, PropertyType::AssetIdArray};
    const Mat3 mat3{Vec3{1.0f, 2.0f, 3.0f}, Vec3{4.0f, 5.0f, 6.0f}, Vec3{7.0f, 8.0f, 9.0f}};
    const Mat4 mat4{Vec4{1.0f, 2.0f, 3.0f, 4.0f}, Vec4{5.0f, 6.0f, 7.0f, 8.0f},
                    Vec4{9.0f, 10.0f, 11.0f, 12.0f}, Vec4{13.0f, 14.0f, 15.0f, 16.0f}};
    std::vector<AssetId> assets(2);
    assets[0].hash.front() = 42;
    assets[1].hash.back() = 21;
    const std::array<PropertyValue, 3> values{mat3, mat4, assets};
    auto& registry = clientSession->getPropertyRegistry();

    for (size_t index = 0; index < hashes.size(); ++index) {
        ASSERT_TRUE(registry.registerProperty({hashes[index], 7, {}, "property" + std::to_string(index),
                                              types[index], 0}).success());
    }

    constexpr size_t DIRECT_COUNT = 3;
    constexpr size_t LEGACY_BATCH_COUNT = 3;
    constexpr size_t BOUNDED_COUNT = 12;
    constexpr size_t UPDATE_COUNT = DIRECT_COUNT + LEGACY_BATCH_COUNT + BOUNDED_COUNT;

    struct Capture {
        std::mutex mutex;
        std::atomic<bool> complete{false};
        std::vector<std::vector<uint8_t>> frames;
        size_t updateCount = 0;
    };

    auto capture = std::make_shared<Capture>();
    serverSession->setPropertyUpdateCallback([capture](const std::vector<uint8_t>& data) {
        auto decoded = deserialize(data);
        ASSERT_TRUE(decoded.success()) << decoded.errorMessage;
        capnp::FlatArrayMessageReader reader(decoded.value.asPtr());
        const auto batch = EntropyEngine::Networking::Protocol::PlatformMessage::read(reader).getPropertyUpdateBatch();
        std::lock_guard lock(capture->mutex);
        capture->frames.push_back(data);
        capture->updateCount += batch.getUpdates().size();
        if (capture->updateCount >= UPDATE_COUNT) {
            capture->complete.store(true, std::memory_order_release);
        }
    });

    for (size_t index = 0; index < DIRECT_COUNT; ++index) {
        const auto result = clientSession->sendPropertyUpdate(hashes[index], types[index], values[index], index, 0, false);
        ASSERT_TRUE(result.success()) << result.errorMessage;
    }

    clientSession->setBatchingEnabled(true);
    for (size_t index = 0; index < LEGACY_BATCH_COUNT; ++index) {
        const auto result = clientSession->sendPropertyUpdate(hashes[index], types[index], values[index],
                                                              DIRECT_COUNT + index, 0, false);
        ASSERT_TRUE(result.success()) << result.errorMessage;
    }

    const auto flushed = clientSession->flushPropertyUpdates();
    ASSERT_TRUE(flushed.success()) << flushed.errorMessage;

    std::vector<NetworkSession::PropertyUpdateView> bounded;
    bounded.reserve(BOUNDED_COUNT);
    for (size_t index = DIRECT_COUNT + LEGACY_BATCH_COUNT; index < UPDATE_COUNT; ++index) {
        const size_t property = index % values.size();
        bounded.push_back({hashes[property], types[property], values[property], index});
    }

    const auto sent = clientSession->sendPropertyUpdateBatch(bounded);
    ASSERT_TRUE(sent.success()) << sent.errorMessage;
    ASSERT_TRUE(waitFor(capture->complete));

    std::lock_guard lock(capture->mutex);
    EXPECT_EQ(capture->updateCount, UPDATE_COUNT);
    ASSERT_GT(capture->frames.size(), DIRECT_COUNT + 2);
    std::array<bool, UPDATE_COUNT> received{};

    for (size_t frameIndex = 0; frameIndex < capture->frames.size(); ++frameIndex) {
        const auto& frame = capture->frames[frameIndex];
        auto decoded = deserialize(frame);
        ASSERT_TRUE(decoded.success()) << decoded.errorMessage;
        capnp::FlatArrayMessageReader reader(decoded.value.asPtr());
        const auto entries = EntropyEngine::Networking::Protocol::PlatformMessage::read(reader).getPropertyUpdateBatch().getUpdates();
        if (frameIndex > DIRECT_COUNT) {
            EXPECT_LE(frame.size(), 1024u);
        }

        for (const auto entry : entries) {
            const uint64_t revision = entry.getRevision();
            ASSERT_LT(revision, UPDATE_COUNT);
            EXPECT_FALSE(received[revision]);
            received[revision] = true;

            const size_t property = revision % values.size();
            EXPECT_EQ(fromCapnpPropertyType(static_cast<uint16_t>(entry.getExpectedType())), types[property]);
            EXPECT_EQ(deserializePropertyValue(entry.getValue()), values[property]);
        }
    }
}

TEST_F(NetworkSessionAction, BatchedPropertyUpdateKeepsNewestRevisionActionNumberAndPreview) {
    ASSERT_TRUE(connectAndHandshake());

    PropertyHash hash{0x1234123412341234ULL, 0x5678567856785678ULL};
    registerFloatProperty(*clientSession, hash);

    std::atomic<bool> received{false};
    std::vector<ReceivedPropertyUpdate> updates;

    serverSession->setPropertyUpdateCallback([&](const std::vector<uint8_t>& data) {
        updates = readPropertyUpdates(data);
        received.store(true, std::memory_order_release);
    });

    clientSession->setBatchingEnabled(true);
    ASSERT_TRUE(clientSession->sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{1.0f}, 3, 0, true).success());
    ASSERT_TRUE(
        clientSession->sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{4.0f}, 7, 12, false).success());
    ASSERT_EQ(clientSession->getPendingPropertyUpdateCount(), 1u);

    auto flushResult = clientSession->flushPropertyUpdates();
    ASSERT_TRUE(flushResult.success()) << flushResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for the PropertyUpdate batch";
    ASSERT_EQ(updates.size(), 1u);
    EXPECT_EQ(updates[0].propertyHash, hash);
    EXPECT_FLOAT_EQ(updates[0].value, 4.0f);
    EXPECT_EQ(updates[0].revision, 7u);
    EXPECT_EQ(updates[0].actionNumber, 12u);
    EXPECT_FALSE(updates[0].preview);
}

TEST_F(NetworkSessionAction, BatchedActionSurvivesALaterPreviewOnTheSameProperty) {
    ASSERT_TRUE(connectAndHandshake());

    PropertyHash hash{0x0A0A0A0A0A0A0A0AULL, 0x0B0B0B0B0B0B0B0BULL};
    registerFloatProperty(*clientSession, hash);

    std::atomic<bool> received{false};
    std::vector<ReceivedPropertyUpdate> updates;

    serverSession->setPropertyUpdateCallback([&](const std::vector<uint8_t>& data) {
        updates = readPropertyUpdates(data);
        received.store(true, std::memory_order_release);
    });

    clientSession->setBatchingEnabled(true);
    ASSERT_TRUE(clientSession->sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{4.0f}, 0, 7, false).success());
    ASSERT_TRUE(clientSession->sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{5.0f}, 0, 0, true).success());

    auto flushResult = clientSession->flushPropertyUpdates();
    ASSERT_TRUE(flushResult.success()) << flushResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for the PropertyUpdate batch";
    ASSERT_EQ(updates.size(), 1u);
    EXPECT_EQ(updates[0].actionNumber, 7u);
    EXPECT_FALSE(updates[0].preview);
    EXPECT_FLOAT_EQ(updates[0].value, 4.0f);
}

TEST_F(NetworkSessionAction, BatchedActionSurvivesALaterSetOnTheSameProperty) {
    ASSERT_TRUE(connectAndHandshake());

    PropertyHash hash{0x0C0C0C0C0C0C0C0CULL, 0x0D0D0D0D0D0D0D0DULL};
    registerFloatProperty(*clientSession, hash);

    std::atomic<bool> received{false};
    std::vector<ReceivedPropertyUpdate> updates;

    serverSession->setPropertyUpdateCallback([&](const std::vector<uint8_t>& data) {
        updates = readPropertyUpdates(data);
        received.store(true, std::memory_order_release);
    });

    clientSession->setBatchingEnabled(true);
    ASSERT_TRUE(clientSession->sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{4.0f}, 0, 7, false).success());
    ASSERT_TRUE(clientSession->sendPropertyUpdate(hash, PropertyType::Float32, PropertyValue{6.0f}, 0, 0, false).success());

    auto flushResult = clientSession->flushPropertyUpdates();
    ASSERT_TRUE(flushResult.success()) << flushResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for the PropertyUpdate batch";
    ASSERT_EQ(updates.size(), 1u);
    EXPECT_EQ(updates[0].actionNumber, 7u);
    EXPECT_FLOAT_EQ(updates[0].value, 4.0f);
}

TEST_F(NetworkSessionAction, EntityDestroyedDeliversActionNumber) {
    ASSERT_TRUE(connectAndHandshake());

    std::atomic<bool> received{false};
    uint64_t receivedEntityId = 0;
    uint64_t receivedActionNumber = 0;

    serverSession->setEntityDestroyedCallback([&](uint64_t entityId, uint64_t actionNumber) {
        receivedEntityId = entityId;
        receivedActionNumber = actionNumber;
        received.store(true, std::memory_order_release);
    });

    auto sendResult = clientSession->sendEntityDestroyed(5150, 77);
    ASSERT_TRUE(sendResult.success()) << sendResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for EntityDestroyed";
    EXPECT_EQ(receivedEntityId, 5150u);
    EXPECT_EQ(receivedActionNumber, 77u);
}

TEST_F(NetworkSessionAction, ComponentRequestsAndFanoutUseSeparateCallbacks) {
    ASSERT_TRUE(connectAndHandshake());
    std::atomic<uint64_t> addedAction{0};
    std::atomic<uint64_t> removedAction{0};
    std::atomic<unsigned> addedFanout{0};
    std::atomic<unsigned> removedFanout{0};
    std::atomic<uint64_t> addedRevision{0};
    std::atomic<uint64_t> removedRevision{0};
    constexpr uint64_t firstRevision = (uint64_t{1} << 36) + 12;
    const ComponentTypeHash typeHash{0x1234, 0x5678};
    serverSession->setComponentAddedRequestCallback([&](uint64_t entityId, const NetworkSession::ComponentGroupData& group,
                                                        uint64_t actionNumber) {
        EXPECT_EQ(entityId, 42u);
        EXPECT_EQ(group.typeHash, typeHash);
        addedAction.store(actionNumber, std::memory_order_release);
    });
    serverSession->setComponentRemovedRequestCallback([&](uint64_t entityId, ComponentTypeHash hash,
                                                          uint64_t actionNumber) {
        EXPECT_EQ(entityId, 42u);
        EXPECT_EQ(hash, typeHash);
        removedAction.store(actionNumber, std::memory_order_release);
    });
    serverSession->setComponentAddedCallback([&](uint64_t, const NetworkSession::ComponentGroupData&) { ++addedFanout; });
    serverSession->setComponentRemovedCallback([&](uint64_t, ComponentTypeHash) { ++removedFanout; });
    clientSession->setComponentAddedStateCallback(
        [&](uint64_t, const NetworkSession::ComponentGroupData&, uint64_t revision) { addedRevision.store(revision); });
    clientSession->setComponentRemovedStateCallback(
        [&](uint64_t, ComponentTypeHash, uint64_t revision) { removedRevision.store(revision); });
    NetworkSession::ComponentGroupData group;
    group.typeHash = typeHash;
    group.componentName = "Test";
    ASSERT_TRUE(clientSession->sendComponentAdded(42, group, 71).success());
    ASSERT_TRUE(clientSession->sendComponentRemoved(42, typeHash, 72).success());
    ASSERT_TRUE(clientSession->sendComponentAdded(42, group).success());
    ASSERT_TRUE(clientSession->sendComponentRemoved(42, typeHash).success());
    ASSERT_TRUE(serverSession->sendComponentAdded(42, group, 0, firstRevision).success());
    ASSERT_TRUE(serverSession->sendComponentRemoved(42, typeHash, 0, firstRevision + 1).success());

    for (int attempt = 0; attempt < 200 &&
         (addedAction.load(std::memory_order_acquire) != 71 || removedAction.load(std::memory_order_acquire) != 72 ||
          addedFanout.load() != 1 || removedFanout.load() != 1 || removedRevision.load() == 0); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(addedAction.load(), 71u);
    EXPECT_EQ(removedAction.load(), 72u);
    EXPECT_EQ(addedFanout.load(), 1u);
    EXPECT_EQ(removedFanout.load(), 1u);
    EXPECT_EQ(addedRevision.load(), firstRevision);
    EXPECT_EQ(removedRevision.load(), firstRevision + 1);
}

TEST_F(NetworkSessionAction, ActionOutcomeRoundTripsEveryField) {
    ASSERT_TRUE(connectAndHandshake());

    std::atomic<bool> received{false};
    NetworkSession::ActionOutcomeData receivedOutcome;

    clientSession->setActionOutcomeCallback([&](const NetworkSession::ActionOutcomeData& outcome) {
        receivedOutcome = outcome;
        received.store(true, std::memory_order_release);
    });

    NetworkSession::ActionOutcomeData outcome;
    outcome.actionNumber = 314;
    outcome.ownAction = true;
    outcome.kind = NetworkSession::ActionKind::SetProperty;
    outcome.entityId = 2718;
    outcome.propertyHash = PropertyHash{0x0102030405060708ULL, 0x1112131415161718ULL};
    outcome.result = NetworkSession::ActionResult::Lost;
    outcome.revision = 55;
    outcome.hasValue = true;
    outcome.expectedType = PropertyType::Vec3;
    outcome.value = PropertyValue{Vec3{1.0f, -2.0f, 3.5f}};
    outcome.componentTypeHash = ComponentTypeHash{0x1234, 0x5678};
    outcome.hasComponentPresence = true;
    outcome.componentPresent = true;

    auto sendResult = serverSession->sendActionOutcome(outcome);
    ASSERT_TRUE(sendResult.success()) << sendResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for ActionOutcome";
    EXPECT_EQ(receivedOutcome.actionNumber, 314u);
    EXPECT_TRUE(receivedOutcome.ownAction);
    EXPECT_EQ(receivedOutcome.kind, NetworkSession::ActionKind::SetProperty);
    EXPECT_EQ(receivedOutcome.entityId, 2718u);
    EXPECT_EQ(receivedOutcome.propertyHash, outcome.propertyHash);
    EXPECT_EQ(receivedOutcome.componentTypeHash, outcome.componentTypeHash);
    EXPECT_TRUE(receivedOutcome.hasComponentPresence);
    EXPECT_TRUE(receivedOutcome.componentPresent);
    EXPECT_EQ(receivedOutcome.result, NetworkSession::ActionResult::Lost);
    EXPECT_EQ(receivedOutcome.revision, 55u);
    EXPECT_TRUE(receivedOutcome.hasValue);
    EXPECT_EQ(receivedOutcome.expectedType, PropertyType::Vec3);
    ASSERT_TRUE(std::holds_alternative<Vec3>(receivedOutcome.value));
    EXPECT_FLOAT_EQ(std::get<Vec3>(receivedOutcome.value).x, 1.0f);
    EXPECT_FLOAT_EQ(std::get<Vec3>(receivedOutcome.value).y, -2.0f);
    EXPECT_FLOAT_EQ(std::get<Vec3>(receivedOutcome.value).z, 3.5f);
}

TEST_F(NetworkSessionAction, ActionOutcomeRoundTripsEveryResultAndKind) {
    ASSERT_TRUE(connectAndHandshake());

    std::atomic<int> receivedCount{0};
    std::vector<NetworkSession::ActionOutcomeData> receivedOutcomes;
    std::mutex receivedMutex;

    clientSession->setActionOutcomeCallback([&](const NetworkSession::ActionOutcomeData& outcome) {
        std::lock_guard<std::mutex> lock(receivedMutex);
        receivedOutcomes.push_back(outcome);
        receivedCount.fetch_add(1, std::memory_order_release);
    });

    const std::vector<NetworkSession::ActionResult> results = {
        NetworkSession::ActionResult::Accepted, NetworkSession::ActionResult::Lost,
        NetworkSession::ActionResult::Rejected, NetworkSession::ActionResult::Refused,
        NetworkSession::ActionResult::NeverArrived, NetworkSession::ActionResult::Pending};

    for (size_t index = 0; index < results.size(); ++index) {
        NetworkSession::ActionOutcomeData outcome;
        outcome.actionNumber = index + 1;
        outcome.ownAction = false;
        outcome.kind = NetworkSession::ActionKind::DestroyEntity;
        if (index == 0) {
            outcome.kind = NetworkSession::ActionKind::AddComponent;
        } else if (index == 1) {
            outcome.kind = NetworkSession::ActionKind::RemoveComponent;
        }
        outcome.entityId = 900 + index;
        outcome.result = results[index];
        outcome.revision = 0;
        outcome.hasValue = false;
        ASSERT_TRUE(serverSession->sendActionOutcome(outcome).success());
    }

    for (int attempt = 0; attempt < 200 && receivedCount.load(std::memory_order_acquire) < 6; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    std::lock_guard<std::mutex> lock(receivedMutex);
    ASSERT_EQ(receivedOutcomes.size(), results.size());

    for (size_t index = 0; index < results.size(); ++index) {
        EXPECT_EQ(receivedOutcomes[index].actionNumber, index + 1);
        EXPECT_FALSE(receivedOutcomes[index].ownAction);
        NetworkSession::ActionKind expectedKind = NetworkSession::ActionKind::DestroyEntity;
        if (index == 0) {
            expectedKind = NetworkSession::ActionKind::AddComponent;
        } else if (index == 1) {
            expectedKind = NetworkSession::ActionKind::RemoveComponent;
        }
        EXPECT_EQ(receivedOutcomes[index].kind, expectedKind);
        EXPECT_EQ(receivedOutcomes[index].entityId, 900 + index);
        EXPECT_EQ(receivedOutcomes[index].result, results[index]);
        EXPECT_FALSE(receivedOutcomes[index].hasValue);
    }
}

TEST_F(NetworkSessionAction, ActionStatusRequestRoundTripsEveryField) {
    ASSERT_TRUE(connectAndHandshake());

    std::atomic<bool> received{false};
    NetworkSession::ActionStatusRequestData receivedRequest;

    serverSession->setActionStatusRequestCallback([&](const NetworkSession::ActionStatusRequestData& request) {
        receivedRequest = request;
        received.store(true, std::memory_order_release);
    });

    NetworkSession::ActionStatusRequestData request;
    request.actionNumber = 4242;
    request.kind = NetworkSession::ActionKind::RemoveComponent;
    request.entityId = 616;
    request.propertyHash = PropertyHash{0xDEADBEEF00000001ULL, 0x00000002CAFEF00DULL};
    request.componentTypeHash = ComponentTypeHash{0x12345678ULL, 0xabcdefULL};

    auto sendResult = clientSession->sendActionStatusRequest(request);
    ASSERT_TRUE(sendResult.success()) << sendResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for ActionStatusRequest";
    EXPECT_EQ(receivedRequest.actionNumber, 4242u);
    EXPECT_EQ(receivedRequest.kind, NetworkSession::ActionKind::RemoveComponent);
    EXPECT_EQ(receivedRequest.entityId, 616u);
    EXPECT_EQ(receivedRequest.componentTypeHash, request.componentTypeHash);
    EXPECT_EQ(receivedRequest.propertyHash, request.propertyHash);
}

TEST_F(NetworkSessionAction, VoteRequestRoundTripsEveryField) {
    ASSERT_TRUE(connectAndHandshake());

    std::atomic<bool> received{false};
    NetworkSession::VoteRequestData receivedRequest;

    clientSession->setVoteRequestCallback([&](const NetworkSession::VoteRequestData& request) {
        receivedRequest = request;
        received.store(true, std::memory_order_release);
    });

    NetworkSession::VoteRequestData request;
    request.voteId = 81;
    request.kind = NetworkSession::ActionKind::SetProperty;
    request.entityId = 1999;
    request.propertyHash = PropertyHash{0x0F0F0F0F0F0F0F0FULL, 0xF0F0F0F0F0F0F0F0ULL};
    request.revision = 123456789012ULL;

    auto sendResult = serverSession->sendVoteRequest(request);
    ASSERT_TRUE(sendResult.success()) << sendResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for VoteRequest";
    EXPECT_EQ(receivedRequest.voteId, 81u);
    EXPECT_EQ(receivedRequest.kind, NetworkSession::ActionKind::SetProperty);
    EXPECT_EQ(receivedRequest.entityId, 1999u);
    EXPECT_EQ(receivedRequest.propertyHash, request.propertyHash);
    EXPECT_EQ(receivedRequest.revision, 123456789012ULL);
}

TEST_F(NetworkSessionAction, VoteAnswerRoundTripsEveryField) {
    ASSERT_TRUE(connectAndHandshake());

    std::atomic<int> receivedCount{0};
    std::vector<std::pair<uint64_t, bool>> receivedAnswers;
    std::mutex receivedMutex;

    serverSession->setVoteAnswerCallback([&](uint64_t voteId, bool possible) {
        std::lock_guard<std::mutex> lock(receivedMutex);
        receivedAnswers.emplace_back(voteId, possible);
        receivedCount.fetch_add(1, std::memory_order_release);
    });

    ASSERT_TRUE(clientSession->sendVoteAnswer(81, true).success());
    ASSERT_TRUE(clientSession->sendVoteAnswer(82, false).success());

    for (int attempt = 0; attempt < 200 && receivedCount.load(std::memory_order_acquire) < 2; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    std::lock_guard<std::mutex> lock(receivedMutex);
    ASSERT_EQ(receivedAnswers.size(), 2u);
    EXPECT_EQ(receivedAnswers[0].first, 81u);
    EXPECT_TRUE(receivedAnswers[0].second);
    EXPECT_EQ(receivedAnswers[1].first, 82u);
    EXPECT_FALSE(receivedAnswers[1].second);
}

TEST_F(NetworkSessionAction, PropertyRevisionSnapshotRoundTripsEveryEntry) {
    ASSERT_TRUE(connectAndHandshake());

    std::atomic<bool> received{false};
    std::vector<NetworkSession::PropertyRevisionData> receivedRevisions;

    clientSession->setPropertyRevisionSnapshotCallback(
        [&](const std::vector<NetworkSession::PropertyRevisionData>& revisions) {
            receivedRevisions = revisions;
            received.store(true, std::memory_order_release);
        });

    std::vector<NetworkSession::PropertyRevisionData> revisions;

    for (uint64_t index = 0; index < 3; ++index) {
        NetworkSession::PropertyRevisionData revision;
        revision.propertyHash = PropertyHash{0x100 + index, 0x200 + index};
        revision.revision = 10 * (index + 1);
        revisions.push_back(revision);
    }

    auto sendResult = serverSession->sendPropertyRevisionSnapshot(revisions);
    ASSERT_TRUE(sendResult.success()) << sendResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for PropertyRevisionSnapshot";
    ASSERT_EQ(receivedRevisions.size(), revisions.size());

    for (size_t index = 0; index < revisions.size(); ++index) {
        EXPECT_EQ(receivedRevisions[index].propertyHash, revisions[index].propertyHash);
        EXPECT_EQ(receivedRevisions[index].revision, revisions[index].revision);
    }
}

TEST_F(NetworkSessionAction, SceneEditPermissionResponseRoundTripsEveryField) {
    ASSERT_TRUE(connectAndHandshake());

    std::atomic<bool> received{false};
    uint64_t receivedRequestId = 0;
    uint64_t receivedRespondingSessionId = 0;
    bool receivedGranted = false;
    bool receivedIsNewGrant = false;

    clientSession->setSceneEditPermissionResponseCallback(
        [&](uint64_t requestId, uint64_t respondingSessionId, bool granted, bool isNewGrant) {
            receivedRequestId = requestId;
            receivedRespondingSessionId = respondingSessionId;
            receivedGranted = granted;
            receivedIsNewGrant = isNewGrant;
            received.store(true, std::memory_order_release);
        });

    auto sendResult = serverSession->sendSceneEditPermissionResponse(46, 210, true, true);
    ASSERT_TRUE(sendResult.success()) << sendResult.errorMessage;

    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for SceneEditPermissionResponse";
    EXPECT_EQ(receivedRequestId, 46u);
    EXPECT_EQ(receivedRespondingSessionId, 210u);
    EXPECT_TRUE(receivedGranted);
    EXPECT_TRUE(receivedIsNewGrant);
}

TEST_F(NetworkSessionAction, HeartbeatResponseReachesSessionManagerCallbackWithOwnTimestamp) {
    auto serverSessionManager = std::make_unique<SessionManager>(serverManager.get(), 8);
    auto clientSessionManager = std::make_unique<SessionManager>(clientManager.get(), 8);
    SessionHandle serverHandle;

    std::thread serverThread([&]() {
        serverConnectionHandle = server->accept();

        if (serverConnectionHandle.valid()) {
            serverHandle = serverSessionManager->createSession(serverConnectionHandle);
        }

        if (serverHandle.valid()) {
            serverSessionManager->startSession(serverHandle);
        }
    });

    clientConnectionHandle = clientManager->openLocalConnection(endpoint);
    bool clientConnected = false;

    if (clientConnectionHandle.valid()) {
        clientConnected = clientConnectionHandle.connect().success();
    }

    serverThread.join();
    ASSERT_TRUE(clientConnected);
    ASSERT_TRUE(serverHandle.valid());

    SessionHandle clientHandle = clientSessionManager->createSession(clientConnectionHandle);
    ASSERT_TRUE(clientHandle.valid());

    for (int attempt = 0; attempt < 100 && (!clientHandle.isConnected() || !serverHandle.isConnected()); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(clientHandle.isConnected() && serverHandle.isConnected());

    std::atomic<bool> received{false};
    uint64_t echoedTimestamp = 0;

    auto callbackResult = clientSessionManager->setHeartbeatResponseCallback(
        clientHandle, [&](uint64_t clientTimestamp, uint64_t serverTime) {
            echoedTimestamp = clientTimestamp;
            received.store(true, std::memory_order_release);
        });
    ASSERT_TRUE(callbackResult.success()) << callbackResult.errorMessage;
    ASSERT_TRUE(clientSessionManager->startSession(clientHandle).success());

    auto handshakeResult = clientHandle.performHandshake("sdk", "test-client", std::vector<uint8_t>(16, 0x01));
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    // sendHeartbeat refuses until the client has the handshake response, so it is retried until it sends.
    uint64_t sentAfter = 0;
    uint64_t sentBefore = 0;
    bool heartbeatSent = false;

    for (int attempt = 0; attempt < 200 && !heartbeatSent; ++attempt) {
        sentBefore = getCurrentTimestampMicros();
        heartbeatSent = clientHandle.sendHeartbeat().success();
        sentAfter = getCurrentTimestampMicros();

        if (!heartbeatSent) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    ASSERT_TRUE(heartbeatSent);
    ASSERT_TRUE(waitFor(received)) << "Timed out waiting for HeartbeatResponse";
    EXPECT_GE(echoedTimestamp, sentBefore);
    EXPECT_LE(echoedTimestamp, sentAfter);

    clientSessionManager.reset();
    serverSessionManager.reset();
}

TEST_F(NetworkSessionAction, HandshakeReceivedBeforeStartSessionWaitsForTheOwnersCallback) {
    auto serverSessionManager = std::make_unique<SessionManager>(serverManager.get(), 8);
    auto clientSessionManager = std::make_unique<SessionManager>(clientManager.get(), 8);
    SessionHandle serverHandle;

    std::thread serverThread([&]() {
        serverConnectionHandle = server->accept();

        if (serverConnectionHandle.valid()) {
            serverHandle = serverSessionManager->createSession(serverConnectionHandle);
        }
    });

    clientConnectionHandle = clientManager->openLocalConnection(endpoint);
    bool clientConnected = false;

    if (clientConnectionHandle.valid()) {
        clientConnected = clientConnectionHandle.connect().success();
    }

    serverThread.join();
    ASSERT_TRUE(clientConnected);
    ASSERT_TRUE(serverHandle.valid());

    SessionHandle clientHandle = clientSessionManager->createSession(clientConnectionHandle);
    ASSERT_TRUE(clientHandle.valid());

    std::atomic<bool> clientAnswered{false};
    auto clientCallbackResult = clientSessionManager->setHandshakeCallback(
        clientHandle, [&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                          const std::vector<uint8_t>&, const std::string&) {
            clientAnswered.store(true, std::memory_order_release);
        });
    ASSERT_TRUE(clientCallbackResult.success()) << clientCallbackResult.errorMessage;
    ASSERT_TRUE(clientSessionManager->startSession(clientHandle).success());

    for (int attempt = 0; attempt < 100 && (!clientHandle.isConnected() || !serverHandle.isConnected()); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(clientHandle.isConnected() && serverHandle.isConnected());

    const uint64_t receivedBefore = serverManager->getManagerMetrics().totalMessagesReceived;
    auto handshakeResult = clientHandle.performHandshake("sdk", "early-client", std::vector<uint8_t>(16, 0x01));
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    for (int attempt = 0;
         attempt < 200 && serverManager->getManagerMetrics().totalMessagesReceived == receivedBefore; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_GT(serverManager->getManagerMetrics().totalMessagesReceived, receivedBefore);

    EXPECT_FALSE(waitFor(clientAnswered, 200)) << "the server session answered before it was started";

    std::atomic<bool> serverSawHandshake{false};
    std::string seenClientId;
    auto callbackResult = serverSessionManager->setHandshakeCallback(
        serverHandle, [&](const std::string&, const std::string& clientId, const std::vector<uint8_t>&,
                          const std::vector<uint8_t>&, const std::string&) {
            seenClientId = clientId;
            serverSawHandshake.store(true, std::memory_order_release);
        });
    ASSERT_TRUE(callbackResult.success()) << callbackResult.errorMessage;
    ASSERT_TRUE(serverSessionManager->startSession(serverHandle).success());

    ASSERT_TRUE(waitFor(serverSawHandshake)) << "the handshake received before startSession never reached its callback";
    EXPECT_EQ(seenClientId, "early-client");
    EXPECT_TRUE(waitFor(clientAnswered));

    clientSessionManager.reset();
    serverSessionManager.reset();
}
