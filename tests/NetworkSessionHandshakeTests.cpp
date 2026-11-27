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
#include <chrono>
#include <condition_variable>
#include <format>
#include <future>
#include <limits>
#include <mutex>
#include <semaphore>
#include <thread>
#include <vector>

#include "../src/Networking/Protocol/MessageSerializer.h"
#include "../src/Networking/Protocol/PlatformMessage.h"
#include "../src/Networking/Session/NetworkSession.h"
#include "../src/Networking/Transport/ConnectionHandle.h"
#include "../src/Networking/Transport/ConnectionManager.h"
#include "../src/Networking/Transport/LocalServer.h"
#include "StateTestCodec.h"

using namespace EntropyEngine::Networking;

namespace {
const std::vector<uint8_t> LAUNCH_ID(16, 0x5A);

Result<std::vector<uint8_t>> serializeContractStateSnapshot(const NetworkSession::ContractStateSnapshot& snapshot) {
    (void)snapshot;
    capnp::MallocMessageBuilder builder;
    auto root = builder.getRoot<capnp::AnyPointer>().initAsAnyStruct(1, 1);
    root.getDataSection()[0] = 120;
    root.getPointerSection()[0].initAsAnyStruct(2, 3);
    return serialize(builder);
}

NetworkSession::ContractCommandFrame contractCall(const std::vector<uint8_t>& payload) {
    return {
        .requestId = 7,
        .operationId = 42,
        .targetCanvas = "canvas-b",
        .targetApp = "gallery",
        .schemaDigest = std::string(64, 'a'),
        .resource = "exhibit",
        .audience = "public",
        .payload = payload
    };
}

void populateContractCall(Protocol::ContractCommand::Builder wire, const NetworkSession::ContractCommandFrame& call) {
    wire.setRequestId(call.requestId);
    wire.setOperationId(call.operationId);
    wire.setTargetCanvas(call.targetCanvas);
    wire.setTargetApp(call.targetApp);
    wire.setSchemaDigest(call.schemaDigest);
    wire.setResource(call.resource);
    wire.setAudience(call.audience);
    wire.setPayload(kj::arrayPtr(call.payload.data(), call.payload.size()));
    wire.setExpiresAtUnixMs(call.expiresAtUnixMs);
}

NetworkSession::PortalAssetRangeRequest portalAssetRangeRequest() {
    NetworkSession::PortalAssetRangeRequest request{
        .share = {"canvas-a", "org.volary.gallery", std::string(64, 'a'), "exhibit/42", "public", 42, {4, 2}},
        .requestId = 7,
        .offset = NetworkSession::CONTRACT_ASSET_RANGE_BYTES
    };
    request.assetId[0] = 9;
    return request;
}

void populatePortalAssetRangeRequest(Protocol::PortalAssetRangeRequest::Builder wire,
                                    const NetworkSession::PortalAssetRangeRequest& request) {
    const auto& share = request.share;
    wire.setRequestId(request.requestId);
    wire.setOrigin(share.origin);
    wire.setAppId(share.appId);
    wire.setSchemaDigest(share.schemaDigest);
    wire.setResource(share.resource);
    wire.setAudience(share.audience);
    wire.setOperationId(share.operationId);
    wire.setPublicationGeneration(share.publicationGeneration);
    auto field = wire.initField(share.field.size());
    for (size_t index = 0; index < share.field.size(); ++index) {
        field.set(index, share.field[index]);
    }

    wire.setAssetId(kj::arrayPtr(request.assetId.data(), request.assetId.size()));
    wire.setOffset(request.offset);
    wire.setById(request.byId);
}
}

/**
 * Tests for handshake protocol in NetworkSession
 * Uses cross-platform LocalServer for local IPC
 */
class NetworkSessionHandshakeTests : public ::testing::Test
{
protected:
    void SetUp() override {
        endpoint = "/tmp/entropy_handshake_test_" + std::to_string(getTestCounter()) + ".sock";

        serverMgr = std::make_unique<ConnectionManager>(8);
        clientMgr = std::make_unique<ConnectionManager>(8);

        server = createLocalServer(serverMgr.get(), endpoint);
        auto listenRes = server->listen();
        ASSERT_TRUE(listenRes.success()) << "Server listen failed: " << listenRes.errorMessage;
    }

    void TearDown() override {
        // Join session workers before closing transports, including a worker that is disconnecting.
        clientSession.reset();
        serverSession.reset();

        // Now safe to close connection handles (which may destroy the underlying connections)
        if (clientConnHandle.valid()) {
            clientConnHandle.close();
        }
        if (serverConnHandle.valid()) {
            serverConnHandle.close();
        }

        // Clean up server
        if (server) {
            server->close();
        }

        // Clean up managers
        clientMgr.reset();
        serverMgr.reset();
    }

    static uint64_t getTestCounter() {
        static std::atomic<uint64_t> counter{0};
        return counter.fetch_add(1, std::memory_order_relaxed);
    }

    bool connectSessions(const std::string& serverDigest = {}, const std::string& clientDigest = {},
                         bool useAutomaticServerHandshake = true, bool startClient = true) {
        // Start server accept in background
        std::thread serverThread([this]() { serverConnHandle = server->accept(); });

        // Connect client
        clientConnHandle = clientMgr->openLocalConnection(endpoint);
        if (!clientConnHandle.valid()) {
            if (serverThread.joinable()) serverThread.join();
            return false;
        }

        auto connectRes = clientConnHandle.connect();
        if (!connectRes.success()) {
            if (serverThread.joinable()) serverThread.join();
            return false;
        }

        // Wait for server to accept
        serverThread.join();
        if (!serverConnHandle.valid()) {
            return false;
        }

        // Wait for connections to establish
        for (int i = 0; i < 100 && (!clientConnHandle.isConnected() || !serverConnHandle.isConnected()); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        if (!clientConnHandle.isConnected() || !serverConnHandle.isConnected()) {
            return false;
        }

        // Get NetworkConnection pointers and create NetworkSession instances
        auto* serverConn = serverMgr->getConnectionPointer(serverConnHandle);
        auto* clientConn = clientMgr->getConnectionPointer(clientConnHandle);

        if (!serverConn || !clientConn) {
            return false;
        }

        serverSession = std::make_unique<NetworkSession>(serverConn, nullptr, nullptr, serverDigest);
        clientSession = std::make_unique<NetworkSession>(clientConn, nullptr, nullptr, clientDigest);

        // Set up callbacks manually (SessionManager does this automatically in production)
        if (useAutomaticServerHandshake) {
            serverSession->setupCallbacks();
        }

        if (startClient) {
            clientSession->setupCallbacks();
        }

        return true;
    }

    std::string endpoint;
    std::unique_ptr<ConnectionManager> serverMgr;
    std::unique_ptr<ConnectionManager> clientMgr;
    std::unique_ptr<LocalServer> server;
    ConnectionHandle serverConnHandle;
    ConnectionHandle clientConnHandle;
    std::unique_ptr<NetworkSession> serverSession;
    std::unique_ptr<NetworkSession> clientSession;
};

TEST_F(NetworkSessionHandshakeTests, ConfiguredSessionRejectsSignedOfferInOrdinaryHandshake) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto codec = std::make_shared<StateTestCodec>();
    auto refused = std::make_shared<std::promise<std::string>>();
    auto refusal = refused->get_future();
    std::atomic<bool> handled{false};
    serverSession->setHandshakeExchangeHandler([&handled](std::span<const uint8_t>,
                                                           const NetworkSession::HandshakeExchangeContext&) {
        handled.store(true);
        return Result<NetworkSession::HandshakeExchangeStep>::ok({{}, false});
    }, codec);
    serverSession->setupCallbacks();
    clientConnHandle.setMessageCallback([codec, refused](const std::vector<uint8_t>& data) {
        const auto words = deserialize(data);
        ASSERT_TRUE(words.success());
        capnp::FlatArrayMessageReader reader(words.value);
        const auto decoded = codec->decode(reader);
        ASSERT_TRUE(decoded.success());
        ASSERT_TRUE(decoded.value.has_value());
        ASSERT_EQ(decoded.value->kind, SessionProtocolKind::Reply);
        refused->set_value(decoded.value->body.as<Protocol::HandshakeResponse>().getErrorMessage().cStr());
    });

