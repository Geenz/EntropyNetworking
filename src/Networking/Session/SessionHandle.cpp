/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#include "SessionHandle.h"

#include <format>

#include "SessionManager.h"

namespace EntropyEngine::Networking
{

SessionManager* SessionHandle::manager() const {
    return static_cast<SessionManager*>(const_cast<void*>(handleOwner()));
}

Result<void> SessionHandle::sendEntityCreated(uint64_t entityId, const std::string& appId, const std::string& typeName,
                                              uint64_t parentId,
                                              const std::vector<NetworkSession::ComponentGroupData>& components,
                                              uint64_t targetSceneId, const std::string& entityName,
                                              const std::string& entityUuid) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendEntityCreated(*this, entityId, appId, typeName, parentId, components, targetSceneId, entityName,
                                  entityUuid);
}

Result<void> SessionHandle::sendEntityDestroyed(uint64_t entityId, uint64_t actionNumber) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendEntityDestroyed(*this, entityId, actionNumber);
}

Result<void> SessionHandle::sendComponentAdded(uint64_t entityId,
                                                const NetworkSession::ComponentGroupData& component,
                                                uint64_t actionNumber, uint64_t componentRevision) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendComponentAdded(*this, entityId, component, actionNumber, componentRevision);
}

Result<void> SessionHandle::sendComponentRemoved(uint64_t entityId, ComponentTypeHash typeHash, uint64_t actionNumber, uint64_t componentRevision) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendComponentRemoved(*this, entityId, typeHash, actionNumber, componentRevision);
}

Result<void> SessionHandle::sendCreateNodeResponse(uint32_t requestId, uint64_t nodeId, bool success,
                                                    const std::string& errorMessage, const std::string& entityUuid) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendCreateNodeResponse(*this, requestId, nodeId, success, errorMessage, entityUuid);
}

Result<void> SessionHandle::sendPropertyUpdate(PropertyHash hash, PropertyType type, const PropertyValue& value,
                                               uint64_t revision, uint64_t actionNumber, bool preview) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendPropertyUpdate(*this, hash, type, value, revision, actionNumber, preview);
}

Result<void> SessionHandle::sendPropertyUpdateBatch(const std::vector<uint8_t>& batchData) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendPropertyUpdateBatch(*this, batchData);
}

Result<void> SessionHandle::sendSceneSnapshot(const std::vector<uint8_t>& snapshotData) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendSceneSnapshot(*this, snapshotData);
}

Result<void> SessionHandle::sendContractStateSnapshot(const NetworkSession::ContractStateSnapshot& snapshot) const {
    auto* sessionManager = manager();

    if (!sessionManager) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return sessionManager->sendContractStateSnapshot(*this, snapshot);
}

Result<void> SessionHandle::sendContractStateStream(const NetworkSession::ContractStateStreamFrame& frame) const {
    auto* sessionManager = manager();
    if (!sessionManager) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return sessionManager->sendContractStateStream(*this, frame);
}

Result<void> SessionHandle::sendContractCommand(const NetworkSession::ContractCommandFrame& frame) const {
    auto* sessionManager = manager();
    if (!sessionManager) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return sessionManager->sendContractCommand(*this, frame);
}

Result<void> SessionHandle::sendContractAssetRequest(const NetworkSession::ContractAssetRequest& request) const {
    auto* sessionManager = manager();
    if (!sessionManager) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return sessionManager->sendContractAssetRequest(*this, request);
}

Result<void> SessionHandle::sendContractAssetResponse(const NetworkSession::ContractAssetResponse& response) const {
    auto* sessionManager = manager();
    if (!sessionManager) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return sessionManager->sendContractAssetResponse(*this, response);
}

Result<void> SessionHandle::sendPortalAssetRangeRequest(const NetworkSession::PortalAssetRangeRequest& request) const {
    auto* sessionManager = manager();
    if (!sessionManager) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return sessionManager->sendPortalAssetRangeRequest(*this, request);
}

Result<void> SessionHandle::sendPortalAssetRangeResponse(const NetworkSession::ContractAssetResponse& response) const {
    auto* sessionManager = manager();
    if (!sessionManager) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return sessionManager->sendPortalAssetRangeResponse(*this, response);
}

Result<void> SessionHandle::sendHeartbeat() const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendHeartbeat(*this);
}

Result<void> SessionHandle::sendHeartbeat(uint64_t timestamp) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendHeartbeat(*this, timestamp);
}

// Asset protocol operations

Result<void> SessionHandle::sendAssetAdvertise(const std::string& appId,
                                               const std::vector<NetworkSession::AssetEntryData>& entries,
                                               uint64_t requestId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetAdvertise(*this, appId, entries, requestId);
}

Result<void> SessionHandle::sendAssetWithdraw(const std::vector<std::array<uint8_t, 32>>& assetIds,
                                              uint64_t requestId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetWithdraw(*this, assetIds, requestId);
}

