/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#include "SessionManager.h"

#include <Logging/Logger.h>

#include <format>

namespace EntropyEngine::Networking
{

SessionManager::SessionManager(ConnectionManager* connectionManager, size_t capacity,
                               ComponentSchemaRegistry* schemaRegistry)
    : _connectionManager(connectionManager),
      _schemaRegistry(schemaRegistry),
      _capacity(capacity),
      _sessionSlots(capacity) {
    // Initialize lock-free free list
    for (size_t i = 0; i < _capacity - 1; ++i) {
        _sessionSlots[i].nextFree.store(static_cast<uint32_t>(i + 1), std::memory_order_relaxed);
    }
    _sessionSlots[_capacity - 1].nextFree.store(INVALID_INDEX, std::memory_order_relaxed);
    _freeListHead.store(0, std::memory_order_relaxed);

    // Hook into schema registry changes if provided
    if (_schemaRegistry) {
        _schemaRegistry->setSchemaPublishedCallback([this](ComponentTypeHash typeHash, const ComponentSchema& schema) {
            broadcastSchemaAdvertisement(typeHash, schema);
        });

        _schemaRegistry->setSchemaUnpublishedCallback(
            [this](ComponentTypeHash typeHash) { broadcastSchemaUnpublish(typeHash); });
    }
}

SessionManager::~SessionManager() {
    // Clean up all sessions
    for (auto& slot : _sessionSlots) {
        slot.session.reset();
    }
}

uint32_t SessionManager::allocateSlot() {
    auto packHead = [](uint32_t idx, uint32_t tag) -> uint64_t {
        return (static_cast<uint64_t>(tag) << 32) | static_cast<uint64_t>(idx);
    };
    auto headIndex = [](uint64_t h) -> uint32_t { return static_cast<uint32_t>(h & 0xFFFFFFFFull); };
    auto headTag = [](uint64_t h) -> uint32_t { return static_cast<uint32_t>(h >> 32); };

    uint64_t head = _freeListHead.load(std::memory_order_acquire);
    for (;;) {
        uint32_t idx = headIndex(head);
        if (idx == INVALID_INDEX) {
            return INVALID_INDEX;  // No free slots
        }
        uint32_t next = _sessionSlots[idx].nextFree.load(std::memory_order_acquire);
        uint64_t newHead = packHead(next, headTag(head) + 1);
        if (_freeListHead.compare_exchange_weak(head, newHead, std::memory_order_acq_rel, std::memory_order_acquire)) {
            _activeCount.fetch_add(1, std::memory_order_acq_rel);
            return idx;
        }
    }
}

void SessionManager::returnSlotToFreeList(uint32_t index) {
    auto& slot = _sessionSlots[index];

    // Increment generation
    slot.generation.fetch_add(1, std::memory_order_acq_rel);

    // Clear session
    slot.session.reset();

    // Decrement active count
    _activeCount.fetch_sub(1, std::memory_order_acq_rel);

    // Push back to free list
    auto packHead = [](uint32_t idx, uint32_t tag) -> uint64_t {
        return (static_cast<uint64_t>(tag) << 32) | static_cast<uint64_t>(idx);
    };
    auto headIndex = [](uint64_t h) -> uint32_t { return static_cast<uint32_t>(h & 0xFFFFFFFFull); };
    auto headTag = [](uint64_t h) -> uint32_t { return static_cast<uint32_t>(h >> 32); };

    uint64_t old = _freeListHead.load(std::memory_order_acquire);
    for (;;) {
        uint32_t oldIdx = headIndex(old);
        slot.nextFree.store(oldIdx, std::memory_order_release);
        uint64_t newH = packHead(index, headTag(old) + 1);
        if (_freeListHead.compare_exchange_weak(old, newH, std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
    }
}

SessionHandle SessionManager::createSession(ConnectionHandle connection, PropertyRegistry* externalRegistry) {
    if (!connection.valid()) {
        return SessionHandle();  // Invalid connection
    }

    uint32_t index = allocateSlot();
    if (index == INVALID_INDEX) {
        return SessionHandle();  // Full
    }

    auto& slot = _sessionSlots[index];
    uint32_t generation = slot.generation.load(std::memory_order_acquire);

    try {
        // Store connection handle
        slot.connection = connection;

        // Get underlying connection pointer
        NetworkConnection* connPtr = _connectionManager->getConnectionPointer(connection);
        ENTROPY_LOG_DEBUG(std::format("SessionManager::createSession: Got connection pointer {} for handle {}/{}",
                                      (void*)connPtr, connection.handleIndex(), connection.handleGeneration()));
        if (!connPtr) {
            returnSlotToFreeList(index);
            return SessionHandle();
        }

        // Create NetworkSession wrapping the connection, optional external registry, and schema registry
        ENTROPY_LOG_DEBUG(
            std::format("SessionManager::createSession: Creating NetworkSession with connection {}", (void*)connPtr));
        slot.session = std::make_unique<NetworkSession>(connPtr, externalRegistry, _schemaRegistry);

        // Register NetworkSession's callbacks with ConnectionManager's fan-out system
        // This ensures callbacks work correctly even after connect() is called
        auto* session = slot.session.get();  // Capture raw pointer for lambda
        _connectionManager->setMessageCallback(connection, [session](const std::vector<uint8_t>& data) {
            // Hot path: removed per-message DEBUG logging
            session->onMessageReceived(data);
        });

        _connectionManager->setStateCallback(
            connection, [session](ConnectionState state) { session->onConnectionStateChanged(state); });

        // Register named channel callbacks directly on the underlying connection.
        // ConnectionManager only fans out the default message callback; named channels
        // (e.g. asset-download, asset-upload) are dispatched by the backend's
        // onChannelMessageReceived → _channelCallbacks map, bypassing ConnectionManager.
        // Without this, messages sent on named data channels are silently dropped.
        auto channelHandler = [session](const std::vector<uint8_t>& data) { session->onMessageReceived(data); };
        connPtr->setChannelMessageCallback(NetworkConnection::CHANNEL_ASSET_DOWNLOAD, channelHandler);
        connPtr->setChannelMessageCallback(NetworkConnection::CHANNEL_ASSET_UPLOAD, channelHandler);

        return SessionHandle(this, index, generation);
    } catch (const std::exception& e) {
        // Failed to create session - return slot to free list
        returnSlotToFreeList(index);
        return SessionHandle();
    }
}

Result<void> SessionManager::destroySession(const SessionHandle& handle) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    // Clear callbacks in NetworkSession before destroying
    if (slot.session) {
        slot.session->clearCallbacks();
    }

    // Clear connection callbacks in ConnectionManager
    if (slot.connection.valid()) {
        _connectionManager->setMessageCallback(slot.connection, nullptr);
        _connectionManager->setStateCallback(slot.connection, nullptr);

        // Clear named channel callbacks set directly on the connection
        NetworkConnection* connPtr = _connectionManager->getConnectionPointer(slot.connection);
        if (connPtr) {
            connPtr->setChannelMessageCallback(NetworkConnection::CHANNEL_ASSET_DOWNLOAD, nullptr);
            connPtr->setChannelMessageCallback(NetworkConnection::CHANNEL_ASSET_UPLOAD, nullptr);
        }
    }

    // Return slot to free list (increments generation, clears session)
    returnSlotToFreeList(index);

    ENTROPY_LOG_DEBUG(std::format("SessionManager: Destroyed session at slot {}", index));
    return Result<void>::ok();
}

bool SessionManager::validateHandle(const SessionHandle& handle) const noexcept {
    if (handle.handleOwner() != static_cast<const void*>(this)) return false;

    uint32_t index = handle.handleIndex();
    if (index >= _capacity) return false;

    uint32_t currentGen = _sessionSlots[index].generation.load(std::memory_order_acquire);
    return currentGen == handle.handleGeneration();
}

bool SessionManager::isValidHandle(const SessionHandle& handle) const noexcept {
    return validateHandle(handle);
}

Result<void> SessionManager::setEntityCreatedCallback(const SessionHandle& handle, EntityCreatedCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setEntityCreatedCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setEntityDestroyedCallback(const SessionHandle& handle, EntityDestroyedCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setEntityDestroyedCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setComponentAddedCallback(const SessionHandle& handle, ComponentAddedCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setComponentAddedCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setComponentRemovedCallback(const SessionHandle& handle,
                                                          ComponentRemovedCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setComponentRemovedCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setCreateNodeResponseCallback(const SessionHandle& handle,
                                                            CreateNodeResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setCreateNodeResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setPropertyUpdateCallback(const SessionHandle& handle, PropertyUpdateCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setPropertyUpdateCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setSceneSnapshotCallback(const SessionHandle& handle, SceneSnapshotCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setSceneSnapshotCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setHandshakeCallback(const SessionHandle& handle, HandshakeCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setHandshakeCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setErrorCallback(const SessionHandle& handle, ErrorCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setErrorCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setHeartbeatCallback(const SessionHandle& handle, HeartbeatCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setHeartbeatCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setDisconnectCallback(const SessionHandle& handle,
                                                   NetworkSession::DisconnectCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setDisconnectCallback(std::move(callback));
    return Result<void>::ok();
}

// Asset callback setters

Result<void> SessionManager::setAssetAdvertiseCallback(const SessionHandle& handle, AssetAdvertiseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // Signatures match directly
    slot.session->setAssetAdvertiseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetWithdrawCallback(const SessionHandle& handle, AssetWithdrawCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // Signatures match directly
    slot.session->setAssetWithdrawCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetWithdrawAllCallback(const SessionHandle& handle,
                                                         AssetWithdrawAllCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetWithdrawAllCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetResolveCallback(const SessionHandle& handle, AssetResolveCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetResolveCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetResolveBatchCallback(const SessionHandle& handle,
                                                          AssetResolveBatchCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetResolveBatchCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetProvideKeyCallback(const SessionHandle& handle, AssetProvideKeyCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // Signatures match directly
    slot.session->setAssetProvideKeyCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetUploadCallback(const SessionHandle& handle, AssetUploadCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetUploadCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetFetchCallback(const SessionHandle& handle, AssetFetchCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetFetchCallback(std::move(callback));
    return Result<void>::ok();
}

// Asset response callback setters
// These create wrapper lambdas to adapt between SessionManager's signature (requestId first)
// and NetworkSession's signature (requestId last or in struct)

Result<void> SessionManager::setAssetAdvertiseResponseCallback(const SessionHandle& handle,
                                                               AssetAdvertiseResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // NetworkSession: (bool, string, uint64_t) -> SessionManager: (uint64_t, bool, string)
    slot.session->setAssetAdvertiseResponseCallback(
        [cb = std::move(callback)](bool success, const std::string& errorMessage, uint64_t requestId) {
            if (cb) cb(requestId, success, errorMessage);
        });
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetWithdrawResponseCallback(const SessionHandle& handle,
                                                              AssetWithdrawResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // NetworkSession: (bool, uint32_t, string, uint64_t) -> SessionManager: (uint64_t, bool, uint32_t, string)
    slot.session->setAssetWithdrawResponseCallback([cb = std::move(callback)](bool success, uint32_t removedCount,
                                                                              const std::string& errorMessage,
                                                                              uint64_t requestId) {
        if (cb) cb(requestId, success, removedCount, errorMessage);
    });
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetWithdrawAllResponseCallback(const SessionHandle& handle,
                                                                 AssetWithdrawAllResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // NetworkSession: (bool, uint32_t, string, uint64_t) -> SessionManager: (uint64_t, bool, uint32_t, string)
    slot.session->setAssetWithdrawAllResponseCallback([cb = std::move(callback)](bool success, uint32_t removedCount,
                                                                                 const std::string& errorMessage,
                                                                                 uint64_t requestId) {
        if (cb) cb(requestId, success, removedCount, errorMessage);
    });
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetResolveResponseCallback(const SessionHandle& handle,
                                                             AssetResolveResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // NetworkSession: (AssetResolveResponseData&) with requestId in struct -> SessionManager: (uint64_t,
    // AssetResolveResponseData&)
    slot.session->setAssetResolveResponseCallback(
        [cb = std::move(callback)](const NetworkSession::AssetResolveResponseData& response) {
            if (cb) cb(response.requestId, response);
        });
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetResolveBatchResponseCallback(const SessionHandle& handle,
                                                                  AssetResolveBatchResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // NetworkSession: (vector<AssetResolveResponseData>&, uint64_t) -> SessionManager: (uint64_t,
    // vector<AssetResolveResponseData>&)
    slot.session->setAssetResolveBatchResponseCallback(
        [cb = std::move(callback)](const std::vector<NetworkSession::AssetResolveResponseData>& responses,
                                   uint64_t requestId) {
            if (cb) cb(requestId, responses);
        });
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetProvideKeyResponseCallback(const SessionHandle& handle,
                                                                AssetProvideKeyResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // NetworkSession: (bool, string, uint64_t) -> SessionManager: (uint64_t, bool, string)
    slot.session->setAssetProvideKeyResponseCallback(
        [cb = std::move(callback)](bool success, const std::string& errorMessage, uint64_t requestId) {
            if (cb) cb(requestId, success, errorMessage);
        });
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetUploadResponseCallback(const SessionHandle& handle,
                                                            AssetUploadResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // NetworkSession: (bool, array<32>, string, string, uint64_t) -> SessionManager: (uint64_t, bool, array<32>,
    // string, string)
    slot.session->setAssetUploadResponseCallback(
        [cb = std::move(callback)](bool success, const std::array<uint8_t, 32>& assetId, const std::string& uri,
                                   const std::string& errorMessage, uint64_t requestId) {
            if (cb) cb(requestId, success, assetId, uri, errorMessage);
        });
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetFetchResponseCallback(const SessionHandle& handle,
                                                           AssetFetchResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    // NetworkSession: (bool, vector<uint8_t>&, string, uint64_t) -> SessionManager: (uint64_t, bool, vector<uint8_t>&,
    // string)
    slot.session->setAssetFetchResponseCallback([cb = std::move(callback)](bool found, const std::vector<uint8_t>& data,
                                                                           const std::string& errorMessage,
                                                                           uint64_t requestId) {
        if (cb) cb(requestId, found, data, errorMessage);
    });
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetFetchBeginCallback(const SessionHandle& handle,
                                                        NetworkSession::AssetFetchBeginCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetFetchBeginCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetFetchChunkCallback(const SessionHandle& handle,
                                                        NetworkSession::AssetFetchChunkCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetFetchChunkCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetUploadBeginResponseCallback(const SessionHandle& handle,
                                                                 AssetUploadBeginResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetUploadBeginResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetUploadChunkResponseCallback(const SessionHandle& handle,
                                                                 AssetUploadChunkResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetUploadChunkResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetUploadCompleteResponseCallback(const SessionHandle& handle,
                                                                    AssetUploadCompleteResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetUploadCompleteResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAssetUploadCancelResponseCallback(const SessionHandle& handle,
                                                                  AssetUploadCancelResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAssetUploadCancelResponseCallback(std::move(callback));
    return Result<void>::ok();
}

// Scene management callback setters

Result<void> SessionManager::setCreateSceneCallback(const SessionHandle& handle, CreateSceneCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setCreateSceneCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setCreateSceneResponseCallback(const SessionHandle& handle,
                                                            CreateSceneResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setCreateSceneResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setDestroySceneCallback(const SessionHandle& handle, DestroySceneCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setDestroySceneCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setDestroySceneResponseCallback(const SessionHandle& handle,
                                                             DestroySceneResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setDestroySceneResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setSetSceneEnabledCallback(const SessionHandle& handle, SetSceneEnabledCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setSetSceneEnabledCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setSetSceneEnabledResponseCallback(const SessionHandle& handle,
                                                                SetSceneEnabledResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setSetSceneEnabledResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAddEntityToSceneCallback(const SessionHandle& handle,
                                                         AddEntityToSceneCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAddEntityToSceneCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setAddEntityToSceneResponseCallback(const SessionHandle& handle,
                                                                 AddEntityToSceneResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setAddEntityToSceneResponseCallback(std::move(callback));
    return Result<void>::ok();
}

// Asset send methods (for clients sending requests)

Result<void> SessionManager::sendAssetAdvertise(const SessionHandle& handle, const std::string& appId,
                                                const std::vector<NetworkSession::AssetEntryData>& entries,
                                                uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetAdvertise(appId, entries, requestId);
}

Result<void> SessionManager::sendAssetWithdraw(const SessionHandle& handle,
                                               const std::vector<std::array<uint8_t, 32>>& assetIds,
                                               uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetWithdraw(assetIds, requestId);
}

Result<void> SessionManager::sendAssetWithdrawAll(const SessionHandle& handle, const std::string& appId,
                                                  uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetWithdrawAll(appId, requestId);
}

Result<void> SessionManager::sendAssetResolve(const SessionHandle& handle, const std::array<uint8_t, 32>& assetId,
                                              uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetResolve(assetId, requestId);
}

Result<void> SessionManager::sendAssetResolveBatch(const SessionHandle& handle,
                                                   const std::vector<std::array<uint8_t, 32>>& assetIds,
                                                   uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetResolveBatch(assetIds, requestId);
}

Result<void> SessionManager::sendAssetProvideKey(const SessionHandle& handle, const std::array<uint8_t, 32>& assetId,
                                                 const std::array<uint8_t, 32>& key, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetProvideKey(assetId, key, requestId);
}

Result<void> SessionManager::sendAssetUpload(const SessionHandle& handle, const std::string& appId,
                                             const std::vector<uint8_t>& data, uint8_t contentType, bool persistent,
                                             uint64_t requestId) {
    return sendAssetUpload(handle, appId, data, contentType, persistent, requestId,
                           NetworkSession::AssetMetadataData{});
}

Result<void> SessionManager::sendAssetUpload(const SessionHandle& handle, const std::string& appId,
                                             const std::vector<uint8_t>& data, uint8_t contentType, bool persistent,
                                             uint64_t requestId, const NetworkSession::AssetMetadataData& metadata) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetUpload(appId, data, contentType, persistent, requestId, metadata);
}

Result<void> SessionManager::sendAssetFetch(const SessionHandle& handle, const std::array<uint8_t, 32>& assetId,
                                            uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetFetch(assetId, requestId);
}

Result<void> SessionManager::sendAssetUploadBegin(const SessionHandle& handle,
                                                  const NetworkSession::AssetUploadBeginData& data) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetUploadBegin(data);
}

Result<void> SessionManager::sendAssetUploadChunk(const SessionHandle& handle,
                                                  const NetworkSession::AssetUploadChunkData& data) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetUploadChunk(data);
}

Result<void> SessionManager::sendAssetUploadComplete(const SessionHandle& handle,
                                                     const NetworkSession::AssetUploadCompleteData& data) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetUploadComplete(data);
}

Result<void> SessionManager::sendAssetUploadCancel(const SessionHandle& handle,
                                                   const std::array<uint8_t, 16>& uploadId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetUploadCancel(uploadId);
}

bool SessionManager::supportsMultipleChannels(const SessionHandle& handle) {
    if (!validateHandle(handle)) {
        return false;
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return false;
    }

    return slot.session->supportsMultipleChannels();
}

Result<void> SessionManager::openChannel(const SessionHandle& handle, const std::string& channel) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->openChannel(channel);
}

Result<void> SessionManager::sendEntityCreated(const SessionHandle& handle, uint64_t entityId, const std::string& appId,
                                               const std::string& typeName, uint64_t parentId,
                                               const std::vector<NetworkSession::ComponentGroupData>& components,
                                               uint64_t targetSceneId, const std::string& entityName) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendEntityCreated(entityId, appId, typeName, parentId, components, targetSceneId, entityName);
}

Result<void> SessionManager::sendEntityDestroyed(const SessionHandle& handle, uint64_t entityId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendEntityDestroyed(entityId);
}

Result<void> SessionManager::sendComponentAdded(const SessionHandle& handle, uint64_t entityId,
                                                const NetworkSession::ComponentGroupData& component) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendComponentAdded(entityId, component);
}

Result<void> SessionManager::sendComponentRemoved(const SessionHandle& handle, uint64_t entityId,
                                                  ComponentTypeHash typeHash) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendComponentRemoved(entityId, typeHash);
}

Result<void> SessionManager::sendCreateNodeResponse(const SessionHandle& handle, uint32_t requestId, uint64_t nodeId,
                                                    bool success, const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendCreateNodeResponse(requestId, nodeId, success, errorMessage);
}

Result<void> SessionManager::sendPropertyUpdate(const SessionHandle& handle, PropertyHash hash, PropertyType type,
                                                const PropertyValue& value) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendPropertyUpdate(hash, type, value);
}

Result<void> SessionManager::sendPropertyUpdateBatch(const SessionHandle& handle,
                                                     const std::vector<uint8_t>& batchData) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendPropertyUpdateBatch(batchData);
}

Result<void> SessionManager::sendSceneSnapshot(const SessionHandle& handle, const std::vector<uint8_t>& snapshotData) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendSceneSnapshot(snapshotData);
}

Result<void> SessionManager::sendHeartbeat(const SessionHandle& handle) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendHeartbeat();
}

// Asset send methods

Result<void> SessionManager::sendAssetResolveResponse(const SessionHandle& handle, bool found,
                                                      const AssetEntryData& entry, bool hasKey,
                                                      const std::array<uint8_t, 32>& key, uint8_t deliveryMethod,
                                                      uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    NetworkSession::AssetResolveResponseData response;
    response.found = found;
    response.entry = entry;
    response.hasKey = hasKey;
    response.key = key;
    response.deliveryMethod = deliveryMethod;
    response.requestId = requestId;

    return slot.session->sendAssetResolveResponse(response);
}

Result<void> SessionManager::sendAssetUploadResponse(const SessionHandle& handle, bool success,
                                                     const std::array<uint8_t, 32>& assetId, const std::string& uri,
                                                     const std::string& errorMessage, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetUploadResponse(success, assetId, uri, errorMessage, requestId);
}

Result<void> SessionManager::sendAssetAdvertiseResponse(const SessionHandle& handle, bool success,
                                                        const std::string& errorMessage, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetAdvertiseResponse(success, errorMessage, requestId);
}

Result<void> SessionManager::sendAssetFetchResponse(const SessionHandle& handle, bool found,
                                                    const std::vector<uint8_t>& data, const std::string& errorMessage,
                                                    uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetFetchResponse(found, data, errorMessage, requestId);
}

Result<void> SessionManager::sendAssetFetchBegin(const SessionHandle& handle, uint64_t requestId, uint64_t totalSize,
                                                 uint32_t chunkCount, uint8_t contentType) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetFetchBegin(requestId, totalSize, chunkCount, contentType);
}

Result<void> SessionManager::sendAssetFetchChunk(const SessionHandle& handle, uint64_t requestId, uint32_t sequence,
                                                 const std::vector<uint8_t>& data) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAssetFetchChunk(requestId, sequence, data);
}

Result<void> SessionManager::performHandshake(const SessionHandle& handle, const std::string& clientType,
                                              const std::string& clientId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->performHandshake(clientType, clientId);
}

// Scene management send methods

Result<void> SessionManager::sendCreateSceneRequest(const SessionHandle& handle, const std::string& sceneName,
                                                    bool transient) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendCreateSceneRequest(sceneName, transient);
}

Result<void> SessionManager::sendCreateSceneResponse(const SessionHandle& handle, bool success, uint64_t sceneId,
                                                     const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendCreateSceneResponse(success, sceneId, errorMessage);
}

Result<void> SessionManager::sendDestroySceneRequest(const SessionHandle& handle, uint64_t sceneId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendDestroySceneRequest(sceneId);
}

Result<void> SessionManager::sendDestroySceneResponse(const SessionHandle& handle, bool success,
                                                      const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendDestroySceneResponse(success, errorMessage);
}

Result<void> SessionManager::sendSetSceneEnabledRequest(const SessionHandle& handle, uint64_t sceneId, bool enabled) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendSetSceneEnabledRequest(sceneId, enabled);
}

Result<void> SessionManager::sendSetSceneEnabledResponse(const SessionHandle& handle, bool success,
                                                         const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendSetSceneEnabledResponse(success, errorMessage);
}

Result<void> SessionManager::sendAddEntityToSceneRequest(const SessionHandle& handle, uint64_t entityId,
                                                         uint64_t sceneId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAddEntityToSceneRequest(entityId, sceneId);
}

Result<void> SessionManager::sendAddEntityToSceneResponse(const SessionHandle& handle, bool success,
                                                          const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendAddEntityToSceneResponse(success, errorMessage);
}

bool SessionManager::isConnected(const SessionHandle& handle) const {
    if (!validateHandle(handle)) return false;

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    if (!slot.session) return false;
    return slot.session->isConnected();
}

ConnectionState SessionManager::getConnectionState(const SessionHandle& handle) const {
    if (!validateHandle(handle)) return ConnectionState::Disconnected;

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    if (!slot.session) return ConnectionState::Disconnected;
    return slot.session->getState();
}

ConnectionStats SessionManager::getConnectionStats(const SessionHandle& handle) const {
    if (!validateHandle(handle)) return ConnectionStats{};

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    if (!slot.session) return ConnectionStats{};
    return slot.session->getStats();
}

ConnectionHandle SessionManager::getConnection(const SessionHandle& handle) const {
    if (!validateHandle(handle)) return ConnectionHandle();

    uint32_t index = handle.handleIndex();
    return _sessionSlots[index].connection;
}

PropertyRegistry& SessionManager::getPropertyRegistry(const SessionHandle& handle) {
    if (!validateHandle(handle)) {
        static PropertyRegistry dummy;
        return dummy;
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    if (!slot.session) {
        static PropertyRegistry dummy;
        return dummy;
    }

    return slot.session->getPropertyRegistry();
}

const PropertyRegistry& SessionManager::getPropertyRegistry(const SessionHandle& handle) const {
    if (!validateHandle(handle)) {
        static PropertyRegistry dummy;
        return dummy;
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    if (!slot.session) {
        static PropertyRegistry dummy;
        return dummy;
    }

    return slot.session->getPropertyRegistry();
}

uint64_t SessionManager::classHash() const noexcept {
    static const uint64_t hash = static_cast<uint64_t>(Core::TypeSystem::createTypeId<SessionManager>().id);
    return hash;
}

std::string SessionManager::toString() const {
    return std::format("{}@{}(cap={}, active={})", className(), static_cast<const void*>(this), _capacity,
                       _activeCount.load(std::memory_order_relaxed));
}

void SessionManager::broadcastSchemaAdvertisement(ComponentTypeHash typeHash, const ComponentSchema& schema) {
    // Iterate all slots and send to connected sessions with completed handshake
    for (size_t i = 0; i < _capacity; ++i) {
        auto& slot = _sessionSlots[i];

        // Try to lock this slot (non-blocking to avoid holding up other broadcasts)
        std::unique_lock<std::mutex> lock(slot.mutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            continue;  // Skip if slot is busy
        }

        // Check if session exists and is connected
        if (!slot.session) {
            continue;
        }

        if (!slot.session->isConnected()) {
            continue;
        }

        // Send schema advertisement
        auto result =
            slot.session->sendSchemaAdvertisement(typeHash, schema.appId, schema.componentName, schema.schemaVersion);

        // Log errors but continue broadcasting to other sessions
        if (result.failed()) {
            ENTROPY_LOG_WARNING_CAT(
                "SessionManager",
                std::format("Failed to broadcast schema advertisement to session {}: {}", i, result.errorMessage));
        }
    }
}

void SessionManager::broadcastSchemaUnpublish(ComponentTypeHash typeHash) {
    // Iterate all slots and send to connected sessions with completed handshake
    for (size_t i = 0; i < _capacity; ++i) {
        auto& slot = _sessionSlots[i];

        // Try to lock this slot (non-blocking to avoid holding up other broadcasts)
        std::unique_lock<std::mutex> lock(slot.mutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            continue;  // Skip if slot is busy
        }

        // Check if session exists and is connected
        if (!slot.session) {
            continue;
        }

        if (!slot.session->isConnected()) {
            continue;
        }

        // Send unpublish notification
        auto result = slot.session->sendUnpublishSchema(typeHash);

        // Log errors but continue broadcasting to other sessions
        if (result.failed()) {
            ENTROPY_LOG_WARNING_CAT(
                "SessionManager",
                std::format("Failed to broadcast schema unpublish to session {}: {}", i, result.errorMessage));
        }
    }
}

void SessionManager::flushAllPropertyBatches() {
    // Iterate all slots and flush property batches for connected sessions
    for (size_t i = 0; i < _capacity; ++i) {
        auto& slot = _sessionSlots[i];

        // Try to lock this slot (non-blocking to avoid holding up other operations)
        std::unique_lock<std::mutex> lock(slot.mutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            continue;  // Skip if slot is busy
        }

        // Check if session exists and is connected
        if (!slot.session) {
            continue;
        }

        if (!slot.session->isConnected()) {
            continue;
        }

        // Flush property update batches
        auto result = slot.session->flushPropertyUpdates();

        // Log errors but continue flushing other sessions
        if (result.failed()) {
            ENTROPY_LOG_WARNING_CAT("SessionManager", std::format("Failed to flush property batches for session {}: {}",
                                                                  i, result.errorMessage));
        }
    }
}

// =============================================================================
// Material system callback setters
// =============================================================================

Result<void> SessionManager::setCreateMaterialCallback(const SessionHandle& handle, CreateMaterialCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setCreateMaterialCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setCreateMaterialResponseCallback(const SessionHandle& handle,
                                                               CreateMaterialResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setCreateMaterialResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setUpdateMaterialPropertyCallback(const SessionHandle& handle,
                                                               UpdateMaterialPropertyCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setUpdateMaterialPropertyCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setUpdateMaterialPropertyResponseCallback(
    const SessionHandle& handle, UpdateMaterialPropertyResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setUpdateMaterialPropertyResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setUpdateMaterialPropertiesBatchCallback(const SessionHandle& handle,
                                                                      UpdateMaterialPropertiesBatchCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setUpdateMaterialPropertiesBatchCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setUpdateMaterialPropertiesBatchResponseCallback(
    const SessionHandle& handle, UpdateMaterialPropertiesBatchResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setUpdateMaterialPropertiesBatchResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMaterialPropertyUpdateCallback(const SessionHandle& handle,
                                                               MaterialPropertyUpdateCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMaterialPropertyUpdateCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMaterialSubscribeCallback(const SessionHandle& handle,
                                                          MaterialSubscribeCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMaterialSubscribeCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMaterialSubscribeResponseCallback(const SessionHandle& handle,
                                                                  MaterialSubscribeResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMaterialSubscribeResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMaterialUnsubscribeCallback(const SessionHandle& handle,
                                                            MaterialUnsubscribeCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMaterialUnsubscribeCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMaterialUnsubscribeResponseCallback(const SessionHandle& handle,
                                                                    MaterialUnsubscribeResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMaterialUnsubscribeResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setGetMaterialCallback(const SessionHandle& handle, GetMaterialCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setGetMaterialCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setGetMaterialResponseCallback(const SessionHandle& handle,
                                                            GetMaterialResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setGetMaterialResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMaterialResolvedCallback(const SessionHandle& handle,
                                                         MaterialResolvedCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMaterialResolvedCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMeshMaterialBindingCallback(const SessionHandle& handle,
                                                            NetworkSession::MeshMaterialBindingCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMeshMaterialBindingCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMeshMaterialBindingResponseCallback(
    const SessionHandle& handle, NetworkSession::MeshMaterialBindingResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMeshMaterialBindingResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setMeshMaterialBindingUpdateCallback(
    const SessionHandle& handle, NetworkSession::MeshMaterialBindingUpdateCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setMeshMaterialBindingUpdateCallback(std::move(callback));
    return Result<void>::ok();
}

// =============================================================================
// Material system send methods
// =============================================================================

Result<void> SessionManager::sendCreateMaterialRequest(const SessionHandle& handle, const MaterialAssetData& material,
                                                       uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendCreateMaterialRequest(material, requestId);
}

Result<void> SessionManager::sendCreateMaterialResponse(const SessionHandle& handle, bool success,
                                                        const std::array<uint8_t, 32>& materialId,
                                                        const std::string& errorMessage, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendCreateMaterialResponse(success, materialId, errorMessage, requestId);
}

Result<void> SessionManager::sendUpdateMaterialPropertyRequest(const SessionHandle& handle,
                                                               const std::array<uint8_t, 32>& materialId,
                                                               const std::string& propertyName,
                                                               const PropertyValue& value, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendUpdateMaterialPropertyRequest(materialId, propertyName, value, requestId);
}

Result<void> SessionManager::sendUpdateMaterialPropertyResponse(const SessionHandle& handle, bool success,
                                                                uint64_t newVersion, const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendUpdateMaterialPropertyResponse(success, newVersion, errorMessage);
}

Result<void> SessionManager::sendUpdateMaterialPropertiesBatchRequest(
    const SessionHandle& handle, const std::array<uint8_t, 32>& materialId,
    const std::vector<MaterialPropertyData>& properties, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendUpdateMaterialPropertiesBatchRequest(materialId, properties, requestId);
}

Result<void> SessionManager::sendUpdateMaterialPropertiesBatchResponse(const SessionHandle& handle, bool success,
                                                                       uint64_t newVersion,
                                                                       const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendUpdateMaterialPropertiesBatchResponse(success, newVersion, errorMessage);
}

Result<void> SessionManager::sendMaterialPropertyUpdate(const SessionHandle& handle,
                                                        const std::array<uint8_t, 32>& materialId,
                                                        const std::string& propertyName, const PropertyValue& value,
                                                        uint64_t newVersion, uint64_t originSessionId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMaterialPropertyUpdate(materialId, propertyName, value, newVersion, originSessionId);
}

Result<void> SessionManager::sendMaterialSubscribeRequest(const SessionHandle& handle,
                                                          const std::array<uint8_t, 32>& materialId,
                                                          uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMaterialSubscribeRequest(materialId, requestId);
}

Result<void> SessionManager::sendMaterialSubscribeResponse(const SessionHandle& handle, bool success,
                                                           const MaterialAssetData& material,
                                                           const std::string& errorMessage, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMaterialSubscribeResponse(success, material, errorMessage, requestId);
}

Result<void> SessionManager::sendMaterialUnsubscribeRequest(const SessionHandle& handle,
                                                            const std::array<uint8_t, 32>& materialId,
                                                            uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMaterialUnsubscribeRequest(materialId, requestId);
}

Result<void> SessionManager::sendMaterialUnsubscribeResponse(const SessionHandle& handle, bool success,
                                                             const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMaterialUnsubscribeResponse(success, errorMessage);
}

Result<void> SessionManager::sendGetMaterialRequest(const SessionHandle& handle,
                                                    const std::array<uint8_t, 32>& materialId, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendGetMaterialRequest(materialId, requestId);
}

Result<void> SessionManager::sendGetMaterialResponse(const SessionHandle& handle, bool success,
                                                     const MaterialAssetData& material,
                                                     const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendGetMaterialResponse(success, material, errorMessage);
}

Result<void> SessionManager::sendMaterialResolved(const SessionHandle& handle,
                                                  const std::array<uint8_t, 32>& materialId,
                                                  const MaterialAssetData& material) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMaterialResolved(materialId, material);
}

Result<void> SessionManager::sendMeshMaterialBindingRequest(const SessionHandle& handle, uint64_t entityId,
                                                            const std::vector<std::array<uint8_t, 32>>& materialIds,
                                                            uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMeshMaterialBindingRequest(entityId, materialIds, requestId);
}

Result<void> SessionManager::sendMeshMaterialBindingResponse(const SessionHandle& handle, bool success,
                                                             const std::string& errorMessage, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMeshMaterialBindingResponse(success, errorMessage, requestId);
}

Result<void> SessionManager::sendMeshMaterialBindingUpdate(const SessionHandle& handle, uint64_t entityId,
                                                           const std::vector<std::array<uint8_t, 32>>& materialIds,
                                                           uint64_t originSessionId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendMeshMaterialBindingUpdate(entityId, materialIds, originSessionId);
}

void SessionManager::broadcastMaterialPropertyUpdate(const std::array<uint8_t, 32>& materialId,
                                                     const std::string& propertyName, const PropertyValue& value,
                                                     uint64_t newVersion, uint64_t originSessionId,
                                                     const std::vector<uint64_t>& subscribedSessionIds) {
    // Iterate all slots and send to subscribed sessions (except origin)
    for (size_t i = 0; i < _capacity; ++i) {
        auto& slot = _sessionSlots[i];

        // Try to lock this slot (non-blocking to avoid holding up other broadcasts)
        std::unique_lock<std::mutex> lock(slot.mutex, std::try_to_lock);
        if (!lock.owns_lock()) {
            continue;  // Skip if slot is busy
        }

        // Check if session exists and is connected
        if (!slot.session) {
            continue;
        }

        if (!slot.session->isConnected()) {
            continue;
        }

        // Check if this session is subscribed and not the origin
        // Note: Session ID tracking would need to be added to NetworkSession
        // For now, we check against the provided subscriber list
        bool isSubscribed = false;
        for (uint64_t subscribedId : subscribedSessionIds) {
            // Simple index-based matching for now
            if (subscribedId == i && subscribedId != originSessionId) {
                isSubscribed = true;
                break;
            }
        }

        if (!isSubscribed) {
            continue;
        }

        // Send material property update
        auto result =
            slot.session->sendMaterialPropertyUpdate(materialId, propertyName, value, newVersion, originSessionId);

        // Log errors but continue broadcasting to other sessions
        if (result.failed()) {
            ENTROPY_LOG_WARNING_CAT(
                "SessionManager",
                std::format("Failed to broadcast material property update to session {}: {}", i, result.errorMessage));
        }
    }
}

// =============================================================================
// Shader system callback setters
// =============================================================================

Result<void> SessionManager::setGetShaderCallback(const SessionHandle& handle,
                                                  NetworkSession::GetShaderCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setGetShaderCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setGetShaderResponseCallback(const SessionHandle& handle,
                                                          NetworkSession::GetShaderResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setGetShaderResponseCallback(std::move(callback));
    return Result<void>::ok();
}

// =============================================================================
// Shader system send methods
// =============================================================================

Result<void> SessionManager::sendGetShaderRequest(const SessionHandle& handle,
                                                  const std::array<uint8_t, 32>& shaderAssetId, uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendGetShaderRequest(shaderAssetId, requestId);
}

Result<void> SessionManager::sendGetShaderResponse(const SessionHandle& handle,
                                                   const NetworkSession::GetShaderResponseData& response,
                                                   uint64_t requestId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendGetShaderResponse(response, requestId);
}

//=============================================================================
// Permission System
//=============================================================================

Result<void> SessionManager::setPermissionRequestCallback(const SessionHandle& handle,
                                                          NetworkSession::PermissionRequestCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setPermissionRequestCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setHeadPosePermissionResponseCallback(
    const SessionHandle& handle, NetworkSession::HeadPosePermissionResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setHeadPosePermissionResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setIdentityPermissionResponseCallback(
    const SessionHandle& handle, NetworkSession::IdentityPermissionResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setIdentityPermissionResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setUsernamePermissionResponseCallback(
    const SessionHandle& handle, NetworkSession::UsernamePermissionResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setUsernamePermissionResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setHostnamePermissionResponseCallback(
    const SessionHandle& handle, NetworkSession::HostnamePermissionResponseCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setHostnamePermissionResponseCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setPermissionRevokedCallback(const SessionHandle& handle,
                                                          NetworkSession::PermissionRevokedCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setPermissionRevokedCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::setPermissionRequestCancelledCallback(
    const SessionHandle& handle, NetworkSession::PermissionRequestCancelledCallback callback) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    slot.session->setPermissionRequestCancelledCallback(std::move(callback));
    return Result<void>::ok();
}

Result<void> SessionManager::sendPermissionRequest(const SessionHandle& handle, uint64_t requestId,
                                                   uint64_t requestingSessionId, const std::string& appId,
                                                   PermissionKey key, const std::string& reason) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendPermissionRequest(requestId, requestingSessionId, appId, key, reason);
}

Result<void> SessionManager::sendHeadPosePermissionResponse(const SessionHandle& handle, uint64_t requestId,
                                                            uint64_t respondingSessionId, bool granted,
                                                            uint64_t grantToken, bool isNewGrant) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendHeadPosePermissionResponse(requestId, respondingSessionId, granted, grantToken,
                                                        isNewGrant);
}

Result<void> SessionManager::sendIdentityPermissionResponse(const SessionHandle& handle, uint64_t requestId,
                                                            uint64_t respondingSessionId, bool granted,
                                                            uint64_t grantToken, bool isNewGrant,
                                                            const std::string& identityHash) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendIdentityPermissionResponse(requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                                        identityHash);
}

Result<void> SessionManager::sendUsernamePermissionResponse(const SessionHandle& handle, uint64_t requestId,
                                                            uint64_t respondingSessionId, bool granted,
                                                            uint64_t grantToken, bool isNewGrant,
                                                            const std::string& username) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendUsernamePermissionResponse(requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                                        username);
}

Result<void> SessionManager::sendHostnamePermissionResponse(const SessionHandle& handle, uint64_t requestId,
                                                            uint64_t respondingSessionId, bool granted,
                                                            uint64_t grantToken, bool isNewGrant,
                                                            const std::string& hostname) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendHostnamePermissionResponse(requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                                        hostname);
}

Result<void> SessionManager::sendPermissionRevoked(const SessionHandle& handle, uint64_t portalSessionId,
                                                   PermissionKey key) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendPermissionRevoked(portalSessionId, key);
}

Result<void> SessionManager::sendPermissionRequestCancelled(const SessionHandle& handle, uint64_t requestId,
                                                            PermissionKey key) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendPermissionRequestCancelled(requestId, key);
}

// Spatial anchoring send methods

Result<void> SessionManager::sendRegisterLandmarkRequest(const SessionHandle& handle, uint64_t requestId,
                                                         const std::vector<uint8_t>& definitionMsgData) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendRegisterLandmarkRequest(requestId, definitionMsgData);
}

Result<void> SessionManager::sendRegisterLandmarkResponse(const SessionHandle& handle, uint64_t requestId, bool success,
                                                          uint64_t landmarkId, const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendRegisterLandmarkResponse(requestId, success, landmarkId, errorMessage);
}

Result<void> SessionManager::sendLandmarkObservation(const SessionHandle& handle, uint64_t landmarkId,
                                                     uint64_t observerSessionId, bool detected,
                                                     const LandmarkPose& pose, float confidence, uint64_t timestamp) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendLandmarkObservation(landmarkId, observerSessionId, detected, pose, confidence, timestamp);
}

Result<void> SessionManager::sendLandmarkStateUpdate(const SessionHandle& handle, uint64_t landmarkId, uint8_t state,
                                                     const LandmarkPose& pose, uint16_t observerCount) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendLandmarkStateUpdate(landmarkId, state, pose, observerCount);
}

Result<void> SessionManager::sendUnregisterLandmarkRequest(const SessionHandle& handle, uint64_t requestId,
                                                           uint64_t landmarkId) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendUnregisterLandmarkRequest(requestId, landmarkId);
}

Result<void> SessionManager::sendUnregisterLandmarkResponse(const SessionHandle& handle, uint64_t requestId,
                                                            bool success, const std::string& errorMessage) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendUnregisterLandmarkResponse(requestId, success, errorMessage);
}

Result<void> SessionManager::sendLandmarkSnapshot(const SessionHandle& handle,
                                                  const std::vector<uint8_t>& snapshotData) {
    if (!validateHandle(handle)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];

    std::lock_guard<std::mutex> lock(slot.mutex);

    if (!slot.session) {
        return Result<void>::err(NetworkError::InvalidParameter, "Session not initialized");
    }

    return slot.session->sendLandmarkSnapshot(snapshotData);
}

// Spatial anchoring callback setters

void SessionManager::setRegisterLandmarkRequestCallback(const SessionHandle& handle,
                                                        NetworkSession::RegisterLandmarkRequestCallback callback) {
    if (!validateHandle(handle)) return;
    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.session) return;
    slot.session->setRegisterLandmarkRequestCallback(std::move(callback));
}

void SessionManager::setRegisterLandmarkResponseCallback(const SessionHandle& handle,
                                                         NetworkSession::RegisterLandmarkResponseCallback callback) {
    if (!validateHandle(handle)) return;
    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.session) return;
    slot.session->setRegisterLandmarkResponseCallback(std::move(callback));
}

void SessionManager::setLandmarkObservationCallback(const SessionHandle& handle,
                                                    NetworkSession::LandmarkObservationMsgCallback callback) {
    if (!validateHandle(handle)) return;
    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.session) return;
    slot.session->setLandmarkObservationCallback(std::move(callback));
}

void SessionManager::setLandmarkStateUpdateCallback(const SessionHandle& handle,
                                                    NetworkSession::LandmarkStateUpdateMsgCallback callback) {
    if (!validateHandle(handle)) return;
    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.session) return;
    slot.session->setLandmarkStateUpdateCallback(std::move(callback));
}

void SessionManager::setUnregisterLandmarkRequestCallback(const SessionHandle& handle,
                                                          NetworkSession::UnregisterLandmarkRequestCallback callback) {
    if (!validateHandle(handle)) return;
    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.session) return;
    slot.session->setUnregisterLandmarkRequestCallback(std::move(callback));
}

void SessionManager::setUnregisterLandmarkResponseCallback(
    const SessionHandle& handle, NetworkSession::UnregisterLandmarkResponseCallback callback) {
    if (!validateHandle(handle)) return;
    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.session) return;
    slot.session->setUnregisterLandmarkResponseCallback(std::move(callback));
}

void SessionManager::setLandmarkSnapshotCallback(const SessionHandle& handle,
                                                 NetworkSession::LandmarkSnapshotMsgCallback callback) {
    if (!validateHandle(handle)) return;
    uint32_t index = handle.handleIndex();
    auto& slot = _sessionSlots[index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.session) return;
    slot.session->setLandmarkSnapshotCallback(std::move(callback));
}

}  // namespace EntropyEngine::Networking