    capnp::MallocMessageBuilder builder;
    auto request = Protocol::PlatformMessage::init(builder).initHandshake();
    request.setProtocolVersion(SESSION_PROTOCOL_VERSION);
    const uint8_t exchange = 1;
    request.setContractExchange(kj::arrayPtr(&exchange, 1));
    const auto serialized = serialize(builder);
    ASSERT_TRUE(serialized.success());
    ASSERT_TRUE(clientConnHandle.send(serialized.value).success());
    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), "Contract handshake requires the session protocol");
    EXPECT_FALSE(handled.load());
    EXPECT_FALSE(serverSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, ConfiguredServerRejectsSignedHelloWithUnsupportedBodyVersion) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto codec = std::make_shared<StateTestCodec>();
    const auto refused = std::make_shared<std::promise<std::string>>();
    auto refusal = refused->get_future();
    serverSession->setHandshakeExchangeHandler([](std::span<const uint8_t>, const auto&) {
        ADD_FAILURE() << "Unsupported handshake version reached the contract verifier";
        return Result<NetworkSession::HandshakeExchangeStep>::err(NetworkError::HandshakeFailed);
    }, codec);
    serverSession->setHandshakeAdmissionCallback([](const auto&) {
        ADD_FAILURE() << "Unsupported handshake version reached admission";
        return Result<void>::ok();
    });
    serverSession->setupCallbacks();
    clientConnHandle.setMessageCallback([codec, refused](const std::vector<uint8_t>& data) {
        const auto words = deserialize(data);
        ASSERT_TRUE(words.success());
        capnp::FlatArrayMessageReader reader(words.value);
        const auto decoded = codec->decode(reader);
        ASSERT_TRUE(decoded.success());
        ASSERT_TRUE(decoded.value.has_value());
        ASSERT_EQ(decoded.value->kind, SessionProtocolKind::Reply);
        const auto response = decoded.value->body.as<Protocol::HandshakeResponse>();
        EXPECT_FALSE(response.getSuccess());
        refused->set_value(response.getErrorMessage().cStr());
    });

    const auto encoded = codec->encode(SessionProtocolKind::Hello, [](capnp::AnyStruct::Builder body) {
        auto hello = body.as<Protocol::Handshake>();
        hello.setProtocolVersion(SESSION_PROTOCOL_VERSION + 1);
        hello.setClientType("sdk");
        hello.setClientId("app");
        hello.setLaunchId(kj::arrayPtr(LAUNCH_ID.data(), LAUNCH_ID.size()));
        const uint8_t offer = 1;
        hello.setContractExchange(kj::arrayPtr(&offer, 1));
    });
    ASSERT_TRUE(encoded.success());
    ASSERT_TRUE(clientConnHandle.send(encoded.value).success());
    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), "Invalid contract handshake request envelope");
    EXPECT_FALSE(serverSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, UnconfiguredServerClosesOrdinaryHandshakeWithSignedOffer) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto disconnected = std::make_shared<std::promise<ConnectionState>>();
    auto termination = disconnected->get_future();
    serverSession->setDisconnectCallback([disconnected](ConnectionState state, const std::string&) {
        disconnected->set_value(state);
    });
    serverSession->setupCallbacks();
    clientConnHandle.setMessageCallback([](const std::vector<uint8_t>&) {
        ADD_FAILURE() << "Signed refusal was sent without a session codec";
    });

    capnp::MallocMessageBuilder builder;
    auto request = Protocol::PlatformMessage::init(builder).initHandshake();
    request.setProtocolVersion(SESSION_PROTOCOL_VERSION);
    const uint8_t exchange = 1;
    request.setContractExchange(kj::arrayPtr(&exchange, 1));
    const auto wireRequest = serialize(builder);
    ASSERT_TRUE(wireRequest.success());
    ASSERT_TRUE(clientConnHandle.send(wireRequest.value).success());
    ASSERT_EQ(termination.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(termination.get(), ConnectionState::Disconnected);
    EXPECT_FALSE(serverSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, ConfiguredServerRejectsReplyWhileAwaitingProof) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto codec = std::make_shared<StateTestCodec>();
    const auto challenged = std::make_shared<std::promise<void>>();
    auto challenge = challenged->get_future();
    auto refused = std::make_shared<std::promise<std::string>>();
    auto refusal = refused->get_future();
    serverSession->setHandshakeExchangeHandler([](std::span<const uint8_t>,
                                                   const NetworkSession::HandshakeExchangeContext&) {
        return Result<NetworkSession::HandshakeExchangeStep>::ok({{2}, false});
    }, codec);
    serverSession->setHandshakeAdmissionCallback([](const NetworkSession::HandshakeExchangeContext&) {
        return Result<void>::ok();
    });
    serverSession->setupCallbacks();
    clientConnHandle.setMessageCallback([codec, challenged, refused](const std::vector<uint8_t>& data) {
        const auto words = deserialize(data);
        ASSERT_TRUE(words.success());
        capnp::FlatArrayMessageReader reader(words.value);
        const auto decoded = codec->decode(reader);
        ASSERT_TRUE(decoded.success());
        ASSERT_TRUE(decoded.value.has_value());
        ASSERT_EQ(decoded.value->kind, SessionProtocolKind::Reply);
        const auto response = decoded.value->body.as<Protocol::HandshakeResponse>();
        EXPECT_FALSE(response.getSuccess());
        if (response.hasContractExchange()) {
            challenged->set_value();
        } else {
            refused->set_value(response.getErrorMessage().cStr());
        }
    });

    const auto request = codec->encode(SessionProtocolKind::Hello, [](capnp::AnyStruct::Builder body) {
        auto hello = body.as<Protocol::Handshake>();
        hello.setProtocolVersion(SESSION_PROTOCOL_VERSION);
        hello.setClientType("sdk");
        hello.setClientId("app");
        hello.setLaunchId(kj::arrayPtr(LAUNCH_ID.data(), LAUNCH_ID.size()));
        const uint8_t offer = 1;
        hello.setContractExchange(kj::arrayPtr(&offer, 1));
    });
    ASSERT_TRUE(request.success());
    ASSERT_TRUE(clientConnHandle.send(request.value).success());
    ASSERT_EQ(challenge.wait_for(std::chrono::seconds(2)), std::future_status::ready);

    const auto reply = codec->encode(SessionProtocolKind::Reply, [](capnp::AnyStruct::Builder) {
    });
    ASSERT_TRUE(reply.success());
    ASSERT_TRUE(clientConnHandle.send(reply.value).success());
    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), "Peer sent a handshake response during the server contract handshake");
    EXPECT_FALSE(serverSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, ContractHandshakeAdmitsAfterProofAndForwardsOnlyContractTraffic) {
    using Step = NetworkSession::HandshakeExchangeStep;
    using Context = NetworkSession::HandshakeExchangeContext;
    ASSERT_TRUE(connectSessions("core", "core", false, false));
    const auto manifest = std::make_shared<const std::string>(R"({"app":{"id":"contract-client"}})");
    const auto expectedBinding = clientMgr->getConnectionPointer(clientConnHandle)->contractChannelBinding(true);
    ASSERT_TRUE(expectedBinding.success()) << expectedBinding.errorMessage;

    const auto challengeReceived = std::make_shared<std::promise<void>>();
    auto challenge = challengeReceived->get_future();
    const auto sendProof = std::make_shared<std::binary_semaphore>(0);
    const auto serverAdmitted = std::make_shared<std::promise<std::vector<uint8_t>>>();
    auto serverToken = serverAdmitted->get_future();
    const auto clientAdmitted = std::make_shared<std::promise<std::vector<uint8_t>>>();
    auto clientToken = clientAdmitted->get_future();
    const auto heartbeatReceived = std::make_shared<std::promise<void>>();
    auto heartbeat = heartbeatReceived->get_future();
    const auto admissionValidated = std::make_shared<std::atomic<bool>>(false);
    const auto unexpectedPayloads = std::make_shared<std::atomic<int>>(0);
    const auto receivedSnapshots = std::make_shared<std::atomic<int>>(0);
    const auto snapshotReceived = std::make_shared<std::promise<NetworkSession::ContractStateSnapshot>>();
    auto receivedSnapshot = snapshotReceived->get_future();
    const auto removalReceived = std::make_shared<std::promise<NetworkSession::ContractStateSnapshot>>();
    auto receivedRemoval = removalReceived->get_future();

    serverSession->setContractStateSnapshotCallback([receivedSnapshots, snapshotReceived, removalReceived](
                                                         NetworkSession::ContractStateSnapshot snapshot) {
        const auto count = (*receivedSnapshots)++;
        if (count == 0) {
            snapshotReceived->set_value(std::move(snapshot));
        } else if (count == 1) {
            removalReceived->set_value(std::move(snapshot));
        }
    });
    serverSession->setRegisterSchemaResponseCallback([unexpectedPayloads](bool, const std::string&) {
        ++*unexpectedPayloads;
    });
    serverSession->setHeartbeatCallback([heartbeatReceived](uint64_t) {
        heartbeatReceived->set_value();
    });
    serverSession->setHandshakeExchangeHandler(
        [this, manifest, binding = expectedBinding.value, mintedToken = std::vector<uint8_t>{}](
            std::span<const uint8_t> data, const Context& context) mutable {
            EXPECT_FALSE(serverSession->isHandshakeComplete());
            EXPECT_TRUE(context.serverSide);
            EXPECT_EQ(context.clientType, "TestClient");
            EXPECT_EQ(context.clientId, "contract-client");
            EXPECT_EQ(context.launchId, LAUNCH_ID);
            EXPECT_EQ(context.manifest, *manifest);
            EXPECT_EQ(context.coreDescriptorDigest, "core");
            EXPECT_EQ(context.channelBinding, binding);
            EXPECT_EQ(context.instanceToken.size(), 32u);

            if (mintedToken.empty()) {
                EXPECT_EQ(data.front(), 1u);
                mintedToken = context.instanceToken;
                return Result<Step>::ok({{2}, false});
            }

            EXPECT_EQ(data.front(), 3u);
            EXPECT_EQ(context.instanceToken, mintedToken);
            return Result<Step>::ok({{4}, true});
        }, std::make_shared<StateTestCodec>());
    serverSession->setHandshakeAdmissionCallback([this, admissionValidated](const Context&) {
        EXPECT_FALSE(serverSession->isHandshakeComplete());
        EXPECT_FALSE(admissionValidated->exchange(true));
        return Result<void>::ok();
    });
    serverSession->setHandshakeCallback([serverAdmitted, admissionValidated](const std::string&, const std::string&,
                                            const std::vector<uint8_t>&, const std::vector<uint8_t>& token,
                                            const std::string&) {
        EXPECT_TRUE(*admissionValidated);
        serverAdmitted->set_value(token);
    });
    clientSession->setHandshakeExchangeHandler(
        [this, challengeReceived, sendProof, binding = expectedBinding.value](std::span<const uint8_t> data,
                                                                            const Context& context) {
            EXPECT_FALSE(clientSession->isHandshakeComplete());
            EXPECT_FALSE(context.serverSide);
            EXPECT_EQ(context.channelBinding, binding);
            EXPECT_EQ(context.instanceToken.size(), 32u);

            if (data.front() == 2) {
                challengeReceived->set_value();
                if (!sendProof->try_acquire_for(std::chrono::seconds(3))) {
                    return Result<Step>::err(NetworkError::HandshakeFailed, "Timed out waiting to send proof");
                }

                return Result<Step>::ok({{3}, false});
            }

            EXPECT_EQ(data.front(), 4u);
            return Result<Step>::ok({{}, true});
        }, std::make_shared<StateTestCodec>());
    clientSession->setHandshakeCallback([clientAdmitted](const std::string&, const std::string&,
                                            const std::vector<uint8_t>&, const std::vector<uint8_t>& token,
                                            const std::string&) {
        clientAdmitted->set_value(token);
    });

    serverSession->setupCallbacks();
    clientSession->setupCallbacks();

    capnp::MallocMessageBuilder builder;
    Protocol::PlatformMessage::init(builder).initRegisterSchemaResponse().setSuccess(true);
    const auto payload = serialize(builder);
    ASSERT_TRUE(payload.success());
    const NetworkSession::ContractStateSnapshot snapshot{42, "resource", "audience", payload.value};
    NetworkSession::ContractStateStreamFrame preAdmission{{42, "resource", "audience", {}},
        NetworkSession::ContractStateStreamKind::Renew, 0, 0, 1};
    EXPECT_EQ(clientSession->sendContractStateStream(preAdmission).error, NetworkError::HandshakeFailed);
    const auto snapshotFrame = serializeContractStateSnapshot(snapshot);
    ASSERT_TRUE(snapshotFrame.success());
    EXPECT_EQ(clientSession->sendContractStateSnapshot(snapshot).error, NetworkError::HandshakeFailed);
    ASSERT_TRUE(clientConnHandle.send(snapshotFrame.value).success());
    ASSERT_TRUE(clientConnHandle.send(payload.value).success());
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "contract-client", LAUNCH_ID, {}, *manifest, {1}).success());
    ASSERT_EQ(challenge.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_FALSE(serverSession->isHandshakeComplete());
    EXPECT_FALSE(clientSession->isHandshakeComplete());
    EXPECT_FALSE(clientSession->performHandshake("TestClient", "contract-client", LAUNCH_ID, {}, *manifest, {1}).success());
    EXPECT_FALSE(clientSession->performHandshake("TestClient", "contract-client", LAUNCH_ID).success());
    EXPECT_EQ(clientSession->sendContractStateSnapshot(snapshot).error, NetworkError::HandshakeFailed);
    const auto earlySnapshot = clientConnHandle.send(snapshotFrame.value);
    EXPECT_TRUE(clientConnHandle.send(payload.value).success());
    sendProof->release();
    ASSERT_TRUE(earlySnapshot.success());

    ASSERT_EQ(serverToken.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_EQ(clientToken.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(serverToken.get(), clientToken.get());
    EXPECT_TRUE(serverSession->isHandshakeComplete());
    EXPECT_TRUE(clientSession->isHandshakeComplete());

    const auto scene = clientSession->sendCreateSceneRequest("legacy scene", true);
    const auto asset = serverSession->sendAssetFetchChunk(1, 0, {1});
    const auto batch = clientSession->sendPropertyUpdateBatch(payload.value);
    clientSession->setBatchingEnabled(true);
    const auto property = clientSession->sendPropertyUpdate({}, PropertyType::Float32, PropertyValue{1.0f}, 0, 0, false);
    for (const auto* blocked : {&scene, &asset, &batch, &property}) {
        EXPECT_EQ(blocked->error, NetworkError::HandshakeFailed);
        EXPECT_EQ(blocked->errorMessage, "This operation requires an ordinary client session");
    }
    EXPECT_EQ(clientSession->getPendingPropertyUpdateCount(), 0u);

    const auto portalRequest = portalAssetRangeRequest();
    const NetworkSession::ContractAssetResponse portalResponse{portalRequest.requestId, false, 0, {}};
    EXPECT_EQ(serverSession->sendPortalAssetRangeRequest(portalRequest).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendPortalAssetRangeResponse(portalResponse).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendVisitRequest(7, "gallery").error, NetworkError::HandshakeFailed);
    EXPECT_EQ(serverSession->sendVisitResult(7, "gallery", true, {}).error, NetworkError::HandshakeFailed);
    const auto unexpectedPortalFrames = std::make_shared<std::atomic<unsigned>>(0);
    clientSession->setPortalAssetRangeRequestCallback([unexpectedPortalFrames](auto) {
        ++*unexpectedPortalFrames;
    });
    serverSession->setPortalAssetRangeResponseCallback([unexpectedPortalFrames](auto) {
        ++*unexpectedPortalFrames;
    });
    capnp::MallocMessageBuilder badPortalRequestBuilder;
    populatePortalAssetRangeRequest(Protocol::PlatformMessage::init(badPortalRequestBuilder).initPortalAssetRangeRequest(),
                                    portalRequest);
    const auto badPortalRequest = serialize(badPortalRequestBuilder);
    ASSERT_TRUE(badPortalRequest.success());
    ASSERT_TRUE(serverConnHandle.send(badPortalRequest.value).success());
    capnp::MallocMessageBuilder badPortalResponseBuilder;
    Protocol::PlatformMessage::init(badPortalResponseBuilder).initPortalAssetRangeResponse().setRequestId(portalRequest.requestId);
    const auto badPortalResponse = serialize(badPortalResponseBuilder);
    ASSERT_TRUE(badPortalResponse.success());
    ASSERT_TRUE(clientConnHandle.send(badPortalResponse.value).success());

    const auto assetRequestReceived = std::make_shared<std::promise<NetworkSession::ContractAssetRequest>>();
    auto assetRequestFuture = assetRequestReceived->get_future();
    clientSession->setContractAssetRequestCallback([assetRequestReceived](NetworkSession::ContractAssetRequest request) {
        assetRequestReceived->set_value(std::move(request));
    });
    const auto assetResponseReceived = std::make_shared<std::promise<NetworkSession::ContractAssetResponse>>();
    auto assetResponseFuture = assetResponseReceived->get_future();
    serverSession->setContractAssetResponseCallback([assetResponseReceived](NetworkSession::ContractAssetResponse response) {
        assetResponseReceived->set_value(std::move(response));
    });
    NetworkSession::ContractAssetRequest request{7, 42, "resource", "audience", {1, 2}, {}, 5};
    request.assetId[0] = 9;
    auto invalidRequest = request;
    invalidRequest.requestId = 0;
    EXPECT_EQ(serverSession->sendContractAssetRequest(invalidRequest).error, NetworkError::InvalidParameter);
    invalidRequest = request;
    invalidRequest.field.resize(17);
    EXPECT_EQ(serverSession->sendContractAssetRequest(invalidRequest).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(serverSession->sendContractAssetRequest(request).success());
    ASSERT_EQ(assetRequestFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto receivedRequest = assetRequestFuture.get();
    EXPECT_EQ(receivedRequest.requestId, request.requestId);
    EXPECT_EQ(receivedRequest.field, request.field);
    EXPECT_EQ(receivedRequest.assetId, request.assetId);
    EXPECT_EQ(receivedRequest.offset, request.offset);
    NetworkSession::ContractAssetResponse response{7, true, 8, {3, 4, 5}};
    auto invalidResponse = response;
    invalidResponse.data.resize(65537);
    EXPECT_EQ(clientSession->sendContractAssetResponse(invalidResponse).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(clientSession->sendContractAssetResponse(response).success());
    ASSERT_EQ(assetResponseFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto receivedResponse = assetResponseFuture.get();
    EXPECT_EQ(receivedResponse.requestId, response.requestId);
    EXPECT_EQ(receivedResponse.totalSize, response.totalSize);
    EXPECT_EQ(receivedResponse.data, response.data);
    EXPECT_EQ(unexpectedPortalFrames->load(), 0u);

    using StreamKind = NetworkSession::ContractStateStreamKind;
    const auto streamReceived = std::make_shared<std::promise<std::vector<NetworkSession::ContractStateStreamFrame>>>();
    auto streamFuture = streamReceived->get_future();
    const auto streams = std::make_shared<std::vector<NetworkSession::ContractStateStreamFrame>>();
    clientSession->setContractStateStreamCallback([streamReceived, streams](NetworkSession::ContractStateStreamFrame frame) {
        streams->push_back(std::move(frame));
        if (streams->size() == 11) {
            streamReceived->set_value(*streams);
        }
    });
    NetworkSession::ContractStateStreamFrame stream{{42, "resource", "audience", {}}, StreamKind::Baseline, 3, 0, 7};
    auto invalidStream = stream;
    invalidStream.requestId = 0;
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    invalidStream = stream;
    invalidStream.state.resource.assign(257, 'r');
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    invalidStream = stream;
    invalidStream.kind = StreamKind::Upsert;
    invalidStream.requestId = 0;
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    invalidStream = stream;
    invalidStream.state.operationId = 0;
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    invalidStream = stream;
    invalidStream.state.payload = std::vector<uint8_t>(1024 * 1024 + 8);
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);

    StateTestCodec stateCodec;
    SessionStateView invalidWire{};
    invalidWire.operationId = 42;
    invalidWire.resource = "resource";
    invalidWire.audience = "audience";
    invalidWire.kind = 99;
    invalidWire.generation = 3;
    invalidWire.requestId = 7;
    auto invalidBytes = stateCodec.encodeState(SessionProtocolKind::StateStream, invalidWire);
    ASSERT_TRUE(invalidBytes.success());
    ASSERT_TRUE(serverConnHandle.send(invalidBytes.value).success());
    invalidWire.kind = static_cast<uint16_t>(StreamKind::Baseline);
    invalidWire.resource = "";
    invalidBytes = stateCodec.encodeState(SessionProtocolKind::StateStream, invalidWire);
    ASSERT_TRUE(invalidBytes.success());
    ASSERT_TRUE(serverConnHandle.send(invalidBytes.value).success());

    capnp::MallocMessageBuilder malformedBuilder;
    auto malformedRoot = malformedBuilder.getRoot<capnp::AnyPointer>().initAsAnyStruct(1, 1);
    malformedRoot.getDataSection()[0] = 123;
    auto malformed = malformedRoot.getPointerSection()[0].initAs<Protocol::ContractStateStream>();
    malformed.setOperationId(42);
    malformed.setResource("resource");
    malformed.setAudience("audience");
    malformed.setKind(99);
    malformed.setGeneration(3);
    malformed.setRequestId(7);
    const auto malformedBytes = serialize(malformedBuilder);
    ASSERT_TRUE(malformedBytes.success());
    ASSERT_TRUE(serverConnHandle.send(malformedBytes.value).success());
    malformed.setKind(static_cast<uint16_t>(StreamKind::Baseline));
    malformed.setResource("");
    const auto invalidScopeBytes = serialize(malformedBuilder);
    ASSERT_TRUE(invalidScopeBytes.success());
    ASSERT_TRUE(serverConnHandle.send(invalidScopeBytes.value).success());
    malformed.setResource("resource");
    std::vector<uint8_t> oversized(1024 * 1024 + 8, 0);
    malformed.setPayload(kj::arrayPtr(oversized.data(), oversized.size()));
    const auto oversizedStreamBytes = serialize(malformedBuilder);
    ASSERT_TRUE(oversizedStreamBytes.success());
    ASSERT_TRUE(serverConnHandle.send(oversizedStreamBytes.value).success());

    const auto populateBaseline = [](Protocol::ContractStateStream::Builder wire) {
        wire.setOperationId(42);
        wire.setResource("resource");
        wire.setAudience("audience");
        wire.setKind(static_cast<uint16_t>(StreamKind::Baseline));
        wire.setGeneration(3);
        wire.setRequestId(7);
    };
    capnp::MallocMessageBuilder relayBuilder;
    auto message = Protocol::PlatformMessage::init(relayBuilder);
    auto relayWire = message.initContractRelayStream();
    populateBaseline(relayWire);
    const auto missingBinding = serialize(relayBuilder);
    ASSERT_TRUE(missingBinding.success());
    ASSERT_TRUE(serverConnHandle.send(missingBinding.value).success());

    const NetworkSession::ContractRelayBinding proof{"origin", "broadcaster", "destination",
        std::vector<uint8_t>(32, 1), std::vector<uint8_t>(64, 2), 1000, {{0, 2}, {1}}};
    const auto populateBinding = [&](Protocol::ContractRelayBinding::Builder binding) {
        binding.setOrigin(proof.origin);
        binding.setBroadcaster(proof.broadcaster);
        binding.setDestination(proof.destination);
        binding.setChallenge(kj::arrayPtr(proof.challenge.data(), proof.challenge.size()));
        binding.setSignature(kj::arrayPtr(proof.signature.data(), proof.signature.size()));
        binding.setExpiresAtUnixMs(proof.expiresAtUnixMs);
    };
    auto binding = relayWire.initRelay();
    populateBinding(binding);
    auto malformedFields = binding.initFields(2);
    malformedFields.init(0, 1).set(0, 0);
    auto overlappingPath = malformedFields.init(1, 2);
    overlappingPath.set(0, 0);
    overlappingPath.set(1, 1);
    const auto overlappingFields = serialize(relayBuilder);
    ASSERT_TRUE(overlappingFields.success());
    ASSERT_TRUE(serverConnHandle.send(overlappingFields.value).success());

    capnp::MallocMessageBuilder directBuilder;
    auto directRoot = directBuilder.getRoot<capnp::AnyPointer>().initAsAnyStruct(1, 1);
    directRoot.getDataSection()[0] = 123;
    auto directWithRelay = directRoot.getPointerSection()[0].initAs<Protocol::ContractStateStream>();
    populateBaseline(directWithRelay);
    populateBinding(directWithRelay.initRelay());
    const auto wrongDiscriminator = serialize(directBuilder);
    ASSERT_TRUE(wrongDiscriminator.success());
    ASSERT_TRUE(serverConnHandle.send(wrongDiscriminator.value).success());

    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());
    stream.kind = StreamKind::Renew;
    stream.generation = 0;
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());
    stream.kind = StreamKind::Upsert;
    stream.generation = 3;
    stream.revision = 1;
    stream.requestId = 0;
    stream.state.payload = payload.value;
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());
    stream.kind = StreamKind::Remove;
    stream.state.payload.clear();
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());
    stream.kind = StreamKind::Withdraw;
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());

    stream.kind = StreamKind::Baseline;
    stream.requestId = 9;
    stream.relay = proof;
    invalidStream = stream;
    invalidStream.relay->destination = invalidStream.relay->origin;
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    invalidStream = stream;
    invalidStream.relay->signature.pop_back();
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    invalidStream = stream;
    invalidStream.relay->fields = {{1}, {0}};
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    invalidStream = stream;
    invalidStream.relay->fields = {{0, 2}, {0, 2}};
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());

    stream.kind = StreamKind::Renew;
    stream.relay->fields.clear();
    stream.relay->signature.clear();
    stream.relay->expiresAtUnixMs = 0;
    invalidStream = stream;
    invalidStream.relay->challenge.assign(32, 0);
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());

    stream.kind = StreamKind::Withdraw;
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());
    stream.requestId = 0;
    stream.relay->challenge.clear();
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());

    stream.kind = StreamKind::Upsert;
    stream.state.payload = payload.value;
    invalidStream = stream;
    invalidStream.relay->fields = {{1}};
    EXPECT_EQ(serverSession->sendContractStateStream(invalidStream).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());
    stream.kind = StreamKind::Remove;
    stream.state.payload.clear();
    ASSERT_TRUE(serverSession->sendContractStateStream(stream).success());

    ASSERT_EQ(streamFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto receivedStreams = streamFuture.get();
    EXPECT_EQ(receivedStreams[0].kind, StreamKind::Baseline);
    EXPECT_TRUE(receivedStreams[0].state.removed);
    EXPECT_EQ(receivedStreams[0].state.streamGeneration, 3u);
    EXPECT_EQ(receivedStreams[0].requestId, 7u);
    EXPECT_EQ(receivedStreams[1].kind, StreamKind::Renew);
    EXPECT_EQ(receivedStreams[2].state.payload, payload.value);
    EXPECT_TRUE(receivedStreams[3].state.removed);
    EXPECT_TRUE(receivedStreams[4].state.removed);
    EXPECT_FALSE(receivedStreams[4].relay);
    EXPECT_EQ(receivedStreams[5].kind, StreamKind::Baseline);
    ASSERT_TRUE(receivedStreams[5].relay);
    EXPECT_EQ(receivedStreams[5].relay->origin, proof.origin);
    EXPECT_EQ(receivedStreams[5].relay->broadcaster, proof.broadcaster);
    EXPECT_EQ(receivedStreams[5].relay->destination, proof.destination);
    EXPECT_EQ(receivedStreams[5].relay->challenge, proof.challenge);
    EXPECT_EQ(receivedStreams[5].relay->signature, proof.signature);
    EXPECT_EQ(receivedStreams[5].relay->expiresAtUnixMs, proof.expiresAtUnixMs);
    EXPECT_EQ(receivedStreams[5].relay->fields, proof.fields);
    EXPECT_EQ(receivedStreams[6].kind, StreamKind::Renew);
    EXPECT_EQ(receivedStreams[7].kind, StreamKind::Withdraw);
    ASSERT_TRUE(receivedStreams[7].relay);
    EXPECT_EQ(receivedStreams[7].relay->challenge, proof.challenge);
    EXPECT_EQ(receivedStreams[8].kind, StreamKind::Withdraw);
    ASSERT_TRUE(receivedStreams[8].relay);
    EXPECT_TRUE(receivedStreams[8].relay->challenge.empty());
    EXPECT_EQ(receivedStreams[9].kind, StreamKind::Upsert);
    EXPECT_EQ(receivedStreams[9].state.payload, payload.value);
    EXPECT_EQ(receivedStreams[10].kind, StreamKind::Remove);

    auto invalidSnapshot = snapshot;
    invalidSnapshot.resource.clear();
    EXPECT_EQ(clientSession->sendContractStateSnapshot(invalidSnapshot).error, NetworkError::InvalidParameter);
    invalidSnapshot.resource.assign(257, 'r');
    EXPECT_EQ(clientSession->sendContractStateSnapshot(invalidSnapshot).error, NetworkError::InvalidParameter);
    invalidSnapshot.resource = snapshot.resource;
    invalidSnapshot.audience = std::string("a\0b", 3);
    EXPECT_EQ(clientSession->sendContractStateSnapshot(invalidSnapshot).error, NetworkError::InvalidParameter);
    const auto invalidRouteFrame = serializeContractStateSnapshot(invalidSnapshot);
    ASSERT_TRUE(invalidRouteFrame.success());
    ASSERT_TRUE(clientConnHandle.send(invalidRouteFrame.value).success());

    invalidSnapshot.audience = snapshot.audience;
    invalidSnapshot.payload.clear();
    EXPECT_EQ(clientSession->sendContractStateSnapshot(invalidSnapshot).error, NetworkError::InvalidParameter);
    invalidSnapshot.removed = true;
    invalidSnapshot.payload = std::vector<uint8_t>(8);
    EXPECT_EQ(clientSession->sendContractStateSnapshot(invalidSnapshot).error, NetworkError::InvalidParameter);
    invalidSnapshot.removed = false;
    invalidSnapshot.payload = std::vector<uint8_t>(9);
    EXPECT_EQ(clientSession->sendContractStateSnapshot(invalidSnapshot).error, NetworkError::InvalidParameter);
    invalidSnapshot.payload = std::vector<uint8_t>(1024 * 1024 + 8);
    EXPECT_EQ(clientSession->sendContractStateSnapshot(invalidSnapshot).error, NetworkError::InvalidParameter);
    const auto oversizedPayloadFrame = serializeContractStateSnapshot(invalidSnapshot);
    ASSERT_TRUE(oversizedPayloadFrame.success());
    ASSERT_TRUE(clientConnHandle.send(oversizedPayloadFrame.value).success());

    ASSERT_TRUE(clientSession->sendContractStateSnapshot(snapshot).success());
    ASSERT_TRUE(clientConnHandle.send(payload.value).success());
    ASSERT_TRUE(clientSession->sendHeartbeat().success());
    ASSERT_EQ(heartbeat.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(*unexpectedPayloads, 0);
    EXPECT_EQ(*receivedSnapshots, 1);
    ASSERT_EQ(receivedSnapshot.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto actualSnapshot = receivedSnapshot.get();
    EXPECT_EQ(actualSnapshot.operationId, snapshot.operationId);
    EXPECT_EQ(actualSnapshot.resource, snapshot.resource);
    EXPECT_EQ(actualSnapshot.audience, snapshot.audience);
    EXPECT_EQ(actualSnapshot.payload, snapshot.payload);
    auto removal = snapshot;
    removal.payload.clear();
    removal.removed = true;
    ASSERT_TRUE(clientSession->sendContractStateSnapshot(removal).success());
    ASSERT_EQ(receivedRemoval.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(receivedRemoval.get().removed);
}

TEST_F(NetworkSessionHandshakeTests, PairedContractCommandsValidateAndRoundTrip) {
    using Frame = NetworkSession::ContractCommandFrame;
    using Kind = NetworkSession::ContractCommandKind;
    using Status = NetworkSession::ContractCommandStatus;
    using Step = NetworkSession::HandshakeExchangeStep;
    using Context = NetworkSession::HandshakeExchangeContext;
    ASSERT_TRUE(connectSessions({}, {}, false, false));

    serverSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context&) {
        if (data.front() == 1) {
            return Result<Step>::ok({{2}, false});
        }

        return Result<Step>::ok({{4}, true});
    }, std::make_shared<StateTestCodec>());
    serverSession->setHandshakeAdmissionCallback([](const Context&) {
        return Result<void>::ok();
    });
    clientSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context&) {
        if (data.front() == 2) {
            return Result<Step>::ok({{3}, false});
        }

        return Result<Step>::ok({{}, true});
    }, std::make_shared<StateTestCodec>());
    const auto clientAccepted = std::make_shared<std::promise<void>>();
    auto clientAdmission = clientAccepted->get_future();
    clientSession->setHandshakeCallback([clientAccepted](const auto&, const auto&, const auto&, const auto&, const auto&) {
        clientAccepted->set_value();
    });
    const auto serverAccepted = std::make_shared<std::promise<void>>();
    auto serverAdmission = serverAccepted->get_future();
    serverSession->setHandshakeCallback([serverAccepted](const auto&, const auto&, const auto&, const auto&, const auto&) {
        serverAccepted->set_value();
    });
    const auto received = std::make_shared<std::vector<Frame>>();
    const auto receivedAll = std::make_shared<std::promise<std::vector<Frame>>>();
    auto commands = receivedAll->get_future();
    serverSession->setContractCommandCallback([received, receivedAll](Frame frame) {
        received->push_back(std::move(frame));
        if (received->size() == 3) {
            receivedAll->set_value(*received);
        }
    });
    serverSession->setupCallbacks();
    clientSession->setupCallbacks();

    capnp::MallocMessageBuilder payloadBuilder;
    payloadBuilder.initRoot<Protocol::Heartbeat>().setTimestamp(42);
    const auto payload = serialize(payloadBuilder);
    ASSERT_TRUE(payload.success());
    const auto call = contractCall(payload.value);
    EXPECT_EQ(clientSession->sendContractCommand(call).error, NetworkError::HandshakeFailed);
    capnp::MallocMessageBuilder rawBuilder;
    auto wire = Protocol::PlatformMessage::init(rawBuilder).initContractCommand();
    populateContractCall(wire, call);
    const auto wireCall = serialize(rawBuilder);
    ASSERT_TRUE(wireCall.success());
    ASSERT_TRUE(clientConnHandle.send(wireCall.value).success());

    ASSERT_TRUE(clientSession->performHandshake("TestClient", "gallery", LAUNCH_ID, {}, "{}", {1}).success());
    ASSERT_EQ(clientAdmission.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_EQ(serverAdmission.wait_for(std::chrono::seconds(2)), std::future_status::ready);

    wire.setExpiresAtUnixMs(0);
    const auto missingExpiry = serialize(rawBuilder);
    ASSERT_TRUE(missingExpiry.success());
    ASSERT_TRUE(clientConnHandle.send(missingExpiry.value).success());
    wire.setExpiresAtUnixMs(call.expiresAtUnixMs);
    wire.setKind(99);
    const auto unknownKind = serialize(rawBuilder);
    ASSERT_TRUE(unknownKind.success());
    ASSERT_TRUE(clientConnHandle.send(unknownKind.value).success());
    wire.setKind(static_cast<uint16_t>(Kind::Call));
    wire.setTargetCanvas(kj::StringPtr("a\0b", 3));
    const auto embeddedNull = serialize(rawBuilder);
    ASSERT_TRUE(embeddedNull.success());
    ASSERT_TRUE(clientConnHandle.send(embeddedNull.value).success());
    auto trailing = wireCall.value;
    trailing.resize(trailing.size() + sizeof(capnp::word));
    ASSERT_TRUE(clientConnHandle.send(trailing).success());
    wire.setTargetCanvas(call.targetCanvas);
    wire.setKind(static_cast<uint16_t>(Kind::Reply));
    wire.setStatus(static_cast<uint16_t>(Status::Throttled));
    wire.setPayload(kj::ArrayPtr<const uint8_t>{});
    const auto missingBackoff = serialize(rawBuilder);
    ASSERT_TRUE(missingBackoff.success());
    ASSERT_TRUE(clientConnHandle.send(missingBackoff.value).success());

    auto invalid = call;
    invalid.expiresAtUnixMs = 0;
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::InvalidParameter);
    invalid = call;
    invalid.schemaDigest.front() = 'A';
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::InvalidParameter);
    invalid = call;
    invalid.payload = std::vector<uint8_t>(call.payload.size() + 1);
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::InvalidParameter);
    invalid = call;
    invalid.payload = std::vector<uint8_t>(1024 * 1024 + sizeof(capnp::word));
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::InvalidParameter);
    invalid = call;
    invalid.originCanvas = "canvas-a";
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(clientSession->sendContractCommand(call).success());

    auto invoke = call;
    invoke.kind = Kind::Invoke;
    invoke.originCanvas = "canvas-a";
    invoke.callerApp = "gallery";
    invoke.callerPrincipal = "operator";
    invoke.callerInstance.assign(64, 'b');
    invoke.callerDigest.assign(64, 'c');
    invoke.callerSignature.assign(64, 0x5a);
    invoke.callerPublisher.assign(64, 'd');
    invalid = invoke;
    invalid.callerSignature.pop_back();
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(clientSession->sendContractCommand(invoke).success());

    auto reply = invoke;
    reply.kind = Kind::Reply;
    reply.status = Status::Throttled;
    reply.payload.clear();
    reply.callerPublisher.clear();
    EXPECT_EQ(clientSession->sendContractCommand(reply).error, NetworkError::InvalidParameter);
    reply.retryAfterMs = 86400001;
    EXPECT_EQ(clientSession->sendContractCommand(reply).error, NetworkError::InvalidParameter);
    reply.retryAfterMs = 2000;
    invalid = reply;
    invalid.status = Status::Applied;
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::InvalidParameter);
    invalid = reply;
    invalid.callerPublisher = invoke.callerPublisher;
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::InvalidParameter);
    invalid = reply;
    invalid.status = Status::InputPermissionRequired;
    invalid.retryAfterMs = 0;
    EXPECT_EQ(clientSession->sendContractCommand(invalid).error, NetworkError::HandshakeFailed);
    ASSERT_TRUE(clientSession->sendContractCommand(reply).success());

    ASSERT_EQ(commands.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto frames = commands.get();
    const auto& receivedCall = frames[0];
    EXPECT_EQ(receivedCall.kind, Kind::Call);
    EXPECT_EQ(receivedCall.status, Status::Pending);
    EXPECT_EQ(receivedCall.requestId, call.requestId);
    EXPECT_EQ(receivedCall.operationId, call.operationId);
    EXPECT_EQ(receivedCall.targetCanvas, call.targetCanvas);
    EXPECT_EQ(receivedCall.targetApp, call.targetApp);
    EXPECT_EQ(receivedCall.schemaDigest, call.schemaDigest);
    EXPECT_EQ(receivedCall.resource, call.resource);
    EXPECT_EQ(receivedCall.audience, call.audience);
    EXPECT_EQ(receivedCall.payload, call.payload);
    EXPECT_EQ(receivedCall.expiresAtUnixMs, call.expiresAtUnixMs);

    const auto& receivedInvoke = frames[1];
    EXPECT_EQ(receivedInvoke.kind, Kind::Invoke);
    EXPECT_EQ(receivedInvoke.originCanvas, invoke.originCanvas);
    EXPECT_EQ(receivedInvoke.callerApp, invoke.callerApp);
    EXPECT_EQ(receivedInvoke.callerPrincipal, invoke.callerPrincipal);
    EXPECT_EQ(receivedInvoke.callerInstance, invoke.callerInstance);
    EXPECT_EQ(receivedInvoke.callerDigest, invoke.callerDigest);
    EXPECT_EQ(receivedInvoke.callerSignature, invoke.callerSignature);
    EXPECT_EQ(receivedInvoke.callerPublisher, invoke.callerPublisher);
    EXPECT_EQ(receivedInvoke.expiresAtUnixMs, call.expiresAtUnixMs);

    const auto& receivedReply = frames[2];
    EXPECT_EQ(receivedReply.kind, Kind::Reply);
    EXPECT_EQ(receivedReply.status, Status::Throttled);
    EXPECT_EQ(receivedReply.retryAfterMs, reply.retryAfterMs);
    EXPECT_EQ(receivedReply.expiresAtUnixMs, call.expiresAtUnixMs);
    EXPECT_TRUE(receivedReply.payload.empty());
    EXPECT_TRUE(receivedReply.callerPublisher.empty());
}