Result<void> SessionHandle::sendAssetWithdrawAll(const std::string& appId, uint64_t requestId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetWithdrawAll(*this, appId, requestId);
}

Result<void> SessionHandle::sendAssetResolve(const std::array<uint8_t, 32>& assetId, uint64_t requestId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetResolve(*this, assetId, requestId);
}

Result<void> SessionHandle::sendAssetResolveBatch(const std::vector<std::array<uint8_t, 32>>& assetIds,
                                                  uint64_t requestId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetResolveBatch(*this, assetIds, requestId);
}

Result<void> SessionHandle::sendAssetProvideKey(const std::array<uint8_t, 32>& assetId,
                                                const std::array<uint8_t, 32>& key, uint64_t requestId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetProvideKey(*this, assetId, key, requestId);
}

Result<void> SessionHandle::sendAssetUpload(const std::string& appId, const std::vector<uint8_t>& data,
                                            uint8_t contentType, bool persistent, uint64_t requestId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetUpload(*this, appId, data, contentType, persistent, requestId);
}

Result<void> SessionHandle::sendAssetUpload(const std::string& appId, const std::vector<uint8_t>& data,
                                            uint8_t contentType, bool persistent, uint64_t requestId,
                                            const NetworkSession::AssetMetadataData& metadata) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetUpload(*this, appId, data, contentType, persistent, requestId, metadata);
}

Result<void> SessionHandle::sendAssetFetch(const std::array<uint8_t, 32>& assetId, uint64_t requestId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetFetch(*this, assetId, requestId);
}

Result<void> SessionHandle::sendAssetUploadBegin(const NetworkSession::AssetUploadBeginData& data) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetUploadBegin(*this, data);
}

Result<void> SessionHandle::sendAssetUploadChunk(const NetworkSession::AssetUploadChunkData& data) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetUploadChunk(*this, data);
}

Result<void> SessionHandle::sendAssetUploadComplete(const NetworkSession::AssetUploadCompleteData& data) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetUploadComplete(*this, data);
}

Result<void> SessionHandle::sendAssetUploadCancel(const std::array<uint8_t, 16>& uploadId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendAssetUploadCancel(*this, uploadId);
}

bool SessionHandle::supportsMultipleChannels() const {
    auto* mgr = manager();
    if (!mgr) {
        return false;
    }
    return mgr->supportsMultipleChannels(*this);
}

Result<void> SessionHandle::openChannel(const std::string& channel) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->openChannel(*this, channel);
}

// Permission system operations

Result<void> SessionHandle::sendPermissionRequest(uint64_t requestId, uint64_t requestingSessionId,
                                                  const std::string& appId, PermissionKey key,
                                                  const std::string& reason) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendPermissionRequest(*this, requestId, requestingSessionId, appId, key, reason);
}

Result<void> SessionHandle::sendHeadPosePermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                           bool granted, uint64_t grantToken, bool isNewGrant) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendHeadPosePermissionResponse(*this, requestId, respondingSessionId, granted, grantToken, isNewGrant);
}

Result<void> SessionHandle::sendIdentityPermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                           bool granted, uint64_t grantToken, bool isNewGrant,
                                                           const std::string& identityHash) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendIdentityPermissionResponse(*this, requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                               identityHash);
}

Result<void> SessionHandle::sendUsernamePermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                           bool granted, uint64_t grantToken, bool isNewGrant,
                                                           const std::string& username) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendUsernamePermissionResponse(*this, requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                               username);
}

Result<void> SessionHandle::sendHostnamePermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                           bool granted, uint64_t grantToken, bool isNewGrant,
                                                           const std::string& hostname) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendHostnamePermissionResponse(*this, requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                               hostname);
}

Result<void> SessionHandle::sendPermissionRevoked(uint64_t portalSessionId, PermissionKey key) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendPermissionRevoked(*this, portalSessionId, key);
}

Result<void> SessionHandle::sendPermissionRequestCancelled(uint64_t requestId, PermissionKey key) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendPermissionRequestCancelled(*this, requestId, key);
}

Result<void> SessionHandle::sendSceneEditPermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                            bool granted, bool isNewGrant) const {
    auto* mgr = manager();

    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return mgr->sendSceneEditPermissionResponse(*this, requestId, respondingSessionId, granted, isNewGrant);
}

// Collaborative edit action operations

Result<void> SessionHandle::sendActionOutcome(const NetworkSession::ActionOutcomeData& outcome) const {
    auto* mgr = manager();

    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return mgr->sendActionOutcome(*this, outcome);
}

Result<void> SessionHandle::sendActionStatusRequest(const NetworkSession::ActionStatusRequestData& request) const {
    auto* mgr = manager();

    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return mgr->sendActionStatusRequest(*this, request);
}