TEST_F(NetworkSessionHandshakeTests, LegacySessionNeverDispatchesContractStateOrCommands) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto snapshots = std::make_shared<std::atomic<int>>(0);
    const auto heartbeatReceived = std::make_shared<std::promise<void>>();
    auto heartbeat = heartbeatReceived->get_future();
    const auto clientAdmitted = std::make_shared<std::promise<void>>();
    auto admission = clientAdmitted->get_future();
    serverSession->setContractStateSnapshotCallback([snapshots](NetworkSession::ContractStateSnapshot) {
        ++*snapshots;
    });
    serverSession->setContractStateStreamCallback([snapshots](NetworkSession::ContractStateStreamFrame) {
        ++*snapshots;
    });
    serverSession->setContractCommandCallback([snapshots](NetworkSession::ContractCommandFrame) {
        ++*snapshots;
    });
    serverSession->setHeartbeatCallback([heartbeatReceived](uint64_t) {
        heartbeatReceived->set_value();
    });
    clientSession->setHandshakeCallback([clientAdmitted](const std::string&, const std::string&,
                                            const std::vector<uint8_t>&, const std::vector<uint8_t>&,
                                            const std::string&) {
        clientAdmitted->set_value();
    });
    serverSession->setupCallbacks();
    clientSession->setupCallbacks();

    capnp::MallocMessageBuilder builder;
    builder.initRoot<Protocol::Heartbeat>().setTimestamp(42);
    const auto payload = serialize(builder);
    ASSERT_TRUE(payload.success());
    const NetworkSession::ContractStateSnapshot snapshot{42, "resource", "audience", payload.value};
    const auto rawSnapshot = serializeContractStateSnapshot(snapshot);
    ASSERT_TRUE(rawSnapshot.success());
    const auto call = contractCall(payload.value);
    capnp::MallocMessageBuilder commandBuilder;
    populateContractCall(Protocol::PlatformMessage::init(commandBuilder).initContractCommand(), call);
    const auto rawCall = serialize(commandBuilder);
    ASSERT_TRUE(rawCall.success());
    ASSERT_TRUE(clientConnHandle.send(rawSnapshot.value).success());
    ASSERT_TRUE(clientConnHandle.send(rawCall.value).success());
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "legacy-client", LAUNCH_ID).success());
    ASSERT_EQ(admission.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(clientSession->sendContractStateSnapshot(snapshot).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendContractCommand(call).error, NetworkError::HandshakeFailed);
    NetworkSession::ContractStateStreamFrame stream{{42, "resource", "audience", {}},
        NetworkSession::ContractStateStreamKind::Renew, 0, 0, 1};
    EXPECT_EQ(clientSession->sendContractStateStream(stream).error, NetworkError::HandshakeFailed);
    capnp::MallocMessageBuilder streamBuilder;
    auto streamRoot = streamBuilder.getRoot<capnp::AnyPointer>().initAsAnyStruct(1, 1);
    streamRoot.getDataSection()[0] = 123;
    auto wire = streamRoot.getPointerSection()[0].initAs<Protocol::ContractStateStream>();
    wire.setOperationId(42);
    wire.setResource("resource");
    wire.setAudience("audience");
    wire.setRequestId(1);
    const auto rawStream = serialize(streamBuilder);
    ASSERT_TRUE(rawStream.success());
    ASSERT_TRUE(clientConnHandle.send(rawStream.value).success());
    ASSERT_TRUE(clientConnHandle.send(rawSnapshot.value).success());
    ASSERT_TRUE(clientConnHandle.send(rawCall.value).success());
    ASSERT_TRUE(clientSession->sendHeartbeat().success());
    ASSERT_EQ(heartbeat.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(*snapshots, 0);
}

TEST_F(NetworkSessionHandshakeTests, CanvasVisitSceneFramesAreBoundedDirectionalAndRoundTrip) {
    using Step = NetworkSession::HandshakeExchangeStep;
    using Context = NetworkSession::HandshakeExchangeContext;
    using Request = NetworkSession::VisitSceneRequest;
    using Snapshot = NetworkSession::VisitSceneSnapshot;
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    serverSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context&) {
        if (data.front() == 1) {
            return Result<Step>::ok({{2}, false});
        }
        return Result<Step>::ok({{4}, true, false, true});
    }, std::make_shared<StateTestCodec>());
    serverSession->setHandshakeAdmissionCallback([](const Context&) { return Result<void>::ok(); });
    clientSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context&) {
        if (data.front() == 2) {
            return Result<Step>::ok({{3}, false});
        }
        return Result<Step>::ok({{}, true, false, true});
    }, std::make_shared<StateTestCodec>());
    auto admitted = std::make_shared<std::promise<void>>();
    auto admission = admitted->get_future();
    clientSession->setHandshakeCallback([admitted](const auto&, const auto&, const auto&, const auto&, const auto&) {
        admitted->set_value();
    });
    auto requestReceived = std::make_shared<std::promise<Request>>();
    auto requestFuture = requestReceived->get_future();
    auto requestCount = std::make_shared<std::atomic<unsigned>>(0);
    serverSession->setVisitSceneRequestCallback([requestReceived, requestCount](Request request) {
        ++*requestCount;
        requestReceived->set_value(std::move(request));
    });
    auto barrierReceived = std::make_shared<std::promise<void>>();
    auto barrier = barrierReceived->get_future();
    serverSession->setHeartbeatCallback([barrierReceived](uint64_t) {
        barrierReceived->set_value();
    });
    auto received = std::make_shared<std::vector<Snapshot>>();
    auto snapshotsReceived = std::make_shared<std::promise<std::vector<Snapshot>>>();
    auto snapshotsFuture = snapshotsReceived->get_future();
    clientSession->setVisitSceneSnapshotCallback([received, snapshotsReceived](Snapshot snapshot) {
        received->push_back(std::move(snapshot));
        if (received->size() == 3) {
            snapshotsReceived->set_value(*received);
        }
    });
    serverSession->setupCallbacks();
    clientSession->setupCallbacks();
    const Request request{{"com.volary.gallery", 42, "exhibit/42", "visitors"}, 7};
    auto assetRequest = portalAssetRangeRequest();
    assetRequest.share.publicationGeneration = 91;
    const NetworkSession::ContractAssetResponse assetResponse{assetRequest.requestId, true, assetRequest.offset + 1, {9}};
    EXPECT_EQ(clientSession->sendVisitSceneRequest(request).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(assetRequest).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(serverSession->sendPortalAssetRangeResponse(assetResponse).error, NetworkError::HandshakeFailed);
    ASSERT_TRUE(clientSession->performHandshake("canvas", "home", LAUNCH_ID, {}, {}, {1}).success());
    ASSERT_EQ(admission.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(serverSession->sendVisitSceneRequest(request).error, NetworkError::HandshakeFailed);
    auto invalidRequest = request;
    invalidRequest.scope.resource = std::string(257, 'x');
    EXPECT_EQ(clientSession->sendVisitSceneRequest(invalidRequest).error, NetworkError::InvalidParameter);
    capnp::MallocMessageBuilder malformedBuilder;
    auto malformed = Protocol::PlatformMessage::init(malformedBuilder).initVisitSceneRequest();
    malformed.setAppId(request.scope.appId);
    malformed.setOperationId(request.scope.operationId);
    malformed.setResource(invalidRequest.scope.resource);
    malformed.setAudience(request.scope.audience);
    malformed.setRequestId(request.requestId);
    const auto malformedBytes = serialize(malformedBuilder);
    ASSERT_TRUE(malformedBytes.success());
    ASSERT_TRUE(clientConnHandle.send(malformedBytes.value).success());
    ASSERT_TRUE(clientSession->sendHeartbeat().success());
    ASSERT_EQ(barrier.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(requestCount->load(), 0u);
    ASSERT_TRUE(clientSession->sendVisitSceneRequest(request).success());
    ASSERT_EQ(requestFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(requestFuture.get().scope, request.scope);

    using Command = NetworkSession::ContractCommandFrame;
    using Kind = NetworkSession::ContractCommandKind;
    using Status = NetworkSession::ContractCommandStatus;
    auto cancel = contractCall({});
    cancel.actor = NetworkSession::ContractCommandActor::Visitor;
    cancel.kind = Kind::Cancel;
    cancel.originCanvas = "home";
    cancel.callerPrincipal = "home";
    cancel.stateOperationId = 17;
    cancel.nativeId = 42;
    cancel.publicationGeneration = 91;
    cancel.entityUuid[6] = 0x40;
    cancel.entityUuid[8] = 0x80;
    auto receivedCancel = std::make_shared<std::promise<Command>>();
    auto cancelFuture = receivedCancel->get_future();
    serverSession->setContractCommandCallback([receivedCancel](Command frame) {
        receivedCancel->set_value(std::move(frame));
    });
    EXPECT_EQ(serverSession->sendContractCommand(cancel).error, NetworkError::HandshakeFailed);
    ASSERT_TRUE(clientSession->sendContractCommand(cancel).success());
    ASSERT_EQ(cancelFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto venueCancellation = cancelFuture.get();
    EXPECT_EQ(venueCancellation.kind, Kind::Cancel);
    EXPECT_EQ(venueCancellation.requestId, cancel.requestId);
    EXPECT_EQ(venueCancellation.publicationGeneration, cancel.publicationGeneration);

    auto ack = cancel;
    ack.kind = Kind::CancelAck;
    EXPECT_EQ(serverSession->sendContractCommand(ack).error, NetworkError::InvalidParameter);
    for (const auto terminal : {Status::Canceled, Status::AlreadyDispatched}) {
        ack.status = terminal;
        EXPECT_EQ(clientSession->sendContractCommand(ack).error, NetworkError::HandshakeFailed);
        auto receivedAck = std::make_shared<std::promise<Command>>();
        auto ackFuture = receivedAck->get_future();
        clientSession->setContractCommandCallback([receivedAck](Command frame) {
            receivedAck->set_value(std::move(frame));
        });
        ASSERT_TRUE(serverSession->sendContractCommand(ack).success());
        ASSERT_EQ(ackFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
        const auto result = ackFuture.get();
        EXPECT_EQ(result.kind, Kind::CancelAck);
        EXPECT_EQ(result.status, terminal);
        EXPECT_EQ(result.requestId, cancel.requestId);
        EXPECT_EQ(result.entityUuid, cancel.entityUuid);
    }

    Snapshot snapshot;
    snapshot.scope = request.scope;
    snapshot.requestId = request.requestId;
    snapshot.revision = 1;
    snapshot.schemaDigest = std::string(64, 'a');
    snapshot.permission = "com.volary.gallery.view";
    snapshot.nativeId = 42;
    snapshot.uuid[6] = 0x40;
    snapshot.uuid[8] = 0x80;
    snapshot.label = "Exhibit";
    snapshot.translation = {1, 2, 3};
    snapshot.mesh.emplace();
    (*snapshot.mesh)[0] = 1;
    snapshot.meshField = {4, 0, 2};
    snapshot.publicationGeneration = 91;
    snapshot.commands.push_back({47, std::vector<uint8_t>(16, 1), "gallery.select"});
    EXPECT_EQ(clientSession->sendVisitSceneSnapshot(snapshot).error, NetworkError::HandshakeFailed);
    auto invalid = snapshot;
    invalid.uuid[6] = 0;
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    invalid = snapshot;
    invalid.publicationGeneration = 0;
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    invalid = snapshot;
    invalid.label = std::string(257, 'x');
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    invalid = snapshot;
    invalid.translation[0] = std::numeric_limits<float>::infinity();
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    invalid = snapshot;
    invalid.meshField.clear();
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    invalid = snapshot;
    invalid.mesh.reset();
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    invalid = snapshot;
    invalid.commands.front().permission.clear();
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    invalid = snapshot;
    invalid.meshField.resize(17);
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(serverSession->sendVisitSceneSnapshot(snapshot).success());
    auto meshless = snapshot;
    meshless.revision = 2;
    meshless.mesh.reset();
    meshless.meshField.clear();
    ASSERT_TRUE(serverSession->sendVisitSceneSnapshot(meshless).success());

    Snapshot removal;
    removal.scope = request.scope;
    removal.requestId = request.requestId;
    removal.revision = 3;
    removal.removed = true;
    invalid = removal;
    invalid.publicationGeneration = 91;
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);
    invalid = removal;
    invalid.meshField = snapshot.meshField;
    EXPECT_EQ(serverSession->sendVisitSceneSnapshot(invalid).error, NetworkError::InvalidParameter);

    capnp::MallocMessageBuilder invalidRemovalBuilder;
    auto invalidRemoval = Protocol::PlatformMessage::init(invalidRemovalBuilder).initVisitSceneSnapshot();
    auto removalScope = invalidRemoval.initRequest();
    removalScope.setAppId(request.scope.appId);
    removalScope.setOperationId(request.scope.operationId);
    removalScope.setResource(request.scope.resource);
    removalScope.setAudience(request.scope.audience);
    removalScope.setRequestId(request.requestId);
    invalidRemoval.setRemoved(true);
    invalidRemoval.setRevision(removal.revision);
    invalidRemoval.initMeshField(1).set(0, 4);
    const auto invalidRemovalBytes = serialize(invalidRemovalBuilder);
    ASSERT_TRUE(invalidRemovalBytes.success());
    ASSERT_TRUE(serverConnHandle.send(invalidRemovalBytes.value).success());

    ASSERT_TRUE(serverSession->sendVisitSceneSnapshot(removal).success());
    ASSERT_EQ(snapshotsFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto actual = snapshotsFuture.get();
    EXPECT_EQ(actual[0], snapshot);
    EXPECT_EQ(actual[1], meshless);
    EXPECT_EQ(actual[2], removal);
    EXPECT_EQ(clientSession->sendVisitScenePublication({42, 42, "exhibit/42", "visitors", false, {}}).error,
              NetworkError::HandshakeFailed);

    using AssetRequest = NetworkSession::PortalAssetRangeRequest;
    using AssetResponse = NetworkSession::ContractAssetResponse;
    auto assetRequestReceived = std::make_shared<std::promise<AssetRequest>>();
    auto assetRequestFuture = assetRequestReceived->get_future();
    serverSession->setPortalAssetRangeRequestCallback([assetRequestReceived](AssetRequest received) {
        assetRequestReceived->set_value(std::move(received));
    });
    auto assetResponseReceived = std::make_shared<std::promise<AssetResponse>>();
    auto assetResponseFuture = assetResponseReceived->get_future();
    clientSession->setPortalAssetRangeResponseCallback([assetResponseReceived](AssetResponse received) {
        assetResponseReceived->set_value(std::move(received));
    });
    const auto reverseAssetFrames = std::make_shared<std::atomic<unsigned>>(0);
    clientSession->setPortalAssetRangeRequestCallback([reverseAssetFrames](AssetRequest) {
        ++*reverseAssetFrames;
    });
    serverSession->setPortalAssetRangeResponseCallback([reverseAssetFrames](AssetResponse) {
        ++*reverseAssetFrames;
    });
    const AssetRequest byIdRequest{
        .assetId = assetRequest.assetId,
        .requestId = assetRequest.requestId + 1,
        .byId = true
    };
    EXPECT_EQ(serverSession->sendPortalAssetRangeRequest(assetRequest).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendPortalAssetRangeResponse(assetResponse).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(byIdRequest).error, NetworkError::InvalidParameter);
    EXPECT_EQ(serverSession->sendPortalAssetRangeRequest(byIdRequest).error, NetworkError::HandshakeFailed);

    auto missingGeneration = assetRequest;
    missingGeneration.requestId += 2;
    missingGeneration.share.publicationGeneration = 0;
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(missingGeneration).error, NetworkError::InvalidParameter);
    capnp::MallocMessageBuilder missingGenerationBuilder;
    populatePortalAssetRangeRequest(
        Protocol::PlatformMessage::init(missingGenerationBuilder).initPortalAssetRangeRequest(), missingGeneration);
    const auto missingGenerationBytes = serialize(missingGenerationBuilder);
    ASSERT_TRUE(missingGenerationBytes.success());
    ASSERT_TRUE(clientConnHandle.send(missingGenerationBytes.value).success());

    capnp::MallocMessageBuilder byIdBuilder;
    populatePortalAssetRangeRequest(Protocol::PlatformMessage::init(byIdBuilder).initPortalAssetRangeRequest(), byIdRequest);
    const auto byIdBytes = serialize(byIdBuilder);
    ASSERT_TRUE(byIdBytes.success());
    ASSERT_TRUE(clientConnHandle.send(byIdBytes.value).success());
    ASSERT_TRUE(serverConnHandle.send(byIdBytes.value).success());

    capnp::MallocMessageBuilder reverseRequestBuilder;
    populatePortalAssetRangeRequest(Protocol::PlatformMessage::init(reverseRequestBuilder).initPortalAssetRangeRequest(),
                                    assetRequest);
    const auto reverseRequest = serialize(reverseRequestBuilder);
    ASSERT_TRUE(reverseRequest.success());
    ASSERT_TRUE(serverConnHandle.send(reverseRequest.value).success());

    capnp::MallocMessageBuilder reverseResponseBuilder;
    Protocol::PlatformMessage::init(reverseResponseBuilder).initPortalAssetRangeResponse().setRequestId(assetRequest.requestId);
    const auto reverseResponse = serialize(reverseResponseBuilder);
    ASSERT_TRUE(reverseResponse.success());
    ASSERT_TRUE(clientConnHandle.send(reverseResponse.value).success());

    ASSERT_TRUE(clientSession->sendPortalAssetRangeRequest(assetRequest).success());
    ASSERT_EQ(assetRequestFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto receivedRequest = assetRequestFuture.get();
    EXPECT_EQ(receivedRequest.requestId, assetRequest.requestId);
    EXPECT_EQ(receivedRequest.assetId, assetRequest.assetId);
    EXPECT_EQ(receivedRequest.share, assetRequest.share);
    EXPECT_EQ(receivedRequest.offset, assetRequest.offset);
    EXPECT_FALSE(receivedRequest.byId);

    ASSERT_TRUE(serverSession->sendPortalAssetRangeResponse(assetResponse).success());
    ASSERT_EQ(assetResponseFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto receivedResponse = assetResponseFuture.get();
    EXPECT_EQ(receivedResponse.requestId, assetResponse.requestId);
    EXPECT_EQ(receivedResponse.found, assetResponse.found);
    EXPECT_EQ(receivedResponse.totalSize, assetResponse.totalSize);
    EXPECT_EQ(receivedResponse.data, assetResponse.data);
    EXPECT_EQ(reverseAssetFrames->load(), 0u);
}

TEST_F(NetworkSessionHandshakeTests, OrdinaryAppVisitScenePublicationRequiresClientDirection) {
    ASSERT_TRUE(connectSessions());
    auto admitted = std::make_shared<std::promise<void>>();
    auto admission = admitted->get_future();
    clientSession->setHandshakeCallback([admitted](const auto&, const auto&, const auto&, const auto&, const auto&) {
        admitted->set_value();
    });
    auto publicationReceived = std::make_shared<std::promise<NetworkSession::VisitScenePublication>>();
    auto publication = publicationReceived->get_future();
    serverSession->setVisitScenePublicationCallback([publicationReceived](auto value) {
        publicationReceived->set_value(std::move(value));
    });
    ASSERT_TRUE(clientSession->performHandshake("app", "gallery", LAUNCH_ID).success());
    ASSERT_EQ(admission.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    NetworkSession::VisitScenePublication value{42, 43, "exhibit/42", "visitors", false, {4, 2}};
    value.commands.push_back({47, std::vector<uint8_t>(16, 1), {}});
    EXPECT_EQ(serverSession->sendVisitScenePublication(value).error, NetworkError::HandshakeFailed);
    auto invalid = value;
    invalid.commands.front().permission = "gallery.select";
    EXPECT_EQ(clientSession->sendVisitScenePublication(invalid).error, NetworkError::InvalidParameter);
    invalid = value;
    invalid.commands.push_back(value.commands.front());
    EXPECT_EQ(clientSession->sendVisitScenePublication(invalid).error, NetworkError::InvalidParameter);
    invalid = value;
    invalid.commands.front().payload = std::vector<uint8_t>(65544, 0);
    EXPECT_EQ(clientSession->sendVisitScenePublication(invalid).error, NetworkError::InvalidParameter);
    invalid = value;
    invalid.nativeId = 0;
    EXPECT_EQ(clientSession->sendVisitScenePublication(invalid).error, NetworkError::InvalidParameter);
    invalid = value;
    invalid.meshField.resize(17);
    EXPECT_EQ(clientSession->sendVisitScenePublication(invalid).error, NetworkError::InvalidParameter);
    invalid = value;
    invalid.removed = true;
    EXPECT_EQ(clientSession->sendVisitScenePublication(invalid).error,
              NetworkError::InvalidParameter);

    capnp::MallocMessageBuilder invalidPublicationBuilder;
    auto invalidPublication = Protocol::PlatformMessage::init(invalidPublicationBuilder).initVisitScenePublication();
    invalidPublication.setNativeId(value.nativeId);
    invalidPublication.setOperationId(value.operationId);
    invalidPublication.setResource(value.resource);
    invalidPublication.setAudience(value.audience);
    invalidPublication.initMeshField(17);
    const auto invalidPublicationBytes = serialize(invalidPublicationBuilder);
    ASSERT_TRUE(invalidPublicationBytes.success());
    ASSERT_TRUE(clientConnHandle.send(invalidPublicationBytes.value).success());

    ASSERT_TRUE(clientSession->sendVisitScenePublication(value).success());
    ASSERT_EQ(publication.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto received = publication.get();
    EXPECT_EQ(received.nativeId, value.nativeId);
    EXPECT_EQ(received.meshField, value.meshField);
    EXPECT_EQ(received.commands, value.commands);
    EXPECT_EQ(clientSession->sendVisitSceneRequest({{"gallery", 43, "exhibit/42", "visitors"}, 7}).error,
              NetworkError::HandshakeFailed);
}

TEST_F(NetworkSessionHandshakeTests, PairedPortalUsesOrdinaryTrafficOnlyAfterBothProofs) {
    using Frame = NetworkSession::ContractCommandFrame;
    using Kind = NetworkSession::ContractCommandKind;
    using Status = NetworkSession::ContractCommandStatus;
    using InputKind = NetworkSession::InputKind;
    using Phase = NetworkSession::InputPhase;
    using Step = NetworkSession::HandshakeExchangeStep;
    using Context = NetworkSession::HandshakeExchangeContext;
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    serverSession->setPortalPairingRequired(true);
    clientSession->setPortalPairingRequired(true);
    serverSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context& context) {
        EXPECT_TRUE(context.instanceToken.empty());
        if (data.front() == 1) {
            return Result<Step>::ok({{2}, false, false});
        }
        return Result<Step>::ok({{4}, true, true});
    }, std::make_shared<StateTestCodec>());
    serverSession->setHandshakeAdmissionCallback([](const Context&) {
        return Result<void>::ok();
    });
    clientSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context& context) {
        EXPECT_TRUE(context.instanceToken.empty());
        if (data.front() == 2) {
            return Result<Step>::ok({{3}, false, false});
        }
        return Result<Step>::ok({{}, true, true});
    }, std::make_shared<StateTestCodec>());
    const auto accepted = std::make_shared<std::promise<std::vector<uint8_t>>>();
    auto admission = accepted->get_future();
    clientSession->setHandshakeCallback([accepted](const auto&, const auto&, const auto&, const auto& token, const auto&) {
        accepted->set_value(token);
    });
    const auto received = std::make_shared<std::promise<void>>();
    auto asset = received->get_future();
    serverSession->setPortalAssetRangeRequestCallback([received](const auto&) {
        received->set_value();
    });

    const std::string venueId = "Gallery Caf\xc3\xa9";
    const auto requestCount = std::make_shared<std::atomic<unsigned>>(0);
    const auto resultCount = std::make_shared<std::atomic<unsigned>>(0);
    const auto wrongDirectionCount = std::make_shared<std::atomic<unsigned>>(0);
    const auto visitRequest = std::make_shared<std::promise<void>>();
    const auto visitResult = std::make_shared<std::promise<void>>();
    const auto leaveRequest = std::make_shared<std::promise<void>>();
    const auto leaveResult = std::make_shared<std::promise<void>>();
    auto requestReceived = visitRequest->get_future();
    auto resultReceived = visitResult->get_future();
    auto leaveRequestReceived = leaveRequest->get_future();
    auto leaveResultReceived = leaveResult->get_future();
    serverSession->setVisitRequestCallback(
        [requestCount, visitRequest, leaveRequest, venueId](uint64_t requestId, const std::string& venue, bool leave) {
            EXPECT_EQ(venue, venueId);
            const auto index = requestCount->fetch_add(1);
            if (index == 0) {
                EXPECT_EQ(requestId, 7u);
                EXPECT_FALSE(leave);
                visitRequest->set_value();
            } else if (index == 1) {
                EXPECT_EQ(requestId, 8u);
                EXPECT_TRUE(leave);
                leaveRequest->set_value();
            }
        });
    clientSession->setVisitResultCallback(
        [resultCount, visitResult, leaveResult, venueId](uint64_t requestId, const std::string& venue, bool accepted,
                                                        const std::string& detail, bool leave) {
            EXPECT_EQ(venue, venueId);
            const auto index = resultCount->fetch_add(1);
            if (index == 0) {
                EXPECT_EQ(requestId, 7u);
                EXPECT_FALSE(accepted);
                EXPECT_FALSE(leave);
                EXPECT_EQ(detail, "Venue unavailable");
                visitResult->set_value();
            } else if (index == 1) {
                EXPECT_EQ(requestId, 8u);
                EXPECT_TRUE(accepted);
                EXPECT_TRUE(leave);
                EXPECT_TRUE(detail.empty());
                leaveResult->set_value();
            }
        });
    clientSession->setVisitRequestCallback([wrongDirectionCount](uint64_t, const std::string&, bool) {
        ++*wrongDirectionCount;
    });
    serverSession->setVisitResultCallback([wrongDirectionCount](uint64_t, const std::string&, bool, const std::string&, bool) {
        ++*wrongDirectionCount;
    });

    serverSession->setupCallbacks();
    clientSession->setupCallbacks();
    EXPECT_FALSE(clientSession->performHandshake("portal", "device", LAUNCH_ID).success());
    EXPECT_FALSE(clientSession->sendPortalAssetRangeRequest(portalAssetRangeRequest()).success());
    EXPECT_EQ(clientSession->sendVisitRequest(7, venueId).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(serverSession->sendVisitResult(7, venueId, false, {}).error, NetworkError::HandshakeFailed);
    capnp::MallocMessageBuilder requestBuilder;
    auto requestWire = Protocol::PlatformMessage::init(requestBuilder).initPortalVisitRequest();
    requestWire.setRequestId(3);
    requestWire.setVenueId(venueId);
    const auto earlyRequest = serialize(requestBuilder);
    ASSERT_TRUE(earlyRequest.success());
    ASSERT_TRUE(clientConnHandle.send(earlyRequest.value).success());

    ASSERT_TRUE(clientSession->performHandshake("portal", "device", LAUNCH_ID, {}, {}, {1}).success());
    ASSERT_EQ(admission.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(admission.get().size(), 32u);
    EXPECT_FALSE(clientSession->sendContractCommand(contractCall({})).success());
    auto command = contractCall(std::vector<uint8_t>(16, 1));
    command.actor = NetworkSession::ContractCommandActor::Visitor;
    command.stateOperationId = 43;
    command.nativeId = 97;
    command.publicationGeneration = 23;
    command.entityUuid[6] = 0x40;
    command.entityUuid[8] = 0x80;
    auto cancel = command;
    cancel.kind = NetworkSession::ContractCommandKind::Cancel;
    EXPECT_EQ(clientSession->sendContractCommand(cancel).error, NetworkError::HandshakeFailed);
    auto commands = std::make_shared<std::vector<Frame>>();
    auto commandReceived = std::make_shared<std::promise<std::vector<Frame>>>();
    auto commandFuture = commandReceived->get_future();
    serverSession->setContractCommandCallback([commands, commandReceived](Frame frame) {
        commands->push_back(std::move(frame));
        if (commands->size() == 16) {
            commandReceived->set_value(*commands);
        }
    });
    EXPECT_EQ(serverSession->sendContractCommand(command).error, NetworkError::HandshakeFailed);
    auto malformedCommand = command;
    malformedCommand.callerPrincipal = "untrusted";
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = command;
    malformedCommand.entityUuid = {};
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(clientSession->sendContractCommand(command).success());

    auto grant = command;
    grant.kind = Kind::GrantInput;
    grant.requestId = 8;
    EXPECT_EQ(serverSession->sendContractCommand(grant).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendContractCommand(grant).error, NetworkError::InvalidParameter);
    grant.payload.clear();
    ASSERT_TRUE(clientSession->sendContractCommand(grant).success());

    auto activation = command;
    activation.requestId = 9;
    activation.input = NetworkSession::InputState{
        .position = glm::vec3(0.0f),
        .changedButton = NetworkSession::InputButton::Primary,
        .buttons = 0,
        .method = NetworkSession::InputMethod::Mouse
    };
    EXPECT_EQ(clientSession->sendContractCommand(activation).error, NetworkError::InvalidParameter);
    activation.inputGrantId = grant.requestId;
    malformedCommand = activation;
    malformedCommand.input->position->x = std::numeric_limits<float>::infinity();
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = activation;
    malformedCommand.input->modifiers = 0x10;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);

    capnp::MallocMessageBuilder malformedBuilder;
    auto wire = Protocol::PlatformMessage::init(malformedBuilder).initContractCommand();
    populateContractCall(wire, activation);
    wire.setActor(static_cast<uint16_t>(activation.actor));
    wire.setStateOperationId(activation.stateOperationId);
    wire.setNativeId(activation.nativeId);
    wire.setPublicationGeneration(activation.publicationGeneration);
    wire.setEntityUuid(kj::arrayPtr(activation.entityUuid.data(), activation.entityUuid.size()));
    wire.setInputGrantId(activation.inputGrantId);
    wire.initInput().setButtons(1);
    const auto malformedInput = serialize(malformedBuilder);
    ASSERT_TRUE(malformedInput.success());
    ASSERT_TRUE(clientConnHandle.send(malformedInput.value).success());
    ASSERT_TRUE(clientSession->sendContractCommand(activation).success());

    auto revoke = grant;
    revoke.kind = Kind::RevokeInput;
    revoke.requestId = 10;
    ASSERT_TRUE(clientSession->sendContractCommand(revoke).success());

    auto movementGrant = grant;
    movementGrant.requestId = 11;
    movementGrant.inputKind = InputKind::Movement;
    ASSERT_TRUE(clientSession->sendContractCommand(movementGrant).success());

    auto movement = activation;
    movement.requestId = 12;
    movement.inputKind = InputKind::Movement;
    movement.inputGrantId = movementGrant.requestId;
    movement.input->phase = Phase::Moved;
    EXPECT_EQ(clientSession->sendContractCommand(movement).error, NetworkError::InvalidParameter);
    movement.input->changedButton.reset();
    EXPECT_EQ(clientSession->sendContractCommand(movement).error, NetworkError::InvalidParameter);
    movement.input->buttons.reset();
    malformedCommand = movement;
    malformedCommand.input->phase = static_cast<Phase>(999);
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = movement;
    malformedCommand.input.reset();
    malformedCommand.inputGrantId = 0;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = movement;
    malformedCommand.inputKind = InputKind::Activation;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    ASSERT_TRUE(clientSession->sendContractCommand(movement).success());

    auto exit = movement;
    exit.requestId = 13;
    exit.input->phase = Phase::Exited;
    EXPECT_EQ(clientSession->sendContractCommand(exit).error, NetworkError::InvalidParameter);
    exit.input->position.reset();
    ASSERT_TRUE(clientSession->sendContractCommand(exit).success());

    auto movementRevoke = revoke;
    movementRevoke.requestId = 14;
    movementRevoke.inputKind = InputKind::Movement;
    ASSERT_TRUE(clientSession->sendContractCommand(movementRevoke).success());

    EXPECT_TRUE(NetworkSession::isControllerPermission(command.targetApp, command.targetApp + ".input.controller"));
    EXPECT_FALSE(NetworkSession::isControllerPermission(command.targetApp, command.targetApp + ".input.movement"));
    EXPECT_FALSE(NetworkSession::isControllerPermission(command.targetApp, "other" + command.targetApp + ".input.controller"));

    auto controllerGrant = grant;
    controllerGrant.requestId = 15;
    controllerGrant.inputKind = InputKind::Controller;
    ASSERT_TRUE(clientSession->sendContractCommand(controllerGrant).success());

    auto controller = command;
    controller.requestId = 16;
    controller.inputKind = InputKind::Controller;
    controller.inputGrantId = controllerGrant.requestId;
    controller.input = NetworkSession::InputState{
        .method = NetworkSession::InputMethod::Controller,
        .rightTrigger = 0.625f
    };

    for (const float invalidTrigger : {-0.01f, 1.01f, std::numeric_limits<float>::infinity(),
                                      std::numeric_limits<float>::quiet_NaN()}) {
        malformedCommand = controller;
        malformedCommand.input->rightTrigger = invalidTrigger;
        EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    }

    malformedCommand = controller;
    malformedCommand.input->rightTrigger.reset();
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = controller;
    malformedCommand.input->position = glm::vec3(0.0f);
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = controller;
    malformedCommand.input->buttons = 0;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = controller;
    malformedCommand.inputKind = InputKind::Activation;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = movement;
    malformedCommand.input->rightTrigger = controller.input->rightTrigger;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);

    capnp::MallocMessageBuilder invalidControllerBuilder;
    auto invalidController = Protocol::PlatformMessage::init(invalidControllerBuilder).initContractCommand();
    populateContractCall(invalidController, controller);
    invalidController.setActor(static_cast<uint16_t>(controller.actor));
    invalidController.setStateOperationId(controller.stateOperationId);
    invalidController.setNativeId(controller.nativeId);
    invalidController.setPublicationGeneration(controller.publicationGeneration);
    invalidController.setEntityUuid(kj::arrayPtr(controller.entityUuid.data(), controller.entityUuid.size()));
    invalidController.setInputGrantId(controller.inputGrantId);
    invalidController.setInputKind(static_cast<uint16_t>(controller.inputKind));
    auto invalidTrigger = invalidController.initInput();
    invalidTrigger.setMethod(static_cast<uint16_t>(NetworkSession::InputMethod::Controller));
    invalidTrigger.initRightTrigger().setValue(std::numeric_limits<float>::quiet_NaN());
    const auto invalidControllerInput = serialize(invalidControllerBuilder);
    ASSERT_TRUE(invalidControllerInput.success());
    ASSERT_TRUE(clientConnHandle.send(invalidControllerInput.value).success());
    ASSERT_TRUE(clientSession->sendContractCommand(controller).success());

    auto release = controller;
    release.requestId = 17;
    release.input->rightTrigger = 0.0f;
    ASSERT_TRUE(clientSession->sendContractCommand(release).success());

    auto controllerRevoke = controllerGrant;
    controllerRevoke.requestId = 18;
    controllerRevoke.kind = Kind::RevokeInput;
    ASSERT_TRUE(clientSession->sendContractCommand(controllerRevoke).success());

    EXPECT_TRUE(NetworkSession::isGazePermission(command.targetApp, command.targetApp + ".input.gaze"));
    EXPECT_FALSE(NetworkSession::isGazePermission(command.targetApp, command.targetApp + ".input.controller"));
    EXPECT_FALSE(NetworkSession::isGazePermission(command.targetApp, "other" + command.targetApp + ".input.gaze"));

    auto gazeGrant = grant;
    gazeGrant.requestId = 19;
    gazeGrant.inputKind = InputKind::Gaze;
    ASSERT_TRUE(clientSession->sendContractCommand(gazeGrant).success());

    auto gaze = command;
    gaze.requestId = 20;
    gaze.inputKind = InputKind::Gaze;
    gaze.inputGrantId = gazeGrant.requestId;
    gaze.input = NetworkSession::InputState{.phase = Phase::Entered};

    for (const auto invalidPhase : {Phase::None, Phase::Moved, static_cast<Phase>(999)}) {
        malformedCommand = gaze;
        malformedCommand.input->phase = invalidPhase;
        EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    }

    malformedCommand = gaze;
    malformedCommand.input->position = glm::vec3(0.0f);
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = gaze;
    malformedCommand.input->changedButton = NetworkSession::InputButton::Primary;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = gaze;
    malformedCommand.input->buttons = 0;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = gaze;
    malformedCommand.input->modifiers = 0;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = gaze;
    malformedCommand.input->rightTrigger = 0.0f;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);
    malformedCommand = gaze;
    malformedCommand.input->method = NetworkSession::InputMethod::Mouse;
    EXPECT_EQ(clientSession->sendContractCommand(malformedCommand).error, NetworkError::InvalidParameter);

    capnp::MallocMessageBuilder invalidGazeBuilder;
    auto invalidGaze = Protocol::PlatformMessage::init(invalidGazeBuilder).initContractCommand();
    populateContractCall(invalidGaze, gaze);
    invalidGaze.setActor(static_cast<uint16_t>(gaze.actor));
    invalidGaze.setStateOperationId(gaze.stateOperationId);
    invalidGaze.setNativeId(gaze.nativeId);
    invalidGaze.setPublicationGeneration(gaze.publicationGeneration);
    invalidGaze.setEntityUuid(kj::arrayPtr(gaze.entityUuid.data(), gaze.entityUuid.size()));
    invalidGaze.setInputGrantId(gaze.inputGrantId);
    invalidGaze.setInputKind(static_cast<uint16_t>(gaze.inputKind));
    auto invalidGazeState = invalidGaze.initInput();
    invalidGazeState.setPhase(static_cast<uint16_t>(Phase::Entered));
    invalidGazeState.setMethod(static_cast<uint16_t>(NetworkSession::InputMethod::Mouse));
    const auto invalidGazeInput = serialize(invalidGazeBuilder);
    ASSERT_TRUE(invalidGazeInput.success());
    ASSERT_TRUE(clientConnHandle.send(invalidGazeInput.value).success());
    ASSERT_TRUE(clientSession->sendContractCommand(gaze).success());

    auto gazeExit = gaze;
    gazeExit.requestId = 21;
    gazeExit.input->phase = Phase::Exited;
    ASSERT_TRUE(clientSession->sendContractCommand(gazeExit).success());

    auto gazeRevoke = gazeGrant;
    gazeRevoke.requestId = 22;
    gazeRevoke.kind = Kind::RevokeInput;
    ASSERT_TRUE(clientSession->sendContractCommand(gazeRevoke).success());

    ASSERT_EQ(commandFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto frames = commandFuture.get();
    const auto& actualCommand = frames[0];
    EXPECT_EQ(actualCommand.actor, command.actor);
    EXPECT_EQ(actualCommand.nativeId, command.nativeId);
    EXPECT_EQ(actualCommand.entityUuid, command.entityUuid);
    EXPECT_EQ(actualCommand.stateOperationId, command.stateOperationId);
    EXPECT_EQ(actualCommand.publicationGeneration, command.publicationGeneration);
    EXPECT_EQ(actualCommand.payload, command.payload);
    EXPECT_EQ(actualCommand.kind, Kind::Call);
    EXPECT_FALSE(actualCommand.input);
    EXPECT_EQ(actualCommand.inputGrantId, 0u);
    EXPECT_EQ(frames[1].kind, Kind::GrantInput);
    EXPECT_EQ(frames[2].kind, Kind::Call);
    EXPECT_EQ(frames[2].input, activation.input);
    EXPECT_EQ(frames[2].inputGrantId, activation.inputGrantId);
    EXPECT_EQ(frames[2].payload, command.payload);
    EXPECT_EQ(frames[3].kind, Kind::RevokeInput);
    EXPECT_EQ(frames[4].kind, Kind::GrantInput);
    EXPECT_EQ(frames[4].inputKind, InputKind::Movement);
    EXPECT_EQ(frames[5].inputKind, InputKind::Movement);
    EXPECT_EQ(frames[5].input, movement.input);
    EXPECT_EQ(frames[6].inputKind, InputKind::Movement);
    EXPECT_EQ(frames[6].input, exit.input);
    EXPECT_EQ(frames[7].kind, Kind::RevokeInput);
    EXPECT_EQ(frames[7].inputKind, InputKind::Movement);
    EXPECT_EQ(frames[8].kind, Kind::GrantInput);
    EXPECT_EQ(frames[8].inputKind, InputKind::Controller);
    EXPECT_EQ(frames[9].kind, Kind::Call);
    EXPECT_EQ(frames[9].inputKind, InputKind::Controller);
    EXPECT_EQ(frames[9].input, controller.input);
    EXPECT_EQ(frames[9].inputGrantId, controllerGrant.requestId);
    EXPECT_EQ(frames[10].inputKind, InputKind::Controller);
    EXPECT_EQ(frames[10].input, release.input);
    EXPECT_EQ(frames[11].kind, Kind::RevokeInput);
    EXPECT_EQ(frames[11].inputKind, InputKind::Controller);
    EXPECT_EQ(frames[12].kind, Kind::GrantInput);
    EXPECT_EQ(frames[12].inputKind, InputKind::Gaze);
    EXPECT_EQ(frames[13].kind, Kind::Call);
    EXPECT_EQ(frames[13].inputKind, InputKind::Gaze);
    EXPECT_EQ(frames[13].input, gaze.input);
    EXPECT_EQ(frames[13].inputGrantId, gazeGrant.requestId);
    EXPECT_EQ(frames[14].kind, Kind::Call);
    EXPECT_EQ(frames[14].inputKind, InputKind::Gaze);
    EXPECT_EQ(frames[14].input, gazeExit.input);
    EXPECT_EQ(frames[15].kind, Kind::RevokeInput);
    EXPECT_EQ(frames[15].inputKind, InputKind::Gaze);

    auto reply = movement;
    reply.kind = Kind::Reply;
    reply.status = Status::InputPermissionRequired;
    reply.payload.clear();
    reply.input.reset();
    reply.inputGrantId = 0;
    EXPECT_EQ(clientSession->sendContractCommand(reply).error, NetworkError::HandshakeFailed);
    auto venueReply = reply;
    venueReply.originCanvas = "canvas-a";
    venueReply.callerPrincipal = "home";
    EXPECT_EQ(serverSession->sendContractCommand(venueReply).error, NetworkError::InvalidParameter);
    const auto replyReceived = std::make_shared<std::promise<Frame>>();
    auto replyFuture = replyReceived->get_future();
    clientSession->setContractCommandCallback([replyReceived](Frame frame) {
        replyReceived->set_value(std::move(frame));
    });
    ASSERT_TRUE(serverSession->sendContractCommand(reply).success());
    ASSERT_EQ(replyFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto actualReply = replyFuture.get();
    EXPECT_EQ(actualReply.status, Status::InputPermissionRequired);
    EXPECT_EQ(actualReply.requestId, movement.requestId);
    EXPECT_EQ(actualReply.inputKind, InputKind::Movement);
    EXPECT_FALSE(actualReply.input);
    EXPECT_EQ(actualReply.inputGrantId, 0u);

    auto controllerReply = reply;
    controllerReply.requestId = controller.requestId;
    controllerReply.inputKind = InputKind::Controller;
    const auto controllerReplyReceived = std::make_shared<std::promise<Frame>>();
    auto controllerReplyFuture = controllerReplyReceived->get_future();
    clientSession->setContractCommandCallback([controllerReplyReceived](Frame frame) {
        controllerReplyReceived->set_value(std::move(frame));
    });
    ASSERT_TRUE(serverSession->sendContractCommand(controllerReply).success());
    ASSERT_EQ(controllerReplyFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto actualControllerReply = controllerReplyFuture.get();
    EXPECT_EQ(actualControllerReply.status, Status::InputPermissionRequired);
    EXPECT_EQ(actualControllerReply.requestId, controller.requestId);
    EXPECT_EQ(actualControllerReply.inputKind, InputKind::Controller);
    EXPECT_FALSE(actualControllerReply.input);
    EXPECT_EQ(actualControllerReply.inputGrantId, 0u);

    ASSERT_TRUE(clientSession->sendPortalAssetRangeRequest(portalAssetRangeRequest()).success());
    EXPECT_EQ(asset.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_FALSE(clientSession->performHandshake("portal", "device", LAUNCH_ID).success());

    EXPECT_EQ(serverSession->sendVisitRequest(7, venueId).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendVisitResult(7, venueId, true, {}).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendVisitRequest(0, venueId).error, NetworkError::InvalidParameter);
    EXPECT_EQ(clientSession->sendVisitRequest(7, {}).error, NetworkError::InvalidParameter);
    EXPECT_EQ(clientSession->sendVisitRequest(7, std::string("a\0b", 3)).error, NetworkError::InvalidParameter);
    EXPECT_EQ(clientSession->sendVisitRequest(7, "bad\xc3").error, NetworkError::InvalidParameter);
    EXPECT_EQ(clientSession->sendVisitRequest(7, std::string(NetworkSession::MAX_VISIT_VENUE_ID_BYTES + 1, 'x')).error,
              NetworkError::InvalidParameter);
    EXPECT_EQ(serverSession->sendVisitResult(7, venueId, false, "Bad\nDetail").error, NetworkError::InvalidParameter);
    EXPECT_EQ(serverSession->sendVisitResult(7, venueId, false, std::string(1025, 'x')).error, NetworkError::InvalidParameter);

    ASSERT_TRUE(serverConnHandle.send(earlyRequest.value).success());
    requestWire.setRequestId(0);
    const auto malformedRequest = serialize(requestBuilder);
    ASSERT_TRUE(malformedRequest.success());
    ASSERT_TRUE(clientConnHandle.send(malformedRequest.value).success());

    capnp::MallocMessageBuilder resultBuilder;
    auto resultWire = Protocol::PlatformMessage::init(resultBuilder).initPortalVisitResult();
    resultWire.setRequestId(3);
    resultWire.setVenueId(venueId);
    const auto reversedResult = serialize(resultBuilder);
    ASSERT_TRUE(reversedResult.success());
    ASSERT_TRUE(clientConnHandle.send(reversedResult.value).success());
    resultWire.setDetail("Bad\nDetail");
    const auto malformedResult = serialize(resultBuilder);
    ASSERT_TRUE(malformedResult.success());
    ASSERT_TRUE(serverConnHandle.send(malformedResult.value).success());

    ASSERT_TRUE(clientSession->sendVisitRequest(7, venueId).success());
    ASSERT_TRUE(serverSession->sendVisitResult(7, venueId, false, "Venue unavailable").success());
    ASSERT_EQ(requestReceived.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_EQ(resultReceived.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_TRUE(clientSession->sendVisitRequest(8, venueId, true).success());
    ASSERT_TRUE(serverSession->sendVisitResult(8, venueId, true, {}, true).success());
    ASSERT_EQ(leaveRequestReceived.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_EQ(leaveResultReceived.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(requestCount->load(), 2u);
    EXPECT_EQ(resultCount->load(), 2u);
    EXPECT_EQ(wrongDirectionCount->load(), 0u);

    const auto disconnected = std::make_shared<std::promise<ConnectionState>>();
    auto termination = disconnected->get_future();
    serverSession->setDisconnectCallback([disconnected](ConnectionState state, const std::string&) {
        disconnected->set_value(state);
    });
    capnp::MallocMessageBuilder ordinaryHelloBuilder;
    auto ordinaryHello = Protocol::PlatformMessage::init(ordinaryHelloBuilder).initHandshake();
    ordinaryHello.setProtocolVersion(SESSION_PROTOCOL_VERSION);
    ordinaryHello.setClientType("sdk");
    ordinaryHello.setClientId("ordinary-client");
    const auto ordinaryHelloBytes = serialize(ordinaryHelloBuilder);
    ASSERT_TRUE(ordinaryHelloBytes.success());
    ASSERT_TRUE(clientConnHandle.send(ordinaryHelloBytes.value).success());
    ASSERT_EQ(termination.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(termination.get(), ConnectionState::Disconnected);
}

TEST_F(NetworkSessionHandshakeTests, RequiredPortalPairingRejectsLegacyHello) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    serverSession->setPortalPairingRequired(true);
    const auto accepted = std::make_shared<std::atomic<int>>(0);
    serverSession->setHandshakeCallback([accepted](const auto&, const auto&, const auto&, const auto&, const auto&) {
        ++*accepted;
    });
    serverSession->setupCallbacks();
    clientSession->setupCallbacks();
    ASSERT_TRUE(clientSession->performHandshake("portal", "device", LAUNCH_ID).success());
    for (int attempt = 0; attempt < 200 && clientConnHandle.isConnected(); ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(serverSession->isHandshakeComplete());
    EXPECT_FALSE(clientSession->isHandshakeComplete());
    EXPECT_EQ(*accepted, 0);
}

TEST_F(NetworkSessionHandshakeTests, PortalOnlySessionRejectsOrdinarySdkHelloWithoutCodec) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    serverSession->setPortalPairingRequired(true, true);
    const auto accepted = std::make_shared<std::atomic<unsigned>>(0);
    const auto disconnected = std::make_shared<std::promise<ConnectionState>>();
    auto termination = disconnected->get_future();
    serverSession->setHandshakeCallback([accepted](const auto&, const auto&, const auto&, const auto&, const auto&) {
        ++*accepted;
    });
    serverSession->setDisconnectCallback([disconnected](ConnectionState state, const std::string&) {
        disconnected->set_value(state);
    });
    serverSession->setupCallbacks();
    clientSession->setupCallbacks();
    ASSERT_TRUE(clientSession->performHandshake("sdk", "remote-app", LAUNCH_ID).success());

    ASSERT_EQ(termination.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(termination.get(), ConnectionState::Disconnected);
    EXPECT_FALSE(serverSession->isConnected());
    EXPECT_FALSE(serverSession->isHandshakeComplete());
    EXPECT_FALSE(clientSession->isHandshakeComplete());
    EXPECT_EQ(accepted->load(), 0u);

    // The owner releases the generation-stamped slot after the disconnect callback returns.
    serverSession.reset();
    ASSERT_TRUE(serverConnHandle.close().success());
    EXPECT_FALSE(serverConnHandle.valid());
}

TEST_F(NetworkSessionHandshakeTests, PortalOnlySessionRejectsContractRoleBeforeExchange) {
    using Step = NetworkSession::HandshakeExchangeStep;
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    serverSession->setPortalPairingRequired(true, true);
    const auto exchanges = std::make_shared<std::atomic<unsigned>>(0);
    const auto codec = std::make_shared<StateTestCodec>();
    serverSession->setHandshakeExchangeHandler([exchanges](auto, const auto&) {
        ++*exchanges;
        return Result<Step>::ok({{2}, false, false});
    }, codec);
    clientSession->setHandshakeExchangeHandler([](auto, const auto&) {
        return Result<Step>::ok({{3}, false, false});
    }, codec);
    const auto failure = std::make_shared<std::promise<std::string>>();
    auto reason = failure->get_future();
    clientSession->setErrorCallback([failure](NetworkError code, const std::string& message) {
        EXPECT_EQ(code, NetworkError::HandshakeFailed);
        failure->set_value(message);
    });

    serverSession->setupCallbacks();
    clientSession->setupCallbacks();
    ASSERT_TRUE(clientSession->performHandshake("canvas", "remote-canvas", LAUNCH_ID, {}, {}, {1}).success());
    ASSERT_EQ(reason.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(reason.get(), "Only paired Portals may attach");
    EXPECT_EQ(exchanges->load(), 0u);
    EXPECT_FALSE(serverSession->isHandshakeComplete());
    EXPECT_FALSE(clientSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, ContractHandshakeRefusalDoesNotCompleteEitherSession) {
    using Step = NetworkSession::HandshakeExchangeStep;
    using Context = NetworkSession::HandshakeExchangeContext;
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto postAdmissions = std::make_shared<std::atomic<int>>(0);
    const auto error = std::make_shared<std::promise<std::string>>();
    auto refusal = error->get_future();

    serverSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context&) {
        if (data.front() == 1) {
            return Result<Step>::ok({{2}, false});
        }

        return Result<Step>::ok({{4}, true});
    }, std::make_shared<StateTestCodec>());
    serverSession->setHandshakeAdmissionCallback([this](const Context&) {
        EXPECT_FALSE(serverSession->isHandshakeComplete());
        return Result<void>::err(NetworkError::HandshakeFailed, "Admission policy refused the contract");
    });
    serverSession->setHandshakeCallback([postAdmissions](const std::string&, const std::string&,
                                            const std::vector<uint8_t>&, const std::vector<uint8_t>&,
                                            const std::string&) {
        ++*postAdmissions;
    });
    clientSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context&) {
        EXPECT_EQ(data.front(), 2u);
        return Result<Step>::ok({{3}, false});
    }, std::make_shared<StateTestCodec>());
    clientSession->setHandshakeCallback([postAdmissions](const std::string&, const std::string&,
                                            const std::vector<uint8_t>&, const std::vector<uint8_t>&,
                                            const std::string&) {
        ++*postAdmissions;
    });
    clientSession->setErrorCallback([error](NetworkError code, const std::string& message) {
        EXPECT_EQ(code, NetworkError::HandshakeFailed);
        error->set_value(message);
    });

    serverSession->setupCallbacks();
    clientSession->setupCallbacks();
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "contract-client", LAUNCH_ID, {}, {}, {1}).success());
    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), "Admission policy refused the contract");
    EXPECT_FALSE(serverSession->isHandshakeComplete());
    EXPECT_FALSE(clientSession->isHandshakeComplete());
    EXPECT_EQ(*postAdmissions, 0);
}

TEST_F(NetworkSessionHandshakeTests, ContractCapacityRefusalIsRetryable) {
    using Step = NetworkSession::HandshakeExchangeStep;
    using Context = NetworkSession::HandshakeExchangeContext;
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto error = std::make_shared<std::promise<NetworkError>>();
    auto refusal = error->get_future();
    serverSession->setHandshakeExchangeHandler([](std::span<const uint8_t>, const Context&) {
        return Result<Step>::err(NetworkError::RegistryFull, "Capacity exhausted");
    }, std::make_shared<StateTestCodec>());
    serverSession->setHandshakeAdmissionCallback([](const Context&) {
        ADD_FAILURE() << "A refused exchange reached final admission";
        return Result<void>::err(NetworkError::HandshakeFailed, "Unexpected admission");
    });
    clientSession->setHandshakeExchangeHandler([](std::span<const uint8_t>, const Context&) {
        return Result<Step>::err(NetworkError::HandshakeFailed, "Unexpected response");
    }, std::make_shared<StateTestCodec>());
    clientSession->setErrorCallback([error](NetworkError code, const std::string&) {
        error->set_value(code);
    });
    serverSession->setupCallbacks();
    clientSession->setupCallbacks();
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "contract-client", LAUNCH_ID, {}, {}, {1}).success());
    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), NetworkError::WouldBlock);
    EXPECT_FALSE(clientSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, OrdinaryRefusalIgnoresRetryableCapacityHint) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto error = std::make_shared<std::promise<NetworkError>>();
    auto refusal = error->get_future();
    clientSession->setErrorCallback([error](NetworkError code, const std::string&) {
        error->set_value(code);
    });
    clientSession->setupCallbacks();
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "legacy-client", LAUNCH_ID).success());
    capnp::MallocMessageBuilder builder;
    auto response = Protocol::PlatformMessage::init(builder).initHandshakeResponse();
    response.setSuccess(false);
    response.setErrorMessage("Capacity exhausted");
    response.setRetryableCapacity(true);
    const auto wireResponse = serialize(builder);
    ASSERT_TRUE(wireResponse.success());
    ASSERT_TRUE(serverConnHandle.send(wireResponse.value).success());
    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), NetworkError::HandshakeFailed);
}

TEST_F(NetworkSessionHandshakeTests, ContractOfferIgnoresOrdinarySuccessResponse) {
    using Step = NetworkSession::HandshakeExchangeStep;
    using Context = NetworkSession::HandshakeExchangeContext;
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto error = std::make_shared<std::promise<std::string>>();
    auto refusal = error->get_future();
    clientSession->setErrorCallback([error](NetworkError code, const std::string& message) {
        EXPECT_EQ(code, NetworkError::HandshakeFailed);
        error->set_value(message);
    });
    const auto codec = std::make_shared<StateTestCodec>();
    clientSession->setHandshakeExchangeHandler([](std::span<const uint8_t>, const Context&) {
        ADD_FAILURE() << "Response without a signed exchange reached the contract verifier";
        return Result<Step>::err(NetworkError::HandshakeFailed, "Missing contract response");
    }, codec);
    clientSession->setupCallbacks();
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "contract-client", LAUNCH_ID, {}, {}, {1}).success());

    capnp::MallocMessageBuilder builder;
    auto response = Protocol::PlatformMessage::init(builder).initHandshakeResponse();
    response.setSuccess(true);
    std::vector<uint8_t> token(32, 0x48);
    response.setInstanceToken(kj::arrayPtr(token.data(), token.size()));
    const auto wireResponse = serialize(builder);
    ASSERT_TRUE(wireResponse.success());
    ASSERT_TRUE(serverConnHandle.send(wireResponse.value).success());

    const auto signedRefusal = codec->encode(SessionProtocolKind::Reply, [](capnp::AnyStruct::Builder body) {
        body.as<Protocol::HandshakeResponse>().setErrorMessage("Signed admission refused");
    });
    ASSERT_TRUE(signedRefusal.success());
    ASSERT_TRUE(serverConnHandle.send(signedRefusal.value).success());
    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), "Signed admission refused");
    EXPECT_FALSE(clientSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, ContractProofCannotReplaceTheOfferedIdentity) {
    using Step = NetworkSession::HandshakeExchangeStep;
    using Context = NetworkSession::HandshakeExchangeContext;
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto firstResponse = std::make_shared<std::promise<void>>();
    auto challenge = firstResponse->get_future();
    const auto secondResponse = std::make_shared<std::promise<std::string>>();
    auto refusal = secondResponse->get_future();

    const auto codec = std::make_shared<StateTestCodec>();
    serverSession->setHandshakeExchangeHandler([](std::span<const uint8_t> data, const Context&) {
        EXPECT_EQ(data.front(), 1u);
        return Result<Step>::ok({{2}, false});
    }, codec);
    serverSession->setHandshakeAdmissionCallback([](const Context&) {
        ADD_FAILURE() << "A changed offer reached admission";
        return Result<void>::ok();
    });
    serverSession->setupCallbacks();

    clientConnHandle.setMessageCallback([codec, firstResponse, secondResponse](const std::vector<uint8_t>& data) {
        const auto parsed = deserialize(data);
        ASSERT_TRUE(parsed.success());
        capnp::FlatArrayMessageReader reader(parsed.value.asPtr());
        const auto decoded = codec->decode(reader);
        ASSERT_TRUE(decoded.success());
        ASSERT_TRUE(decoded.value.has_value());
        ASSERT_EQ(decoded.value->kind, SessionProtocolKind::Reply);
        const auto response = decoded.value->body.as<Protocol::HandshakeResponse>();
        EXPECT_FALSE(response.getSuccess());

        if (response.getContractExchange().size() != 0) {
            firstResponse->set_value();
        } else {
            secondResponse->set_value(response.getErrorMessage().cStr());
        }
    });

    const auto handshake = [&](const char* clientId, uint8_t exchange) {
        return codec->encode(SessionProtocolKind::Hello, [&](capnp::AnyStruct::Builder body) {
            auto request = body.as<Protocol::Handshake>();
            request.setProtocolVersion(SESSION_PROTOCOL_VERSION);
            request.setClientType("TestClient");
            request.setClientId(clientId);
            request.setLaunchId(kj::arrayPtr(LAUNCH_ID.data(), LAUNCH_ID.size()));
            request.setContractExchange(kj::arrayPtr(&exchange, 1));
        });
    };
    const auto offered = handshake("initial-client", 1);
    ASSERT_TRUE(offered.success());
    ASSERT_TRUE(clientConnHandle.send(offered.value).success());
    ASSERT_EQ(challenge.wait_for(std::chrono::seconds(2)), std::future_status::ready);

    const auto proof = handshake("replacement-client", 3);
    ASSERT_TRUE(proof.success());
    ASSERT_TRUE(clientConnHandle.send(proof.value).success());
    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), "Contract handshake request changed its offered identity");
    EXPECT_FALSE(serverSession->isHandshakeComplete());
}