Result<void> SessionHandle::sendVoteRequest(const NetworkSession::VoteRequestData& request) const {
    auto* mgr = manager();

    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return mgr->sendVoteRequest(*this, request);
}

Result<void> SessionHandle::sendVoteAnswer(uint64_t voteId, bool possible) const {
    auto* mgr = manager();

    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return mgr->sendVoteAnswer(*this, voteId, possible);
}

Result<void> SessionHandle::sendPropertyRevisionSnapshot(
    const std::vector<NetworkSession::PropertyRevisionData>& revisions) const {
    auto* mgr = manager();

    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }

    return mgr->sendPropertyRevisionSnapshot(*this, revisions);
}

// Spatial anchoring operations

Result<void> SessionHandle::sendRegisterLandmarkRequest(uint64_t requestId,
                                                        const EntropyShared::Spatial::TrackableDefinition& definition) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendRegisterLandmarkRequest(*this, requestId, definition);
}

Result<void> SessionHandle::sendRegisterLandmarkResponse(uint64_t requestId, bool success, uint64_t landmarkId,
                                                         const std::string& errorMessage) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendRegisterLandmarkResponse(*this, requestId, success, landmarkId, errorMessage);
}

Result<void> SessionHandle::sendLandmarkObservation(uint64_t landmarkId, uint64_t observerSessionId, bool detected,
                                                    const LandmarkPose& pose, float confidence,
                                                    uint64_t timestamp) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendLandmarkObservation(*this, landmarkId, observerSessionId, detected, pose, confidence, timestamp);
}

Result<void> SessionHandle::sendLandmarkStateUpdate(uint64_t landmarkId, uint8_t state, const LandmarkPose& pose,
                                                    uint16_t observerCount) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendLandmarkStateUpdate(*this, landmarkId, state, pose, observerCount);
}

Result<void> SessionHandle::sendUnregisterLandmarkRequest(uint64_t requestId, uint64_t landmarkId) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendUnregisterLandmarkRequest(*this, requestId, landmarkId);
}

Result<void> SessionHandle::sendUnregisterLandmarkResponse(uint64_t requestId, bool success,
                                                           const std::string& errorMessage) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendUnregisterLandmarkResponse(*this, requestId, success, errorMessage);
}

Result<void> SessionHandle::sendLandmarkSnapshot(const std::vector<uint8_t>& snapshotData) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->sendLandmarkSnapshot(*this, snapshotData);
}

Result<void> SessionHandle::performHandshake(const std::string& clientType, const std::string& clientId,
                                             const std::vector<uint8_t>& launchId,
                                             const std::vector<uint8_t>& instanceToken,
                                             const std::string& manifest,
                                             const std::vector<uint8_t>& contractExchange) const {
    auto* mgr = manager();
    if (!mgr) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid session handle");
    }
    return mgr->performHandshake(*this, clientType, clientId, launchId, instanceToken, manifest, contractExchange);
}

bool SessionHandle::isConnected() const {
    auto* mgr = manager();
    if (!mgr) return false;
    return mgr->isConnected(*this);
}

ConnectionState SessionHandle::getConnectionState() const {
    auto* mgr = manager();
    if (!mgr) return ConnectionState::Disconnected;
    return mgr->getConnectionState(*this);
}

ConnectionStats SessionHandle::getConnectionStats() const {
    auto* mgr = manager();
    if (!mgr) return ConnectionStats{};
    return mgr->getConnectionStats(*this);
}

ConnectionHandle SessionHandle::getConnection() const {
    auto* mgr = manager();
    if (!mgr) return ConnectionHandle();
    return mgr->getConnection(*this);
}

PropertyRegistry& SessionHandle::getPropertyRegistry() {
    auto* mgr = manager();
    if (!mgr) {
        // This is dangerous - we shouldn't return a reference to nothing
        // But the API requires it. In practice, valid() should be checked first.
        static PropertyRegistry dummy;
        return dummy;
    }
    return mgr->getPropertyRegistry(*this);
}

const PropertyRegistry& SessionHandle::getPropertyRegistry() const {
    auto* mgr = manager();
    if (!mgr) {
        static PropertyRegistry dummy;
        return dummy;
    }
    return mgr->getPropertyRegistry(*this);
}

bool SessionHandle::valid() const {
    auto* mgr = manager();
    if (!mgr) return false;
    return mgr->isValidHandle(*this);
}

uint64_t SessionHandle::classHash() const noexcept {
    static const uint64_t hash = static_cast<uint64_t>(Core::TypeSystem::createTypeId<SessionHandle>().id);
    return hash;
}

std::string SessionHandle::toString() const {
    if (!hasHandle()) {
        return std::format("{}@{}(invalid)", className(), static_cast<const void*>(this));
    }
    return std::format("{}@{}(owner={}, idx={}, gen={})", className(), static_cast<const void*>(this), handleOwner(),
                       handleIndex(), handleGeneration());
}

}  // namespace EntropyEngine::Networking