// Test: Client initiates handshake, server responds automatically
TEST_F(NetworkSessionHandshakeTests, OrdinaryHandshakeCompletesWithSignedCodecsConfigured) {
    ASSERT_TRUE(connectSessions({}, {}, false, false));
    const auto codec = std::make_shared<StateTestCodec>();
    const auto rejectUnexpectedExchange = [](std::span<const uint8_t>, const auto&) {
        ADD_FAILURE() << "Ordinary handshake reached the contract verifier";
        return Result<NetworkSession::HandshakeExchangeStep>::err(NetworkError::HandshakeFailed);
    };
    clientSession->setHandshakeExchangeHandler(rejectUnexpectedExchange, codec);
    serverSession->setHandshakeExchangeHandler(rejectUnexpectedExchange, codec);
    serverSession->setupCallbacks();
    clientSession->setupCallbacks();

    // Initiate handshake from client
    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    // Wait for handshake to complete (server auto-responds, client receives response)
    for (int i = 0; i < 100; ++i) {
        if (clientSession->isHandshakeComplete() && serverSession->isHandshakeComplete()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // Both sides should have completed handshake
    EXPECT_TRUE(clientSession->isHandshakeComplete())
        << "Client handshake should complete after receiving HANDSHAKE_RESPONSE";
    EXPECT_TRUE(serverSession->isHandshakeComplete())
        << "Server handshake should complete after sending HANDSHAKE_RESPONSE";
}

TEST_F(NetworkSessionHandshakeTests, HandshakeAcceptsExactCoreDigest) {
    const std::string digest(64, 'a');
    ASSERT_TRUE(connectSessions(digest, digest));
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "matching-core", LAUNCH_ID).success());

    for (int attempt = 0; attempt < 100; ++attempt) {
        if (clientSession->isHandshakeComplete() && serverSession->isHandshakeComplete()) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(clientSession->isHandshakeComplete());
    EXPECT_TRUE(serverSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, HandshakeRejectsDifferentCoreDigest) {
    ASSERT_TRUE(connectSessions(std::string(64, 'a'), std::string(64, 'b')));
    auto lastError = std::make_shared<std::atomic<NetworkError>>(NetworkError::None);
    clientSession->setErrorCallback([lastError](NetworkError error, const std::string&) {
        lastError->store(error);
    });
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "different-core", LAUNCH_ID).success());

    for (int attempt = 0; attempt < 100; ++attempt) {
        if (lastError->load() != NetworkError::None) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_EQ(lastError->load(), NetworkError::HandshakeFailed);
    EXPECT_FALSE(clientSession->isHandshakeComplete());
    EXPECT_FALSE(serverSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, HandshakeRejectsUnsupportedProtocolVersion) {
    ASSERT_TRUE(connectSessions({}, {}, true, false));
    const auto offeredVersion = SESSION_PROTOCOL_VERSION + 1;
    const auto refused = std::make_shared<std::promise<std::string>>();
    auto refusal = refused->get_future();
    clientConnHandle.setMessageCallback([refused](const std::vector<uint8_t>& data) {
        const auto parsed = deserialize(data);
        ASSERT_TRUE(parsed.success());
        capnp::FlatArrayMessageReader reader(parsed.value.asPtr());
        auto message = Protocol::PlatformMessage::read(reader);
        ASSERT_TRUE(message.isHandshakeResponse());
        auto response = message.getHandshakeResponse();
        EXPECT_FALSE(response.getSuccess());
        EXPECT_EQ(response.getContractExchange().size(), 0u);
        refused->set_value(response.getErrorMessage().cStr());
    });

    capnp::MallocMessageBuilder builder;
    auto offer = Protocol::PlatformMessage::init(builder).initHandshake();
    offer.setProtocolVersion(offeredVersion);
    offer.setClientId("future-client");
    const auto frame = serialize(builder);
    ASSERT_TRUE(frame.success());
    ASSERT_TRUE(clientConnHandle.send(frame.value).success());

    ASSERT_EQ(refusal.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(refusal.get(), std::format("Unsupported session protocol version {} (expected {})",
                                       offeredVersion, SESSION_PROTOCOL_VERSION));
    EXPECT_FALSE(clientSession->isHandshakeComplete());
    EXPECT_FALSE(serverSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, HandshakeRejectsLegacySuccessWithoutRequestedCoreDigest) {
    ASSERT_TRUE(connectSessions({}, std::string(64, 'a'), false));
    auto lastError = std::make_shared<std::atomic<NetworkError>>(NetworkError::None);
    clientSession->setErrorCallback([lastError](NetworkError error, const std::string&) {
        lastError->store(error);
    });
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "exact-core", LAUNCH_ID).success());

    capnp::MallocMessageBuilder reply;
    Protocol::PlatformMessage::init(reply).initHandshakeResponse().setSuccess(true);
    const auto serialized = serialize(reply);
    ASSERT_TRUE(serialized.success());
    ASSERT_TRUE(serverConnHandle.send(serialized.value).success());

    for (int attempt = 0; attempt < 100; ++attempt) {
        if (lastError->load() != NetworkError::None) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_EQ(lastError->load(), NetworkError::HandshakeFailed);
    EXPECT_FALSE(clientSession->isHandshakeComplete());
}

TEST_F(NetworkSessionHandshakeTests, HandshakeAcceptsOrdinaryClientWithoutCoreDigestOffer) {
    ASSERT_TRUE(connectSessions(std::string(64, 'a')));
    ASSERT_TRUE(clientSession->performHandshake("TestClient", "legacy-client", LAUNCH_ID).success());

    for (int attempt = 0; attempt < 100; ++attempt) {
        if (clientSession->isHandshakeComplete() && serverSession->isHandshakeComplete()) {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(clientSession->isHandshakeComplete());
    EXPECT_TRUE(serverSession->isHandshakeComplete());
}

// Test: Messages are blocked before handshake completes
TEST_F(NetworkSessionHandshakeTests, MessagesBlockedBeforeHandshake) {
    ASSERT_TRUE(connectSessions());

    // Try to send EntityCreated before handshake
    auto result = clientSession->sendEntityCreated(123, "TestApp", "TestEntity", 0);

    // Should fail with handshake error
    EXPECT_TRUE(result.failed());
    EXPECT_EQ(result.error, NetworkError::HandshakeFailed);
}

TEST_F(NetworkSessionHandshakeTests, PortalAssetRangesRequireHandshakeAndValidateBothDirections) {
    ASSERT_TRUE(connectSessions());
    using Request = NetworkSession::PortalAssetRangeRequest;
    const auto request = portalAssetRangeRequest();
    const Request byIdRequest{
        .assetId = request.assetId,
        .requestId = request.requestId + 3,
        .offset = request.offset,
        .byId = true
    };
    auto visitExhibit = request;
    visitExhibit.requestId += 4;
    visitExhibit.share.publicationGeneration = 91;
    const NetworkSession::ContractAssetResponse response{request.requestId, true, request.offset + 3, {3, 4, 5}};
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(request).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(byIdRequest).error, NetworkError::HandshakeFailed);
    EXPECT_EQ(serverSession->sendPortalAssetRangeResponse(response).error, NetworkError::HandshakeFailed);

    const auto requests = std::make_shared<std::vector<Request>>();
    const auto requestReceived = std::make_shared<std::promise<std::vector<Request>>>();
    auto requestFuture = requestReceived->get_future();
    serverSession->setPortalAssetRangeRequestCallback([requestReceived, requests](Request received) {
        requests->push_back(std::move(received));
        if (requests->size() == 3) {
            requestReceived->set_value(*requests);
        }
    });
    using Response = NetworkSession::ContractAssetResponse;
    const auto responses = std::make_shared<std::vector<Response>>();
    const auto responseReceived = std::make_shared<std::promise<std::vector<Response>>>();
    auto responseFuture = responseReceived->get_future();
    clientSession->setPortalAssetRangeResponseCallback([responseReceived, responses](Response received) {
        responses->push_back(std::move(received));
        if (responses->size() == 3) {
            responseReceived->set_value(std::move(*responses));
        }
    });
    const auto accepted = std::make_shared<std::promise<void>>();
    auto acceptance = accepted->get_future();
    clientSession->setHandshakeCallback([accepted](const auto&, const auto&, const auto&, const auto&, const auto&) {
        accepted->set_value();
    });

    capnp::MallocMessageBuilder requestBuilder;
    auto requestWire = Protocol::PlatformMessage::init(requestBuilder).initPortalAssetRangeRequest();
    populatePortalAssetRangeRequest(requestWire, request);
    requestWire.setRequestId(request.requestId + 1);
    const auto preHandshake = serialize(requestBuilder);
    ASSERT_TRUE(preHandshake.success());
    ASSERT_TRUE(clientConnHandle.send(preHandshake.value).success());
    ASSERT_TRUE(clientSession->performHandshake("portal", "portal-asset-range-test", LAUNCH_ID).success());
    ASSERT_EQ(acceptance.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_TRUE(serverSession->isHandshakeComplete());
    EXPECT_EQ(clientSession->sendVisitRequest(7, "gallery").error, NetworkError::HandshakeFailed);
    EXPECT_EQ(serverSession->sendVisitResult(7, "gallery", true, {}).error, NetworkError::HandshakeFailed);

    auto invalidRequest = request;
    invalidRequest.requestId = 0;
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(invalidRequest).error, NetworkError::InvalidParameter);
    invalidRequest = request;
    invalidRequest.share.operationId = 0;
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(invalidRequest).error, NetworkError::InvalidParameter);
    invalidRequest = request;
    invalidRequest.share.field.resize(17);
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(invalidRequest).error, NetworkError::InvalidParameter);
    invalidRequest = request;
    invalidRequest.assetId.fill(0);
    EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(invalidRequest).error, NetworkError::InvalidParameter);

    requestWire.setSchemaDigest(std::string(64, 'A'));
    const auto invalidDigest = serialize(requestBuilder);
    ASSERT_TRUE(invalidDigest.success());
    ASSERT_TRUE(clientConnHandle.send(invalidDigest.value).success());
    requestWire.setSchemaDigest(request.share.schemaDigest);
    requestWire.setAssetId(kj::arrayPtr(request.assetId.data(), request.assetId.size() - 1));
    const auto invalidHash = serialize(requestBuilder);
    ASSERT_TRUE(invalidHash.success());
    ASSERT_TRUE(clientConnHandle.send(invalidHash.value).success());
    auto trailingWords = preHandshake.value;
    trailingWords.resize(trailingWords.size() + sizeof(capnp::word));
    ASSERT_TRUE(clientConnHandle.send(trailingWords).success());

    auto missingShare = byIdRequest;
    missingShare.byId = false;
    auto missingRequestIdById = byIdRequest;
    missingRequestIdById.requestId = 0;
    auto missingAsset = byIdRequest;
    missingAsset.assetId.fill(0);
    auto mixedModes = request;
    mixedModes.byId = true;
    auto mixedField = byIdRequest;
    mixedField.share.field = {0};
    auto mixedGeneration = byIdRequest;
    mixedGeneration.share.publicationGeneration = visitExhibit.share.publicationGeneration;
    for (const auto& malformed : {missingShare, missingRequestIdById, missingAsset, mixedModes, mixedField,
                                 mixedGeneration}) {
        EXPECT_EQ(clientSession->sendPortalAssetRangeRequest(malformed).error, NetworkError::InvalidParameter);
        capnp::MallocMessageBuilder malformedBuilder;
        auto malformedWire = Protocol::PlatformMessage::init(malformedBuilder).initPortalAssetRangeRequest();
        populatePortalAssetRangeRequest(malformedWire, malformed);
        const auto serialized = serialize(malformedBuilder);
        ASSERT_TRUE(serialized.success());
        ASSERT_TRUE(clientConnHandle.send(serialized.value).success());
    }

    ASSERT_TRUE(clientSession->sendPortalAssetRangeRequest(request).success());
    ASSERT_TRUE(clientSession->sendPortalAssetRangeRequest(byIdRequest).success());
    ASSERT_TRUE(clientSession->sendPortalAssetRangeRequest(visitExhibit).success());
    ASSERT_EQ(requestFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto receivedRequests = requestFuture.get();
    const auto& receivedRequest = receivedRequests[0];
    EXPECT_FALSE(receivedRequest.byId);
    EXPECT_EQ(receivedRequest.requestId, request.requestId);
    EXPECT_EQ(receivedRequest.offset, request.offset);
    EXPECT_EQ(receivedRequest.assetId, request.assetId);
    EXPECT_EQ(receivedRequest.share.origin, request.share.origin);
    EXPECT_EQ(receivedRequest.share.appId, request.share.appId);
    EXPECT_EQ(receivedRequest.share.schemaDigest, request.share.schemaDigest);
    EXPECT_EQ(receivedRequest.share.resource, request.share.resource);
    EXPECT_EQ(receivedRequest.share.audience, request.share.audience);
    EXPECT_EQ(receivedRequest.share.operationId, request.share.operationId);
    EXPECT_EQ(receivedRequest.share.field, request.share.field);
    EXPECT_EQ(receivedRequest.share.publicationGeneration, 0u);
    EXPECT_EQ(receivedRequests[2].requestId, visitExhibit.requestId);
    EXPECT_EQ(receivedRequests[2].share, visitExhibit.share);
    const auto& receivedById = receivedRequests[1];
    EXPECT_TRUE(receivedById.byId);
    EXPECT_EQ(receivedById.requestId, byIdRequest.requestId);
    EXPECT_EQ(receivedById.offset, byIdRequest.offset);
    EXPECT_EQ(receivedById.assetId, byIdRequest.assetId);
    EXPECT_TRUE(receivedById.share.origin.empty());
    EXPECT_TRUE(receivedById.share.appId.empty());
    EXPECT_TRUE(receivedById.share.schemaDigest.empty());
    EXPECT_TRUE(receivedById.share.resource.empty());
    EXPECT_TRUE(receivedById.share.audience.empty());
    EXPECT_EQ(receivedById.share.operationId, 0u);
    EXPECT_TRUE(receivedById.share.field.empty());

    auto invalidResponse = response;
    invalidResponse.data.resize(NetworkSession::CONTRACT_ASSET_RANGE_BYTES + 1);
    EXPECT_EQ(serverSession->sendPortalAssetRangeResponse(invalidResponse).error, NetworkError::InvalidParameter);
    capnp::MallocMessageBuilder responseBuilder;
    auto responseWire = Protocol::PlatformMessage::init(responseBuilder).initPortalAssetRangeResponse();
    responseWire.setTotalSize(response.totalSize);
    responseWire.setData(kj::arrayPtr(response.data.data(), response.data.size()));
    const auto missingRequestId = serialize(responseBuilder);
    ASSERT_TRUE(missingRequestId.success());
    ASSERT_TRUE(serverConnHandle.send(missingRequestId.value).success());

    responseWire.setRequestId(request.requestId + 1);
    const auto invalidMiss = serialize(responseBuilder);
    ASSERT_TRUE(invalidMiss.success());
    ASSERT_TRUE(serverConnHandle.send(invalidMiss.value).success());

    responseWire.setRequestId(request.requestId + 2);
    responseWire.setFound(true);
    responseWire.setTotalSize(invalidResponse.data.size());
    responseWire.setData(kj::arrayPtr(invalidResponse.data.data(), invalidResponse.data.size()));
    const auto oversizedData = serialize(responseBuilder);
    ASSERT_TRUE(oversizedData.success());
    ASSERT_TRUE(serverConnHandle.send(oversizedData.value).success());

    ASSERT_TRUE(serverSession->sendPortalAssetRangeResponse(response).success());
    ASSERT_EQ(responseFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto receivedResponses = responseFuture.get();
    for (size_t index = 0; index < 2; ++index) {
        const auto& rejectedResponse = receivedResponses[index];
        EXPECT_EQ(rejectedResponse.requestId, request.requestId + 1 + index);
        EXPECT_FALSE(rejectedResponse.found);
        EXPECT_EQ(rejectedResponse.totalSize, 0u);
        EXPECT_TRUE(rejectedResponse.data.empty());
    }

    const auto& receivedResponse = receivedResponses[2];
    EXPECT_EQ(receivedResponse.requestId, response.requestId);
    EXPECT_TRUE(receivedResponse.found);
    EXPECT_EQ(receivedResponse.totalSize, response.totalSize);
    EXPECT_EQ(receivedResponse.data, response.data);
}

// Test: Messages allowed after handshake completes
TEST_F(NetworkSessionHandshakeTests, MessagesAllowedAfterHandshake) {
    ASSERT_TRUE(connectSessions());

    std::atomic<bool> receivedEntity{false};
    std::atomic<uint64_t> receivedEntityId{0};

    // Set up server callback for EntityCreated
    serverSession->setEntityCreatedCallback([&](uint64_t entityId, const std::string& appId,
                                                const std::string& typeName, uint64_t parentId,
                                                const std::vector<NetworkSession::ComponentGroupData>& /*components*/,
                                                uint64_t /*targetSceneId*/, const std::string& /*entityName*/, const std::string&) {
        receivedEntityId = entityId;
        receivedEntity = true;
    });

    // Perform handshake
    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    // Wait for handshake to complete
    for (int i = 0; i < 100 && !clientSession->isHandshakeComplete(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(clientSession->isHandshakeComplete());

    // Now try to send EntityCreated
    auto result = clientSession->sendEntityCreated(12345, "TestApp", "TestEntity", 0);
    EXPECT_TRUE(result.success()) << result.errorMessage;

    // Wait for server to receive message
    for (int i = 0; i < 100 && !receivedEntity.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(receivedEntity.load()) << "Server should receive EntityCreated message";
    EXPECT_EQ(receivedEntityId.load(), 12345u);
}

// Test: Bidirectional entity messages after handshake
TEST_F(NetworkSessionHandshakeTests, BidirectionalEntityMessagesAfterHandshake) {
    ASSERT_TRUE(connectSessions());

    std::atomic<bool> serverReceivedEntity{false};
    std::atomic<bool> clientReceivedEntity{false};
    std::atomic<uint64_t> serverEntityId{0};
    std::atomic<uint64_t> clientEntityId{0};

    // Set up callbacks
    serverSession->setEntityCreatedCallback([&](uint64_t entityId, const std::string&, const std::string&, uint64_t,
                                                const std::vector<NetworkSession::ComponentGroupData>&, uint64_t,
                                                const std::string&, const std::string&) {
        serverEntityId = entityId;
        serverReceivedEntity = true;
    });

    clientSession->setEntityCreatedCallback([&](uint64_t entityId, const std::string&, const std::string&, uint64_t,
                                                const std::vector<NetworkSession::ComponentGroupData>&, uint64_t,
                                                const std::string&, const std::string&) {
        clientEntityId = entityId;
        clientReceivedEntity = true;
    });

    // Perform handshake
    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success());

    // Wait for handshake
    for (int i = 0; i < 100 && !clientSession->isHandshakeComplete(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(clientSession->isHandshakeComplete());
    ASSERT_TRUE(serverSession->isHandshakeComplete());

    // Send entity from client to server
    auto result1 = clientSession->sendEntityCreated(1001, "ClientApp", "ClientEntity", 0);
    EXPECT_TRUE(result1.success());

    // Send entity from server to client
    auto result2 = serverSession->sendEntityCreated(2002, "ServerApp", "ServerEntity", 0);
    EXPECT_TRUE(result2.success());

    // Wait for both messages to be received
    for (int i = 0; i < 100 && (!serverReceivedEntity.load() || !clientReceivedEntity.load()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(serverReceivedEntity.load());
    EXPECT_EQ(serverEntityId.load(), 1001u);

    EXPECT_TRUE(clientReceivedEntity.load());
    EXPECT_EQ(clientEntityId.load(), 2002u);
}

// EntityCreated's embedded component properties decode to the same PropertyType the
// sender registered them with.
TEST_F(NetworkSessionHandshakeTests, EntityCreatedPropertyTypeRoundTrips) {
    ASSERT_TRUE(connectSessions());

    std::atomic<bool> received{false};
    std::atomic<size_t> propertyCount{0};
    std::atomic<PropertyType> receivedType{PropertyType::Int32};

    serverSession->setEntityCreatedCallback(
        [&](uint64_t, const std::string&, const std::string&, uint64_t,
            const std::vector<NetworkSession::ComponentGroupData>& components, uint64_t, const std::string&, const std::string&) {
            if (!components.empty() && !components[0].properties.empty()) {
                propertyCount = components[0].properties.size();
                receivedType = components[0].properties[0].type;
            }
            received = true;
        });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success());

    for (int i = 0; i < 100 && !clientSession->isHandshakeComplete(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(clientSession->isHandshakeComplete());
    ASSERT_TRUE(serverSession->isHandshakeComplete());

    NetworkSession::ComponentGroupData component;
    component.typeHash = ComponentTypeHash{0x1234ULL, 0x5678ULL};
    component.componentName = "TestComponent";
    PropertyMetadata prop;
    prop.hash = PropertyHash{0xCCCCCCCCCCCCCCCCULL, 0xDDDDDDDDDDDDDDDDULL};
    prop.entityId = 55;
    prop.componentType = component.typeHash;
    prop.propertyName = "rotation";
    prop.type = PropertyType::Quat;
    prop.registeredAt = 0;
    component.properties.push_back(prop);

    auto result = clientSession->sendEntityCreated(55, "TestApp", "TestEntity", 0, {component});
    EXPECT_TRUE(result.success()) << result.errorMessage;

    for (int i = 0; i < 100 && !received.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(received.load());
    ASSERT_EQ(propertyCount.load(), 1u);
    EXPECT_EQ(receivedType.load(), PropertyType::Quat)
        << "ENTITY_CREATED decode must produce the same PropertyType the sender registered, via "
           "fromCapnpPropertyType";
}

TEST_F(NetworkSessionHandshakeTests, EntityCreatedPreservesScopedAssetMetadataAndRejectsInvalidShares) {
    ASSERT_TRUE(connectSessions());
    auto admitted = std::make_shared<std::promise<void>>();
    auto admission = admitted->get_future();
    clientSession->setHandshakeCallback([admitted](const auto&, const auto&, const auto&, const auto&, const auto&) {
        admitted->set_value();
    });
    using Group = NetworkSession::ComponentGroupData;
    auto groupsReceived = std::make_shared<std::promise<std::vector<Group>>>();
    auto groupsFuture = groupsReceived->get_future();
    clientSession->setEntityCreatedCallback(
        [groupsReceived](uint64_t, const std::string&, const std::string&, uint64_t, const std::vector<Group>& groups,
                         uint64_t, const std::string&, const std::string&) {
            groupsReceived->set_value(groups);
        });
    ASSERT_TRUE(clientSession->performHandshake("portal", "owner", LAUNCH_ID).success());
    ASSERT_EQ(admission.wait_for(std::chrono::seconds(2)), std::future_status::ready);

    auto share = portalAssetRangeRequest().share;
    share.publicationGeneration = 91;
    Group meshGroup;
    meshGroup.componentName = "MeshComponent";
    meshGroup.assetShare = share;

    auto invalidGroup = meshGroup;
    invalidGroup.assetShare->field.clear();
    EXPECT_EQ(serverSession->sendEntityCreated(55, "Gallery", "Exhibit", 0, {invalidGroup}).error,
              NetworkError::InvalidParameter);
    invalidGroup = meshGroup;
    invalidGroup.assetShare->publicationGeneration = 0;
    EXPECT_EQ(serverSession->sendEntityCreated(55, "Gallery", "Exhibit", 0, {invalidGroup}).error,
              NetworkError::InvalidParameter);
    EXPECT_EQ(serverSession->sendComponentAdded(55, meshGroup).error, NetworkError::InvalidParameter);

    capnp::MallocMessageBuilder invalidBuilder;
    auto invalidEntity = Protocol::PlatformMessage::init(invalidBuilder).initEntityCreated();
    invalidEntity.setEntityId(55);
    auto invalidShare = invalidEntity.initComponents(1)[0].initAssetShare();
    invalidShare.setOrigin(share.origin);
    invalidShare.setAppId(share.appId);
    invalidShare.setSchemaDigest(share.schemaDigest);
    invalidShare.setResource(share.resource);
    invalidShare.setAudience(share.audience);
    invalidShare.setOperationId(share.operationId);
    auto field = invalidShare.initField(share.field.size());
    for (size_t index = 0; index < share.field.size(); ++index) {
        field.set(index, share.field[index]);
    }

    const auto invalidBytes = serialize(invalidBuilder);
    ASSERT_TRUE(invalidBytes.success());
    ASSERT_TRUE(serverConnHandle.send(invalidBytes.value).success());

    Group transformGroup;
    transformGroup.componentName = "Transform";
    ASSERT_TRUE(serverSession->sendEntityCreated(55, "Gallery", "Exhibit", 0, {transformGroup, meshGroup}).success());
    ASSERT_EQ(groupsFuture.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto groups = groupsFuture.get();
    ASSERT_EQ(groups.size(), 2u);
    EXPECT_FALSE(groups[0].assetShare);
    ASSERT_TRUE(groups[1].assetShare);
    EXPECT_EQ(*groups[1].assetShare, share);
}

// ComponentAdded round-trips with correct entityId/typeHash/properties and does not
// fire the error callback: an unhandled message type falls into the dispatch's default
// case, which logs "Unknown message type" and fires the error callback.
TEST_F(NetworkSessionHandshakeTests, ComponentAddedRoundTripsWithoutError) {
    ASSERT_TRUE(connectSessions());

    std::atomic<bool> receivedComponentAdded{false};
    std::atomic<bool> errorFired{false};
    std::atomic<uint64_t> receivedEntityId{0};
    std::atomic<uint64_t> receivedTypeHashHigh{0};
    std::atomic<uint64_t> receivedTypeHashLow{0};
    std::atomic<size_t> receivedPropertyCount{0};
    std::atomic<PropertyType> receivedPropertyType{PropertyType::Int32};

    serverSession->setErrorCallback([&](NetworkError, const std::string&) { errorFired = true; });

    serverSession->setComponentAddedCallback(
        [&](uint64_t entityId, const NetworkSession::ComponentGroupData& component) {
            receivedEntityId = entityId;
            receivedTypeHashHigh = component.typeHash.high;
            receivedTypeHashLow = component.typeHash.low;
            receivedPropertyCount = component.properties.size();
            if (!component.properties.empty()) {
                receivedPropertyType = component.properties[0].type;
            }
            receivedComponentAdded = true;
        });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success());

    for (int i = 0; i < 100 && !clientSession->isHandshakeComplete(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(clientSession->isHandshakeComplete());
    ASSERT_TRUE(serverSession->isHandshakeComplete());

    NetworkSession::ComponentGroupData component;
    component.typeHash = ComponentTypeHash{0x1111222233334444ULL, 0x5555666677778888ULL};
    component.componentName = "TestComponent";
    PropertyMetadata prop;
    prop.hash = PropertyHash{0xAAAAAAAAAAAAAAAAULL, 0xBBBBBBBBBBBBBBBBULL};
    prop.entityId = 42;
    prop.componentType = component.typeHash;
    prop.propertyName = "value";
    prop.type = PropertyType::Float32;
    prop.registeredAt = 0;
    component.properties.push_back(prop);

    auto result = clientSession->sendComponentAdded(42, component);
    EXPECT_TRUE(result.success()) << result.errorMessage;

    for (int i = 0; i < 100 && !receivedComponentAdded.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(receivedComponentAdded.load()) << "Server should receive ComponentAdded message";
    EXPECT_EQ(receivedEntityId.load(), 42u);
    EXPECT_EQ(receivedTypeHashHigh.load(), 0x1111222233334444ULL);
    EXPECT_EQ(receivedTypeHashLow.load(), 0x5555666677778888ULL);
    ASSERT_EQ(receivedPropertyCount.load(), 1u);
    EXPECT_EQ(receivedPropertyType.load(), PropertyType::Float32)
        << "COMPONENT_ADDED decode must produce the same PropertyType the sender registered, via "
           "fromCapnpPropertyType";

    // Give any spurious error callback time to fire before asserting it did not.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(errorFired.load()) << "ComponentAdded must not be treated as an unknown message type";
}

// ComponentRemoved round-trips with correct entityId/typeHash and does not fire the
// error callback.
TEST_F(NetworkSessionHandshakeTests, ComponentRemovedRoundTripsWithoutError) {
    ASSERT_TRUE(connectSessions());

    std::atomic<bool> receivedComponentRemoved{false};
    std::atomic<bool> errorFired{false};
    std::atomic<uint64_t> receivedEntityId{0};
    std::atomic<uint64_t> receivedTypeHashHigh{0};
    std::atomic<uint64_t> receivedTypeHashLow{0};

    serverSession->setErrorCallback([&](NetworkError, const std::string&) { errorFired = true; });

    serverSession->setComponentRemovedCallback([&](uint64_t entityId, ComponentTypeHash typeHash) {
        receivedEntityId = entityId;
        receivedTypeHashHigh = typeHash.high;
        receivedTypeHashLow = typeHash.low;
        receivedComponentRemoved = true;
    });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success());

    for (int i = 0; i < 100 && !clientSession->isHandshakeComplete(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(clientSession->isHandshakeComplete());
    ASSERT_TRUE(serverSession->isHandshakeComplete());

    ComponentTypeHash typeHash{0x9999AAAABBBBCCCCULL, 0xDDDDEEEEFFFF0000ULL};
    auto result = clientSession->sendComponentRemoved(77, typeHash);
    EXPECT_TRUE(result.success()) << result.errorMessage;

    for (int i = 0; i < 100 && !receivedComponentRemoved.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(receivedComponentRemoved.load()) << "Server should receive ComponentRemoved message";
    EXPECT_EQ(receivedEntityId.load(), 77u);
    EXPECT_EQ(receivedTypeHashHigh.load(), 0x9999AAAABBBBCCCCULL);
    EXPECT_EQ(receivedTypeHashLow.load(), 0xDDDDEEEEFFFF0000ULL);

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(errorFired.load()) << "ComponentRemoved must not be treated as an unknown message type";
}

// CreateNodeResponse round-trips all four fields and does not fire the error callback.
TEST_F(NetworkSessionHandshakeTests, CreateNodeResponseRoundTripsWithoutError) {
    ASSERT_TRUE(connectSessions());

    std::atomic<bool> receivedResponse{false};
    std::atomic<bool> errorFired{false};
    std::atomic<uint32_t> receivedRequestId{0};
    std::atomic<uint64_t> receivedNodeId{0};
    std::atomic<bool> receivedSuccess{true};
    std::mutex messageMutex;
    std::string receivedErrorMessage;

    clientSession->setErrorCallback([&](NetworkError, const std::string&) { errorFired = true; });

    clientSession->setCreateNodeResponseCallback(
        [&](uint32_t requestId, uint64_t nodeId, bool success, const std::string& errorMessage, const std::string&) {
            {
                std::lock_guard<std::mutex> lock(messageMutex);
                receivedErrorMessage = errorMessage;
            }
            receivedRequestId = requestId;
            receivedNodeId = nodeId;
            receivedSuccess = success;
            receivedResponse = true;
        });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success());

    for (int i = 0; i < 100 && !clientSession->isHandshakeComplete(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(clientSession->isHandshakeComplete());
    ASSERT_TRUE(serverSession->isHandshakeComplete());

    auto result = serverSession->sendCreateNodeResponse(0xDEADBEEFu, 0x1122334455667788ULL, false, "boom");
    EXPECT_TRUE(result.success()) << result.errorMessage;

    // The error callback is checked only after the response callback fired or the bounded wait expired.
    for (int i = 0; i < 200 && !receivedResponse.load() && !errorFired.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(receivedResponse.load()) << "Client should receive CreateNodeResponse message";
    EXPECT_EQ(receivedRequestId.load(), 0xDEADBEEFu);
    EXPECT_EQ(receivedNodeId.load(), 0x1122334455667788ULL);
    EXPECT_FALSE(receivedSuccess.load());
    {
        std::lock_guard<std::mutex> lock(messageMutex);
        EXPECT_EQ(receivedErrorMessage, "boom");
    }
    EXPECT_FALSE(errorFired.load()) << "CreateNodeResponse must not be treated as an unknown message type";
}

// Test: Handshake with protocol version and capabilities
TEST_F(NetworkSessionHandshakeTests, HandshakeNegotiatesCapabilities) {
    ASSERT_TRUE(connectSessions());

    // Perform handshake (client sends capabilities, server echoes them back)
    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success());

    // Wait for handshake to complete
    for (int i = 0; i < 100 && !clientSession->isHandshakeComplete(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(clientSession->isHandshakeComplete());
    EXPECT_TRUE(serverSession->isHandshakeComplete());

    // In the current implementation, server echoes client capabilities
    // Both should agree on schema support being enabled
    // (This is implicit - actual capability values would need getters to verify)
}

// Test: Handshake timeout scenario (server never responds)
// Note: This test verifies client behavior when handshake isn't completed
TEST_F(NetworkSessionHandshakeTests, IncompleteHandshakeBlocksSending) {
    ASSERT_TRUE(connectSessions());

    // Don't perform handshake - just try to send

    auto result = clientSession->sendEntityCreated(999, "TestApp", "TestEntity", 0);
    EXPECT_TRUE(result.failed());
    EXPECT_EQ(result.error, NetworkError::HandshakeFailed);
}

// Test: Handshake callback is invoked on server when handshake completes
TEST_F(NetworkSessionHandshakeTests, ServerHandshakeCallbackInvoked) {
    ASSERT_TRUE(connectSessions());

    std::atomic<bool> callbackInvoked{false};
    std::string receivedClientType;
    std::string receivedClientId;
    std::mutex callbackMutex;

    // Set handshake callback on server
    serverSession->setHandshakeCallback([&](const std::string& clientType, const std::string& clientId,
                                            const std::vector<uint8_t>&, const std::vector<uint8_t>&,
                                            const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        receivedClientType = clientType;
        receivedClientId = clientId;
        callbackInvoked = true;
    });

    // Client initiates handshake
    auto handshakeResult = clientSession->performHandshake("TestClient", "client-123", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    // Wait for handshake to complete and callback to be invoked
    for (int i = 0; i < 100 && !callbackInvoked.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // Verify callback was invoked with correct parameters
    EXPECT_TRUE(callbackInvoked.load()) << "Server handshake callback should be invoked";
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        EXPECT_EQ(receivedClientType, "TestClient");
        EXPECT_EQ(receivedClientId, "client-123");
    }

    // Both sessions should have completed handshake
    EXPECT_TRUE(serverSession->isHandshakeComplete());
    EXPECT_TRUE(clientSession->isHandshakeComplete());
}

// Test: Handshake callback timing - invoked before messages can be sent
TEST_F(NetworkSessionHandshakeTests, HandshakeCallbackTimingCorrect) {
    ASSERT_TRUE(connectSessions());

    std::atomic<bool> handshakeCallbackInvoked{false};
    std::atomic<bool> canSendMessages{false};
    std::condition_variable cv;
    std::mutex mtx;

    // Set handshake callback that signals when handshake completes
    serverSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                                            const std::vector<uint8_t>&, const std::string&) {
        handshakeCallbackInvoked = true;
        // At this point, server should be able to send messages
        auto result = serverSession->sendEntityCreated(999, "ServerApp", "ServerEntity", 0);
        canSendMessages = result.success();
        cv.notify_all();
    });

    // Client initiates handshake
    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success());

    // Wait for callback with timeout
    {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait_for(lock, std::chrono::seconds(1), [&] { return handshakeCallbackInvoked.load(); });
    }

    EXPECT_TRUE(handshakeCallbackInvoked.load()) << "Handshake callback should be invoked";
    EXPECT_TRUE(canSendMessages.load()) << "Server should be able to send messages from within handshake callback";
}

// Test: Canvas mints a 32-byte instance token when none is presented
TEST_F(NetworkSessionHandshakeTests, InstanceTokenMintedWhenNonePresented) {
    ASSERT_TRUE(connectSessions());

    std::mutex callbackMutex;
    std::vector<uint8_t> serverToken;
    std::vector<uint8_t> clientToken;
    std::atomic<bool> serverInvoked{false};
    std::atomic<bool> clientInvoked{false};

    serverSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                                            const std::vector<uint8_t>& token, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        serverToken = token;
        serverInvoked = true;
    });
    clientSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                                            const std::vector<uint8_t>& token, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        clientToken = token;
        clientInvoked = true;
    });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    for (int i = 0; i < 100 && !(serverInvoked.load() && clientInvoked.load()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(serverInvoked.load());
    ASSERT_TRUE(clientInvoked.load());
    std::lock_guard<std::mutex> lock(callbackMutex);
    EXPECT_EQ(serverToken.size(), 32u);
    EXPECT_EQ(clientToken, serverToken);
}

// Test: A 32-byte token presented by the client is echoed back unchanged
TEST_F(NetworkSessionHandshakeTests, InstanceTokenEchoedWhenPresented) {
    ASSERT_TRUE(connectSessions());

    std::vector<uint8_t> presentedToken(32);
    for (size_t index = 0; index < presentedToken.size(); ++index) {
        presentedToken[index] = static_cast<uint8_t>(index + 1);
    }

    std::mutex callbackMutex;
    std::vector<uint8_t> serverToken;
    std::vector<uint8_t> clientToken;
    std::atomic<bool> serverInvoked{false};
    std::atomic<bool> clientInvoked{false};

    serverSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                                            const std::vector<uint8_t>& token, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        serverToken = token;
        serverInvoked = true;
    });
    clientSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                                            const std::vector<uint8_t>& token, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        clientToken = token;
        clientInvoked = true;
    });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID, presentedToken);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    for (int i = 0; i < 100 && !(serverInvoked.load() && clientInvoked.load()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(serverInvoked.load());
    ASSERT_TRUE(clientInvoked.load());
    std::lock_guard<std::mutex> lock(callbackMutex);
    EXPECT_EQ(serverToken, presentedToken);
    EXPECT_EQ(clientToken, presentedToken);
}

// Test: A token that is not 32 bytes is replaced by a freshly minted 32-byte token
TEST_F(NetworkSessionHandshakeTests, InstanceTokenWrongSizeIsReplaced) {
    ASSERT_TRUE(connectSessions());

    std::vector<uint8_t> shortToken = {1, 2, 3, 4, 5};

    std::mutex callbackMutex;
    std::vector<uint8_t> serverToken;
    std::vector<uint8_t> clientToken;
    std::atomic<bool> serverInvoked{false};
    std::atomic<bool> clientInvoked{false};

    serverSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                                            const std::vector<uint8_t>& token, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        serverToken = token;
        serverInvoked = true;
    });
    clientSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                                            const std::vector<uint8_t>& token, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        clientToken = token;
        clientInvoked = true;
    });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID, shortToken);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    for (int i = 0; i < 100 && !(serverInvoked.load() && clientInvoked.load()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(serverInvoked.load());
    ASSERT_TRUE(clientInvoked.load());
    std::lock_guard<std::mutex> lock(callbackMutex);
    EXPECT_EQ(serverToken.size(), 32u);
    EXPECT_EQ(clientToken, serverToken);
    EXPECT_NE(serverToken, shortToken);
}

// Test: The manifest text passed to performHandshake reaches the server callback unchanged
TEST_F(NetworkSessionHandshakeTests, ManifestDeliveredToServerCallback) {
    ASSERT_TRUE(connectSessions());

    const std::string manifestText = R"({"manifestVersion":1,"app":{"id":"client-001","name":"client-001","developer":"Test","version":"1.0.0","kind":"headless"}})";

    std::mutex callbackMutex;
    std::string receivedManifest;
    std::atomic<bool> serverInvoked{false};

    serverSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>&,
                                            const std::vector<uint8_t>&, const std::string& manifest) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        receivedManifest = manifest;
        serverInvoked = true;
    });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID, {}, manifestText);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    for (int i = 0; i < 100 && !serverInvoked.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(serverInvoked.load());
    std::lock_guard<std::mutex> lock(callbackMutex);
    EXPECT_EQ(receivedManifest, manifestText);
}

// Test: The 16-byte launch id passed to performHandshake reaches the server callback unchanged
TEST_F(NetworkSessionHandshakeTests, LaunchIdDeliveredToServerCallback) {
    ASSERT_TRUE(connectSessions());

    std::vector<uint8_t> sentLaunchId(16);
    for (size_t index = 0; index < sentLaunchId.size(); ++index) {
        sentLaunchId[index] = static_cast<uint8_t>(0xF0 - index);
    }

    std::mutex callbackMutex;
    std::vector<uint8_t> receivedLaunchId;
    std::atomic<bool> serverInvoked{false};

    serverSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>& launchId,
                                            const std::vector<uint8_t>&, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        receivedLaunchId = launchId;
        serverInvoked = true;
    });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", sentLaunchId);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    for (int i = 0; i < 100 && !serverInvoked.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(serverInvoked.load());
    std::lock_guard<std::mutex> lock(callbackMutex);
    EXPECT_EQ(receivedLaunchId.size(), 16u);
    EXPECT_EQ(receivedLaunchId, sentLaunchId);
}

// Test: The client handshake callback reports the client's own launch id
TEST_F(NetworkSessionHandshakeTests, LaunchIdReportedToClientCallback) {
    ASSERT_TRUE(connectSessions());

    std::vector<uint8_t> sentLaunchId(16);
    for (size_t index = 0; index < sentLaunchId.size(); ++index) {
        sentLaunchId[index] = static_cast<uint8_t>(index + 0x20);
    }

    std::mutex callbackMutex;
    std::vector<uint8_t> reportedLaunchId;
    std::atomic<bool> clientInvoked{false};

    clientSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>& launchId,
                                            const std::vector<uint8_t>&, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        reportedLaunchId = launchId;
        clientInvoked = true;
    });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", sentLaunchId);
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    for (int i = 0; i < 100 && !clientInvoked.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(clientInvoked.load());
    std::lock_guard<std::mutex> lock(callbackMutex);
    EXPECT_EQ(reportedLaunchId, sentLaunchId);
}

// Test: The session layer passes an empty launch id through; refusing it is the canvas's job
TEST_F(NetworkSessionHandshakeTests, EmptyLaunchIdDeliveredEmpty) {
    ASSERT_TRUE(connectSessions());

    std::mutex callbackMutex;
    std::vector<uint8_t> receivedLaunchId = {1, 2, 3};
    std::atomic<bool> serverInvoked{false};

    serverSession->setHandshakeCallback([&](const std::string&, const std::string&, const std::vector<uint8_t>& launchId,
                                            const std::vector<uint8_t>&, const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        receivedLaunchId = launchId;
        serverInvoked = true;
    });

    auto handshakeResult = clientSession->performHandshake("TestClient", "client-001", {});
    ASSERT_TRUE(handshakeResult.success()) << handshakeResult.errorMessage;

    for (int i = 0; i < 100 && !serverInvoked.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    ASSERT_TRUE(serverInvoked.load());
    std::lock_guard<std::mutex> lock(callbackMutex);
    EXPECT_TRUE(receivedLaunchId.empty());
    EXPECT_TRUE(serverSession->isHandshakeComplete());
}

// Test: Multiple sessions each get their own handshake callbacks
TEST_F(NetworkSessionHandshakeTests, MultipleSessionHandshakeCallbacks) {
    // Create first connection pair
    ASSERT_TRUE(connectSessions());

    std::atomic<int> handshakeCount{0};
    std::string firstClientId;
    std::string secondClientId;
    std::mutex callbackMutex;

    // Set handshake callback on first server session
    serverSession->setHandshakeCallback([&](const std::string&, const std::string& clientId,
                                            const std::vector<uint8_t>&, const std::vector<uint8_t>&,
                                            const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        firstClientId = clientId;
        handshakeCount++;
    });

    // Client initiates handshake
    auto handshake1 = clientSession->performHandshake("TestClient", "client-001", LAUNCH_ID);
    ASSERT_TRUE(handshake1.success());

    // Wait for first handshake
    for (int i = 0; i < 100 && handshakeCount.load() < 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_EQ(handshakeCount.load(), 1);
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        EXPECT_EQ(firstClientId, "client-001");
    }

    // Create second connection pair
    std::string endpoint2 = "/tmp/entropy_handshake_test_multi_" + std::to_string(getTestCounter()) + ".sock";
    auto serverMgr2 = std::make_unique<ConnectionManager>(8);
    auto clientMgr2 = std::make_unique<ConnectionManager>(8);
    auto server2 = createLocalServer(serverMgr2.get(), endpoint2);
    ASSERT_TRUE(server2->listen().success());

    ConnectionHandle serverConnHandle2;
    std::thread serverThread([&]() { serverConnHandle2 = server2->accept(); });

    auto clientConnHandle2 = clientMgr2->openLocalConnection(endpoint2);
    ASSERT_TRUE(clientConnHandle2.valid());
    ASSERT_TRUE(clientConnHandle2.connect().success());

    serverThread.join();
    ASSERT_TRUE(serverConnHandle2.valid());

    // Wait for connection
    for (int i = 0; i < 100 && !clientConnHandle2.isConnected(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    auto* serverConn2 = serverMgr2->getConnectionPointer(serverConnHandle2);
    auto* clientConn2 = clientMgr2->getConnectionPointer(clientConnHandle2);
    ASSERT_NE(serverConn2, nullptr);
    ASSERT_NE(clientConn2, nullptr);

    auto serverSession2 = std::make_unique<NetworkSession>(serverConn2);
    auto clientSession2 = std::make_unique<NetworkSession>(clientConn2);

    // Set up callbacks manually (SessionManager does this automatically in production)
    serverSession2->setupCallbacks();
    clientSession2->setupCallbacks();

    // Set handshake callback on second server session
    serverSession2->setHandshakeCallback([&](const std::string&, const std::string& clientId,
                                             const std::vector<uint8_t>&, const std::vector<uint8_t>&,
                                             const std::string&) {
        std::lock_guard<std::mutex> lock(callbackMutex);
        secondClientId = clientId;
        handshakeCount++;
    });

    // Second client initiates handshake
    auto handshake2 = clientSession2->performHandshake("TestClient", "client-002", LAUNCH_ID);
    ASSERT_TRUE(handshake2.success());

    // Wait for second handshake
    for (int i = 0; i < 100 && handshakeCount.load() < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_EQ(handshakeCount.load(), 2) << "Both handshake callbacks should be invoked";
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        EXPECT_EQ(firstClientId, "client-001");
        EXPECT_EQ(secondClientId, "client-002");
    }

    // Cleanup second connection
    clientSession2.reset();
    serverSession2.reset();
    clientConnHandle2.close();
    serverConnHandle2.close();
    server2->close();
}
