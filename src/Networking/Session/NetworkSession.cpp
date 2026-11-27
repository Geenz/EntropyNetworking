/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#include "NetworkSession.h"

#include <capnp/message.h>
#include <capnp/serialize.h>
#include <kj/encoding.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <random>
#include <set>
#include <string_view>

#include "../Core/TimeUtils.h"
#include "../Protocol/ComponentSchemaSerializer.h"
#include "../Protocol/TrackableDefinitionSerializer.h"
#include "../Transport/ConnectionManager.h"
#include "Networking/Protocol/PlatformMessage.h"

namespace EntropyEngine::Networking
{

namespace
{
constexpr size_t kInstanceTokenSize = 32;
constexpr uint32_t CONTRACT_PROTOCOL_VERSION = 2;
constexpr size_t MAX_CONTRACT_EXCHANGE_SIZE = 1024 * 1024 + 4096;
constexpr size_t MAX_CONTRACT_FRAME_SIZE = MAX_CONTRACT_EXCHANGE_SIZE + 64 * 1024;
static_assert(MAX_CONTRACT_FRAME_SIZE <= DEFAULT_WEBRTC_MAX_MESSAGE_SIZE);
constexpr size_t MAX_CONTRACT_MANIFEST_SIZE = 32 * 1024;
constexpr size_t MAX_CONTRACT_IDENTIFIER_SIZE = 256;
constexpr size_t MAX_CONTRACT_STATE_PAYLOAD_SIZE = 1024 * 1024;
constexpr size_t MAX_CONTRACT_STATE_FRAME_SIZE = MAX_CONTRACT_STATE_PAYLOAD_SIZE + 4096;
constexpr size_t MAX_CONTRACT_RELAY_FRAME_SIZE = MAX_CONTRACT_STATE_FRAME_SIZE + 64 * 1024;
constexpr size_t CONTRACT_RELAY_CHALLENGE_SIZE = 32;
constexpr size_t CONTRACT_RELAY_SIGNATURE_SIZE = 64;
constexpr size_t MAX_CONTRACT_RELAY_FIELDS = 1024;
constexpr size_t MAX_CONTRACT_RELAY_FIELD_DEPTH = 16;
constexpr size_t MAX_CONTRACT_COMMAND_PAYLOAD_SIZE = 1024 * 1024;
constexpr size_t MAX_CONTRACT_COMMAND_FRAME_SIZE = MAX_CONTRACT_COMMAND_PAYLOAD_SIZE + 4096;
constexpr uint32_t MAX_CONTRACT_COMMAND_RETRY_AFTER_MS = 24 * 60 * 60 * 1000;
constexpr size_t MAX_CONTRACT_ASSET_FRAME_SIZE = NetworkSession::CONTRACT_ASSET_RANGE_BYTES + 4096;
constexpr size_t MAX_CONTRACT_ASSET_FIELD_DEPTH = 16;
constexpr size_t MAX_VISIT_DETAIL_BYTES = 1024;
constexpr size_t MAX_VISIT_FRAME_BYTES = NetworkSession::MAX_VISIT_VENUE_ID_BYTES + MAX_VISIT_DETAIL_BYTES + 512;
constexpr size_t MAX_VISIT_COMMANDS = 16;
constexpr size_t MAX_VISIT_COMMAND_BYTES = 64 * 1024;
constexpr size_t MAX_VISIT_SCENE_FRAME_BYTES = MAX_VISIT_COMMAND_BYTES + 16384;
static_assert(MAX_CONTRACT_STATE_FRAME_SIZE <= DEFAULT_WEBRTC_MAX_MESSAGE_SIZE);
static_assert(MAX_CONTRACT_RELAY_FRAME_SIZE <= DEFAULT_WEBRTC_MAX_MESSAGE_SIZE);
static_assert(MAX_CONTRACT_COMMAND_FRAME_SIZE <= DEFAULT_WEBRTC_MAX_MESSAGE_SIZE);
constexpr size_t MAX_PENDING_SESSION_MESSAGES = 32;
constexpr size_t MAX_PENDING_CONTRACT_BYTES = 4 * MAX_CONTRACT_FRAME_SIZE;
constexpr size_t MAX_PENDING_UNNEGOTIATED_BYTES = DEFAULT_XPC_MAX_MESSAGE_SIZE;
constexpr size_t MAX_RETAINED_CONTRACT_BYTES = 32 * 1024 * 1024;
std::mutex receiveBudgetMutex;
size_t retainedContractBytes = 0;
constexpr size_t MAX_STAGED_CONTRACT_STATES = 32;
constexpr size_t MAX_STAGED_CONTRACT_PAYLOAD_BYTES = 4 * MAX_CONTRACT_STATE_PAYLOAD_SIZE;

bool validContractText(std::string_view value, size_t maximumSize) {
    return value.size() <= maximumSize && value.find('\0') == std::string_view::npos;
}

bool validVisitText(std::string_view value, size_t maximumSize) {
    if (!validContractText(value, maximumSize)) {
        return false;
    }

    if (value.empty()) {
        return true;
    }

    const auto decoded = kj::encodeUtf32(kj::arrayPtr(value.data(), value.size()));
    return !decoded.hadErrors && std::ranges::none_of(decoded, [](char32_t character) {
        return character < 0x20 || (character >= 0x7f && character <= 0x9f);
    });
}

bool validContractDigest(std::string_view digest) {
    return digest.size() == 64 && std::ranges::all_of(digest, [](char character) {
        return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
    });
}

bool validInputState(const NetworkSession::InputState& input, NetworkSession::InputKind kind) {
    using Button = NetworkSession::InputButton;
    using Modifier = NetworkSession::InputModifier;
    using Method = NetworkSession::InputMethod;
    using Phase = NetworkSession::InputPhase;

    if (kind == NetworkSession::InputKind::Gaze) {
        return input.method == Method::Unspecified && (input.phase == Phase::Entered || input.phase == Phase::Exited) &&
               !input.position && !input.changedButton && !input.buttons && !input.modifiers && !input.rightTrigger;
    }

    if (kind == NetworkSession::InputKind::Controller) {
        return input.method == Method::Controller && input.phase == Phase::None && !input.position &&
               !input.changedButton && !input.buttons && !input.modifiers && input.rightTrigger &&
               *input.rightTrigger >= 0.0f && *input.rightTrigger <= 1.0f;
    }

    const bool validPosition = !input.position || (std::isfinite(input.position->x) &&
                                                   std::isfinite(input.position->y) &&
                                                   std::isfinite(input.position->z));
    if (input.method > Method::Controller || !validPosition || input.rightTrigger) {
        return false;
    }

    if (kind == NetworkSession::InputKind::Movement) {
        return !input.changedButton && !input.buttons && !input.modifiers &&
               (input.phase == Phase::Entered || input.phase == Phase::Moved ||
                (input.phase == Phase::Exited && !input.position));
    }

    constexpr uint16_t BUTTONS = static_cast<uint16_t>(Button::Primary) | static_cast<uint16_t>(Button::Secondary) |
                                 static_cast<uint16_t>(Button::Auxiliary);
    constexpr uint16_t MODIFIERS = static_cast<uint16_t>(Modifier::Shift) | static_cast<uint16_t>(Modifier::Control) |
                                   static_cast<uint16_t>(Modifier::Alt) | static_cast<uint16_t>(Modifier::Meta);
    return input.phase == Phase::None &&
           (!input.changedButton || *input.changedButton == Button::Primary ||
            *input.changedButton == Button::Secondary || *input.changedButton == Button::Auxiliary) &&
           (input.buttons.value_or(0) & ~BUTTONS) == 0 && (input.modifiers.value_or(0) & ~MODIFIERS) == 0;
}

bool validContractCommand(NetworkSession::ContractCommandKind kind, NetworkSession::ContractCommandStatus status,
                          uint64_t requestId, uint64_t operationId, uint64_t expiresAtUnixMs, size_t payloadSize,
                          const std::array<std::string_view, 4>& scope, std::string_view schemaDigest,
                          const std::array<std::string_view, 3>& origin, std::string_view callerInstance,
                          std::string_view callerDigest, size_t callerSignatureSize, std::string_view callerPublisher,
                          uint32_t retryAfterMs, NetworkSession::ContractCommandActor actor,
                          uint64_t stateOperationId, uint64_t nativeId, uint64_t publicationGeneration,
                          std::span<const uint8_t> entityUuid, const std::optional<NetworkSession::InputState>& input,
                          uint64_t inputGrantId, NetworkSession::InputKind inputKind) {
    const auto validName = [](std::string_view name) {
        return !name.empty() && validContractText(name, MAX_CONTRACT_IDENTIFIER_SIZE);
    };
    if (!requestId || !operationId || !expiresAtUnixMs || !std::ranges::all_of(scope, validName) ||
        !validContractDigest(schemaDigest)) {
        return false;
    }

    const bool emptyOrigin = std::ranges::all_of(origin, &std::string_view::empty) && callerInstance.empty() &&
                             callerDigest.empty() && callerSignatureSize == 0;
    bool completeOrigin = std::ranges::all_of(origin, validName) && validContractDigest(callerInstance) &&
                          validContractDigest(callerDigest) && callerSignatureSize == 64;
    if (actor == NetworkSession::ContractCommandActor::Visitor) {
        if (!stateOperationId || !nativeId || !publicationGeneration || entityUuid.size() != 16 ||
            (entityUuid[6] & 0xf0) != 0x40 || (entityUuid[8] & 0xc0) != 0x80 || !callerPublisher.empty()) {
            return false;
        }

        completeOrigin = validName(origin[0]) && origin[1].empty() && validName(origin[2]) &&
                         callerInstance.empty() && callerDigest.empty() && callerSignatureSize == 0;
    } else if (actor != NetworkSession::ContractCommandActor::App || stateOperationId || nativeId ||
               publicationGeneration || !entityUuid.empty()) {
        return false;
    }
    const bool validPayload = payloadSize != 0 && payloadSize <= MAX_CONTRACT_COMMAND_PAYLOAD_SIZE &&
                              payloadSize % sizeof(capnp::word) == 0;
    using Kind = NetworkSession::ContractCommandKind;
    using Status = NetworkSession::ContractCommandStatus;
    using InputKind = NetworkSession::InputKind;
    const bool visitor = actor == NetworkSession::ContractCommandActor::Visitor;
    const bool deliversInput = kind == Kind::Call || kind == Kind::Invoke;
    const bool continuousInput = NetworkSession::isContinuousInput(inputKind);
    if ((inputKind != InputKind::Activation && !continuousInput) ||
        (continuousInput && (!visitor || (deliversInput && !input))) ||
        (input && (!visitor || !deliversInput || !validInputState(*input, inputKind))) ||
        (inputGrantId != 0) != (input.has_value() && kind == Kind::Call)) {
        return false;
    }

    if (status == Status::Throttled) {
        if (kind != Kind::Reply || retryAfterMs == 0 || retryAfterMs > MAX_CONTRACT_COMMAND_RETRY_AFTER_MS) {
            return false;
        }
    } else if (retryAfterMs != 0) {
        return false;
    }

    switch (kind) {
        case Kind::Call:
            return status == Status::Pending && validPayload && emptyOrigin && callerPublisher.empty();
        case Kind::GrantInput:
        case Kind::RevokeInput:
            return visitor && status == Status::Pending && payloadSize == 0 && emptyOrigin && callerPublisher.empty();
        case Kind::Invoke:
            return status == Status::Pending && validPayload && completeOrigin &&
                   (callerPublisher.empty() || validContractDigest(callerPublisher));
        case Kind::Reply:
            if (status == Status::InputPermissionRequired) {
                return visitor && emptyOrigin && callerPublisher.empty() && payloadSize == 0;
            }
            return (status == Status::Applied || status == Status::Denied || status == Status::Unavailable ||
                    status == Status::Conflict || status == Status::Throttled) && payloadSize == 0 &&
                   (emptyOrigin || completeOrigin) &&
                   callerPublisher.empty();
    }

    return false;
}

bool validContractStateSnapshot(std::string_view resource, std::string_view audience, size_t payloadSize) {
    const auto validIdentifier = [](std::string_view value) {
        return !value.empty() && value.size() <= MAX_CONTRACT_IDENTIFIER_SIZE &&
               std::ranges::all_of(value, [](unsigned char character) {
                   return character >= 0x20 && character <= 0x7e;
               });
    };

    return validIdentifier(resource) && validIdentifier(audience) && payloadSize != 0 &&
           payloadSize <= MAX_CONTRACT_STATE_PAYLOAD_SIZE && payloadSize % sizeof(capnp::word) == 0;
}

bool validVisitSceneScope(const NetworkSession::VisitSceneScope& scope) {
    return !scope.appId.empty() && validVisitText(scope.appId, MAX_CONTRACT_IDENTIFIER_SIZE) &&
           scope.operationId && validContractStateSnapshot(scope.resource, scope.audience, sizeof(capnp::word));
}

bool validVisitCommands(const std::vector<NetworkSession::VisitCommandBinding>& commands, bool published) {
    if (commands.size() > MAX_VISIT_COMMANDS) {
        return false;
    }

    size_t total = 0;
    std::set<uint64_t> operations;
    for (const auto& command : commands) {
        if (!command.operationId || !operations.insert(command.operationId).second || command.payload.empty() ||
            command.payload.size() % sizeof(capnp::word) || command.payload.size() > MAX_VISIT_COMMAND_BYTES - total ||
            command.permission.empty() != published || !validVisitText(command.permission, MAX_CONTRACT_IDENTIFIER_SIZE)) {
            return false;
        }

        total += command.payload.size();
    }

    return true;
}

void writeVisitCommands(auto wire, const std::vector<NetworkSession::VisitCommandBinding>& commands) {
    auto list = wire.initCommands(commands.size());
    for (size_t index = 0; index < commands.size(); ++index) {
        const auto& command = commands[index];
        list[index].setOperationId(command.operationId);
        list[index].setPayload(kj::arrayPtr(command.payload.data(), command.payload.size()));
        list[index].setPermission(command.permission);
    }
}

bool readVisitCommands(auto wire, std::vector<NetworkSession::VisitCommandBinding>& commands, bool published) {
    const auto list = wire.getCommands();
    if (list.size() > MAX_VISIT_COMMANDS) {
        return false;
    }

    size_t remaining = MAX_VISIT_COMMAND_BYTES;
    for (const auto entry : list) {
        const auto payload = entry.getPayload();
        const auto permission = entry.getPermission();
        if (payload.size() > remaining || permission.size() > MAX_CONTRACT_IDENTIFIER_SIZE) {
            return false;
        }

        remaining -= payload.size();
        commands.push_back({entry.getOperationId(), std::vector<uint8_t>(payload.begin(), payload.end()),
                            std::string(permission.begin(), permission.size())});
    }

    return validVisitCommands(commands, published);
}

bool validVisitCommandTarget(const NetworkSession::VisitCommandTarget& target) {
    return target.nativeId && target.publicationGeneration && target.stateOperationId &&
           !target.origin.empty() && validVisitText(target.origin, MAX_CONTRACT_IDENTIFIER_SIZE) &&
           !target.appId.empty() && validVisitText(target.appId, MAX_CONTRACT_IDENTIFIER_SIZE) &&
           validContractDigest(target.schemaDigest) &&
           validContractStateSnapshot(target.resource, target.audience, sizeof(capnp::word)) &&
           (target.entityUuid[6] & 0xf0) == 0x40 && (target.entityUuid[8] & 0xc0) == 0x80 &&
           !target.commands.empty() && validVisitCommands(target.commands, false);
}

bool validVisitSceneSnapshot(const NetworkSession::VisitSceneSnapshot& snapshot) {
    if (!validVisitSceneScope(snapshot.scope) || !snapshot.requestId || !validVisitCommands(snapshot.commands, false)) {
        return false;
    }

    if (snapshot.removed) {
        return snapshot.commands.empty() && snapshot.nativeId == 0 && snapshot.publicationGeneration == 0 && snapshot.label.empty() && snapshot.schemaDigest.empty() &&
               snapshot.permission.empty() && !snapshot.mesh && snapshot.meshField.empty() &&
               std::ranges::all_of(snapshot.uuid, [](uint8_t value) { return value == 0; });
    }

    if (snapshot.mesh.has_value() == snapshot.meshField.empty() ||
        snapshot.meshField.size() > MAX_CONTRACT_ASSET_FIELD_DEPTH) {
        return false;
    }

    return snapshot.revision && snapshot.publicationGeneration && snapshot.nativeId && validContractDigest(snapshot.schemaDigest) &&
           !snapshot.permission.empty() && validVisitText(snapshot.permission, MAX_CONTRACT_IDENTIFIER_SIZE) &&
           validVisitText(snapshot.label, MAX_CONTRACT_IDENTIFIER_SIZE) &&
           (snapshot.uuid[6] & 0xf0) == 0x40 && (snapshot.uuid[8] & 0xc0) == 0x80 &&
           std::ranges::all_of(snapshot.translation, [](float value) { return std::isfinite(value); }) &&
           std::ranges::all_of(snapshot.rotation, [](float value) { return std::isfinite(value); }) &&
           std::ranges::all_of(snapshot.scale, [](float value) { return std::isfinite(value); }) &&
           (!snapshot.mesh || std::ranges::any_of(*snapshot.mesh, [](uint8_t value) { return value != 0; }));
}

bool validPortalAssetShare(uint64_t operationId, std::string_view origin, std::string_view appId,
                          std::string_view schemaDigest, std::string_view resource, std::string_view audience,
                          size_t fieldDepth) {
    return operationId != 0 && !origin.empty() && validContractText(origin, MAX_CONTRACT_IDENTIFIER_SIZE) &&
           !appId.empty() && validContractText(appId, MAX_CONTRACT_IDENTIFIER_SIZE) && validContractDigest(schemaDigest) &&
           validContractStateSnapshot(resource, audience, sizeof(capnp::word)) && fieldDepth != 0 &&
           fieldDepth <= MAX_CONTRACT_ASSET_FIELD_DEPTH;
}

bool validPortalAssetRangeRequest(uint64_t requestId, uint64_t operationId, std::string_view origin,
                                 std::string_view appId, std::string_view schemaDigest, std::string_view resource,
                                 std::string_view audience, size_t fieldDepth, std::span<const uint8_t> assetId,
                                 bool byId, uint64_t publicationGeneration, bool visiting) {
    const bool validAsset = assetId.size() == 32 && std::ranges::any_of(assetId, [](uint8_t byte) {
        return byte != 0;
    });

    if (requestId == 0 || !validAsset) {
        return false;
    }

    if (byId) {
        return !visiting && publicationGeneration == 0 && operationId == 0 && origin.empty() && appId.empty() &&
               schemaDigest.empty() && resource.empty() && audience.empty() && fieldDepth == 0;
    }

    return (!visiting || publicationGeneration != 0) &&
           validPortalAssetShare(operationId, origin, appId, schemaDigest, resource, audience, fieldDepth);
}

bool validContractAssetRangeResponse(uint64_t requestId, bool found, uint64_t totalSize, size_t dataSize) {
    return requestId != 0 && dataSize <= NetworkSession::CONTRACT_ASSET_RANGE_BYTES && dataSize <= totalSize &&
           (found || (totalSize == 0 && dataSize == 0));
}

bool validContractStateValue(std::string_view resource, std::string_view audience, size_t payloadSize, bool removed) {
    if (removed) {
        return payloadSize == 0 && validContractStateSnapshot(resource, audience, sizeof(capnp::word));
    }

    return validContractStateSnapshot(resource, audience, payloadSize);
}

bool validContractStateStream(NetworkSession::ContractStateStreamKind kind, uint64_t generation, uint64_t revision,
                              uint64_t requestId, std::string_view resource, std::string_view audience, size_t payloadSize) {
    if (!validContractStateSnapshot(resource, audience, sizeof(capnp::word))) {
        return false;
    }

    using Kind = NetworkSession::ContractStateStreamKind;
    switch (kind) {
        case Kind::Renew:
            return requestId != 0 && payloadSize == 0 && (generation != 0 || revision == 0);
        case Kind::Baseline:
            return generation != 0 && requestId != 0 &&
                   (payloadSize == 0 || (revision != 0 && validContractStateSnapshot(resource, audience, payloadSize)));
        case Kind::Upsert:
            return generation != 0 && revision != 0 && requestId == 0 && validContractStateSnapshot(resource, audience, payloadSize);
        case Kind::Remove:
            return generation != 0 && revision != 0 && requestId == 0 && payloadSize == 0;
        case Kind::Withdraw:
            return generation != 0 && payloadSize == 0;
    }

    return false;
}

template<class Fields>
bool validContractRelayFields(const Fields& fields) {
    const auto count = fields.size();
    if (count > MAX_CONTRACT_RELAY_FIELDS) {
        return false;
    }

    for (decltype(fields.size()) index = 0; index < count; ++index) {
        const auto& field = fields[index];
        if (field.size() == 0 || field.size() > MAX_CONTRACT_RELAY_FIELD_DEPTH) {
            return false;
        }

        if (index != 0) {
            const auto& previous = fields[index - 1];
            const auto sharedDepth = std::min(previous.size(), field.size());
            decltype(field.size()) ordinal = 0;
            while (ordinal < sharedDepth && previous[ordinal] == field[ordinal]) {
                ++ordinal;
            }

            if (ordinal == sharedDepth || previous[ordinal] >= field[ordinal]) {
                return false;
            }
        }
    }

    return true;
}

bool validContractRelayBinding(NetworkSession::ContractStateStreamKind kind, uint64_t requestId,
                               const std::array<std::string_view, 3>& route, std::span<const uint8_t> challenge,
                               size_t signatureSize, uint64_t expiresAtUnixMs, size_t fieldCount) {
    const auto validCanvas = [](std::string_view id) {
        return !id.empty() && validContractText(id, MAX_CONTRACT_IDENTIFIER_SIZE);
    };
    if (!std::ranges::all_of(route, validCanvas) || route[0] == route[1] || route[0] == route[2] || route[1] == route[2]) {
        return false;
    }

    const bool hasChallenge = challenge.size() == CONTRACT_RELAY_CHALLENGE_SIZE &&
                              std::ranges::any_of(challenge, [](uint8_t byte) {
                                  return byte != 0;
                              });
    const bool noProof = signatureSize == 0 && expiresAtUnixMs == 0;
    using Kind = NetworkSession::ContractStateStreamKind;
    if (kind != Kind::Baseline && fieldCount != 0) {
        return false;
    }

    switch (kind) {
        case Kind::Renew:
            return hasChallenge && noProof;
        case Kind::Baseline:
            return hasChallenge && signatureSize == CONTRACT_RELAY_SIGNATURE_SIZE && expiresAtUnixMs != 0;
        case Kind::Withdraw:
            if (requestId != 0) {
                return hasChallenge && noProof;
            }

            return challenge.empty() && noProof;
        case Kind::Upsert:
        case Kind::Remove:
            return challenge.empty() && noProof;
    }

    return false;
}

void writeSessionInfo(Protocol::SessionInfo::Builder builder, const NetworkSession::SessionInfoData& info) {
    builder.setSessionId(info.sessionId);
    builder.setAppId(info.appId);
    builder.setAppKind(info.appKind);
    builder.setIsLocal(info.isLocal);
    builder.setConnectedAtUnixMs(info.connectedAtUnixMs);
    builder.setName(info.name);
    builder.setDeveloper(info.developer);
    builder.setVersion(info.version);
    builder.setIsSigned(info.isSigned);
    builder.setManifestValid(info.manifestValid);

    Protocol::Launcher launcher = Protocol::Launcher::USER;

    if (info.launcher == NetworkSession::Launcher::System) {
        launcher = Protocol::Launcher::SYSTEM;
    }

    builder.setLauncher(launcher);

    builder.setLocation(info.location);
    builder.setCpuPercent(info.cpuPercent);
    builder.setMemoryBytes(info.memoryBytes);
    builder.setStatsAvailable(info.statsAvailable);
    builder.setEntityCount(info.entityCount);
}

NetworkSession::SessionInfoData readSessionInfo(Protocol::SessionInfo::Reader reader) {
    NetworkSession::SessionInfoData info;
    info.sessionId = reader.getSessionId();
    info.appId = reader.getAppId().cStr();
    info.appKind = reader.getAppKind().cStr();
    info.isLocal = reader.getIsLocal();
    info.connectedAtUnixMs = reader.getConnectedAtUnixMs();
    info.name = reader.getName().cStr();
    info.developer = reader.getDeveloper().cStr();
    info.version = reader.getVersion().cStr();
    info.isSigned = reader.getIsSigned();
    info.manifestValid = reader.getManifestValid();

    if (reader.getLauncher() == Protocol::Launcher::SYSTEM) {
        info.launcher = NetworkSession::Launcher::System;
    }

    info.location = reader.getLocation().cStr();
    info.cpuPercent = reader.getCpuPercent();
    info.memoryBytes = reader.getMemoryBytes();
    info.statsAvailable = reader.getStatsAvailable();
    info.entityCount = reader.getEntityCount();
    return info;
}

std::vector<NetworkSession::SceneInfoData> readSceneInfoList(capnp::List<Protocol::SceneInfo>::Reader list) {
    std::vector<NetworkSession::SceneInfoData> scenes;
    scenes.reserve(list.size());

    for (auto entry : list) {
        NetworkSession::SceneInfoData scene;
        scene.sceneId = entry.getSceneId();
        scene.name = entry.getName().cStr();
        scene.entityCount = entry.getEntityCount();
        scene.assetBytes = entry.getAssetBytes();
        scene.triangleCount = entry.getTriangleCount();
        scenes.push_back(std::move(scene));
    }

    return scenes;
}

std::vector<NetworkSession::SessionInfoData> readSessionInfoList(capnp::List<Protocol::SessionInfo>::Reader list) {
    std::vector<NetworkSession::SessionInfoData> sessions;
    sessions.reserve(list.size());

    for (auto entry : list) {
        sessions.push_back(readSessionInfo(entry));
    }

    return sessions;
}

Protocol::ActionKind toProtocolActionKind(NetworkSession::ActionKind kind) {
    Protocol::ActionKind protocolKind = Protocol::ActionKind::SET_PROPERTY;

    if (kind == NetworkSession::ActionKind::DestroyEntity) {
        protocolKind = Protocol::ActionKind::DESTROY_ENTITY;
    } else if (kind == NetworkSession::ActionKind::AddComponent) {
        protocolKind = Protocol::ActionKind::ADD_COMPONENT;
    } else if (kind == NetworkSession::ActionKind::RemoveComponent) {
        protocolKind = Protocol::ActionKind::REMOVE_COMPONENT;
    }

    return protocolKind;
}

NetworkSession::ActionKind fromProtocolActionKind(Protocol::ActionKind protocolKind) {
    NetworkSession::ActionKind kind = NetworkSession::ActionKind::SetProperty;

    if (protocolKind == Protocol::ActionKind::DESTROY_ENTITY) {
        kind = NetworkSession::ActionKind::DestroyEntity;
    } else if (protocolKind == Protocol::ActionKind::ADD_COMPONENT) {
        kind = NetworkSession::ActionKind::AddComponent;
    } else if (protocolKind == Protocol::ActionKind::REMOVE_COMPONENT) {
        kind = NetworkSession::ActionKind::RemoveComponent;
    }

    return kind;
}

Protocol::ActionResult toProtocolActionResult(NetworkSession::ActionResult result) {
    switch (result) {
        case NetworkSession::ActionResult::Accepted:
            return Protocol::ActionResult::ACCEPTED;
        case NetworkSession::ActionResult::Lost:
            return Protocol::ActionResult::LOST;
        case NetworkSession::ActionResult::Rejected:
            return Protocol::ActionResult::REJECTED;
        case NetworkSession::ActionResult::Refused:
            return Protocol::ActionResult::REFUSED;
        case NetworkSession::ActionResult::NeverArrived:
            return Protocol::ActionResult::NEVER_ARRIVED;
        case NetworkSession::ActionResult::Pending:
            return Protocol::ActionResult::PENDING;
    }

    ENTROPY_LOG_ERROR(std::format("toProtocolActionResult: unknown action result {}", static_cast<uint32_t>(result)));
    return Protocol::ActionResult::REFUSED;
}

std::optional<NetworkSession::ActionResult> fromProtocolActionResult(Protocol::ActionResult protocolResult) {
    switch (protocolResult) {
        case Protocol::ActionResult::ACCEPTED:
            return NetworkSession::ActionResult::Accepted;
        case Protocol::ActionResult::LOST:
            return NetworkSession::ActionResult::Lost;
        case Protocol::ActionResult::REJECTED:
            return NetworkSession::ActionResult::Rejected;
        case Protocol::ActionResult::REFUSED:
            return NetworkSession::ActionResult::Refused;
        case Protocol::ActionResult::NEVER_ARRIVED:
            return NetworkSession::ActionResult::NeverArrived;
        case Protocol::ActionResult::PENDING:
            return NetworkSession::ActionResult::Pending;
    }

    return std::nullopt;
}

void writePropertyHash(Protocol::PropertyHash128::Builder builder, const PropertyHash& hash) {
    builder.setHigh(hash.high);
    builder.setLow(hash.low);
}

void writePropertyUpdate(Protocol::PropertyUpdate::Builder builder, const NetworkSession::PropertyUpdateView& update,
                         uint64_t actionNumber, bool preview) {
    writePropertyHash(builder.initPropertyHash(), update.hash);
    builder.setExpectedType(static_cast<Protocol::PropertyType>(toCapnpPropertyType(update.type)));
    builder.setRevision(update.revision);
    builder.setActionNumber(actionNumber);
    builder.setPreview(preview);
    serializePropertyValue(update.value, builder.initValue());
}

constexpr size_t MAX_PROPERTY_BATCH_BYTES = 1024;
constexpr size_t MAX_PROPERTY_BATCH_WORDS = MAX_PROPERTY_BATCH_BYTES / sizeof(capnp::word);
// Single segment table, root pointer and inline-composite list tag.
constexpr size_t PROPERTY_BATCH_HEADER_WORDS =
    3 + capnp::sizeInWords<Protocol::PlatformFrame>() + capnp::sizeInWords<Protocol::PlatformFrameHeader>() +
    capnp::sizeInWords<Protocol::PropertyUpdateBatch>();
constexpr size_t PROPERTY_UPDATE_WORDS = capnp::sizeInWords<Protocol::PropertyUpdate>() +
                                         capnp::sizeInWords<Protocol::PropertyHash128>() +
                                         capnp::sizeInWords<Protocol::PropertyValue>();
constexpr size_t MAX_PROPERTY_BATCH_UPDATES =
    (MAX_PROPERTY_BATCH_WORDS - PROPERTY_BATCH_HEADER_WORDS) / PROPERTY_UPDATE_WORDS;
static_assert(MAX_PROPERTY_BATCH_UPDATES > 0);

std::optional<size_t> propertyUpdateWords(const PropertyValue& propertyValue) {
    const auto valueWords = std::visit([](const auto& value) -> std::optional<size_t> {
        using Value = std::decay_t<decltype(value)>;

        if constexpr (std::is_same_v<Value, Vec2>) {
            return capnp::sizeInWords<Protocol::Vec2>();
        } else if constexpr (std::is_same_v<Value, Vec3>) {
            return capnp::sizeInWords<Protocol::Vec3>();
        } else if constexpr (std::is_same_v<Value, Vec4>) {
            return capnp::sizeInWords<Protocol::Vec4>();
        } else if constexpr (std::is_same_v<Value, Quat>) {
            return capnp::sizeInWords<Protocol::Quat>();
        } else if constexpr (std::is_same_v<Value, Mat3>) {
            return capnp::sizeInWords<Protocol::Mat3>() + 3 * capnp::sizeInWords<Protocol::Vec3>();
        } else if constexpr (std::is_same_v<Value, Mat4>) {
            return capnp::sizeInWords<Protocol::Mat4>() + 4 * capnp::sizeInWords<Protocol::Vec4>();
        } else if constexpr (std::is_same_v<Value, std::string>) {
            return std::min(value.size(), MAX_PROPERTY_BATCH_BYTES) / sizeof(capnp::word) + 1;
        } else if constexpr (std::is_same_v<Value, std::vector<uint8_t>>) {
            return (std::min(value.size(), MAX_PROPERTY_BATCH_BYTES) + sizeof(capnp::word) - 1) / sizeof(capnp::word);
        } else if constexpr (std::is_same_v<Value, AssetId>) {
            return value.hash.size() / sizeof(capnp::word);
        } else if constexpr (std::is_same_v<Value, std::vector<AssetId>>) {
            constexpr size_t ASSET_ENTRY_WORDS = 1 + AssetId{}.hash.size() / sizeof(capnp::word);
            return std::min(value.size(), MAX_PROPERTY_BATCH_WORDS) * ASSET_ENTRY_WORDS;
        } else if constexpr (std::is_same_v<Value, int32_t> || std::is_same_v<Value, int64_t> ||
                             std::is_same_v<Value, float> || std::is_same_v<Value, double> ||
                             std::is_same_v<Value, bool>) {
            return 0;
        } else {
            return std::nullopt;
        }
    }, propertyValue);

    if (!valueWords) {
        return std::nullopt;
    }

    return PROPERTY_UPDATE_WORDS + *valueWords;
}

PropertyHash readPropertyHash(Protocol::PropertyHash128::Reader reader) {
    return PropertyHash{reader.getHigh(), reader.getLow()};
}

// Helper to serialize a PropertyValue into a Cap'n Proto PropertyValue builder
// (Duplicated here because the main serializePropertyValue is defined later in the file)
void serializePropertyValueForMetadata(Protocol::PropertyValue::Builder& builder, const PropertyValue& value) {
    std::visit(
        [&builder](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, int32_t>)
                builder.setInt32(v);
            else if constexpr (std::is_same_v<T, int64_t>)
                builder.setInt64(v);
            else if constexpr (std::is_same_v<T, float>)
                builder.setFloat32(v);
            else if constexpr (std::is_same_v<T, double>)
                builder.setFloat64(v);
            else if constexpr (std::is_same_v<T, Vec2>) {
                auto b = builder.initVec2();
                b.setX(v.x);
                b.setY(v.y);
            } else if constexpr (std::is_same_v<T, Vec3>) {
                auto b = builder.initVec3();
                b.setX(v.x);
                b.setY(v.y);
                b.setZ(v.z);
            } else if constexpr (std::is_same_v<T, Vec4>) {
                auto b = builder.initVec4();
                b.setX(v.x);
                b.setY(v.y);
                b.setZ(v.z);
                b.setW(v.w);
            } else if constexpr (std::is_same_v<T, Quat>) {
                auto b = builder.initQuat();
                b.setX(v.x);
                b.setY(v.y);
                b.setZ(v.z);
                b.setW(v.w);
            } else if constexpr (std::is_same_v<T, std::string>)
                builder.setString(v);
            else if constexpr (std::is_same_v<T, bool>)
                builder.setBool(v);
            else if constexpr (std::is_same_v<T, std::vector<uint8_t>>)
                builder.setBytes(kj::arrayPtr(v.data(), v.size()));
            else if constexpr (std::is_same_v<T, AssetId>)
                builder.setAssetId(kj::arrayPtr(v.hash.data(), v.hash.size()));
            else if constexpr (std::is_same_v<T, Mat3>) {
                auto b = builder.initMat3();
                auto col0 = b.initCol0();
                col0.setX(v[0].x);
                col0.setY(v[0].y);
                col0.setZ(v[0].z);
                auto col1 = b.initCol1();
                col1.setX(v[1].x);
                col1.setY(v[1].y);
                col1.setZ(v[1].z);
                auto col2 = b.initCol2();
                col2.setX(v[2].x);
                col2.setY(v[2].y);
                col2.setZ(v[2].z);
            } else if constexpr (std::is_same_v<T, Mat4>) {
                auto b = builder.initMat4();
                auto col0 = b.initCol0();
                col0.setX(v[0].x);
                col0.setY(v[0].y);
                col0.setZ(v[0].z);
                col0.setW(v[0].w);
                auto col1 = b.initCol1();
                col1.setX(v[1].x);
                col1.setY(v[1].y);
                col1.setZ(v[1].z);
                col1.setW(v[1].w);
                auto col2 = b.initCol2();
                col2.setX(v[2].x);
                col2.setY(v[2].y);
                col2.setZ(v[2].z);
                col2.setW(v[2].w);
                auto col3 = b.initCol3();
                col3.setX(v[3].x);
                col3.setY(v[3].y);
                col3.setZ(v[3].z);
                col3.setW(v[3].w);
            }
        },
        value);
}

void writeAssetMetadata(Protocol::AssetMetadata::Builder metaBuilder,
                        const NetworkSession::AssetMetadataData& metadata) {
    using AssetMetadataType = NetworkSession::AssetMetadataType;

    if (metadata.type == AssetMetadataType::Shader && metadata.shaderMetadata) {
        auto shader = metaBuilder.initShader();
        const auto& sm = *metadata.shaderMetadata;
        shader.setName(sm.name);
        shader.setDescription(sm.description);
        shader.setRenderQueue(sm.renderQueue);
        shader.setCastsShadows(sm.castsShadows);
        shader.setTransparent(sm.transparent);
        shader.setAuthor(sm.author);

        auto keywordsBuilder = shader.initKeywords(sm.keywords.size());
        for (size_t i = 0; i < sm.keywords.size(); ++i) {
            keywordsBuilder.set(i, sm.keywords[i]);
        }

        auto paramsBuilder = shader.initParameters(sm.parameters.size());
        for (size_t i = 0; i < sm.parameters.size(); ++i) {
            auto& param = sm.parameters[i];
            auto paramBuilder = paramsBuilder[i];
            paramBuilder.setName(param.name);
            paramBuilder.setDisplayName(param.displayName);
            paramBuilder.setType(static_cast<Protocol::PropertyType>(toCapnpPropertyType(param.type)));
            if (param.defaultValue) {
                auto valueBuilder = paramBuilder.initDefaultValue();
                serializePropertyValueForMetadata(valueBuilder, *param.defaultValue);
            }
            auto attrsBuilder = paramBuilder.initAttributes(param.attributes.size());
            size_t j = 0;
            for (const auto& [key, val] : param.attributes) {
                attrsBuilder[j].setKey(key);
                attrsBuilder[j].setValue(val);
                ++j;
            }
        }
    } else if (metadata.type == AssetMetadataType::Texture && metadata.textureMetadata) {
        auto tex = metaBuilder.initTexture();
        const auto& tm = *metadata.textureMetadata;
        tex.setWidth(tm.width);
        tex.setHeight(tm.height);
        tex.setDepth(tm.depth);
        tex.setMipLevels(tm.mipLevels);
        tex.setArrayLayers(tm.arrayLayers);
        tex.setTextureType(tm.textureType);
        tex.setFormat(tm.format);
        tex.setColorSpace(tm.colorSpace);
        tex.setGenerateMips(tm.generateMips);
        tex.setSourceFile(tm.sourceFile);
    }
}

NetworkSession::AssetMetadataData readAssetMetadata(Protocol::AssetMetadata::Reader metaReader) {
    using AssetMetadataType = NetworkSession::AssetMetadataType;

    NetworkSession::AssetMetadataData metadata;
    if (metaReader.isShader()) {
        metadata.type = AssetMetadataType::Shader;
        auto shaderMeta = metaReader.getShader();
        NetworkSession::ShaderMetadataData shaderData;
        shaderData.name = shaderMeta.getName().cStr();
        shaderData.description = shaderMeta.getDescription().cStr();
        shaderData.renderQueue = shaderMeta.getRenderQueue();
        shaderData.castsShadows = shaderMeta.getCastsShadows();
        shaderData.transparent = shaderMeta.getTransparent();
        shaderData.author = shaderMeta.getAuthor().cStr();
        for (auto kw : shaderMeta.getKeywords()) {
            shaderData.keywords.push_back(kw.cStr());
        }
        for (auto param : shaderMeta.getParameters()) {
            NetworkSession::ShaderParameterDefData paramData;
            paramData.name = param.getName().cStr();
            paramData.displayName = param.getDisplayName().cStr();
            paramData.type = fromCapnpPropertyType(static_cast<uint16_t>(param.getType()));
            if (param.hasDefaultValue()) {
                paramData.defaultValue = deserializePropertyValue(param.getDefaultValue());
            }
            for (auto attr : param.getAttributes()) {
                paramData.attributes[attr.getKey().cStr()] = attr.getValue().cStr();
            }
            shaderData.parameters.push_back(std::move(paramData));
        }
        metadata.shaderMetadata = std::move(shaderData);
    } else if (metaReader.isTexture()) {
        metadata.type = AssetMetadataType::Texture;
        auto texMeta = metaReader.getTexture();
        NetworkSession::TextureMetadataData texData;
        texData.width = texMeta.getWidth();
        texData.height = texMeta.getHeight();
        texData.depth = texMeta.getDepth();
        texData.mipLevels = texMeta.getMipLevels();
        texData.arrayLayers = texMeta.getArrayLayers();
        texData.textureType = texMeta.getTextureType();
        texData.format = texMeta.getFormat();
        texData.colorSpace = texMeta.getColorSpace();
        texData.generateMips = texMeta.getGenerateMips();
        texData.sourceFile = texMeta.getSourceFile().cStr();
        metadata.textureMetadata = std::move(texData);
    }
    return metadata;
}

void writeAssetEntry(Protocol::AssetEntry::Builder entry, const NetworkSession::AssetEntryData& data) {
    entry.setId(kj::arrayPtr(data.id.data(), data.id.size()));
    entry.setUri(data.uri);
    entry.setContentType(data.contentType);
    entry.setSizeBytes(data.sizeBytes);
    entry.setEncrypted(data.encrypted);
    entry.setPlaintextHash(kj::arrayPtr(data.plaintextHash.data(), data.plaintextHash.size()));
    entry.setAppId(data.appId);
    entry.setPersistent(data.persistent);
    writeAssetMetadata(entry.initMetadata(), data.metadata);
}

NetworkSession::AssetEntryData readAssetEntry(Protocol::AssetEntry::Reader src) {
    NetworkSession::AssetEntryData entry;
    auto idData = src.getId();
    if (idData.size() == 32) {
        std::memcpy(entry.id.data(), idData.begin(), 32);
    }
    entry.uri = std::string(src.getUri().cStr());
    entry.contentType = src.getContentType();
    entry.sizeBytes = src.getSizeBytes();
    entry.encrypted = src.getEncrypted();
    auto hashData = src.getPlaintextHash();
    if (hashData.size() == 32) {
        std::memcpy(entry.plaintextHash.data(), hashData.begin(), 32);
    }
    entry.appId = std::string(src.getAppId().cStr());
    entry.persistent = src.getPersistent();
    if (src.hasMetadata()) {
        entry.metadata = readAssetMetadata(src.getMetadata());
    }
    return entry;
}
}  // namespace

struct NetworkSession::ReceiveFrame {
    explicit ReceiveFrame(std::vector<uint8_t> data) : bytes(std::move(data)) {}

    ~ReceiveFrame() {
        releaseQueue();
        if (peer) {
            const std::lock_guard lock(receiveBudgetMutex);
            *peer -= charge;
            retainedContractBytes -= charge;
        }
    }

    bool reserveQueue() {
        queued = ConnectionManager::tryReservePendingReceiveBytes(charge);
        return queued;
    }

    void releaseQueue() {
        if (queued) {
            ConnectionManager::releasePendingReceiveBytes(charge);
            queued = false;
        }
    }

    // A consumer holding its full data allowance can still receive withdrawals and heartbeats.
    bool retain(const std::shared_ptr<size_t>& account) {
        const std::lock_guard lock(receiveBudgetMutex);
        if (charge > MAX_PENDING_CONTRACT_BYTES || *account > MAX_PENDING_CONTRACT_BYTES - charge ||
            retainedContractBytes > MAX_RETAINED_CONTRACT_BYTES - charge) {
            return false;
        }
        *account += charge;
        retainedContractBytes += charge;
        peer = account;
        releaseQueue();
        return true;
    }

    std::vector<uint8_t> bytes;
    kj::Array<capnp::word> aligned;
    const size_t charge = bytes.capacity() +
        (reinterpret_cast<uintptr_t>(bytes.data()) % alignof(capnp::word) ? bytes.size() : 0);
private:
    std::shared_ptr<size_t> peer;
    bool queued = false;
};

NetworkSession::ContractPayload::ContractPayload(std::vector<uint8_t> bytes) {
    if (!bytes.empty()) {
        auto owner = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
        _size = owner->size();
        _data = std::shared_ptr<const uint8_t>(owner, owner->data());
    }
}

NetworkSession::ContractPayload::ContractPayload(const std::shared_ptr<const void>& owner, std::span<const uint8_t> bytes) {
    if (!bytes.empty()) {
        _data = std::shared_ptr<const uint8_t>(owner, bytes.data());
        _size = bytes.size();
    }
}

bool NetworkSession::ContractPayload::operator==(const ContractPayload& other) const {
    return std::ranges::equal(*this, other);
}

bool NetworkSession::ContractPayload::operator==(const std::vector<uint8_t>& other) const {
    return std::ranges::equal(*this, other);
}

size_t NetworkSession::ActionKeyHash::operator()(const ActionKey& key) const noexcept {
    size_t seed = std::hash<uint64_t>{}(key.entityId);
    seed ^= std::hash<uint64_t>{}(key.propertyHash.high) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    seed ^= std::hash<uint64_t>{}(key.propertyHash.low) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    seed ^= std::hash<uint64_t>{}(key.componentTypeHash.high) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    seed ^= std::hash<uint64_t>{}(key.componentTypeHash.low) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    seed ^= std::hash<uint8_t>{}(static_cast<uint8_t>(key.kind)) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    return seed;
}

std::string NetworkSession::generateSessionId() {
    static std::atomic<uint64_t> ctr{0};
    auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return "session-" + std::to_string(now) + "-" + std::to_string(ctr.fetch_add(1, std::memory_order_relaxed));
}

NetworkSession::NetworkSession(NetworkConnection* connection, PropertyRegistry* externalRegistry,
                               ComponentSchemaRegistry* schemaRegistry, std::string coreDescriptorDigest)
    : _connection(connection),
      _propertyRegistry(externalRegistry),
      _schemaRegistry(schemaRegistry),
      _coreDescriptorDigest(std::move(coreDescriptorDigest)),
      _sessionId(generateSessionId()) {
    // If no external registry provided, create and own one
    if (!_propertyRegistry) {
        _ownedRegistry = std::make_unique<PropertyRegistry>();
        _propertyRegistry = _ownedRegistry.get();
    }

    ENTROPY_LOG_DEBUG(std::format("NetworkSession: Constructor called with connection {}, session {}",
                                  (void*)_connection, (void*)this));

    if (_connection) {
        _connection->retain();
        _state = _connection->getState();

        // Note: Callbacks are NOT set here. SessionManager will register our callbacks
        // with ConnectionManager's fan-out system after construction.
    }

    // The worker starts once the owner has installed its callbacks; received messages queue until then
}

NetworkSession::~NetworkSession() {
    // Set shutdown flag to prevent new callback invocations and new messages from being queued
    _shuttingDown.store(true, std::memory_order_release);

    // Stop the message worker thread - this will drain remaining messages
    stopMessageWorker();

    // Clear connection callbacks FIRST to prevent new invocations
    if (_connection) {
        _connection->setMessageCallback(nullptr);
        _connection->setStateCallback(nullptr);
        _connection->setChannelMessageCallback(NetworkConnection::CHANNEL_ASSET_DOWNLOAD, nullptr);
        _connection->setChannelMessageCallback(NetworkConnection::CHANNEL_ASSET_UPLOAD, nullptr);

        // Wait for active callbacks to complete
        while (_activeCallbacks.load(std::memory_order_acquire) > 0) {
            std::this_thread::yield();
        }

        // Release our reference to the connection
        _connection->release();
        _connection = nullptr;
    }

    // Clear all callbacks - safe now that active count is zero
    _entityCreatedCallback = nullptr;
    _entityDestroyedCallback = nullptr;
    _componentAddedCallback = nullptr;
    _componentRemovedCallback = nullptr;
    _componentAddedRequestCallback = nullptr;
    _componentAddedStateCallback = nullptr;
    _componentRemovedRequestCallback = nullptr;
    _componentRemovedStateCallback = nullptr;
    _createNodeResponseCallback = nullptr;
    _propertyUpdateCallback.store(nullptr);
    _sceneSnapshotCallback = nullptr;
    _handshakeCallback = nullptr;
    _handshakeExchangeHandler.reset();
    _handshakeAdmissionCallback = nullptr;
    _contractStateSnapshotCallback = nullptr;
    _contractStateStreamCallback = nullptr;
    _contractCommandCallback = nullptr;
    _contractAssetRequestCallback = nullptr;
    _contractAssetResponseCallback = nullptr;
    _portalAssetRangeRequestCallback = nullptr;
    _portalAssetRangeResponseCallback = nullptr;
    _visitRequestCallback = nullptr;
    _visitResultCallback = nullptr;
    _errorCallback = nullptr;
    _registerSchemaResponseCallback = nullptr;
    _queryPublicSchemasResponseCallback = nullptr;
    _publishSchemaResponseCallback = nullptr;
    _unpublishSchemaResponseCallback = nullptr;
    _schemaNackCallback = nullptr;
    _schemaAdvertisementCallback = nullptr;
    _heartbeatCallback = nullptr;
    _heartbeatResponseCallback = nullptr;
    _sceneEditPermissionResponseCallback = nullptr;
    _actionOutcomeCallback = nullptr;
    _actionStatusRequestCallback = nullptr;
    _voteRequestCallback = nullptr;
    _voteAnswerCallback = nullptr;
    _propertyRevisionSnapshotCallback = nullptr;
    _registerLandmarkRequestCallback = nullptr;
    _registerLandmarkResponseCallback = nullptr;
    _landmarkObservationCallback = nullptr;
    _landmarkStateUpdateCallback = nullptr;
    _unregisterLandmarkRequestCallback = nullptr;
    _unregisterLandmarkResponseCallback = nullptr;
    _landmarkSnapshotCallback = nullptr;
}

Result<void> NetworkSession::connect() {
    if (!_connection) {
        return Result<void>::err(NetworkError::InvalidParameter, "No connection");
    }

    return _connection->connect();
}

Result<void> NetworkSession::disconnect() {
    if (!_connection) {
        return Result<void>::ok();
    }

    return _connection->disconnect();
}

void NetworkSession::setupCallbacks() {
    if (!_connection) {
        return;
    }

    // Register message and state callbacks with the connection
    // This is what SessionManager does automatically, but direct users must call manually
    _connection->setMessageCallback([this](std::vector<uint8_t> data) {
        onMessageReceived(std::move(data));
    });

    _connection->setStateCallback([this](ConnectionState state) { this->onConnectionStateChanged(state); });

    // Register callbacks for named data channels (WebRTC bulk transfer channels).
    // These channels carry the same Cap'n Proto protocol messages as the default channel,
    // just isolated for bandwidth management. Route them to the same message handler.
    auto channelHandler = [this](std::vector<uint8_t> data) {
        onMessageReceived(std::move(data));
    };
    _connection->setChannelMessageCallback(NetworkConnection::CHANNEL_ASSET_DOWNLOAD, channelHandler);
    _connection->setChannelMessageCallback(NetworkConnection::CHANNEL_ASSET_UPLOAD, channelHandler);

    startMessageWorker();
}

bool NetworkSession::isConnected() const {
    return _connection && _connection->isConnected();
}

ConnectionState NetworkSession::getState() const {
    return _state;
}

bool NetworkSession::supportsMultipleChannels() const {
    return _connection && _connection->supportsMultipleChannels();
}

Result<void> NetworkSession::openChannel(const std::string& channel) {
    if (!_connection) {
        return Result<void>::err(NetworkError::ConnectionClosed, "No connection");
    }
    return _connection->openChannel(channel);
}

Result<void> NetworkSession::performHandshake(const std::string& clientType, const std::string& clientId,
                                              const std::vector<uint8_t>& launchId,
                                              const std::vector<uint8_t>& instanceToken, const std::string& manifest,
                                              const std::vector<uint8_t>& contractExchange) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (_onlyPairedPortal.load()) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Only incoming paired Portal handshakes are allowed");
    }

    const bool contract = !contractExchange.empty();
    if (_portalPairingRequired.load() && clientType == "portal" && !contract) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Portal pairing is required");
    }
    std::array<uint8_t, 32> channelBinding{};

    if (contract) {
        if (contractExchange.size() > MAX_CONTRACT_EXCHANGE_SIZE ||
            !validContractText(clientType, MAX_CONTRACT_IDENTIFIER_SIZE) ||
            !validContractText(clientId, MAX_CONTRACT_IDENTIFIER_SIZE) ||
            !validContractText(manifest, MAX_CONTRACT_MANIFEST_SIZE) ||
            !validContractText(_coreDescriptorDigest, MAX_CONTRACT_IDENTIFIER_SIZE) || launchId.size() != 16 ||
            (!instanceToken.empty() && instanceToken.size() != kInstanceTokenSize)) {
            return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract handshake offer envelope");
        }

        auto binding = _connection->contractChannelBinding(true);
        if (binding.failed()) {
            return Result<void>::err(binding.error, binding.errorMessage);
        }

        channelBinding = binding.value;
    }

    {
        std::lock_guard<std::mutex> lock(_mutex);

        if (_shuttingDown.load()) {
            return Result<void>::err(NetworkError::ConnectionClosed, "Session is shutting down");
        }

        if (_contractHandshakePhase.load() != ContractHandshakePhase::Idle ||
            (contract && (_handshakeRequested || _legacyHandshakeReceived || _handshakeComplete))) {
            return Result<void>::err(NetworkError::HandshakeFailed, "A handshake has already started on this session");
        }

        if (contract) {
            if (!_handshakeExchangeHandler) {
                return Result<void>::err(NetworkError::HandshakeFailed, "No contract handshake exchange handler installed");
            }

            _contractContext = {false, clientType, clientId, launchId, instanceToken, manifest,
                                _coreDescriptorDigest, channelBinding};
            _contractPresentedToken = instanceToken;
            _handshakeRequested = true;
            _contractHandshakePhase.store(ContractHandshakePhase::ClientSending);
        } else {
            _clientType = clientType;
            _clientId = clientId;
            _launchId = launchId;
            _instanceToken = instanceToken;
            _manifest = manifest;
            _handshakeRequested = true;
        }
    }

    if (!contract) {
        return sendHandshakeRequest(clientType, clientId, launchId, instanceToken, manifest, contractExchange);
    }

    auto nextPhase = ContractHandshakePhase::Failed;
    KJ_DEFER({
        _contractHandshakePhase.store(nextPhase);
        _contractHandshakePhase.notify_all();
    });

    auto sent = sendHandshakeRequest(clientType, clientId, launchId, instanceToken, manifest, contractExchange);
    if (sent.success()) {
        nextPhase = ContractHandshakePhase::ClientChallenge;
    } else {
        _contractContext = {};
        _contractPresentedToken = std::vector<uint8_t>{};
    }

    return sent;
}

Result<void> NetworkSession::sendHandshakeRequest(const std::string& clientType, const std::string& clientId,
                                                  const std::vector<uint8_t>& launchId,
                                                  const std::vector<uint8_t>& instanceToken, const std::string& manifest,
                                                  const std::vector<uint8_t>& contractExchange) {
    try {
        std::shared_ptr<const SessionProtocolCodec> codec;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            codec = _sessionProtocolCodec;
        }

        if (!contractExchange.empty() && !codec) {
            return Result<void>::err(NetworkError::HandshakeFailed, "Contract handshake requires the session protocol");
        }

        const bool contractCodec = codec && !contractExchange.empty();
        const auto writeHandshake = [&](Protocol::Handshake::Builder handshake) {
            handshake.setProtocolVersion(SESSION_PROTOCOL_VERSION);
            handshake.setClientType(clientType);
            handshake.setClientId(clientId);
            handshake.setInstanceToken(kj::arrayPtr(instanceToken.data(), instanceToken.size()));
            handshake.setManifest(manifest);
            handshake.setLaunchId(kj::arrayPtr(launchId.data(), launchId.size()));
            if (!contractExchange.empty()) {
                handshake.setProtocolVersion(CONTRACT_PROTOCOL_VERSION);
                handshake.setContractExchange(kj::arrayPtr(contractExchange.data(), contractExchange.size()));
            }
            if (contractCodec || !_coreDescriptorDigest.empty()) {
                handshake.setCoreDescriptorDigest(_coreDescriptorDigest);
            }
            handshake.setSupportsSchemaMetadata(true);
            handshake.setSupportsSchemaAck(true);
            handshake.setSupportsSchemaAdvert(true);
        };

        if (contractCodec) {
            auto encoded = codec->encode(SessionProtocolKind::Hello, [&](capnp::AnyStruct::Builder body) {
                writeHandshake(body.as<Protocol::Handshake>());
            });
            if (encoded.failed()) {
                return Result<void>::err(encoded.error, encoded.errorMessage);
            }
            return _connection->send(encoded.value);
        }

        capnp::MallocMessageBuilder builder;
        auto msg = Protocol::PlatformMessage::init(builder);
        writeHandshake(msg.initHandshake());

        auto ser = serialize(builder);
        if (ser.failed()) {
            return Result<void>::err(ser.error, ser.errorMessage);
        }

        return _connection->send(ser.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::checkOrdinarySend() const {
    const auto phase = _contractHandshakePhase.load();
    if ((phase != ContractHandshakePhase::Idle && phase != ContractHandshakePhase::PairedPortal) ||
        (_portalPairingRequired.load() && !_handshakeComplete.load())) {
        return Result<void>::err(NetworkError::HandshakeFailed, "This operation requires an ordinary client session");
    }

    return Result<void>::ok();
}

Result<void> NetworkSession::sendLegacyMessage(const std::vector<uint8_t>& data, LegacyDelivery delivery) const {
    auto allowed = checkOrdinarySend();
    if (allowed.failed()) {
        return allowed;
    }

    switch (delivery) {
        case LegacyDelivery::Unreliable:
            return _connection->sendUnreliable(data);
        case LegacyDelivery::AssetUpload:
            return _connection->sendOnChannel(NetworkConnection::CHANNEL_ASSET_UPLOAD, data);
        case LegacyDelivery::AssetDownload:
            return _connection->sendOnChannel(NetworkConnection::CHANNEL_ASSET_DOWNLOAD, data);
        case LegacyDelivery::Reliable:
            return _connection->send(data);
    }

    return Result<void>::err(NetworkError::InvalidParameter, "Unknown legacy message delivery mode");
}

Result<void> NetworkSession::sendEntityCreated(uint64_t entityId, const std::string& appId, const std::string& typeName,
                                               uint64_t parentId, const std::vector<ComponentGroupData>& components,
                                               uint64_t targetSceneId, const std::string& entityName,
                                               const std::string& entityUuid) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto ec = message.initEntityCreated();
        ec.setEntityId(entityId);
        ec.setAppId(appId);
        ec.setTypeName(typeName);
        ec.setParentId(parentId);
        ec.setTargetSceneId(targetSceneId);
        ec.setEntityName(entityName);
        ec.setEntityUuid(entityUuid);

        // Build component groups
        bool sentCommandTarget = false;
        auto componentList = ec.initComponents(components.size());
        for (size_t i = 0; i < components.size(); ++i) {
            const auto& comp = components[i];
            auto cg = componentList[i];

            // Set component type hash
            auto th = cg.initTypeHash();
            th.setHigh(comp.typeHash.high);
            th.setLow(comp.typeHash.low);

            // Set component name
            cg.setComponentName(comp.componentName);

            if (comp.assetShare) {
                const auto& share = *comp.assetShare;
                if (!share.publicationGeneration ||
                    !validPortalAssetShare(share.operationId, share.origin, share.appId, share.schemaDigest,
                                          share.resource, share.audience, share.field.size())) {
                    return Result<void>::err(NetworkError::InvalidParameter, "Invalid component asset share");
                }

                auto wire = cg.initAssetShare();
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
            }

            if (comp.commandTarget) {
                const auto& target = *comp.commandTarget;
                if (sentCommandTarget || _contractHandshakePhase.load() != ContractHandshakePhase::PairedPortal ||
                    !_pairedPortalServerSide.load() || target.nativeId != entityId || !validVisitCommandTarget(target)) {
                    return Result<void>::err(NetworkError::InvalidParameter, "Invalid visitor command target");
                }

                auto wire = cg.initCommandTarget();
                wire.setOrigin(target.origin);
                wire.setAppId(target.appId);
                wire.setSchemaDigest(target.schemaDigest);
                wire.setResource(target.resource);
                wire.setAudience(target.audience);
                wire.setStateOperationId(target.stateOperationId);
                wire.setNativeId(target.nativeId);
                wire.setPublicationGeneration(target.publicationGeneration);
                wire.setEntityUuid(kj::arrayPtr(target.entityUuid.data(), target.entityUuid.size()));
                writeVisitCommands(wire, target.commands);
                sentCommandTarget = true;
            }

            // Build properties within this component
            auto propList = cg.initProperties(comp.properties.size());
            for (size_t j = 0; j < comp.properties.size(); ++j) {
                const auto& pm = comp.properties[j];
                auto pr = propList[j];
                auto ph = pr.initPropertyHash();
                ph.setHigh(pm.hash.high);
                ph.setLow(pm.hash.low);
                pr.setEntityId(pm.entityId);
                auto ct = pr.initComponentType();
                ct.setHigh(pm.componentType.high);
                ct.setLow(pm.componentType.low);
                pr.setPropertyName(pm.propertyName);
                pr.setType(static_cast<Protocol::PropertyType>(toCapnpPropertyType(pm.type)));
                pr.setRegisteredAt(pm.registeredAt);
            }
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendComponentAdded(uint64_t entityId, const ComponentGroupData& component,
                                                uint64_t actionNumber, uint64_t componentRevision) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    if (component.assetShare || component.commandTarget) {
        return Result<void>::err(NetworkError::InvalidParameter, "Component asset shares require entity creation");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto ca = message.initComponentAdded();
        ca.setEntityId(entityId);
        ca.setActionNumber(actionNumber);
        ca.setComponentRevision(componentRevision);

        // Build component group
        auto cg = ca.initComponent();
        auto th = cg.initTypeHash();
        th.setHigh(component.typeHash.high);
        th.setLow(component.typeHash.low);
        cg.setComponentName(component.componentName);

        // Build properties
        auto propList = cg.initProperties(component.properties.size());
        for (size_t i = 0; i < component.properties.size(); ++i) {
            const auto& pm = component.properties[i];
            auto pr = propList[i];
            auto ph = pr.initPropertyHash();
            ph.setHigh(pm.hash.high);
            ph.setLow(pm.hash.low);
            pr.setEntityId(pm.entityId);
            auto ct = pr.initComponentType();
            ct.setHigh(pm.componentType.high);
            ct.setLow(pm.componentType.low);
            pr.setPropertyName(pm.propertyName);
            pr.setType(static_cast<Protocol::PropertyType>(toCapnpPropertyType(pm.type)));
            pr.setRegisteredAt(pm.registeredAt);
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendComponentRemoved(uint64_t entityId, ComponentTypeHash typeHash, uint64_t actionNumber, uint64_t componentRevision) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto cr = message.initComponentRemoved();
        cr.setEntityId(entityId);
        cr.setActionNumber(actionNumber);
        cr.setComponentRevision(componentRevision);

        auto th = cr.initTypeHash();
        th.setHigh(typeHash.high);
        th.setLow(typeHash.low);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendCreateNodeResponse(uint32_t requestId, uint64_t nodeId, bool success,
                                                    const std::string& errorMessage, const std::string& entityUuid) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initCreateNodeResponse();
        response.setRequestId(requestId);
        response.setNodeId(nodeId);
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);
        response.setEntityUuid(entityUuid);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendEntityDestroyed(uint64_t entityId, uint64_t actionNumber) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto entityDestroyed = message.initEntityDestroyed();
        entityDestroyed.setEntityId(entityId);
        entityDestroyed.setActionNumber(actionNumber);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        // EntityDestroyed goes on reliable channel
        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendPropertyUpdate(PropertyHash hash, PropertyType type, const PropertyValue& value,
                                                uint64_t revision, uint64_t actionNumber, bool preview) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    auto allowed = checkOrdinarySend();
    if (allowed.failed()) {
        return allowed;
    }

    auto validateResult = _propertyRegistry->validatePropertyValue(hash, value);
    if (validateResult.failed()) {
        return validateResult;
    }

    if (type != getPropertyType(value)) {
        return Result<void>::err(NetworkError::TypeMismatch, "Declared property type does not match the value");
    }

    // Check if batching is enabled
    if (_batchingEnabled.load(std::memory_order_relaxed)) {
        // Accumulate for batching
        std::lock_guard<std::mutex> lock(_pendingUpdatesMutex);

        // Check if this property already has a pending update (deduplication)
        auto it = _pendingPropertyUpdates.find(hash);
        if (it != _pendingPropertyUpdates.end()) {
            // A pending action is replaced only by a newer action; a later set or preview would erase it.
            if (it->second.actionNumber > 0 && actionNumber == 0) {
                std::string droppedKind = "set";
                if (preview) {
                    droppedKind = "preview";
                }

                ENTROPY_LOG_DEBUG(std::format("NetworkSession: dropped a batched {} on a property with pending action {}",
                                              droppedKind, it->second.actionNumber));
            } else {
                it->second.value = value;
                it->second.timestamp = std::chrono::steady_clock::now();
                it->second.revision = revision;
                it->second.actionNumber = actionNumber;
                it->second.preview = preview;
            }

            std::lock_guard<std::mutex> statsLock(_batchStatsMutex);
            _batchStats.updatesDeduped++;
        } else {
            // New update
            _pendingPropertyUpdates[hash] = PendingPropertyUpdate{
                type, value, std::chrono::steady_clock::now(), revision, actionNumber, preview};
        }

        return Result<void>::ok();
    }

    // Batching disabled - send immediately (original behavior)
    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto batch = message.initPropertyUpdateBatch();

        batch.setTimestamp(getCurrentTimestampMicros());
        batch.setSequence(_nextSendSequence.fetch_add(1, std::memory_order_relaxed));

        auto updates = batch.initUpdates(1);
        writePropertyUpdate(updates[0], {hash, type, value, revision}, actionNumber, preview);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value, LegacyDelivery::Unreliable);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendPropertyUpdateBatch(const std::vector<uint8_t>& batchData) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    // PropertyUpdateBatch goes on unreliable channel
    return sendLegacyMessage(batchData, LegacyDelivery::Unreliable);
}

Result<void> NetworkSession::sendPropertyUpdateBatch(std::span<const PropertyUpdateView> updates,
                                                     const PropertyRegistry* presentationRegistry) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    auto allowed = checkOrdinarySend();
    if (allowed.failed()) {
        return allowed;
    }

    Result<void> firstError = Result<void>::ok();
    size_t failedUpdates = 0;
    size_t submittedFrames = 0;
    const auto recordFailure = [&](Result<void> result, size_t count) {
        failedUpdates += count;
        if (firstError.success()) {
            firstError = std::move(result);
        }
    };

    std::array<const PropertyUpdateView*, MAX_PROPERTY_BATCH_UPDATES> pending{};
    size_t pendingCount = 0;
    size_t pendingWords = PROPERTY_BATCH_HEADER_WORDS;
    const auto flush = [&] {
        if (pendingCount == 0) {
            return;
        }

        try {
            capnp::MallocMessageBuilder builder(MAX_PROPERTY_BATCH_WORDS);
            auto batch = Protocol::PlatformMessage::init(builder).initPropertyUpdateBatch();
            batch.setTimestamp(getCurrentTimestampMicros());
            auto entries = batch.initUpdates(static_cast<unsigned int>(pendingCount));

            for (size_t index = 0; index < pendingCount; ++index) {
                writePropertyUpdate(entries[static_cast<unsigned int>(index)], *pending[index], 0, false);
            }

            if (pendingCount > 1 && capnp::computeSerializedSizeInWords(builder) > MAX_PROPERTY_BATCH_WORDS) {
                recordFailure(Result<void>::err(NetworkError::SerializationFailed, "Property batch exceeds size limit"),
                              pendingCount);
            } else {
                batch.setSequence(_nextSendSequence.fetch_add(1, std::memory_order_relaxed));
                auto serialized = serialize(builder);
                if (serialized.failed()) {
                    recordFailure(Result<void>::err(serialized.error, std::move(serialized.errorMessage)), pendingCount);
                } else {
                    auto result = Result<void>::ok();
                    if (presentationRegistry) {
                        result = sendLegacyMessage(serialized.value, LegacyDelivery::Reliable);
                    } else {
                        result = sendPropertyUpdateBatch(serialized.value);
                    }
                    if (result.failed()) {
                        recordFailure(std::move(result), pendingCount);
                    } else {
                        ++submittedFrames;
                    }
                }
            }
        } catch (const std::exception& error) {
            recordFailure(Result<void>::err(NetworkError::SerializationFailed, error.what()), pendingCount);
        }

        pendingCount = 0;
        pendingWords = PROPERTY_BATCH_HEADER_WORDS;
    };

    for (const auto& update : updates) {
        const auto* registry = _propertyRegistry;
        if (presentationRegistry) {
            registry = presentationRegistry;
        }
        auto validation = registry->validatePropertyValue(update.hash, update.value);
        if (validation.failed()) {
            recordFailure(std::move(validation), 1);
            continue;
        }

        if (update.type != getPropertyType(update.value)) {
            recordFailure(Result<void>::err(NetworkError::TypeMismatch,
                                            "Declared property type does not match the value"), 1);
            continue;
        }

        const auto updateWords = propertyUpdateWords(update.value);
        if (!updateWords) {
            recordFailure(Result<void>::err(NetworkError::SerializationFailed,
                                            std::format("{} has no property update wire representation",
                                                        propertyTypeToString(update.type))), 1);
            continue;
        }

        if (pendingCount == pending.size() || pendingWords + *updateWords > MAX_PROPERTY_BATCH_WORDS) {
            flush();
        }

        pending[pendingCount++] = &update;
        pendingWords += *updateWords;

        if (pendingWords > MAX_PROPERTY_BATCH_WORDS) {
            flush();
        }
    }

    flush();

    if (firstError.failed()) {
        firstError.errorMessage = std::format("{} ({} property updates failed, {} frames submitted)",
                                             firstError.errorMessage, failedUpdates, submittedFrames);
    }

    return firstError;
}

Result<void> NetworkSession::sendSceneSnapshot(const std::vector<uint8_t>& snapshotData) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    // SceneSnapshot goes on reliable channel
    return sendLegacyMessage(snapshotData);
}

Result<void> NetworkSession::sendRegisterSchema(const ComponentSchema& schema) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initRegisterSchemaRequest();

        // Serialize the schema using ComponentSchemaSerializer
        auto schemaBuilder = request.initSchema();
        serializeComponentSchema(schema, schemaBuilder);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        // Schema messages go on reliable channel
        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendQueryPublicSchemas() {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        message.initQueryPublicSchemasRequest();

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendPublishSchema(ComponentTypeHash typeHash) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initPublishSchemaRequest();

        auto hashBuilder = request.initTypeHash();
        hashBuilder.setHigh(typeHash.high);
        hashBuilder.setLow(typeHash.low);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendUnpublishSchema(ComponentTypeHash typeHash) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initUnpublishSchemaRequest();

        auto hashBuilder = request.initTypeHash();
        hashBuilder.setHigh(typeHash.high);
        hashBuilder.setLow(typeHash.low);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSchemaNack(ComponentTypeHash typeHash, const std::string& reason) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    auto allowed = checkOrdinarySend();
    if (allowed.failed()) {
        return allowed;
    }

    // Check global policy - if disabled, don't send NACK but still count it
    auto& policy = SchemaNackPolicy::instance();
    if (!policy.isEnabled()) {
        // Policy disabled - metrics counted, but no NACK sent
        return Result<void>::ok();
    }

    // Check if we should send NACK (rate limiting)
    if (!_nackTracker.shouldSendNack(typeHash)) {
        // Rate limited - silently skip
        return Result<void>::ok();
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto nack = message.initSchemaNack();

        auto hashBuilder = nack.initTypeHash();
        hashBuilder.setHigh(typeHash.high);
        hashBuilder.setLow(typeHash.low);
        nack.setReason(reason);
        nack.setTimestamp(getCurrentTimestampMicros());

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        auto result = sendLegacyMessage(serialized.value);
        if (result.success()) {
            // Record that we sent the NACK
            _nackTracker.recordNackSent(typeHash);
        }

        return result;

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSchemaAdvertisement(ComponentTypeHash typeHash, const std::string& appId,
                                                     const std::string& componentName, uint32_t schemaVersion) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto advert = message.initSchemaAdvertisement();

        auto hashBuilder = advert.initTypeHash();
        hashBuilder.setHigh(typeHash.high);
        hashBuilder.setLow(typeHash.low);
        advert.setAppId(appId);
        advert.setComponentName(componentName);
        advert.setSchemaVersion(schemaVersion);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::ContractStateAccumulator::stage(ContractStateSnapshot snapshot) {
    const auto payloadSize = snapshot.payload.size();
    if (!validContractStateValue(snapshot.resource, snapshot.audience, payloadSize, snapshot.removed)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract state snapshot route or payload size");
    }

    const auto previous = std::ranges::find_if(_pending, [&snapshot](const auto& candidate) {
        return candidate->operationId == snapshot.operationId && candidate->resource == snapshot.resource &&
               candidate->audience == snapshot.audience;
    });
    size_t retainedBytes = _payloadBytes;

    if (previous != _pending.end()) {
        retainedBytes -= (*previous)->payload.size();
    } else if (_pending.size() >= MAX_STAGED_CONTRACT_STATES) {
        return Result<void>::err(NetworkError::ResourceLimitExceeded, "Too many pending contract state snapshots");
    }

    if (retainedBytes > MAX_STAGED_CONTRACT_PAYLOAD_BYTES - payloadSize) {
        return Result<void>::err(NetworkError::ResourceLimitExceeded, "Pending contract state payloads exceed byte limit");
    }

    auto latest = std::make_shared<const ContractStateSnapshot>(std::move(snapshot));
    if (previous == _pending.end()) {
        _pending.push_back(std::move(latest));
    } else {
        *previous = std::move(latest);
    }

    _payloadBytes = retainedBytes + payloadSize;
    return Result<void>::ok();
}

bool NetworkSession::ContractStateAccumulator::empty() const {
    return _pending.empty();
}

bool NetworkSession::ContractStateAccumulator::contains(uint64_t operationId, std::string_view resource,
                                                        std::string_view audience) const {
    return std::ranges::any_of(_pending, [&](const auto& snapshot) {
        return snapshot->operationId == operationId && snapshot->resource == resource &&
               snapshot->audience == audience;
    });
}

NetworkSession::ContractStateAccumulator::SnapshotPtr NetworkSession::ContractStateAccumulator::takeNext() {
    if (_pending.empty()) {
        return {};
    }

    auto snapshot = std::move(_pending.front());
    _pending.pop_front();
    _payloadBytes -= snapshot->payload.size();
    return snapshot;
}

const std::deque<NetworkSession::ContractStateAccumulator::SnapshotPtr>&
NetworkSession::ContractStateAccumulator::pending() const {
    return _pending;
}

void NetworkSession::ContractStateAccumulator::erase(const SnapshotPtr& snapshot) {
    const auto found = std::ranges::find(_pending, snapshot);
    if (found != _pending.end()) {
        _payloadBytes -= (*found)->payload.size();
        _pending.erase(found);
    }
}

void NetworkSession::ContractStateAccumulator::clear() {
    _pending.clear();
    _payloadBytes = 0;
}

Result<void> NetworkSession::sendContractStateSnapshot(const ContractStateSnapshot& snapshot) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) ||
        !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete.load() || _contractHandshakePhase.load() != ContractHandshakePhase::Complete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "State snapshots require an admitted contract session");
    }

    if (!validContractStateValue(snapshot.resource, snapshot.audience, snapshot.payload.size(), snapshot.removed)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract state snapshot route or payload size");
    }

    std::shared_ptr<const SessionProtocolCodec> codec;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        codec = _sessionProtocolCodec;
    }
    if (!codec) {
        return Result<void>::err(NetworkError::SerializationFailed, "State snapshots require a session codec");
    }
    SessionStateView state{};
    state.operationId = snapshot.operationId;
    state.resource = snapshot.resource;
    state.audience = snapshot.audience;
    state.payload = {snapshot.payload.data(), snapshot.payload.size()};
    state.removed = snapshot.removed;
    const auto encoded = codec->encodeState(SessionProtocolKind::StateSnapshot, state);
    if (encoded.failed()) {
        return Result<void>::err(encoded.error, encoded.errorMessage);
    }
    return _connection->send(encoded.value);
}

Result<void> NetworkSession::sendContractStateStream(const ContractStateStreamFrame& frame) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) || !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete.load() || _contractHandshakePhase.load() != ContractHandshakePhase::Complete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "State streams require an admitted contract session");
    }

    if (!frame.state.operationId || !validContractStateStream(frame.kind, frame.generation, frame.revision, frame.requestId,
                                  frame.state.resource, frame.state.audience, frame.state.payload.size())) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract state stream frame");
    }

    if (frame.relay && !validContractRelayBinding(frame.kind, frame.requestId,
                                                 {frame.relay->origin, frame.relay->broadcaster, frame.relay->destination},
                                                 frame.relay->challenge, frame.relay->signature.size(),
                                                 frame.relay->expiresAtUnixMs, frame.relay->fields.size())) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract state relay binding");
    }

    if (frame.relay && !validContractRelayFields(frame.relay->fields)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract state relay fields");
    }

    if (!frame.relay) {
        std::shared_ptr<const SessionProtocolCodec> codec;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            codec = _sessionProtocolCodec;
        }
        if (!codec) {
            return Result<void>::err(NetworkError::SerializationFailed, "State streams require a session codec");
        }
        SessionStateView state{};
        state.operationId = frame.state.operationId;
        state.resource = frame.state.resource;
        state.audience = frame.state.audience;
        state.payload = {frame.state.payload.data(), frame.state.payload.size()};
        state.kind = static_cast<uint16_t>(frame.kind);
        state.generation = frame.generation;
        state.revision = frame.revision;
        state.requestId = frame.requestId;
        const auto encoded = codec->encodeState(SessionProtocolKind::StateStream, state);
        if (encoded.failed()) {
            return Result<void>::err(encoded.error, encoded.errorMessage);
        }
        return _connection->send(encoded.value);
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto wire = message.initContractRelayStream();

        wire.setOperationId(frame.state.operationId);
        wire.setResource(frame.state.resource);
        wire.setAudience(frame.state.audience);
        wire.setPayload(kj::arrayPtr(frame.state.payload.data(), frame.state.payload.size()));
        wire.setKind(static_cast<uint16_t>(frame.kind));
        wire.setGeneration(frame.generation);
        wire.setRevision(frame.revision);
        wire.setRequestId(frame.requestId);
        if (frame.relay) {
            auto binding = wire.initRelay();
            binding.setOrigin(frame.relay->origin);
            binding.setBroadcaster(frame.relay->broadcaster);
            binding.setDestination(frame.relay->destination);
            binding.setChallenge(kj::arrayPtr(frame.relay->challenge.data(), frame.relay->challenge.size()));
            binding.setSignature(kj::arrayPtr(frame.relay->signature.data(), frame.relay->signature.size()));
            binding.setExpiresAtUnixMs(frame.relay->expiresAtUnixMs);
            if (!frame.relay->fields.empty()) {
                auto fields = binding.initFields(static_cast<unsigned int>(frame.relay->fields.size()));
                for (unsigned int fieldIndex = 0; fieldIndex < fields.size(); ++fieldIndex) {
                    const auto& path = frame.relay->fields[fieldIndex];
                    auto wirePath = fields.init(fieldIndex, static_cast<unsigned int>(path.size()));
                    for (unsigned int ordinalIndex = 0; ordinalIndex < wirePath.size(); ++ordinalIndex) {
                        wirePath.set(ordinalIndex, path[ordinalIndex]);
                    }
                }
            }
        }

        const auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return _connection->send(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

uint64_t NetworkSession::ContractCommandFrame::defaultExpiryUnixMs() {
    const auto expiresAt = std::chrono::system_clock::now() + std::chrono::minutes(5);
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(expiresAt.time_since_epoch()).count());
}

bool NetworkSession::isActivationPermission(std::string_view appId, std::string_view permission) {
    return !appId.empty() && permission.starts_with(appId) && permission.substr(appId.size()) == ".input.activate";
}

bool NetworkSession::isMovementPermission(std::string_view appId, std::string_view permission) {
    return !appId.empty() && permission.starts_with(appId) && permission.substr(appId.size()) == ".input.movement";
}

bool NetworkSession::isControllerPermission(std::string_view appId, std::string_view permission) {
    return !appId.empty() && permission.starts_with(appId) && permission.substr(appId.size()) == ".input.controller";
}

bool NetworkSession::isGazePermission(std::string_view appId, std::string_view permission) {
    return !appId.empty() && permission.starts_with(appId) && permission.substr(appId.size()) == ".input.gaze";
}

bool NetworkSession::allowsContractCommand(ContractCommandActor actor, ContractCommandKind kind,
                                          ContractCommandStatus status, bool sending) const {
    const auto phase = _contractHandshakePhase.load();
    const bool fromServer = _pairedPortalServerSide.load() == sending;
    if (status == ContractCommandStatus::InputPermissionRequired) {
        return actor == ContractCommandActor::Visitor && kind == ContractCommandKind::Reply &&
               phase == ContractHandshakePhase::PairedPortal && fromServer;
    }

    if (actor == ContractCommandActor::App) {
        return phase == ContractHandshakePhase::Complete;
    }

    if (actor != ContractCommandActor::Visitor) {
        return false;
    }

    if (phase == ContractHandshakePhase::PairedPortal) {
        using Kind = ContractCommandKind;
        return ((kind == Kind::Call || kind == Kind::GrantInput || kind == Kind::RevokeInput) && !fromServer) ||
               (kind == Kind::Reply && fromServer);
    }

    if (phase == ContractHandshakePhase::CanvasVisit) {
        return (kind == ContractCommandKind::Invoke && !fromServer) || (kind == ContractCommandKind::Reply && fromServer);
    }

    return phase == ContractHandshakePhase::Complete &&
           ((kind == ContractCommandKind::Invoke && fromServer) || (kind == ContractCommandKind::Reply && !fromServer));
}

Result<void> NetworkSession::sendContractCommand(const ContractCommandFrame& frame) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) || !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete.load() || !allowsContractCommand(frame.actor, frame.kind, frame.status, true)) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Command direction requires a matching admitted session");
    }

    std::span<const uint8_t> uuid = frame.entityUuid;
    const auto zero = [](uint8_t value) {
        return value == 0;
    };
    if (frame.actor == ContractCommandActor::App && std::ranges::all_of(uuid, zero)) {
        uuid = {};
    }

    if (!validContractCommand(frame.kind, frame.status, frame.requestId, frame.operationId, frame.expiresAtUnixMs,
                              frame.payload.size(),
                              {frame.targetCanvas, frame.targetApp, frame.resource, frame.audience}, frame.schemaDigest,
                              {frame.originCanvas, frame.callerApp, frame.callerPrincipal}, frame.callerInstance,
                              frame.callerDigest, frame.callerSignature.size(), frame.callerPublisher, frame.retryAfterMs,
                              frame.actor, frame.stateOperationId, frame.nativeId, frame.publicationGeneration, uuid,
                              frame.input, frame.inputGrantId, frame.inputKind)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract command frame");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto wire = Protocol::PlatformMessage::init(builder).initContractCommand();
        wire.setActor(static_cast<uint16_t>(frame.actor));
        wire.setStateOperationId(frame.stateOperationId);
        wire.setNativeId(frame.nativeId);
        wire.setPublicationGeneration(frame.publicationGeneration);
        if (!uuid.empty()) {
            wire.setEntityUuid(kj::arrayPtr(uuid.data(), uuid.size()));
        }

        if (frame.input) {
            auto input = wire.initInput();
            if (const auto& position = frame.input->position) {
                auto point = input.initPosition();
                point.setX(position->x);
                point.setY(position->y);
                point.setZ(position->z);
            }
            input.setMethod(static_cast<uint16_t>(frame.input->method));
            input.setPhase(static_cast<uint16_t>(frame.input->phase));
            if (const auto button = frame.input->changedButton) {
                input.setChangedButton(static_cast<uint16_t>(*button));
            }
            if (const auto buttons = frame.input->buttons) {
                input.setButtonsKnown(true);
                input.setButtons(*buttons);
            }
            if (const auto modifiers = frame.input->modifiers) {
                input.setModifiersKnown(true);
                input.setModifiers(*modifiers);
            }

            if (const auto trigger = frame.input->rightTrigger) {
                input.initRightTrigger().setValue(*trigger);
            }
        }
        wire.setInputGrantId(frame.inputGrantId);
        wire.setInputKind(static_cast<uint16_t>(frame.inputKind));
        wire.setKind(static_cast<uint16_t>(frame.kind));
        wire.setStatus(static_cast<uint16_t>(frame.status));
        wire.setRequestId(frame.requestId);
        wire.setOperationId(frame.operationId);
        wire.setTargetCanvas(frame.targetCanvas);
        wire.setTargetApp(frame.targetApp);
        wire.setSchemaDigest(frame.schemaDigest);
        wire.setResource(frame.resource);
        wire.setAudience(frame.audience);
        wire.setOriginCanvas(frame.originCanvas);
        wire.setCallerApp(frame.callerApp);
        wire.setCallerPrincipal(frame.callerPrincipal);
        wire.setCallerInstance(frame.callerInstance);
        wire.setPayload(kj::arrayPtr(frame.payload.data(), frame.payload.size()));
        wire.setCallerDigest(frame.callerDigest);
        wire.setCallerSignature(kj::arrayPtr(frame.callerSignature.data(), frame.callerSignature.size()));
        wire.setCallerPublisher(frame.callerPublisher);
        wire.setRetryAfterMs(frame.retryAfterMs);
        wire.setExpiresAtUnixMs(frame.expiresAtUnixMs);
        const auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return _connection->send(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendContractAssetRequest(const ContractAssetRequest& request) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) || !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete.load() || _contractHandshakePhase.load() != ContractHandshakePhase::Complete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Asset requests require an admitted contract session");
    }
    if (!request.requestId || request.field.empty() || request.field.size() > MAX_CONTRACT_ASSET_FIELD_DEPTH ||
        !validContractStateSnapshot(request.resource, request.audience, sizeof(capnp::word))) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract asset request");
    }
    try {
        capnp::MallocMessageBuilder builder;
        auto frame = Protocol::PlatformMessage::init(builder).initContractAssetRequest();
        frame.setRequestId(request.requestId);
        frame.setOperationId(request.operationId);
        frame.setResource(request.resource);
        frame.setAudience(request.audience);
        auto field = frame.initField(request.field.size());
        for (size_t index = 0; index < request.field.size(); ++index) {
            field.set(index, request.field[index]);
        }
        frame.setAssetId(kj::arrayPtr(request.assetId.data(), request.assetId.size()));
        frame.setOffset(request.offset);
        const auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return _connection->send(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendContractAssetResponse(const ContractAssetResponse& response) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) || !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete.load() || _contractHandshakePhase.load() != ContractHandshakePhase::Complete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Asset responses require an admitted contract session");
    }
    if (!validContractAssetRangeResponse(response.requestId, response.found, response.totalSize, response.data.size())) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid contract asset response");
    }
    try {
        capnp::MallocMessageBuilder builder;
        auto frame = Protocol::PlatformMessage::init(builder).initContractAssetResponse();
        frame.setRequestId(response.requestId);
        frame.setFound(response.found);
        frame.setTotalSize(response.totalSize);
        frame.setData(kj::arrayPtr(response.data.data(), response.data.size()));
        const auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return _connection->send(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendPortalAssetRangeRequest(const PortalAssetRangeRequest& request) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) ||
        !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    const auto phase = _contractHandshakePhase.load();
    const bool visiting = phase == ContractHandshakePhase::CanvasVisit;
    const bool visitDirection = visiting && !_pairedPortalServerSide.load();
    if (!_handshakeComplete.load() ||
        (!visitDirection && phase != ContractHandshakePhase::Idle && phase != ContractHandshakePhase::PairedPortal)) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Asset requests require an ordinary session or an admitted visit from Home");
    }

    const auto& share = request.share;
    if (!validPortalAssetRangeRequest(request.requestId, share.operationId, share.origin, share.appId, share.schemaDigest,
                                      share.resource, share.audience, share.field.size(), request.assetId, request.byId,
                                      share.publicationGeneration, visiting)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid Portal asset range request");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto frame = Protocol::PlatformMessage::init(builder).initPortalAssetRangeRequest();
        frame.setRequestId(request.requestId);

        if (!request.byId) {
            frame.setOrigin(share.origin);
            frame.setAppId(share.appId);
            frame.setSchemaDigest(share.schemaDigest);
            frame.setResource(share.resource);
            frame.setAudience(share.audience);
            frame.setOperationId(share.operationId);
            frame.setPublicationGeneration(share.publicationGeneration);
            auto field = frame.initField(share.field.size());

            for (size_t index = 0; index < share.field.size(); ++index) {
                field.set(index, share.field[index]);
            }
        }

        frame.setAssetId(kj::arrayPtr(request.assetId.data(), request.assetId.size()));
        frame.setOffset(request.offset);
        frame.setById(request.byId);
        const auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        if (visiting) {
            return _connection->send(serialized.value);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendPortalAssetRangeResponse(const ContractAssetResponse& response) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) ||
        !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    const auto phase = _contractHandshakePhase.load();
    const bool visiting = phase == ContractHandshakePhase::CanvasVisit;
    const bool visitDirection = visiting && _pairedPortalServerSide.load();
    if (!_handshakeComplete.load() ||
        (!visitDirection && phase != ContractHandshakePhase::Idle && phase != ContractHandshakePhase::PairedPortal)) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Asset responses require an ordinary session or an admitted visit from the venue");
    }

    if (!validContractAssetRangeResponse(response.requestId, response.found, response.totalSize, response.data.size())) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid Portal asset range response");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto frame = Protocol::PlatformMessage::init(builder).initPortalAssetRangeResponse();
        frame.setRequestId(response.requestId);
        frame.setFound(response.found);
        frame.setTotalSize(response.totalSize);
        frame.setData(kj::arrayPtr(response.data.data(), response.data.size()));
        const auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        if (visiting) {
            return _connection->sendOnChannel(NetworkConnection::CHANNEL_ASSET_DOWNLOAD, serialized.value);
        }

        return sendLegacyMessage(serialized.value, LegacyDelivery::AssetDownload);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

bool NetworkSession::isValidVisitVenueId(std::string_view venueId) {
    return !venueId.empty() && validVisitText(venueId, MAX_VISIT_VENUE_ID_BYTES);
}

Result<void> NetworkSession::sendVisitSceneRequest(const VisitSceneRequest& request) {
    if (!isConnected() || !_handshakeComplete.load() || _contractTransportClosed.load() ||
        _contractHandshakePhase.load() != ContractHandshakePhase::CanvasVisit || _pairedPortalServerSide.load()) {
        return Result<void>::err(NetworkError::HandshakeFailed, "A visit scene request requires an admitted home");
    }
    if (!request.requestId || !validVisitSceneScope(request.scope)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid visit scene request");
    }
    try {
        capnp::MallocMessageBuilder builder;
        auto wire = Protocol::PlatformMessage::init(builder).initVisitSceneRequest();
        wire.setAppId(request.scope.appId);
        wire.setOperationId(request.scope.operationId);
        wire.setResource(request.scope.resource);
        wire.setAudience(request.scope.audience);
        wire.setRequestId(request.requestId);
        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return _connection->send(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendVisitSceneSnapshot(const VisitSceneSnapshot& snapshot) {
    if (!isConnected() || !_handshakeComplete.load() || _contractTransportClosed.load() ||
        _contractHandshakePhase.load() != ContractHandshakePhase::CanvasVisit || !_pairedPortalServerSide.load()) {
        return Result<void>::err(NetworkError::HandshakeFailed, "A visit scene snapshot requires an admitted venue");
    }
    if (!validVisitSceneSnapshot(snapshot)) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid visit scene snapshot");
    }
    try {
        capnp::MallocMessageBuilder builder;
        auto wire = Protocol::PlatformMessage::init(builder).initVisitSceneSnapshot();
        auto request = wire.initRequest();
        request.setAppId(snapshot.scope.appId);
        request.setOperationId(snapshot.scope.operationId);
        request.setResource(snapshot.scope.resource);
        request.setAudience(snapshot.scope.audience);
        request.setRequestId(snapshot.requestId);
        wire.setRevision(snapshot.revision);
        wire.setRemoved(snapshot.removed);
        if (!snapshot.removed) {
            writeVisitCommands(wire, snapshot.commands);
            wire.setPublicationGeneration(snapshot.publicationGeneration);
            wire.setSchemaDigest(snapshot.schemaDigest);
            wire.setPermission(snapshot.permission);
            wire.setNativeId(snapshot.nativeId);
            wire.setUuid(kj::arrayPtr(snapshot.uuid.data(), snapshot.uuid.size()));
            wire.setLabel(snapshot.label);
            auto translation = wire.initTranslation(snapshot.translation.size());
            auto rotation = wire.initRotation(snapshot.rotation.size());
            auto scale = wire.initScale(snapshot.scale.size());
            for (size_t index = 0; index < snapshot.translation.size(); ++index) {
                translation.set(index, snapshot.translation[index]);
                scale.set(index, snapshot.scale[index]);
            }
            for (size_t index = 0; index < snapshot.rotation.size(); ++index) {
                rotation.set(index, snapshot.rotation[index]);
            }
            if (snapshot.mesh) {
                wire.setMesh(kj::arrayPtr(snapshot.mesh->data(), snapshot.mesh->size()));
                auto meshField = wire.initMeshField(snapshot.meshField.size());
                for (size_t index = 0; index < snapshot.meshField.size(); ++index) {
                    meshField.set(index, snapshot.meshField[index]);
                }
            }
        }
        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return _connection->send(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendVisitScenePublication(const VisitScenePublication& publication) {
    if (!isConnected() || !_handshakeComplete.load() || _contractTransportClosed.load() ||
        _contractHandshakePhase.load() != ContractHandshakePhase::Idle || _pairedPortalServerSide.load()) {
        return Result<void>::err(NetworkError::HandshakeFailed, "A visit scene publication requires an admitted app");
    }
    if (!publication.nativeId || !publication.operationId ||
        publication.meshField.size() > MAX_CONTRACT_ASSET_FIELD_DEPTH ||
        !validVisitCommands(publication.commands, true) ||
        (publication.removed && (!publication.meshField.empty() || !publication.commands.empty())) ||
        !validContractStateSnapshot(publication.resource, publication.audience, sizeof(capnp::word))) {
        return Result<void>::err(NetworkError::InvalidParameter, "Invalid visit scene publication");
    }
    try {
        capnp::MallocMessageBuilder builder;
        auto wire = Protocol::PlatformMessage::init(builder).initVisitScenePublication();
        wire.setNativeId(publication.nativeId);
        wire.setOperationId(publication.operationId);
        wire.setResource(publication.resource);
        wire.setAudience(publication.audience);
        wire.setRemoved(publication.removed);
        writeVisitCommands(wire, publication.commands);

        if (!publication.meshField.empty()) {
            auto meshField = wire.initMeshField(publication.meshField.size());
            for (size_t index = 0; index < publication.meshField.size(); ++index) {
                meshField.set(index, publication.meshField[index]);
            }
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendVisitRequest(uint64_t requestId, const std::string& venueId) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) ||
        !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete.load() || _contractHandshakePhase.load() != ContractHandshakePhase::PairedPortal ||
        _pairedPortalServerSide.load()) {
        return Result<void>::err(NetworkError::HandshakeFailed, "A visit request requires a paired Portal client");
    }

    try {
        if (requestId == 0 || !isValidVisitVenueId(venueId)) {
            return Result<void>::err(NetworkError::InvalidParameter, "Invalid visit request");
        }

        capnp::MallocMessageBuilder builder;
        auto frame = Protocol::PlatformMessage::init(builder).initPortalVisitRequest();
        frame.setRequestId(requestId);
        frame.setVenueId(venueId);
        const auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendVisitResult(uint64_t requestId, const std::string& venueId, bool accepted,
                                            const std::string& detail) {
    if (_shuttingDown.load(std::memory_order_acquire) || _contractTransportClosed.load(std::memory_order_acquire) ||
        !isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete.load() || _contractHandshakePhase.load() != ContractHandshakePhase::PairedPortal ||
        !_pairedPortalServerSide.load()) {
        return Result<void>::err(NetworkError::HandshakeFailed, "A visit result requires the paired Portal server");
    }

    try {
        if (requestId == 0 || !isValidVisitVenueId(venueId) || !validVisitText(detail, MAX_VISIT_DETAIL_BYTES)) {
            return Result<void>::err(NetworkError::InvalidParameter, "Invalid visit result");
        }

        capnp::MallocMessageBuilder builder;
        auto frame = Protocol::PlatformMessage::init(builder).initPortalVisitResult();
        frame.setRequestId(requestId);
        frame.setVenueId(venueId);
        frame.setAccepted(accepted);
        frame.setDetail(detail);
        const auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& error) {
        return Result<void>::err(NetworkError::SerializationFailed, error.what());
    }
}

Result<void> NetworkSession::sendHeartbeat() {
    return sendHeartbeat(getCurrentTimestampMicros());
}

Result<void> NetworkSession::sendHeartbeat(uint64_t timestamp) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        std::shared_ptr<const SessionProtocolCodec> codec;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            codec = _sessionProtocolCodec;
        }
        if (codec && (_contractHandshakePhase.load() == ContractHandshakePhase::Complete ||
                      _contractHandshakePhase.load() == ContractHandshakePhase::CanvasVisit)) {
            auto encoded = codec->encode(SessionProtocolKind::Heartbeat, [&](capnp::AnyStruct::Builder body) {
                body.as<Protocol::Heartbeat>().setTimestamp(timestamp);
            });
            if (encoded.failed()) {
                return Result<void>::err(encoded.error, encoded.errorMessage);
            }
            return _connection->send(encoded.value);
        }

        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto heartbeat = message.initHeartbeat();

        heartbeat.setTimestamp(timestamp);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        // Heartbeats go on reliable channel
        return _connection->send(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendHeartbeatResponse(uint64_t clientTimestamp) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        std::shared_ptr<const SessionProtocolCodec> codec;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            codec = _sessionProtocolCodec;
        }
        if (codec && (_contractHandshakePhase.load() == ContractHandshakePhase::Complete ||
                      _contractHandshakePhase.load() == ContractHandshakePhase::CanvasVisit)) {
            auto encoded = codec->encode(SessionProtocolKind::HeartbeatResponse, [&](capnp::AnyStruct::Builder body) {
                auto response = body.as<Protocol::HeartbeatResponse>();
                response.setTimestamp(clientTimestamp);
                response.setServerTime(getCurrentTimestampMicros());
            });
            if (encoded.failed()) {
                return Result<void>::err(encoded.error, encoded.errorMessage);
            }
            return _connection->send(encoded.value);
        }

        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initHeartbeatResponse();

        response.setTimestamp(clientTimestamp);
        response.setServerTime(getCurrentTimestampMicros());

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        // Heartbeat responses go on reliable channel
        return _connection->send(serialized.value);

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

// ============================================================================
// Asset Protocol Messages
// ============================================================================

Result<void> NetworkSession::sendAssetAdvertise(const std::string& appId, const std::vector<AssetEntryData>& entries,
                                                uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetAdvertiseRequest();
        request.setAppId(appId);
        request.setRequestId(requestId);

        auto entriesList = request.initEntries(entries.size());
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            auto capnpEntry = entriesList[i];
            writeAssetEntry(capnpEntry, entry);
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetAdvertiseResponse(bool success, const std::string& errorMessage,
                                                        uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetAdvertiseResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetWithdraw(const std::vector<std::array<uint8_t, 32>>& assetIds,
                                               uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetWithdrawRequest();
        request.setRequestId(requestId);
        auto list = request.initAssetIds(assetIds.size());
        for (size_t i = 0; i < assetIds.size(); ++i) {
            list.set(i, kj::arrayPtr(assetIds[i].data(), 32));
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetWithdrawResponse(bool success, uint32_t removedCount,
                                                       const std::string& errorMessage, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetWithdrawResponse();
        response.setSuccess(success);
        response.setRemovedCount(removedCount);
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetWithdrawAll(const std::string& appId, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetWithdrawAllRequest();
        request.setAppId(appId);
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetWithdrawAllResponse(bool success, uint32_t removedCount,
                                                          const std::string& errorMessage, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetWithdrawAllResponse();
        response.setSuccess(success);
        response.setRemovedCount(removedCount);
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetResolve(const std::array<uint8_t, 32>& assetId, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetResolveRequest();
        request.setAssetId(kj::arrayPtr(assetId.data(), 32));
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetResolveResponse(const AssetResolveResponseData& response) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto resp = message.initAssetResolveResponse();
        resp.setFound(response.found);
        resp.setRequestId(response.requestId);

        if (response.found) {
            auto entry = resp.initEntry();
            writeAssetEntry(entry, response.entry);
        }

        resp.setHasKey(response.hasKey);
        if (response.hasKey) {
            resp.setKey(kj::arrayPtr(response.key.data(), 32));
        }
        resp.setDeliveryMethod(response.deliveryMethod);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetResolveBatch(const std::vector<std::array<uint8_t, 32>>& assetIds,
                                                   uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetResolveBatchRequest();
        request.setRequestId(requestId);
        auto list = request.initAssetIds(assetIds.size());
        for (size_t i = 0; i < assetIds.size(); ++i) {
            list.set(i, kj::arrayPtr(assetIds[i].data(), 32));
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetResolveBatchResponse(const std::vector<AssetResolveResponseData>& responses,
                                                           uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto batchResp = message.initAssetResolveBatchResponse();
        batchResp.setRequestId(requestId);
        auto responsesList = batchResp.initResponses(responses.size());

        for (size_t i = 0; i < responses.size(); ++i) {
            const auto& r = responses[i];
            auto resp = responsesList[i];
            resp.setFound(r.found);

            if (r.found) {
                auto entry = resp.initEntry();
                writeAssetEntry(entry, r.entry);
            }

            resp.setHasKey(r.hasKey);
            if (r.hasKey) {
                resp.setKey(kj::arrayPtr(r.key.data(), 32));
            }
            resp.setDeliveryMethod(r.deliveryMethod);
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetProvideKey(const std::array<uint8_t, 32>& assetId,
                                                 const std::array<uint8_t, 32>& key, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetProvideKeyRequest();
        request.setAssetId(kj::arrayPtr(assetId.data(), 32));
        request.setKey(kj::arrayPtr(key.data(), 32));
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetProvideKeyResponse(bool success, const std::string& errorMessage,
                                                         uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetProvideKeyResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUpload(const std::string& appId, const std::vector<uint8_t>& data,
                                             uint8_t contentType, bool persistent, uint64_t requestId) {
    return sendAssetUpload(appId, data, contentType, persistent, requestId, AssetMetadataData{});
}

Result<void> NetworkSession::sendAssetUpload(const std::string& appId, const std::vector<uint8_t>& data,
                                             uint8_t contentType, bool persistent, uint64_t requestId,
                                             const AssetMetadataData& metadata) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetUploadRequest();
        request.setAppId(appId);
        request.setData(kj::arrayPtr(data.data(), data.size()));
        request.setContentType(contentType);
        request.setPersistent(persistent);
        request.setRequestId(requestId);

        auto metaBuilder = request.initMetadata();
        writeAssetMetadata(metaBuilder, metadata);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUploadResponse(bool success, const std::array<uint8_t, 32>& assetId,
                                                     const std::string& uri, const std::string& errorMessage,
                                                     uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetUploadResponse();
        response.setSuccess(success);
        response.setAssetId(kj::arrayPtr(assetId.data(), 32));
        response.setUri(uri);
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetFetch(const std::array<uint8_t, 32>& assetId, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetFetchRequest();
        request.setAssetId(kj::arrayPtr(assetId.data(), 32));
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetFetchResponse(bool found, const std::vector<uint8_t>& data,
                                                    const std::string& errorMessage, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetFetchResponse();
        response.setFound(found);
        response.setData(kj::arrayPtr(data.data(), data.size()));
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        // Route bulk asset data to dedicated download channel
        // Falls back to default channel if multi-channel not supported
        return sendLegacyMessage(serialized.value, LegacyDelivery::AssetDownload);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

// ============================================================================
// Chunked Download Send Methods
// ============================================================================

Result<void> NetworkSession::sendAssetFetchBegin(uint64_t requestId, uint64_t totalSize, uint32_t chunkCount,
                                                 uint8_t contentType) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto begin = message.initAssetFetchBegin();
        begin.setRequestId(requestId);
        begin.setTotalSize(totalSize);
        begin.setChunkCount(chunkCount);
        begin.setContentType(contentType);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value, LegacyDelivery::AssetDownload);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetFetchChunk(uint64_t requestId, uint32_t sequence,
                                                 const std::vector<uint8_t>& data) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto chunk = message.initAssetFetchChunk();
        chunk.setRequestId(requestId);
        chunk.setSequence(sequence);
        chunk.setData(kj::arrayPtr(data.data(), data.size()));

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value, LegacyDelivery::AssetDownload);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

// ============================================================================
// Chunked Upload Send Methods
// ============================================================================

Result<void> NetworkSession::sendAssetUploadBegin(const AssetUploadBeginData& data) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetUploadBeginRequest();
        request.setAppId(data.appId);
        request.setTotalSize(data.totalSize);
        request.setContentType(data.contentType);
        request.setPersistent(data.persistent);
        request.setChunkSize(data.chunkSize);
        request.setEncrypted(data.encrypted);
        request.setPlaintextHash(kj::arrayPtr(data.plaintextHash.data(), data.plaintextHash.size()));
        request.setRequestId(data.requestId);
        auto metaBuilder = request.initMetadata();
        writeAssetMetadata(metaBuilder, data.metadata);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUploadBeginResponse(const AssetUploadBeginResponseData& data) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetUploadBeginResponse();
        response.setSuccess(data.success);
        response.setUploadId(kj::arrayPtr(data.uploadId.data(), data.uploadId.size()));
        response.setChunkSize(data.chunkSize);
        response.setErrorMessage(data.errorMessage);
        response.setRequestId(data.requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUploadChunk(const AssetUploadChunkData& data) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetUploadChunkRequest();
        request.setUploadId(kj::arrayPtr(data.uploadId.data(), data.uploadId.size()));
        request.setOffset(data.offset);
        request.setData(kj::arrayPtr(data.data.data(), data.data.size()));
        request.setSequence(data.sequence);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        // Route chunk data to dedicated channel to avoid blocking control messages
        // Falls back to default channel if multi-channel not supported
        return sendLegacyMessage(serialized.value, LegacyDelivery::AssetUpload);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUploadChunkResponse(const AssetUploadChunkResponseData& data) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetUploadChunkResponse();
        response.setSuccess(data.success);
        response.setUploadId(kj::arrayPtr(data.uploadId.data(), data.uploadId.size()));
        response.setBytesReceived(data.bytesReceived);
        response.setErrorMessage(data.errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        // Route on same channel as request for consistency
        return sendLegacyMessage(serialized.value, LegacyDelivery::AssetUpload);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUploadComplete(const AssetUploadCompleteData& data) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetUploadCompleteRequest();
        request.setUploadId(kj::arrayPtr(data.uploadId.data(), data.uploadId.size()));
        request.setTotalChunks(data.totalChunks);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUploadCompleteResponse(const AssetUploadCompleteResponseData& data) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetUploadCompleteResponse();
        response.setSuccess(data.success);
        response.setAssetId(kj::arrayPtr(data.assetId.data(), data.assetId.size()));
        response.setUri(data.uri);
        response.setBytesStored(data.bytesStored);
        response.setErrorMessage(data.errorMessage);
        response.setUploadId(kj::arrayPtr(data.uploadId.data(), data.uploadId.size()));

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUploadCancel(const std::array<uint8_t, 16>& uploadId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAssetUploadCancelRequest();
        request.setUploadId(kj::arrayPtr(uploadId.data(), uploadId.size()));

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAssetUploadCancelResponse(bool success, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAssetUploadCancelResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

// =============================================================================
// Scene Management Messages
// =============================================================================

Result<void> NetworkSession::sendCreateSceneRequest(const std::string& sceneName, bool transient) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initCreateSceneRequest();
        request.setSceneName(sceneName);
        request.setTransient(transient);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendCreateSceneResponse(bool success, uint64_t sceneId, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initCreateSceneResponse();
        response.setSuccess(success);
        response.setSceneId(sceneId);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendDestroySceneRequest(uint64_t sceneId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initDestroySceneRequest();
        request.setSceneId(sceneId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendDestroySceneResponse(bool success, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initDestroySceneResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendListAppsRequest() {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        message.initListAppsRequest();

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendListAppsResponse(bool success, const std::vector<SessionInfoData>& sessions,
                                                  const CanvasStatsData& canvas, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initListAppsResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);
        response.setCanvasCpuPercent(canvas.cpuPercent);
        response.setCanvasMemoryBytes(canvas.memoryBytes);
        response.setCanvasStatsAvailable(canvas.statsAvailable);

        auto list = response.initSessions(static_cast<unsigned>(sessions.size()));

        for (size_t index = 0; index < sessions.size(); ++index) {
            writeSessionInfo(list[static_cast<unsigned>(index)], sessions[index]);
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendListClientsRequest() {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        message.initListClientsRequest();

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendListClientsResponse(bool success, const std::vector<SessionInfoData>& sessions,
                                                     const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initListClientsResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto list = response.initSessions(static_cast<unsigned>(sessions.size()));

        for (size_t index = 0; index < sessions.size(); ++index) {
            writeSessionInfo(list[static_cast<unsigned>(index)], sessions[index]);
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendDisconnectSessionRequest(uint64_t targetSessionId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initDisconnectSessionRequest();
        request.setSessionId(targetSessionId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendDisconnectSessionResponse(bool success, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initDisconnectSessionResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSessionConnected(const SessionInfoData& session, bool isPortal) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto event = message.initSessionConnected();
        writeSessionInfo(event.initSession(), session);
        event.setIsPortal(isPortal);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSessionDisconnected(const SessionInfoData& session, bool isPortal) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto event = message.initSessionDisconnected();
        writeSessionInfo(event.initSession(), session);
        event.setIsPortal(isPortal);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendListScenesRequest() {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        message.initListScenesRequest();

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendListScenesResponse(bool success, const std::vector<SceneInfoData>& scenes,
                                                    const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initListScenesResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto list = response.initScenes(static_cast<unsigned>(scenes.size()));

        for (size_t index = 0; index < scenes.size(); ++index) {
            auto entry = list[static_cast<unsigned>(index)];
            entry.setSceneId(scenes[index].sceneId);
            entry.setName(scenes[index].name);
            entry.setEntityCount(scenes[index].entityCount);
            entry.setAssetBytes(scenes[index].assetBytes);
            entry.setTriangleCount(scenes[index].triangleCount);
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSubscribeLogsRequest() {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        message.initSubscribeLogsRequest();

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSubscribeLogsResponse(bool success, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initSubscribeLogsResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendLogEntries(const std::vector<LogEntryData>& entries) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto batch = message.initLogEntries();
        auto list = batch.initEntries(static_cast<unsigned>(entries.size()));

        for (size_t index = 0; index < entries.size(); ++index) {
            auto entry = list[static_cast<unsigned>(index)];
            entry.setLevel(entries[index].level);
            entry.setCategory(entries[index].category);
            entry.setMessage(entries[index].message);
            entry.setTimestampUnixMs(entries[index].timestampUnixMs);
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendCloseRequested(const std::string& reason) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto event = message.initCloseRequested();
        event.setReason(reason);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendKillSessionRequest(uint64_t targetSessionId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initKillSessionRequest();
        request.setSessionId(targetSessionId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendKillSessionResponse(bool success, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initKillSessionResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSetSceneEnabledRequest(uint64_t sceneId, bool enabled) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initSetSceneEnabledRequest();
        request.setSceneId(sceneId);
        request.setEnabled(enabled);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSetSceneEnabledResponse(bool success, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initSetSceneEnabledResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAddEntityToSceneRequest(uint64_t entityId, uint64_t sceneId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initAddEntityToSceneRequest();
        request.setEntityId(entityId);
        request.setSceneId(sceneId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendAddEntityToSceneResponse(bool success, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initAddEntityToSceneResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

// ============================================================================
// Material System Send Methods
// ============================================================================

namespace
{

// Helper to serialize a PropertyValue into a Cap'n Proto PropertyValue builder
void serializePropertyValue(Protocol::PropertyValue::Builder& builder, const PropertyValue& value) {
    std::visit(
        [&builder](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, int32_t>)
                builder.setInt32(v);
            else if constexpr (std::is_same_v<T, int64_t>)
                builder.setInt64(v);
            else if constexpr (std::is_same_v<T, float>)
                builder.setFloat32(v);
            else if constexpr (std::is_same_v<T, double>)
                builder.setFloat64(v);
            else if constexpr (std::is_same_v<T, Vec2>) {
                auto b = builder.initVec2();
                b.setX(v.x);
                b.setY(v.y);
            } else if constexpr (std::is_same_v<T, Vec3>) {
                auto b = builder.initVec3();
                b.setX(v.x);
                b.setY(v.y);
                b.setZ(v.z);
            } else if constexpr (std::is_same_v<T, Vec4>) {
                auto b = builder.initVec4();
                b.setX(v.x);
                b.setY(v.y);
                b.setZ(v.z);
                b.setW(v.w);
            } else if constexpr (std::is_same_v<T, Quat>) {
                auto b = builder.initQuat();
                b.setX(v.x);
                b.setY(v.y);
                b.setZ(v.z);
                b.setW(v.w);
            } else if constexpr (std::is_same_v<T, std::string>)
                builder.setString(v);
            else if constexpr (std::is_same_v<T, bool>)
                builder.setBool(v);
            else if constexpr (std::is_same_v<T, std::vector<uint8_t>>)
                builder.setBytes(kj::arrayPtr(v.data(), v.size()));
            else if constexpr (std::is_same_v<T, AssetId>)
                builder.setAssetId(kj::arrayPtr(v.hash.data(), v.hash.size()));
            else if constexpr (std::is_same_v<T, Mat3>) {
                auto b = builder.initMat3();
                auto col0 = b.initCol0();
                col0.setX(v[0].x);
                col0.setY(v[0].y);
                col0.setZ(v[0].z);
                auto col1 = b.initCol1();
                col1.setX(v[1].x);
                col1.setY(v[1].y);
                col1.setZ(v[1].z);
                auto col2 = b.initCol2();
                col2.setX(v[2].x);
                col2.setY(v[2].y);
                col2.setZ(v[2].z);
            } else if constexpr (std::is_same_v<T, Mat4>) {
                auto b = builder.initMat4();
                auto col0 = b.initCol0();
                col0.setX(v[0].x);
                col0.setY(v[0].y);
                col0.setZ(v[0].z);
                col0.setW(v[0].w);
                auto col1 = b.initCol1();
                col1.setX(v[1].x);
                col1.setY(v[1].y);
                col1.setZ(v[1].z);
                col1.setW(v[1].w);
                auto col2 = b.initCol2();
                col2.setX(v[2].x);
                col2.setY(v[2].y);
                col2.setZ(v[2].z);
                col2.setW(v[2].w);
                auto col3 = b.initCol3();
                col3.setX(v[3].x);
                col3.setY(v[3].y);
                col3.setZ(v[3].z);
                col3.setW(v[3].w);
            }
        },
        value);
}

// Helper to serialize MaterialAssetData into a Cap'n Proto MaterialAssetData builder
void serializeMaterialAssetData(Protocol::MaterialAssetData::Builder& builder,
                                const NetworkSession::MaterialAssetData& data) {
    builder.setName(data.name);
    builder.setShaderAssetId(kj::arrayPtr(data.shaderAssetId.data(), data.shaderAssetId.size()));

    auto propsBuilder = builder.initProperties(data.properties.size());
    for (size_t i = 0; i < data.properties.size(); ++i) {
        propsBuilder[i].setName(data.properties[i].name);
        auto valueBuilder = propsBuilder[i].initValue();
        serializePropertyValue(valueBuilder, data.properties[i].value);
    }

    auto keywordsBuilder = builder.initEnabledKeywords(data.enabledKeywords.size());
    for (size_t i = 0; i < data.enabledKeywords.size(); ++i) {
        keywordsBuilder.set(i, data.enabledKeywords[i]);
    }

    builder.setRenderQueue(data.renderQueue);
    builder.setCastsShadows(data.castsShadows);
    builder.setReceivesShadows(data.receivesShadows);
    builder.setDepthWrite(data.depthWrite);
    builder.setDepthCompare(data.depthCompare);
    builder.setCullMode(data.cullMode);
    builder.setCreatorSessionId(data.creatorSessionId);
    builder.setVersion(data.version);
    builder.setModifiedAt(data.modifiedAt);
    builder.setAppId(data.appId);
    builder.setUseOIT(data.useOIT);
    builder.setRenderQueueAuthored(data.renderQueueAuthored);
    builder.setDepthWriteAuthored(data.depthWriteAuthored);
    builder.setBlendStateAuthored(data.blendStateAuthored);
    builder.setUseOITAuthored(data.useOITAuthored);

    auto blendBuilder = builder.initBlendState();
    blendBuilder.setEnabled(data.blendState.enabled);
    blendBuilder.setSrcColor(data.blendState.srcColor);
    blendBuilder.setDstColor(data.blendState.dstColor);
    blendBuilder.setSrcAlpha(data.blendState.srcAlpha);
    blendBuilder.setDstAlpha(data.blendState.dstAlpha);
    blendBuilder.setColorOp(data.blendState.colorOp);
    blendBuilder.setAlphaOp(data.blendState.alphaOp);

    // Sampler overrides
    if (!data.samplerOverrides.empty()) {
        auto overridesBuilder = builder.initSamplerOverrides(data.samplerOverrides.size());
        for (size_t i = 0; i < data.samplerOverrides.size(); ++i) {
            overridesBuilder[i].setSlotName(data.samplerOverrides[i].slotName);
            overridesBuilder[i].setSamplerAssetId(kj::arrayPtr(data.samplerOverrides[i].samplerAssetId.data(),
                                                               data.samplerOverrides[i].samplerAssetId.size()));
        }
    }

    builder.setMaterialXDocumentId(kj::arrayPtr(data.materialXDocumentId.data(), data.materialXDocumentId.size()));
    builder.setMaterialXElement(data.materialXElement);
    builder.setMaterialXAlphaMode(data.materialXAlphaMode);
    builder.setMaterialXAlphaCutoff(data.materialXAlphaCutoff);
    builder.setMaterialXPreviewOpacityThreshold(data.materialXPreviewOpacityThreshold);

    if (!data.materialXTextures.empty()) {
        auto texturesBuilder = builder.initMaterialXTextures(data.materialXTextures.size());

        for (size_t i = 0; i < data.materialXTextures.size(); ++i) {
            texturesBuilder[i].setFile(data.materialXTextures[i].file);
            texturesBuilder[i].setTextureAssetId(kj::arrayPtr(data.materialXTextures[i].textureAssetId.data(),
                                                              data.materialXTextures[i].textureAssetId.size()));
        }
    }
}

// Helper to deserialize a Cap'n Proto MaterialAssetData reader into the C++ mirror.
// Callers own the destination; this appends to existing property/keyword vectors
// so they should typically pass in a freshly constructed MaterialAssetData.
void deserializeMaterialAssetData(Protocol::MaterialAssetData::Reader matReader,
                                  NetworkSession::MaterialAssetData& material) {
    material.name = matReader.getName().cStr();

    auto shaderIdData = matReader.getShaderAssetId();
    if (shaderIdData.size() == 32) {
        std::copy(shaderIdData.begin(), shaderIdData.end(), material.shaderAssetId.begin());
    }

    for (auto propReader : matReader.getProperties()) {
        NetworkSession::MaterialPropertyData prop;
        prop.name = propReader.getName().cStr();
        prop.value = deserializePropertyValue(propReader.getValue());
        material.properties.push_back(std::move(prop));
    }

    for (auto kw : matReader.getEnabledKeywords()) {
        material.enabledKeywords.push_back(kw.cStr());
    }

    material.renderQueue = matReader.getRenderQueue();
    material.castsShadows = matReader.getCastsShadows();
    material.receivesShadows = matReader.getReceivesShadows();
    material.depthWrite = matReader.getDepthWrite();
    material.depthCompare = matReader.getDepthCompare().cStr();
    material.cullMode = matReader.getCullMode();
    material.creatorSessionId = matReader.getCreatorSessionId();
    material.version = matReader.getVersion();
    material.modifiedAt = matReader.getModifiedAt();
    material.appId = matReader.getAppId().cStr();
    material.useOIT = matReader.getUseOIT();
    material.renderQueueAuthored = matReader.getRenderQueueAuthored();
    material.depthWriteAuthored = matReader.getDepthWriteAuthored();
    material.blendStateAuthored = matReader.getBlendStateAuthored();
    material.useOITAuthored = matReader.getUseOITAuthored();

    if (matReader.hasBlendState()) {
        auto blend = matReader.getBlendState();
        material.blendState.enabled = blend.getEnabled();
        material.blendState.srcColor = blend.getSrcColor();
        material.blendState.dstColor = blend.getDstColor();
        material.blendState.srcAlpha = blend.getSrcAlpha();
        material.blendState.dstAlpha = blend.getDstAlpha();
        material.blendState.colorOp = blend.getColorOp();
        material.blendState.alphaOp = blend.getAlphaOp();
    }

    if (matReader.hasSamplerOverrides()) {
        for (auto override : matReader.getSamplerOverrides()) {
            NetworkSession::SamplerOverrideData overrideData;
            overrideData.slotName = override.getSlotName().cStr();
            auto assetIdData = override.getSamplerAssetId();
            if (assetIdData.size() == 32) {
                std::memcpy(overrideData.samplerAssetId.data(), assetIdData.begin(), 32);
            }
            material.samplerOverrides.push_back(std::move(overrideData));
        }
    }

    auto documentIdData = matReader.getMaterialXDocumentId();

    if (documentIdData.size() == 32) {
        std::copy(documentIdData.begin(), documentIdData.end(), material.materialXDocumentId.begin());
    }

    material.materialXElement = matReader.getMaterialXElement().cStr();
    material.materialXAlphaMode = matReader.getMaterialXAlphaMode().cStr();
    material.materialXAlphaCutoff = matReader.getMaterialXAlphaCutoff();
    material.materialXPreviewOpacityThreshold = matReader.getMaterialXPreviewOpacityThreshold();

    if (matReader.hasMaterialXTextures()) {
        for (auto texture : matReader.getMaterialXTextures()) {
            NetworkSession::MaterialXTextureData textureData;
            textureData.file = texture.getFile().cStr();
            auto textureIdData = texture.getTextureAssetId();

            if (textureIdData.size() == 32) {
                std::copy(textureIdData.begin(), textureIdData.end(), textureData.textureAssetId.begin());
            }

            material.materialXTextures.push_back(std::move(textureData));
        }
    }
}

}  // namespace

Result<void> NetworkSession::sendCreateMaterialRequest(const MaterialAssetData& material, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initCreateMaterialRequest();
        auto matBuilder = request.initMaterial();
        serializeMaterialAssetData(matBuilder, material);
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendCreateMaterialResponse(bool success, const std::array<uint8_t, 32>& materialId,
                                                        const std::string& errorMessage, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initCreateMaterialResponse();
        response.setSuccess(success);
        response.setMaterialId(kj::arrayPtr(materialId.data(), materialId.size()));
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendUpdateMaterialPropertyRequest(const std::array<uint8_t, 32>& materialId,
                                                               const std::string& propertyName,
                                                               const PropertyValue& value, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initUpdateMaterialPropertyRequest();
        request.setMaterialId(kj::arrayPtr(materialId.data(), materialId.size()));
        request.setPropertyName(propertyName);
        auto valueBuilder = request.initValue();
        serializePropertyValue(valueBuilder, value);
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendUpdateMaterialPropertyResponse(bool success, uint64_t newVersion,
                                                                const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initUpdateMaterialPropertyResponse();
        response.setSuccess(success);
        response.setNewVersion(newVersion);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendUpdateMaterialPropertiesBatchRequest(
    const std::array<uint8_t, 32>& materialId, const std::vector<MaterialPropertyData>& properties,
    uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initUpdateMaterialPropertiesBatchRequest();
        request.setMaterialId(kj::arrayPtr(materialId.data(), materialId.size()));

        auto propsBuilder = request.initProperties(properties.size());
        for (size_t i = 0; i < properties.size(); ++i) {
            propsBuilder[i].setName(properties[i].name);
            auto valueBuilder = propsBuilder[i].initValue();
            serializePropertyValue(valueBuilder, properties[i].value);
        }

        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendUpdateMaterialPropertiesBatchResponse(bool success, uint64_t newVersion,
                                                                       const std::string& errorMessage,
                                                                       uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initUpdateMaterialPropertiesBatchResponse();
        response.setSuccess(success);
        response.setNewVersion(newVersion);
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMaterialPropertyUpdate(const std::array<uint8_t, 32>& materialId,
                                                        const std::string& propertyName, const PropertyValue& value,
                                                        uint64_t newVersion, uint64_t originSessionId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto update = message.initMaterialPropertyUpdate();
        update.setMaterialId(kj::arrayPtr(materialId.data(), materialId.size()));
        update.setPropertyName(propertyName);
        auto valueBuilder = update.initValue();
        serializePropertyValue(valueBuilder, value);
        update.setVersion(newVersion);
        update.setOriginSessionId(originSessionId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMaterialSubscribeRequest(const std::array<uint8_t, 32>& materialId,
                                                          uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initMaterialSubscribeRequest();
        request.setMaterialId(kj::arrayPtr(materialId.data(), materialId.size()));
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMaterialSubscribeResponse(bool success, const MaterialAssetData& material,
                                                           const std::string& errorMessage, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initMaterialSubscribeResponse();
        response.setSuccess(success);
        if (success) {
            auto matBuilder = response.initMaterial();
            serializeMaterialAssetData(matBuilder, material);
        }
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMaterialUnsubscribeRequest(const std::array<uint8_t, 32>& materialId,
                                                            uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initMaterialUnsubscribeRequest();
        request.setMaterialId(kj::arrayPtr(materialId.data(), materialId.size()));
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMaterialUnsubscribeResponse(bool success, const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initMaterialUnsubscribeResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendGetMaterialRequest(const std::array<uint8_t, 32>& materialId, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initGetMaterialRequest();
        request.setMaterialId(kj::arrayPtr(materialId.data(), materialId.size()));
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendGetMaterialResponse(bool success, const MaterialAssetData& material,
                                                     const std::string& /*errorMessage*/) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initGetMaterialResponse();
        response.setFound(success);
        if (success) {
            auto matBuilder = response.initMaterial();
            serializeMaterialAssetData(matBuilder, material);
        }
        // Note: errorMessage not in current schema, ignored for now
        response.setRequestId(0);  // No request correlation in current signature

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMaterialResolved(const std::array<uint8_t, 32>& materialId,
                                                  const MaterialAssetData& material) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto resolved = message.initMaterialResolved();
        resolved.setMaterialId(kj::arrayPtr(materialId.data(), materialId.size()));
        auto matBuilder = resolved.initMaterial();
        serializeMaterialAssetData(matBuilder, material);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMeshMaterialBindingRequest(uint64_t entityId,
                                                            const std::vector<std::array<uint8_t, 32>>& materialIds,
                                                            uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initMeshMaterialBindingRequest();
        request.setEntityId(entityId);
        request.setRequestId(requestId);

        auto matIdsBuilder = request.initMaterialIds(materialIds.size());
        for (size_t i = 0; i < materialIds.size(); ++i) {
            matIdsBuilder.set(i, kj::arrayPtr(materialIds[i].data(), materialIds[i].size()));
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMeshMaterialBindingResponse(bool success, const std::string& errorMessage,
                                                             uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initMeshMaterialBindingResponse();
        response.setSuccess(success);
        response.setErrorMessage(errorMessage);
        response.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendMeshMaterialBindingUpdate(uint64_t entityId,
                                                           const std::vector<std::array<uint8_t, 32>>& materialIds,
                                                           uint64_t originSessionId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto update = message.initMeshMaterialBindingUpdate();
        update.setEntityId(entityId);
        update.setOriginSessionId(originSessionId);

        auto matIdsBuilder = update.initMaterialIds(materialIds.size());
        for (size_t i = 0; i < materialIds.size(); ++i) {
            matIdsBuilder.set(i, kj::arrayPtr(materialIds[i].data(), materialIds[i].size()));
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

//=============================================================================
// Shader Protocol Messages
//=============================================================================

Result<void> NetworkSession::sendGetShaderRequest(const std::array<uint8_t, 32>& shaderAssetId, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initGetShaderRequest();
        request.setShaderAssetId(kj::arrayPtr(shaderAssetId.data(), shaderAssetId.size()));
        request.setRequestId(requestId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendGetShaderResponse(const GetShaderResponseData& response, uint64_t requestId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto resp = message.initGetShaderResponse();
        resp.setFound(response.found);
        resp.setIsBuiltin(response.isBuiltin);
        resp.setMainSource(response.mainSource);
        resp.setRequestId(requestId);

        // Modules
        auto modulesBuilder = resp.initModules(response.modules.size());
        for (size_t i = 0; i < response.modules.size(); ++i) {
            modulesBuilder[i].setModuleName(response.modules[i].moduleName);
            modulesBuilder[i].setSource(response.modules[i].source);
        }

        // Metadata
        auto metaBuilder = resp.initMetadata();
        metaBuilder.setName(response.metadata.name);
        metaBuilder.setDescription(response.metadata.description);
        metaBuilder.setRenderQueue(response.metadata.renderQueue);
        metaBuilder.setCastsShadows(response.metadata.castsShadows);
        metaBuilder.setTransparent(response.metadata.transparent);
        metaBuilder.setAuthor(response.metadata.author);

        // Keywords
        auto keywordsBuilder = metaBuilder.initKeywords(response.metadata.keywords.size());
        for (size_t i = 0; i < response.metadata.keywords.size(); ++i) {
            keywordsBuilder.set(i, response.metadata.keywords[i]);
        }

        // Parameters (native typed)
        auto paramsBuilder = metaBuilder.initParameters(response.metadata.parameters.size());
        for (size_t i = 0; i < response.metadata.parameters.size(); ++i) {
            const auto& param = response.metadata.parameters[i];
            paramsBuilder[i].setName(param.name);
            paramsBuilder[i].setDisplayName(param.displayName);
            paramsBuilder[i].setType(static_cast<Protocol::PropertyType>(toCapnpPropertyType(param.type)));
            // Serialize defaultValue if present
            if (param.defaultValue.has_value()) {
                auto valueBuilder = paramsBuilder[i].initDefaultValue();
                serializePropertyValue(valueBuilder, param.defaultValue.value());
            }
            // Serialize KeyValue attributes
            auto attrsBuilder = paramsBuilder[i].initAttributes(param.attributes.size());
            size_t j = 0;
            for (const auto& [key, value] : param.attributes) {
                attrsBuilder[j].setKey(key);
                attrsBuilder[j].setValue(value);
                ++j;
            }
        }

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

//=============================================================================
// Permission System Messages
//=============================================================================

Result<void> NetworkSession::sendPermissionRequest(uint64_t requestId, uint64_t requestingSessionId,
                                                   const std::string& appId, PermissionKey key,
                                                   const std::string& reason) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto request = message.initPermissionRequest();
        request.setRequestId(requestId);
        request.setRequestingSessionId(requestingSessionId);
        request.setRequestingAppId(appId);
        auto keyBuilder = request.initKey();
        keyBuilder.setCategory(key.category);
        keyBuilder.setPermission(key.permission);
        request.setReason(reason);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendHeadPosePermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                            bool granted, uint64_t grantToken, bool isNewGrant) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initHeadPosePermissionResponse();
        response.setRequestId(requestId);
        response.setRespondingSessionId(respondingSessionId);
        response.setGranted(granted);
        response.setGrantToken(grantToken);
        response.setIsNewGrant(isNewGrant);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendIdentityPermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                            bool granted, uint64_t grantToken, bool isNewGrant,
                                                            const std::string& identityHash) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initIdentityPermissionResponse();
        response.setRequestId(requestId);
        response.setRespondingSessionId(respondingSessionId);
        response.setGranted(granted);
        response.setGrantToken(grantToken);
        response.setIsNewGrant(isNewGrant);
        response.setIdentityHash(identityHash);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendUsernamePermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                            bool granted, uint64_t grantToken, bool isNewGrant,
                                                            const std::string& username) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initUsernamePermissionResponse();
        response.setRequestId(requestId);
        response.setRespondingSessionId(respondingSessionId);
        response.setGranted(granted);
        response.setGrantToken(grantToken);
        response.setIsNewGrant(isNewGrant);
        response.setUsername(username);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendHostnamePermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                            bool granted, uint64_t grantToken, bool isNewGrant,
                                                            const std::string& hostname) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initHostnamePermissionResponse();
        response.setRequestId(requestId);
        response.setRespondingSessionId(respondingSessionId);
        response.setGranted(granted);
        response.setGrantToken(grantToken);
        response.setIsNewGrant(isNewGrant);
        response.setHostname(hostname);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendPermissionRevoked(uint64_t portalSessionId, PermissionKey key) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto revoked = message.initPermissionRevoked();
        revoked.setPortalSessionId(portalSessionId);
        auto keyBuilder = revoked.initKey();
        keyBuilder.setCategory(key.category);
        keyBuilder.setPermission(key.permission);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendPermissionRequestCancelled(uint64_t requestId, PermissionKey key) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto cancelled = message.initPermissionRequestCancelled();
        cancelled.setRequestId(requestId);
        auto keyBuilder = cancelled.initKey();
        keyBuilder.setCategory(key.category);
        keyBuilder.setPermission(key.permission);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendSceneEditPermissionResponse(uint64_t requestId, uint64_t respondingSessionId,
                                                             bool granted, bool isNewGrant) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto response = message.initSceneEditPermissionResponse();
        response.setRequestId(requestId);
        response.setRespondingSessionId(respondingSessionId);
        response.setGranted(granted);
        response.setIsNewGrant(isNewGrant);

        auto serialized = serialize(builder);

        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendActionOutcome(const ActionOutcomeData& outcome) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto outcomeBuilder = message.initActionOutcome();
        outcomeBuilder.setActionNumber(outcome.actionNumber);
        outcomeBuilder.setOwnAction(outcome.ownAction);
        outcomeBuilder.setKind(toProtocolActionKind(outcome.kind));
        outcomeBuilder.setEntityId(outcome.entityId);
        writePropertyHash(outcomeBuilder.initPropertyHash(), outcome.propertyHash);
        auto componentHash = outcomeBuilder.initComponentTypeHash();
        componentHash.setHigh(outcome.componentTypeHash.high);
        componentHash.setLow(outcome.componentTypeHash.low);
        outcomeBuilder.setHasComponentPresence(outcome.hasComponentPresence);
        outcomeBuilder.setComponentPresent(outcome.componentPresent);
        outcomeBuilder.setResult(toProtocolActionResult(outcome.result));
        outcomeBuilder.setRevision(outcome.revision);
        outcomeBuilder.setHasValue(outcome.hasValue);
        outcomeBuilder.setExpectedType(
            static_cast<Protocol::PropertyType>(toCapnpPropertyType(outcome.expectedType)));

        if (outcome.hasValue) {
            serializePropertyValue(outcome.value, outcomeBuilder.initValue());
        }

        auto serialized = serialize(builder);

        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendActionStatusRequest(const ActionStatusRequestData& request) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto requestBuilder = message.initActionStatusRequest();
        requestBuilder.setActionNumber(request.actionNumber);
        requestBuilder.setKind(toProtocolActionKind(request.kind));
        requestBuilder.setEntityId(request.entityId);
        writePropertyHash(requestBuilder.initPropertyHash(), request.propertyHash);
        auto componentHash = requestBuilder.initComponentTypeHash();
        componentHash.setHigh(request.componentTypeHash.high);
        componentHash.setLow(request.componentTypeHash.low);

        auto serialized = serialize(builder);

        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendVoteRequest(const VoteRequestData& request) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto requestBuilder = message.initVoteRequest();
        requestBuilder.setVoteId(request.voteId);
        requestBuilder.setKind(toProtocolActionKind(request.kind));
        requestBuilder.setEntityId(request.entityId);
        writePropertyHash(requestBuilder.initPropertyHash(), request.propertyHash);
        requestBuilder.setRevision(request.revision);

        auto serialized = serialize(builder);

        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendVoteAnswer(uint64_t voteId, bool possible) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto answer = message.initVoteAnswer();
        answer.setVoteId(voteId);
        answer.setPossible(possible);

        auto serialized = serialize(builder);

        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendPropertyRevisionSnapshot(const std::vector<PropertyRevisionData>& revisions) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto snapshot = message.initPropertyRevisionSnapshot();
        auto revisionList = snapshot.initRevisions(static_cast<unsigned int>(revisions.size()));

        for (size_t index = 0; index < revisions.size(); ++index) {
            auto entry = revisionList[static_cast<unsigned int>(index)];
            writePropertyHash(entry.initPropertyHash(), revisions[index].propertyHash);
            entry.setRevision(revisions[index].revision);
        }

        auto serialized = serialize(builder);

        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendRegisterLandmarkRequest(uint64_t requestId,
                                                         const EntropyShared::Spatial::TrackableDefinition& definition) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto req = message.initRegisterLandmarkRequest();
        req.setRequestId(requestId);

        serializeTrackableDefinition(definition, req.initDefinition());

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendRegisterLandmarkResponse(uint64_t requestId, bool success, uint64_t landmarkId,
                                                          const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto resp = message.initRegisterLandmarkResponse();
        resp.setRequestId(requestId);
        resp.setSuccess(success);
        resp.setLandmarkId(landmarkId);
        resp.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendLandmarkObservation(uint64_t landmarkId, uint64_t observerSessionId, bool detected,
                                                     const LandmarkPose& lmPose, float confidence, uint64_t timestamp) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto obs = message.initLandmarkObservation();
        obs.setLandmarkId(landmarkId);
        obs.setObserverSessionId(observerSessionId);
        obs.setDetected(detected);
        auto pose = obs.initPose();
        auto pos = pose.initPosition();
        pos.setX(lmPose.posX);
        pos.setY(lmPose.posY);
        pos.setZ(lmPose.posZ);
        auto orient = pose.initOrientation();
        orient.setX(lmPose.oriX);
        orient.setY(lmPose.oriY);
        orient.setZ(lmPose.oriZ);
        orient.setW(lmPose.oriW);
        obs.setConfidence(confidence);
        obs.setTimestamp(timestamp);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendLandmarkStateUpdate(uint64_t landmarkId, uint8_t state, const LandmarkPose& lmPose,
                                                     uint16_t observerCount) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto update = message.initLandmarkStateUpdate();
        update.setLandmarkId(landmarkId);
        update.setState(static_cast<Protocol::TrackingStateEnum>(state));
        auto pose = update.initPose();
        auto pos = pose.initPosition();
        pos.setX(lmPose.posX);
        pos.setY(lmPose.posY);
        pos.setZ(lmPose.posZ);
        auto orient = pose.initOrientation();
        orient.setX(lmPose.oriX);
        orient.setY(lmPose.oriY);
        orient.setZ(lmPose.oriZ);
        orient.setW(lmPose.oriW);
        update.setObserverCount(observerCount);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendUnregisterLandmarkRequest(uint64_t requestId, uint64_t landmarkId) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto req = message.initUnregisterLandmarkRequest();
        req.setRequestId(requestId);
        req.setLandmarkId(landmarkId);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendUnregisterLandmarkResponse(uint64_t requestId, bool success,
                                                            const std::string& errorMessage) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    try {
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto resp = message.initUnregisterLandmarkResponse();
        resp.setRequestId(requestId);
        resp.setSuccess(success);
        resp.setErrorMessage(errorMessage);

        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }
        return sendLegacyMessage(serialized.value);
    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

Result<void> NetworkSession::sendLandmarkSnapshot(const std::vector<uint8_t>& snapshotData) {
    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    // snapshotData is a pre-serialized capnp Message containing a LandmarkSnapshot
    return sendLegacyMessage(snapshotData);
}

std::chrono::steady_clock::time_point NetworkSession::getLastHeartbeatReceived() const {
    uint64_t ms = _lastHeartbeatReceivedMs.load(std::memory_order_relaxed);
    return std::chrono::steady_clock::time_point(std::chrono::milliseconds(ms));
}

void NetworkSession::setEntityCreatedCallback(EntityCreatedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _entityCreatedCallback = std::move(callback);
}

void NetworkSession::setEntityDestroyedCallback(EntityDestroyedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _entityDestroyedCallback = std::move(callback);
}

void NetworkSession::setComponentAddedCallback(ComponentAddedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _componentAddedCallback = std::move(callback);
}

void NetworkSession::setComponentRemovedCallback(ComponentRemovedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _componentRemovedCallback = std::move(callback);
}

void NetworkSession::setComponentAddedRequestCallback(ComponentAddedRequestCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _componentAddedRequestCallback = std::move(callback);
}

void NetworkSession::setComponentAddedStateCallback(ComponentAddedStateCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _componentAddedStateCallback = std::move(callback);
}

void NetworkSession::setComponentRemovedRequestCallback(ComponentRemovedRequestCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _componentRemovedRequestCallback = std::move(callback);
}

void NetworkSession::setComponentRemovedStateCallback(ComponentRemovedStateCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _componentRemovedStateCallback = std::move(callback);
}

void NetworkSession::setCreateNodeResponseCallback(CreateNodeResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _createNodeResponseCallback = std::move(callback);
}

void NetworkSession::setPropertyUpdateCallback(PropertyUpdateCallback callback) {
    std::lock_guard<std::mutex> lock(_mutex);

    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    if (callback) {
        _propertyUpdateCallback.store(std::make_shared<const PropertyUpdateHandler>(std::move(callback)));
    } else {
        _propertyUpdateCallback.store(nullptr);
    }
}

void NetworkSession::setPropertyUpdateReaderCallback(PropertyUpdateReaderCallback callback) {
    std::lock_guard<std::mutex> lock(_mutex);

    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    if (callback) {
        _propertyUpdateCallback.store(std::make_shared<const PropertyUpdateHandler>(std::move(callback)));
    } else {
        _propertyUpdateCallback.store(nullptr);
    }
}

void NetworkSession::setSceneSnapshotCallback(SceneSnapshotCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _sceneSnapshotCallback = std::move(callback);
}

void NetworkSession::setHandshakeCallback(HandshakeCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _handshakeCallback = std::move(callback);
}

void NetworkSession::setHandshakeExchangeHandler(HandshakeExchangeHandler handler,
                                                std::shared_ptr<const SessionProtocolCodec> codec) {
    std::lock_guard<std::mutex> lock(_mutex);

    if (!_shuttingDown.load() && _contractHandshakePhase.load() == ContractHandshakePhase::Idle) {
        _sessionProtocolCodec = std::move(codec);
        if (handler) {
            _handshakeExchangeHandler = std::make_shared<const HandshakeExchangeHandler>(std::move(handler));
        } else {
            _handshakeExchangeHandler.reset();
        }
    }
}

void NetworkSession::setHandshakeAdmissionCallback(HandshakeAdmissionCallback callback) {
    std::lock_guard<std::mutex> lock(_mutex);

    if (!_shuttingDown.load() && _contractHandshakePhase.load() == ContractHandshakePhase::Idle) {
        _handshakeAdmissionCallback = std::move(callback);
    }
}

void NetworkSession::setPortalPairingRequired(bool required, bool onlyPairedPortal) {
    std::lock_guard<std::mutex> lock(_mutex);
    if (!_shuttingDown.load() && !_handshakeRequested && !_legacyHandshakeReceived &&
        !_handshakeComplete.load() && _contractHandshakePhase.load() == ContractHandshakePhase::Idle) {
        _portalPairingRequired.store(required || onlyPairedPortal);
        _onlyPairedPortal.store(onlyPairedPortal);
    }
}

void NetworkSession::setContractStateSnapshotCallback(ContractStateSnapshotCallback callback) {
    const std::lock_guard lock(_mutex);

    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _contractStateSnapshotCallback = std::move(callback);
    }
}

void NetworkSession::setContractStateStreamCallback(ContractStateStreamCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _contractStateStreamCallback = std::move(callback);
    }
}

void NetworkSession::setContractCommandCallback(ContractCommandCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _contractCommandCallback = std::move(callback);
    }
}

void NetworkSession::setContractAssetRequestCallback(ContractAssetRequestCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _contractAssetRequestCallback = std::move(callback);
    }
}

void NetworkSession::setContractAssetResponseCallback(ContractAssetResponseCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _contractAssetResponseCallback = std::move(callback);
    }
}

void NetworkSession::setPortalAssetRangeRequestCallback(PortalAssetRangeRequestCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _portalAssetRangeRequestCallback = std::move(callback);
    }
}

void NetworkSession::setPortalAssetRangeResponseCallback(PortalAssetRangeResponseCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _portalAssetRangeResponseCallback = std::move(callback);
    }
}

void NetworkSession::setVisitRequestCallback(VisitRequestCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _visitRequestCallback = std::move(callback);
    }
}

void NetworkSession::setVisitSceneRequestCallback(VisitSceneRequestCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _visitSceneRequestCallback = std::move(callback);
    }
}

void NetworkSession::setVisitSceneSnapshotCallback(VisitSceneSnapshotCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _visitSceneSnapshotCallback = std::move(callback);
    }
}

void NetworkSession::setVisitScenePublicationCallback(VisitScenePublicationCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _visitScenePublicationCallback = std::move(callback);
    }
}

void NetworkSession::setVisitResultCallback(VisitResultCallback callback) {
    const std::lock_guard lock(_mutex);
    if (!_shuttingDown.load(std::memory_order_acquire)) {
        _visitResultCallback = std::move(callback);
    }
}

void NetworkSession::setErrorCallback(ErrorCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _errorCallback = std::move(callback);
}

void NetworkSession::setRegisterSchemaResponseCallback(RegisterSchemaResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _registerSchemaResponseCallback = std::move(callback);
}

void NetworkSession::setQueryPublicSchemasResponseCallback(QueryPublicSchemasResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _queryPublicSchemasResponseCallback = std::move(callback);
}

void NetworkSession::setPublishSchemaResponseCallback(PublishSchemaResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _publishSchemaResponseCallback = std::move(callback);
}

void NetworkSession::setUnpublishSchemaResponseCallback(UnpublishSchemaResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _unpublishSchemaResponseCallback = std::move(callback);
}

void NetworkSession::setSchemaNackCallback(SchemaNackCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _schemaNackCallback = std::move(callback);
}

void NetworkSession::setSchemaAdvertisementCallback(SchemaAdvertisementCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _schemaAdvertisementCallback = std::move(callback);
}

void NetworkSession::setHeartbeatCallback(HeartbeatCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _heartbeatCallback = std::move(callback);
}

void NetworkSession::setHeartbeatResponseCallback(HeartbeatResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _heartbeatResponseCallback = std::move(callback);
}

void NetworkSession::setDisconnectCallback(DisconnectCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;  // Don't set callbacks during shutdown
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _disconnectCallback = std::move(callback);
}

void NetworkSession::setAssetAdvertiseCallback(AssetAdvertiseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetAdvertiseCallback = std::move(callback);
}

void NetworkSession::setAssetAdvertiseResponseCallback(AssetAdvertiseResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetAdvertiseResponseCallback = std::move(callback);
}

void NetworkSession::setAssetWithdrawCallback(AssetWithdrawCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetWithdrawCallback = std::move(callback);
}

void NetworkSession::setAssetWithdrawResponseCallback(AssetWithdrawResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetWithdrawResponseCallback = std::move(callback);
}

void NetworkSession::setAssetWithdrawAllCallback(AssetWithdrawAllCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetWithdrawAllCallback = std::move(callback);
}

void NetworkSession::setAssetWithdrawAllResponseCallback(AssetWithdrawAllResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetWithdrawAllResponseCallback = std::move(callback);
}

void NetworkSession::setAssetResolveCallback(AssetResolveCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetResolveCallback = std::move(callback);
}

void NetworkSession::setAssetResolveResponseCallback(AssetResolveResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetResolveResponseCallback = std::move(callback);
}

void NetworkSession::setAssetResolveBatchCallback(AssetResolveBatchCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetResolveBatchCallback = std::move(callback);
}

void NetworkSession::setAssetResolveBatchResponseCallback(AssetResolveBatchResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetResolveBatchResponseCallback = std::move(callback);
}

void NetworkSession::setAssetProvideKeyCallback(AssetProvideKeyCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetProvideKeyCallback = std::move(callback);
}

void NetworkSession::setAssetProvideKeyResponseCallback(AssetProvideKeyResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetProvideKeyResponseCallback = std::move(callback);
}

void NetworkSession::setAssetUploadCallback(AssetUploadCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadCallback = std::move(callback);
}

void NetworkSession::setAssetUploadResponseCallback(AssetUploadResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadResponseCallback = std::move(callback);
}

void NetworkSession::setAssetFetchCallback(AssetFetchCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetFetchCallback = std::move(callback);
}

void NetworkSession::setAssetFetchResponseCallback(AssetFetchResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetFetchResponseCallback = std::move(callback);
}

void NetworkSession::setAssetFetchBeginCallback(AssetFetchBeginCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetFetchBeginCallback = std::move(callback);
}

void NetworkSession::setAssetFetchChunkCallback(AssetFetchChunkCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetFetchChunkCallback = std::move(callback);
}

void NetworkSession::setAssetUploadBeginCallback(AssetUploadBeginCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadBeginCallback = std::move(callback);
}

void NetworkSession::setAssetUploadBeginResponseCallback(AssetUploadBeginResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadBeginResponseCallback = std::move(callback);
}

void NetworkSession::setAssetUploadChunkCallback(AssetUploadChunkCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadChunkCallback = std::move(callback);
}

void NetworkSession::setAssetUploadChunkResponseCallback(AssetUploadChunkResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadChunkResponseCallback = std::move(callback);
}

void NetworkSession::setAssetUploadCompleteCallback(AssetUploadCompleteCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadCompleteCallback = std::move(callback);
}

void NetworkSession::setAssetUploadCompleteResponseCallback(AssetUploadCompleteResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadCompleteResponseCallback = std::move(callback);
}

void NetworkSession::setAssetUploadCancelCallback(AssetUploadCancelCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadCancelCallback = std::move(callback);
}

void NetworkSession::setAssetUploadCancelResponseCallback(AssetUploadCancelResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _assetUploadCancelResponseCallback = std::move(callback);
}

// Scene management callback setters
void NetworkSession::setCreateSceneCallback(CreateSceneCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _createSceneCallback = std::move(callback);
}

void NetworkSession::setCreateSceneResponseCallback(CreateSceneResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _createSceneResponseCallback = std::move(callback);
}

void NetworkSession::setDestroySceneCallback(DestroySceneCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _destroySceneCallback = std::move(callback);
}

void NetworkSession::setDestroySceneResponseCallback(DestroySceneResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _destroySceneResponseCallback = std::move(callback);
}

void NetworkSession::setListAppsCallback(ListAppsCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _listAppsCallback = std::move(callback);
}

void NetworkSession::setListAppsResponseCallback(ListAppsResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _listAppsResponseCallback = std::move(callback);
}

void NetworkSession::setListClientsCallback(ListClientsCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _listClientsCallback = std::move(callback);
}

void NetworkSession::setListClientsResponseCallback(ListClientsResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _listClientsResponseCallback = std::move(callback);
}

void NetworkSession::setDisconnectSessionCallback(DisconnectSessionCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _disconnectSessionCallback = std::move(callback);
}

void NetworkSession::setDisconnectSessionResponseCallback(DisconnectSessionResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _disconnectSessionResponseCallback = std::move(callback);
}

void NetworkSession::setSessionConnectedCallback(SessionConnectedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _sessionConnectedCallback = std::move(callback);
}

void NetworkSession::setSessionDisconnectedCallback(SessionDisconnectedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _sessionDisconnectedCallback = std::move(callback);
}

void NetworkSession::setListScenesCallback(ListScenesCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _listScenesCallback = std::move(callback);
}

void NetworkSession::setListScenesResponseCallback(ListScenesResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _listScenesResponseCallback = std::move(callback);
}

void NetworkSession::setSubscribeLogsCallback(SubscribeLogsCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _subscribeLogsCallback = std::move(callback);
}

void NetworkSession::setSubscribeLogsResponseCallback(SubscribeLogsResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _subscribeLogsResponseCallback = std::move(callback);
}

void NetworkSession::setLogEntriesCallback(LogEntriesCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _logEntriesCallback = std::move(callback);
}

void NetworkSession::setCloseRequestedCallback(CloseRequestedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _closeRequestedCallback = std::move(callback);
}

void NetworkSession::setKillSessionCallback(KillSessionCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _killSessionCallback = std::move(callback);
}

void NetworkSession::setKillSessionResponseCallback(KillSessionResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _killSessionResponseCallback = std::move(callback);
}

void NetworkSession::setSetSceneEnabledCallback(SetSceneEnabledCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _setSceneEnabledCallback = std::move(callback);
}

void NetworkSession::setSetSceneEnabledResponseCallback(SetSceneEnabledResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _setSceneEnabledResponseCallback = std::move(callback);
}

void NetworkSession::setAddEntityToSceneCallback(AddEntityToSceneCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _addEntityToSceneCallback = std::move(callback);
}

void NetworkSession::setAddEntityToSceneResponseCallback(AddEntityToSceneResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _addEntityToSceneResponseCallback = std::move(callback);
}

// Material system callback setters
void NetworkSession::setCreateMaterialCallback(CreateMaterialCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _createMaterialCallback = std::move(callback);
}

void NetworkSession::setCreateMaterialResponseCallback(CreateMaterialResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _createMaterialResponseCallback = std::move(callback);
}

void NetworkSession::setUpdateMaterialPropertyCallback(UpdateMaterialPropertyCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _updateMaterialPropertyCallback = std::move(callback);
}

void NetworkSession::setUpdateMaterialPropertyResponseCallback(UpdateMaterialPropertyResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _updateMaterialPropertyResponseCallback = std::move(callback);
}

void NetworkSession::setUpdateMaterialPropertiesBatchCallback(UpdateMaterialPropertiesBatchCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _updateMaterialPropertiesBatchCallback = std::move(callback);
}

void NetworkSession::setUpdateMaterialPropertiesBatchResponseCallback(
    UpdateMaterialPropertiesBatchResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _updateMaterialPropertiesBatchResponseCallback = std::move(callback);
}

void NetworkSession::setMaterialPropertyUpdateCallback(MaterialPropertyUpdateCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _materialPropertyUpdateCallback = std::move(callback);
}

void NetworkSession::setMaterialSubscribeCallback(MaterialSubscribeCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _materialSubscribeCallback = std::move(callback);
}

void NetworkSession::setMaterialSubscribeResponseCallback(MaterialSubscribeResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _materialSubscribeResponseCallback = std::move(callback);
}

void NetworkSession::setMaterialUnsubscribeCallback(MaterialUnsubscribeCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _materialUnsubscribeCallback = std::move(callback);
}

void NetworkSession::setMaterialUnsubscribeResponseCallback(MaterialUnsubscribeResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _materialUnsubscribeResponseCallback = std::move(callback);
}

void NetworkSession::setGetMaterialCallback(GetMaterialCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _getMaterialCallback = std::move(callback);
}

void NetworkSession::setGetMaterialResponseCallback(GetMaterialResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _getMaterialResponseCallback = std::move(callback);
}

void NetworkSession::setMaterialResolvedCallback(MaterialResolvedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _materialResolvedCallback = std::move(callback);
}

void NetworkSession::setMeshMaterialBindingCallback(MeshMaterialBindingCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _meshMaterialBindingCallback = std::move(callback);
}

void NetworkSession::setMeshMaterialBindingResponseCallback(MeshMaterialBindingResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _meshMaterialBindingResponseCallback = std::move(callback);
}

void NetworkSession::setMeshMaterialBindingUpdateCallback(MeshMaterialBindingUpdateCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _meshMaterialBindingUpdateCallback = std::move(callback);
}

void NetworkSession::setGetShaderCallback(GetShaderCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _getShaderCallback = std::move(callback);
}

void NetworkSession::setGetShaderResponseCallback(GetShaderResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _getShaderResponseCallback = std::move(callback);
}

void NetworkSession::setPermissionRequestCallback(PermissionRequestCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _permissionRequestCallback = std::move(callback);
}

void NetworkSession::setHeadPosePermissionResponseCallback(HeadPosePermissionResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _headPosePermissionResponseCallback = std::move(callback);
}

void NetworkSession::setIdentityPermissionResponseCallback(IdentityPermissionResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _identityPermissionResponseCallback = std::move(callback);
}

void NetworkSession::setUsernamePermissionResponseCallback(UsernamePermissionResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _usernamePermissionResponseCallback = std::move(callback);
}

void NetworkSession::setHostnamePermissionResponseCallback(HostnamePermissionResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _hostnamePermissionResponseCallback = std::move(callback);
}

void NetworkSession::setPermissionRevokedCallback(PermissionRevokedCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _permissionRevokedCallback = std::move(callback);
}

void NetworkSession::setPermissionRequestCancelledCallback(PermissionRequestCancelledCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _permissionRequestCancelledCallback = std::move(callback);
}

void NetworkSession::setSceneEditPermissionResponseCallback(SceneEditPermissionResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _sceneEditPermissionResponseCallback = std::move(callback);
}

void NetworkSession::setActionOutcomeCallback(ActionOutcomeCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _actionOutcomeCallback = std::move(callback);
}

void NetworkSession::setActionStatusRequestCallback(ActionStatusRequestCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _actionStatusRequestCallback = std::move(callback);
}

void NetworkSession::setVoteRequestCallback(VoteRequestCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _voteRequestCallback = std::move(callback);
}

void NetworkSession::setVoteAnswerCallback(VoteAnswerCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _voteAnswerCallback = std::move(callback);
}

void NetworkSession::setPropertyRevisionSnapshotCallback(PropertyRevisionSnapshotCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _propertyRevisionSnapshotCallback = std::move(callback);
}

void NetworkSession::setRegisterLandmarkRequestCallback(RegisterLandmarkRequestCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _registerLandmarkRequestCallback = std::move(callback);
}

void NetworkSession::setRegisterLandmarkResponseCallback(RegisterLandmarkResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _registerLandmarkResponseCallback = std::move(callback);
}

void NetworkSession::setLandmarkObservationCallback(LandmarkObservationMsgCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _landmarkObservationCallback = std::move(callback);
}

void NetworkSession::setLandmarkStateUpdateCallback(LandmarkStateUpdateMsgCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _landmarkStateUpdateCallback = std::move(callback);
}

void NetworkSession::setUnregisterLandmarkRequestCallback(UnregisterLandmarkRequestCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _unregisterLandmarkRequestCallback = std::move(callback);
}

void NetworkSession::setUnregisterLandmarkResponseCallback(UnregisterLandmarkResponseCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _unregisterLandmarkResponseCallback = std::move(callback);
}

void NetworkSession::setLandmarkSnapshotCallback(LandmarkSnapshotMsgCallback callback) {
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    _landmarkSnapshotCallback = std::move(callback);
}

void NetworkSession::clearCallbacks() {
    // Mark as shutting down to prevent new callbacks
    _shuttingDown.store(true, std::memory_order_release);

    // Wait for active callbacks to complete
    while (_activeCallbacks.load(std::memory_order_acquire) > 0) {
        std::this_thread::yield();
    }

    // Clear all callbacks
    std::lock_guard<std::mutex> lock(_mutex);
    _entityCreatedCallback = nullptr;
    _entityDestroyedCallback = nullptr;
    _componentAddedCallback = nullptr;
    _componentRemovedCallback = nullptr;
    _componentAddedRequestCallback = nullptr;
    _componentAddedStateCallback = nullptr;
    _componentRemovedRequestCallback = nullptr;
    _componentRemovedStateCallback = nullptr;
    _createNodeResponseCallback = nullptr;
    _propertyUpdateCallback.store(nullptr);
    _sceneSnapshotCallback = nullptr;
    _handshakeCallback = nullptr;
    _handshakeExchangeHandler.reset();
    _handshakeAdmissionCallback = nullptr;
    _contractStateSnapshotCallback = nullptr;
    _contractStateStreamCallback = nullptr;
    _contractCommandCallback = nullptr;
    _contractAssetRequestCallback = nullptr;
    _contractAssetResponseCallback = nullptr;
    _portalAssetRangeRequestCallback = nullptr;
    _portalAssetRangeResponseCallback = nullptr;
    _visitRequestCallback = nullptr;
    _visitResultCallback = nullptr;
    _errorCallback = nullptr;
    _heartbeatCallback = nullptr;
    _heartbeatResponseCallback = nullptr;
    _registerSchemaResponseCallback = nullptr;
    _queryPublicSchemasResponseCallback = nullptr;
    _publishSchemaResponseCallback = nullptr;
    _unpublishSchemaResponseCallback = nullptr;
    _schemaNackCallback = nullptr;
    _schemaAdvertisementCallback = nullptr;

    // Asset callbacks
    _assetAdvertiseCallback = nullptr;
    _assetAdvertiseResponseCallback = nullptr;
    _assetWithdrawCallback = nullptr;
    _assetWithdrawResponseCallback = nullptr;
    _assetWithdrawAllCallback = nullptr;
    _assetWithdrawAllResponseCallback = nullptr;
    _assetResolveCallback = nullptr;
    _assetResolveResponseCallback = nullptr;
    _assetResolveBatchCallback = nullptr;
    _assetResolveBatchResponseCallback = nullptr;
    _assetProvideKeyCallback = nullptr;
    _assetProvideKeyResponseCallback = nullptr;
    _assetUploadCallback = nullptr;
    _assetUploadResponseCallback = nullptr;
    _assetFetchCallback = nullptr;
    _assetFetchResponseCallback = nullptr;

    // Chunked upload callbacks
    _assetUploadBeginCallback = nullptr;
    _assetUploadBeginResponseCallback = nullptr;
    _assetUploadChunkCallback = nullptr;
    _assetUploadChunkResponseCallback = nullptr;
    _assetUploadCompleteCallback = nullptr;
    _assetUploadCompleteResponseCallback = nullptr;
    _assetUploadCancelCallback = nullptr;
    _assetUploadCancelResponseCallback = nullptr;

    // Scene management callbacks
    _createSceneCallback = nullptr;
    _createSceneResponseCallback = nullptr;
    _destroySceneCallback = nullptr;
    _destroySceneResponseCallback = nullptr;
    _listAppsCallback = nullptr;
    _listAppsResponseCallback = nullptr;
    _listClientsCallback = nullptr;
    _listClientsResponseCallback = nullptr;
    _disconnectSessionCallback = nullptr;
    _disconnectSessionResponseCallback = nullptr;
    _sessionConnectedCallback = nullptr;
    _sessionDisconnectedCallback = nullptr;
    _listScenesCallback = nullptr;
    _listScenesResponseCallback = nullptr;
    _subscribeLogsCallback = nullptr;
    _subscribeLogsResponseCallback = nullptr;
    _logEntriesCallback = nullptr;
    _closeRequestedCallback = nullptr;
    _killSessionCallback = nullptr;
    _killSessionResponseCallback = nullptr;
    _setSceneEnabledCallback = nullptr;
    _setSceneEnabledResponseCallback = nullptr;
    _addEntityToSceneCallback = nullptr;
    _addEntityToSceneResponseCallback = nullptr;

    // Material system callbacks
    _createMaterialCallback = nullptr;
    _createMaterialResponseCallback = nullptr;
    _updateMaterialPropertyCallback = nullptr;
    _updateMaterialPropertyResponseCallback = nullptr;
    _updateMaterialPropertiesBatchCallback = nullptr;
    _updateMaterialPropertiesBatchResponseCallback = nullptr;
    _materialPropertyUpdateCallback = nullptr;
    _materialSubscribeCallback = nullptr;
    _materialSubscribeResponseCallback = nullptr;
    _materialUnsubscribeCallback = nullptr;
    _materialUnsubscribeResponseCallback = nullptr;
    _getMaterialCallback = nullptr;
    _getMaterialResponseCallback = nullptr;
    _materialResolvedCallback = nullptr;

    // Mesh-material binding callbacks
    _meshMaterialBindingCallback = nullptr;
    _meshMaterialBindingResponseCallback = nullptr;
    _meshMaterialBindingUpdateCallback = nullptr;

    // Shader callbacks
    _getShaderCallback = nullptr;
    _getShaderResponseCallback = nullptr;

    // Permission system callbacks
    _permissionRequestCallback = nullptr;
    _headPosePermissionResponseCallback = nullptr;
    _identityPermissionResponseCallback = nullptr;
    _usernamePermissionResponseCallback = nullptr;
    _hostnamePermissionResponseCallback = nullptr;
    _permissionRevokedCallback = nullptr;
    _permissionRequestCancelledCallback = nullptr;
    _sceneEditPermissionResponseCallback = nullptr;

    // Collaborative edit action callbacks
    _actionOutcomeCallback = nullptr;
    _actionStatusRequestCallback = nullptr;
    _voteRequestCallback = nullptr;
    _voteAnswerCallback = nullptr;
    _propertyRevisionSnapshotCallback = nullptr;

    // Spatial anchoring callbacks
    _registerLandmarkRequestCallback = nullptr;
    _registerLandmarkResponseCallback = nullptr;
    _landmarkObservationCallback = nullptr;
    _landmarkStateUpdateCallback = nullptr;
    _unregisterLandmarkRequestCallback = nullptr;
    _unregisterLandmarkResponseCallback = nullptr;
    _landmarkSnapshotCallback = nullptr;
}

void NetworkSession::handleUnknownSchema(ComponentTypeHash typeHash) {
    // ALWAYS increment unknown schema counter, regardless of policy
    _unknownSchemaDrops.fetch_add(1, std::memory_order_relaxed);

    // ALWAYS emit rate-limited log
    auto& policy = SchemaNackPolicy::instance();
    auto logInterval = std::chrono::milliseconds(policy.getLogIntervalMs());
    if (_logRateLimiter.shouldLog(typeHash, logInterval)) {
        std::string typeHashStr = Networking::toString(typeHash);
        std::string logMessage = "Unknown schema encountered: " + typeHashStr +
                                 " (error: " + std::string(errorToString(NetworkError::SchemaNotFound)) + ")";
        ENTROPY_LOG_WARNING(logMessage);
    }

    // If policy enabled, enqueue NACK feedback asynchronously (non-blocking)
    if (policy.isEnabled()) {
        // sendSchemaNack already handles rate limiting via SchemaNackTracker
        // and uses the non-blocking reliable send path (_connection->send())
        // The send() call enqueues the message without blocking the caller
        sendSchemaNack(typeHash, "Schema not found in registry");
    }
}

ConnectionStats NetworkSession::getStats() const {
    if (!_connection) {
        return ConnectionStats{};
    }
    return _connection->getStats();
}

// ============================================================================
// Async Message Queue Implementation
// ============================================================================
// Decouples the receive thread from message processing. This ensures:
// 1. Slow callbacks don't block the receive thread
// 2. Heartbeat detection works correctly even when app is busy
// 3. Connection can detect broken pipes immediately
// ============================================================================

void NetworkSession::startMessageWorker() {
    bool expected = false;
    if (!_messageWorkerRunning.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        // Already running
        return;
    }

    _messageWorkerThread = std::thread([this]() { messageWorkerLoop(); });

    ENTROPY_LOG_DEBUG(std::format("NetworkSession {}: Message worker thread started", _sessionId));
}

void NetworkSession::stopMessageWorker() {
    bool expected = true;
    if (!_messageWorkerRunning.compare_exchange_strong(expected, false, std::memory_order_acq_rel)) {
        // Not running or already stopping
        return;
    }

    // Wake up the worker thread
    {
        std::lock_guard<std::mutex> lock(_messageQueueMutex);
        _messageQueueCV.notify_one();
    }

    // Wait for worker to finish
    if (_messageWorkerThread.joinable()) {
        _messageWorkerThread.join();
    }

    // Drain any remaining messages (discard since we're shutting down)
    {
        std::lock_guard<std::mutex> lock(_messageQueueMutex);
        _messageQueue.clear();
        _messageQueueBytes = 0;
    }

    ENTROPY_LOG_DEBUG(std::format("NetworkSession {}: Message worker thread stopped", _sessionId));
}

void NetworkSession::messageWorkerLoop() {
    while (_messageWorkerRunning.load(std::memory_order_acquire)) {
        std::shared_ptr<ReceiveFrame> message;

        {
            std::unique_lock<std::mutex> lock(_messageQueueMutex);

            // Wait for messages or shutdown signal
            _messageQueueCV.wait(lock, [this]() {
                return !_messageQueue.empty() || !_messageWorkerRunning.load(std::memory_order_acquire);
            });

            // Check if we should exit
            if (!_messageWorkerRunning.load(std::memory_order_acquire) && _messageQueue.empty()) {
                break;
            }

            // Pop message from queue
            if (!_messageQueue.empty()) {
                message = std::move(_messageQueue.front());
                _messageQueue.pop_front();
                _messageQueueBytes -= message->charge;
            }
        }

        // Process the message outside the lock
        if (message) {
            handleReceivedMessage(message);
        }
    }
}

void NetworkSession::onMessageReceived(std::vector<uint8_t> data) {
    // Check shutdown flag to prevent further processing during destruction
    if (data.empty() || _shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    // Queue the message for the worker thread to process
    // This keeps the receive thread responsive for immediate disconnect detection
    {
        std::lock_guard<std::mutex> lock(_messageQueueMutex);

        if (_shuttingDown.load(std::memory_order_acquire)) {
            return;
        }

        const auto phase = _contractHandshakePhase.load();

        auto frame = std::make_shared<ReceiveFrame>(std::move(data));
        const bool bounded = phase != ContractHandshakePhase::Idle || !_handshakeComplete.load();
        if (bounded) {
            size_t maxPendingBytes = MAX_PENDING_UNNEGOTIATED_BYTES;

            if (phase != ContractHandshakePhase::Idle) {
                if (_contractTransportClosed.load(std::memory_order_acquire)) {
                    return;
                }

                maxPendingBytes = MAX_PENDING_CONTRACT_BYTES;
            }

            // Preserve the order of queued frames and drop the newest at capacity.
            if (_messageQueue.size() >= MAX_PENDING_SESSION_MESSAGES || frame->charge > maxPendingBytes ||
                _messageQueueBytes > maxPendingBytes - frame->charge || !frame->reserveQueue()) {
                return;
            }
        }

        _messageQueue.push_back(std::move(frame));
        _messageQueueBytes += _messageQueue.back()->charge;
    }
    _messageQueueCV.notify_one();
}

void NetworkSession::onConnectionStateChanged(ConnectionState state) {
    // Check shutdown flag to prevent further processing during destruction
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    ConnectionState prevState = _state;
    _state = state;

    if (state == ConnectionState::Disconnected || state == ConnectionState::Failed) {
        _contractTransportClosed.store(true, std::memory_order_release);
    }

    // Invoke disconnect callback immediately when connection dies
    // This enables immediate session cleanup for local IPC instead of waiting for heartbeat timeout
    if ((state == ConnectionState::Disconnected || state == ConnectionState::Failed) &&
        prevState != ConnectionState::Disconnected && prevState != ConnectionState::Failed) {
        DisconnectCallback cb;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            cb = _disconnectCallback;
        }
        if (cb) {
            std::string reason = (state == ConnectionState::Failed) ? "Connection failed" : "Connection closed";
            cb(state, reason);
        }
    }
}

void NetworkSession::handleContractHandshake(capnp::AnyStruct::Reader message, size_t frameSize) {
    _contractHandshakePhase.wait(ContractHandshakePhase::ClientSending);
    auto phase = _contractHandshakePhase.load();
    if (phase == ContractHandshakePhase::Idle) {
        std::lock_guard<std::mutex> lock(_mutex);
        phase = _contractHandshakePhase.load();

        if (phase == ContractHandshakePhase::Idle && !_handshakeRequested && !_legacyHandshakeReceived &&
            !_handshakeComplete) {
            phase = ContractHandshakePhase::ServerHello;
            _contractHandshakePhase.store(phase);
        }
    }

    if (phase == ContractHandshakePhase::Complete || phase == ContractHandshakePhase::PairedPortal ||
        phase == ContractHandshakePhase::CanvasVisit ||
        phase == ContractHandshakePhase::Failed || _handshakeComplete) {
        return;
    }

    if (phase == ContractHandshakePhase::ClientChallenge || phase == ContractHandshakePhase::ClientFinal) {
        failContractHandshake(false, "Peer sent a handshake request during the client contract handshake");
        return;
    }

    try {
        if (phase == ContractHandshakePhase::Idle || frameSize > MAX_CONTRACT_FRAME_SIZE) {
            failContractHandshake(true, "Unexpected or oversized contract handshake request");
            return;
        }

        const auto handshake = message.as<Protocol::Handshake>();
        const auto exchange = handshake.getContractExchange();
        const auto typeText = handshake.getClientType();
        const auto idText = handshake.getClientId();
        const auto manifestText = handshake.getManifest();
        const auto coreText = handshake.getCoreDescriptorDigest();
        const std::string_view clientType(typeText.begin(), typeText.size());
        const std::string_view clientId(idText.begin(), idText.size());
        const std::string_view manifest(manifestText.begin(), manifestText.size());
        const std::string_view coreDigest(coreText.begin(), coreText.size());
        const auto launchId = handshake.getLaunchId();
        const auto token = handshake.getInstanceToken();

        if (_onlyPairedPortal.load() && clientType != "portal") {
            failContractHandshake(true, "Only paired Portals may attach");
            return;
        }

        if (handshake.getProtocolVersion() != CONTRACT_PROTOCOL_VERSION || exchange.size() == 0 ||
            exchange.size() > MAX_CONTRACT_EXCHANGE_SIZE || !validContractText(clientType, MAX_CONTRACT_IDENTIFIER_SIZE) ||
            !validContractText(clientId, MAX_CONTRACT_IDENTIFIER_SIZE) ||
            !validContractText(manifest, MAX_CONTRACT_MANIFEST_SIZE) ||
            !validContractText(coreDigest, MAX_CONTRACT_IDENTIFIER_SIZE) || launchId.size() != 16 ||
            (token.size() != 0 && token.size() != kInstanceTokenSize)) {
            failContractHandshake(true, "Invalid contract handshake request envelope");
            return;
        }

        if (!coreDigest.empty() && coreDigest != _coreDescriptorDigest) {
            failContractHandshake(true, "BuiltInGlobal descriptor digest does not match");
            return;
        }

        const uint8_t capabilities = static_cast<uint8_t>(handshake.getSupportsSchemaMetadata() |
            (handshake.getSupportsSchemaAck() << 1) | (handshake.getSupportsSchemaAdvert() << 2));
        const bool proof = phase == ContractHandshakePhase::ServerProof;
        const auto binding = _connection->contractChannelBinding(false);
        if (binding.failed()) {
            failContractHandshake(true, binding.errorMessage);
            return;
        }

        if (proof) {
            if (binding.value != _contractContext.channelBinding) {
                failContractHandshake(true, "Transport binding changed during the contract handshake");
                return;
            }

            if (clientType != _contractContext.clientType || clientId != _contractContext.clientId ||
                manifest != _contractContext.manifest || coreDigest != _contractContext.coreDescriptorDigest ||
                capabilities != _contractCapabilities ||
                !std::equal(launchId.begin(), launchId.end(), _contractContext.launchId.begin(), _contractContext.launchId.end()) ||
                !std::equal(token.begin(), token.end(), _contractPresentedToken.begin(), _contractPresentedToken.end())) {
                failContractHandshake(true, "Contract handshake request changed its offered identity");
                return;
            }

            if (std::equal(exchange.begin(), exchange.end(), _contractHello.begin(), _contractHello.end())) {
                failContractHandshake(true, "Duplicate contract handshake offer");
                return;
            }
        } else {
            _contractContext.serverSide = true;
            _contractContext.clientType = clientType;
            _contractContext.clientId = clientId;
            _contractContext.launchId.assign(launchId.begin(), launchId.end());
            _contractContext.manifest = manifest;
            _contractContext.coreDescriptorDigest = coreDigest;
            _contractContext.channelBinding = binding.value;
            _contractPresentedToken.assign(token.begin(), token.end());
            _contractContext.instanceToken = _contractPresentedToken;
            _contractCapabilities = capabilities;
            _contractHello.assign(exchange.begin(), exchange.end());

            if (_contractContext.instanceToken.empty() &&
                !(_portalPairingRequired.load() && clientType == "portal")) {
                std::random_device randomDevice;
                _contractContext.instanceToken.resize(kInstanceTokenSize);

                for (auto& tokenByte : _contractContext.instanceToken) {
                    tokenByte = static_cast<uint8_t>(randomDevice());
                }
            }
        }

        std::shared_ptr<const HandshakeExchangeHandler> handler;
        HandshakeAdmissionCallback admit;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            handler = _handshakeExchangeHandler;
            admit = _handshakeAdmissionCallback;
        }

        if (!handler || !admit) {
            failContractHandshake(true, "Canvas does not support this contract handshake");
            return;
        }

        auto step = (*handler)({exchange.begin(), exchange.size()}, _contractContext);
        if (step.failed()) {
            failContractHandshake(true, step.errorMessage, step.error);
            return;
        }

        if (step.value.complete != proof || step.value.reply.empty() ||
            (step.value.pairedPortal && (!proof || clientType != "portal" || !_portalPairingRequired.load())) ||
            (proof && clientType == "portal" && _portalPairingRequired.load() && !step.value.pairedPortal) ||
            step.value.reply.size() > MAX_CONTRACT_EXCHANGE_SIZE) {
            failContractHandshake(true, "Invalid contract handshake stage or reply size");
            return;
        }

        if (proof) {
            auto admission = admit(_contractContext);
            if (admission.failed()) {
                failContractHandshake(true, admission.errorMessage, admission.error);
                return;
            }
            if (step.value.pairedPortal && _contractContext.instanceToken.empty()) {
                std::random_device randomDevice;
                _contractContext.instanceToken.resize(kInstanceTokenSize);
                for (auto& tokenByte : _contractContext.instanceToken) {
                    tokenByte = static_cast<uint8_t>(randomDevice());
                }
            }
        } else {
            _contractHandshakePhase.store(ContractHandshakePhase::ServerProof);
        }

        const auto sent = sendContractHandshakeResponse(step.value.reply, proof, {});
        if (sent.failed()) {
            failContractHandshake(true, sent.errorMessage);
            return;
        }

        if (proof) {
            completeContractHandshake(step.value.pairedPortal, step.value.canvasVisit);
        }
    } catch (const std::exception&) {
        if (!_handshakeComplete) {
            failContractHandshake(true, "Could not process contract handshake request");
        } else {
            throw;
        }
    }
}

void NetworkSession::handleContractHandshakeResponse(capnp::AnyStruct::Reader message, size_t frameSize) {
    _contractHandshakePhase.wait(ContractHandshakePhase::ClientSending);
    const auto phase = _contractHandshakePhase.load();
    if (phase != ContractHandshakePhase::ClientChallenge && phase != ContractHandshakePhase::ClientFinal) {
        return;
    }

    try {
        if (frameSize > MAX_CONTRACT_FRAME_SIZE) {
            failContractHandshake(false, "Contract handshake response is too large");
            return;
        }

        const auto response = message.as<Protocol::HandshakeResponse>();
        const auto exchange = response.getContractExchange();
        const auto error = response.getErrorMessage();

        if (exchange.size() == 0) {
            if (!response.getSuccess() && error.size() != 0 && error.size() <= 512) {
                auto errorCode = NetworkError::HandshakeFailed;
                if (response.getRetryableCapacity()) {
                    errorCode = NetworkError::WouldBlock;
                }

                failContractHandshake(false, std::string(error.begin(), error.size()), errorCode);
            } else {
                failContractHandshake(false, "Peer did not return a contract handshake response");
            }

            return;
        }

        const bool finalResponse = phase == ContractHandshakePhase::ClientFinal;
        const auto responseDigest = response.getCoreDescriptorDigest();
        const auto responseToken = response.getInstanceToken();

        if (exchange.size() > MAX_CONTRACT_EXCHANGE_SIZE || error.size() != 0 || response.getRetryableCapacity() ||
            response.getSuccess() != finalResponse ||
            (responseToken.size() != kInstanceTokenSize &&
             !(_portalPairingRequired.load() && _contractContext.clientType == "portal" &&
               !finalResponse && responseToken.size() == 0)) ||
            !response.getSupportsSchemaMetadata() || !response.getSupportsSchemaAck() ||
            !response.getSupportsSchemaAdvert() ||
            std::string_view(responseDigest.begin(), responseDigest.size()) != _contractContext.coreDescriptorDigest ||
            (!_contractContext.instanceToken.empty() && !(responseToken.size() == 0 && !finalResponse &&
              _portalPairingRequired.load() && _contractContext.clientType == "portal") &&
             !std::equal(responseToken.begin(), responseToken.end(), _contractContext.instanceToken.begin(),
                         _contractContext.instanceToken.end()))) {
            failContractHandshake(false, "Invalid contract handshake response stage, digest, or token");
            return;
        }

        std::shared_ptr<const HandshakeExchangeHandler> handler;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            handler = _handshakeExchangeHandler;
        }

        if (!handler) {
            failContractHandshake(false, "No contract handshake exchange handler installed");
            return;
        }

        const auto binding = _connection->contractChannelBinding(true);
        if (binding.failed()) {
            failContractHandshake(false, binding.errorMessage);
            return;
        }

        if (binding.value != _contractContext.channelBinding) {
            failContractHandshake(false, "Transport binding changed during the contract handshake");
            return;
        }

        if (!(_portalPairingRequired.load() && _contractContext.clientType == "portal")) {
            _contractContext.instanceToken.assign(responseToken.begin(), responseToken.end());
        }
        auto step = (*handler)({exchange.begin(), exchange.size()}, _contractContext);
        if (step.failed()) {
            failContractHandshake(false, step.errorMessage);
            return;
        }

        if (step.value.complete != finalResponse || step.value.reply.empty() != finalResponse ||
            (step.value.pairedPortal && (!finalResponse || _contractContext.clientType != "portal" ||
                                         !_portalPairingRequired.load())) ||
            (finalResponse && _contractContext.clientType == "portal" && _portalPairingRequired.load() &&
             !step.value.pairedPortal) ||
            step.value.reply.size() > MAX_CONTRACT_EXCHANGE_SIZE) {
            failContractHandshake(false, "Invalid contract handshake stage or reply size");
            return;
        }

        if (finalResponse) {
            _contractContext.instanceToken.assign(responseToken.begin(), responseToken.end());
            completeContractHandshake(step.value.pairedPortal, step.value.canvasVisit);
            return;
        }

        _contractHandshakePhase.store(ContractHandshakePhase::ClientFinal);
        const auto sent = sendHandshakeRequest(_contractContext.clientType, _contractContext.clientId,
                                               _contractContext.launchId, _contractPresentedToken,
                                               _contractContext.manifest, step.value.reply);
        if (sent.failed()) {
            failContractHandshake(false, sent.errorMessage);
        }
    } catch (const std::exception&) {
        if (!_handshakeComplete) {
            failContractHandshake(false, "Could not process contract handshake response");
        } else {
            throw;
        }
    }
}

Result<void> NetworkSession::sendContractHandshakeResponse(const std::vector<uint8_t>& reply, bool complete,
                                                            const std::string& refusal, bool retryableCapacity) {
    const auto writeResponse = [&](Protocol::HandshakeResponse::Builder response) {
        response.setSuccess(complete);
        response.setServerId(_sessionId);
        if (!refusal.empty()) {
            response.setErrorMessage(refusal);
            response.setRetryableCapacity(retryableCapacity);
        } else {
            response.setContractExchange(kj::arrayPtr(reply.data(), reply.size()));
            if (complete || !_portalPairingRequired.load() || _contractContext.clientType != "portal") {
                response.setInstanceToken(kj::arrayPtr(_contractContext.instanceToken.data(), _contractContext.instanceToken.size()));
            }
            response.setCoreDescriptorDigest(_contractContext.coreDescriptorDigest);
            response.setSupportsSchemaMetadata((_contractCapabilities & 1) != 0);
            response.setSupportsSchemaAck((_contractCapabilities & 2) != 0);
            response.setSupportsSchemaAdvert((_contractCapabilities & 4) != 0);
        }
    };
    std::shared_ptr<const SessionProtocolCodec> codec;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        codec = _sessionProtocolCodec;
    }
    if (codec) {
        auto encoded = codec->encode(SessionProtocolKind::Reply, [&](capnp::AnyStruct::Builder body) {
            writeResponse(body.as<Protocol::HandshakeResponse>());
        });
        if (encoded.failed()) {
            return Result<void>::err(encoded.error, encoded.errorMessage);
        }
        return _connection->send(encoded.value);
    }

    capnp::MallocMessageBuilder builder;
    writeResponse(Protocol::PlatformMessage::init(builder).initHandshakeResponse());

    const auto serialized = serialize(builder);
    if (serialized.failed()) {
        return Result<void>::err(serialized.error, serialized.errorMessage);
    }

    return _connection->send(serialized.value);
}

void NetworkSession::failContractHandshake(bool serverSide, const std::string& reason, NetworkError error) {
    if (_contractHandshakePhase.exchange(ContractHandshakePhase::Failed) == ContractHandshakePhase::Failed) {
        return;
    }

    std::string refusal = reason.substr(0, 512);
    if (refusal.empty()) {
        refusal = "Contract handshake refused";
    }

    _contractContext = {};
    _contractPresentedToken = std::vector<uint8_t>{};
    _contractHello = std::vector<uint8_t>{};
    {
        const std::lock_guard lock(_mutex);
        _handshakeExchangeHandler.reset();
        _handshakeAdmissionCallback = {};
    }

    if (serverSide) {
        ENTROPY_LOG_WARNING_CAT("NetworkSession", std::format("Contract handshake refused: {}", refusal));
        const bool retryableCapacity = error == NetworkError::WouldBlock || error == NetworkError::RegistryFull;
        const auto sent = sendContractHandshakeResponse({}, false, refusal, retryableCapacity);
        if (sent.failed()) {
            ENTROPY_LOG_WARNING_CAT("NetworkSession", std::format("Could not send handshake refusal: {}", sent.errorMessage));
        }

        return;
    }

    ErrorCallback callback;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        callback = _errorCallback;
    }

    if (!_shuttingDown.load() && callback) {
        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
        KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
        callback(error, refusal);
    }

    disconnect();
}

void NetworkSession::completeContractHandshake(bool pairedPortal, bool canvasVisit) {
    auto context = std::move(_contractContext);
    _pairedPortalServerSide.store(context.serverSide);
    _contractPresentedToken = std::vector<uint8_t>{};
    _contractHello = std::vector<uint8_t>{};
    HandshakeCallback callback;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        callback = _handshakeCallback;
        _handshakeExchangeHandler.reset();
        _handshakeAdmissionCallback = nullptr;
    }

    if (pairedPortal) {
        _contractHandshakePhase.store(ContractHandshakePhase::PairedPortal);
    } else if (canvasVisit) {
        _contractHandshakePhase.store(ContractHandshakePhase::CanvasVisit);
    } else {
        _contractHandshakePhase.store(ContractHandshakePhase::Complete);
    }
    _handshakeComplete.store(true);

    if (pairedPortal && context.serverSide && _schemaRegistry) {
        for (const auto& schema : _schemaRegistry->getPublicSchemas()) {
            auto result = sendSchemaAdvertisement(schema.typeHash, schema.appId, schema.componentName, schema.schemaVersion);
            if (result.failed()) {
                ENTROPY_LOG_WARNING_CAT("NetworkSession", std::format("Failed to auto-send schema {}.{}: {}",
                                                                       schema.appId, schema.componentName, result.errorMessage));
            }
        }
    }

    if (!_shuttingDown.load() && callback) {
        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
        KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
        callback(context.clientType, context.clientId, context.launchId, context.instanceToken, context.manifest);
    }
}

void NetworkSession::handleHeartbeat(uint64_t timestamp) {
    const auto now = std::chrono::steady_clock::now();
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    _lastHeartbeatReceivedMs.store(static_cast<uint64_t>(nowMs), std::memory_order_relaxed);
    sendHeartbeatResponse(timestamp);
    _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
    KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
    if (!_shuttingDown.load(std::memory_order_acquire) && _heartbeatCallback) {
        _heartbeatCallback(timestamp);
    }
}

void NetworkSession::handleHeartbeatResponse(uint64_t timestamp, uint64_t serverTime) {
    _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
    KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
    if (!_shuttingDown.load(std::memory_order_acquire) && _heartbeatResponseCallback) {
        _heartbeatResponseCallback(timestamp, serverTime);
    }
}

void NetworkSession::handleReceivedMessage(const std::shared_ptr<ReceiveFrame>& received) {
    // Check shutdown flag with acquire ordering - if true, we see all callback clears
    if (_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    if (_contractTransportClosed.load(std::memory_order_acquire) &&
        _contractHandshakePhase.load() != ContractHandshakePhase::Idle) {
        return;
    }

    const auto& wireBytes = received->bytes;
    try {
        if (wireBytes.size() % sizeof(capnp::word) != 0) {
            ENTROPY_LOG_WARNING(std::format("handleReceivedMessage: Invalid word count ({} bytes)", wireBytes.size()));
            _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
            if (!_shuttingDown.load(std::memory_order_acquire) && _errorCallback) {
                _errorCallback(NetworkError::DeserializationFailed, "Buffer size not aligned to word boundary");
            }
            _activeCallbacks.fetch_sub(1, std::memory_order_release);
            return;
        }

        const auto count = wireBytes.size() / sizeof(capnp::word);
        auto* begin = reinterpret_cast<const capnp::word*>(wireBytes.data());
        if (reinterpret_cast<uintptr_t>(wireBytes.data()) % alignof(capnp::word) != 0) {
            received->aligned = kj::heapArray<capnp::word>(count);
            std::memcpy(received->aligned.begin(), wireBytes.data(), wireBytes.size());
            begin = received->aligned.begin();
        }
        const auto words = kj::arrayPtr(begin, count);
        std::shared_ptr<const SessionProtocolCodec> codec;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            codec = _sessionProtocolCodec;
        }
        capnp::ReaderOptions options;
        if (_contractHandshakePhase.load() != ContractHandshakePhase::Idle) {
            options.traversalLimitInWords = 4 * MAX_CONTRACT_RELAY_FRAME_SIZE / sizeof(capnp::word);
            options.nestingLimit = 32;
        }
        if (codec) {
            capnp::ReaderOptions classificationOptions;
            classificationOptions.traversalLimitInWords = 4 * MAX_CONTRACT_RELAY_FRAME_SIZE / sizeof(capnp::word);
            classificationOptions.nestingLimit = 32;
            capnp::FlatArrayMessageReader classificationReader(words, classificationOptions);
            auto decoded = codec->decode(classificationReader);
            _contractHandshakePhase.wait(ContractHandshakePhase::ClientSending);
            const auto initialPhase = _contractHandshakePhase.load();
            const bool serverSide = initialPhase != ContractHandshakePhase::ClientSending &&
                                    initialPhase != ContractHandshakePhase::ClientChallenge &&
                                    initialPhase != ContractHandshakePhase::ClientFinal;
            if (decoded.failed()) {
                if (_handshakeComplete.load()) {
                    disconnect();
                    return;
                }
                failContractHandshake(serverSide, decoded.errorMessage, NetworkError::HandshakeFailed);
                return;
            }
            if (decoded.value) {
                const auto frame = *decoded.value;
                size_t maximumFrameSize = MAX_CONTRACT_FRAME_SIZE;
                if (frame.kind == SessionProtocolKind::StateSnapshot || frame.kind == SessionProtocolKind::StateStream) {
                    maximumFrameSize = MAX_CONTRACT_STATE_FRAME_SIZE;
                }
                if (wireBytes.size() > maximumFrameSize || classificationReader.getEnd() != words.end()) {
                    if (_handshakeComplete.load()) {
                        disconnect();
                        return;
                    }
                    failContractHandshake(serverSide, "Invalid session protocol frame size");
                    return;
                }
                const auto phase = _contractHandshakePhase.load();
                switch (frame.kind) {
                    case SessionProtocolKind::StateSnapshot: {
                        const auto& state = frame.state;
                        if (phase != ContractHandshakePhase::Complete || !_handshakeComplete.load() ||
                            _contractTransportClosed.load(std::memory_order_acquire) ||
                            !validContractStateValue(state.resource, state.audience, state.payload.size(), state.removed)) {
                            return;
                        }
                        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                        KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                        ContractStateSnapshotCallback callback;
                        {
                            const std::lock_guard lock(_mutex);
                            if (!_shuttingDown.load(std::memory_order_acquire)) {
                                callback = _contractStateSnapshotCallback;
                            }
                        }
                        if (callback && (state.payload.empty() || received->retain(_retainedFrameBytes))) {
                            callback({state.operationId, std::string(state.resource), std::string(state.audience),
                                      ContractPayload(received, state.payload), state.removed});
                        }
                        return;
                    }
                    case SessionProtocolKind::StateStream: {
                        const auto& state = frame.state;
                        const auto streamKind = static_cast<ContractStateStreamKind>(state.kind);
                        if (phase != ContractHandshakePhase::Complete || !_handshakeComplete.load() ||
                            _contractTransportClosed.load(std::memory_order_acquire) || !state.operationId ||
                            !validContractStateStream(streamKind, state.generation, state.revision, state.requestId,
                                                      state.resource, state.audience, state.payload.size())) {
                            return;
                        }
                        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                        KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                        ContractStateStreamCallback callback;
                        {
                            const std::lock_guard lock(_mutex);
                            if (!_shuttingDown.load(std::memory_order_acquire)) {
                                callback = _contractStateStreamCallback;
                            }
                        }
                        if (callback && (state.payload.empty() || received->retain(_retainedFrameBytes))) {
                            bool removed = streamKind == ContractStateStreamKind::Remove || streamKind == ContractStateStreamKind::Withdraw;
                            if (streamKind == ContractStateStreamKind::Baseline && state.payload.empty()) {
                                removed = true;
                            }
                            ContractStateSnapshot snapshot{state.operationId, std::string(state.resource), std::string(state.audience),
                                                           ContractPayload(received, state.payload), removed, state.generation, state.revision};
                            callback({std::move(snapshot), streamKind, state.generation, state.revision, state.requestId, std::nullopt});
                        }
                        return;
                    }
                    case SessionProtocolKind::Hello:
                        handleContractHandshake(frame.body, wireBytes.size());
                        return;
                    case SessionProtocolKind::Reply:
                        if (phase == ContractHandshakePhase::ServerHello || phase == ContractHandshakePhase::ServerProof) {
                            failContractHandshake(true, "Peer sent a handshake response during the server contract handshake");
                            return;
                        }
                        handleContractHandshakeResponse(frame.body, wireBytes.size());
                        return;
                    case SessionProtocolKind::Heartbeat: {
                        if ((phase != ContractHandshakePhase::Complete && phase != ContractHandshakePhase::CanvasVisit) || !_handshakeComplete.load()) {
                            return;
                        }
                        handleHeartbeat(frame.body.as<Protocol::Heartbeat>().getTimestamp());
                        return;
                    }
                    case SessionProtocolKind::HeartbeatResponse: {
                        if ((phase != ContractHandshakePhase::Complete && phase != ContractHandshakePhase::CanvasVisit) || !_handshakeComplete.load()) {
                            return;
                        }
                        const auto response = frame.body.as<Protocol::HeartbeatResponse>();
                        handleHeartbeatResponse(response.getTimestamp(), response.getServerTime());
                        return;
                    }
                }
                if (_handshakeComplete.load()) {
                    disconnect();
                } else {
                    failContractHandshake(serverSide, "Unknown session protocol message");
                }
                return;
            }
        }
        capnp::FlatArrayMessageReader reader(words, options);
        auto message = Protocol::PlatformMessage::read(reader);
        const auto kind = message.which();
        const auto phase = _contractHandshakePhase.load();

        if (_onlyPairedPortal.load()) {
            if (kind == Protocol::PlatformMessage::HANDSHAKE || kind == Protocol::PlatformMessage::HANDSHAKE_RESPONSE) {
                disconnect();
                return;
            }

            if (phase != ContractHandshakePhase::PairedPortal || !_handshakeComplete.load()) {
                return;
            }
        }

        if (codec && phase != ContractHandshakePhase::Idle && phase != ContractHandshakePhase::PairedPortal &&
            (kind == Protocol::PlatformMessage::HANDSHAKE || kind == Protocol::PlatformMessage::HANDSHAKE_RESPONSE ||
             kind == Protocol::PlatformMessage::HEARTBEAT || kind == Protocol::PlatformMessage::HEARTBEAT_RESPONSE)) {
            return;
        }

        const bool contractRelay = kind == Protocol::PlatformMessage::CONTRACT_RELAY_STREAM;
        const bool contractAsset = kind == Protocol::PlatformMessage::CONTRACT_ASSET_REQUEST || kind == Protocol::PlatformMessage::CONTRACT_ASSET_RESPONSE;
        const bool contractCommand = kind == Protocol::PlatformMessage::CONTRACT_COMMAND;
        const bool portalAsset = kind == Protocol::PlatformMessage::PORTAL_ASSET_RANGE_REQUEST ||
                                 kind == Protocol::PlatformMessage::PORTAL_ASSET_RANGE_RESPONSE;
        const bool visitRequest = kind == Protocol::PlatformMessage::PORTAL_VISIT_REQUEST;
        const bool visitResult = kind == Protocol::PlatformMessage::PORTAL_VISIT_RESULT;
        const bool sceneRequest = kind == Protocol::PlatformMessage::VISIT_SCENE_REQUEST;
        const bool sceneSnapshot = kind == Protocol::PlatformMessage::VISIT_SCENE_SNAPSHOT;
        const bool scenePublication = kind == Protocol::PlatformMessage::VISIT_SCENE_PUBLICATION;
        if (contractRelay || contractAsset || contractCommand) {
            if ((!contractCommand && phase != ContractHandshakePhase::Complete) || !_handshakeComplete.load() ||
                _contractTransportClosed.load(std::memory_order_acquire) ||
                (contractRelay && wireBytes.size() > MAX_CONTRACT_RELAY_FRAME_SIZE) ||
                (contractAsset && wireBytes.size() > MAX_CONTRACT_ASSET_FRAME_SIZE) ||
                (contractCommand && wireBytes.size() > MAX_CONTRACT_COMMAND_FRAME_SIZE) ||
                reader.getEnd() != words.end()) {
                return;
            }
        } else if (portalAsset) {
            const bool assetRequest = kind == Protocol::PlatformMessage::PORTAL_ASSET_RANGE_REQUEST;
            const bool visitDirection = phase == ContractHandshakePhase::CanvasVisit &&
                _pairedPortalServerSide.load() == assetRequest;
            if ((!visitDirection && phase != ContractHandshakePhase::Idle && phase != ContractHandshakePhase::PairedPortal) ||
                !_handshakeComplete.load() ||
                _contractTransportClosed.load(std::memory_order_acquire) ||
                wireBytes.size() > MAX_CONTRACT_ASSET_FRAME_SIZE || reader.getEnd() != words.end()) {
                return;
            }
        } else if (sceneRequest || sceneSnapshot || scenePublication) {
            const bool visitDirection = phase == ContractHandshakePhase::CanvasVisit &&
                _pairedPortalServerSide.load() == sceneRequest && !scenePublication;
            const bool appDirection = phase == ContractHandshakePhase::Idle &&
                _pairedPortalServerSide.load() && scenePublication;
            if ((!visitDirection && !appDirection) || !_handshakeComplete.load() ||
                _contractTransportClosed.load(std::memory_order_acquire) ||
                wireBytes.size() > MAX_VISIT_SCENE_FRAME_BYTES || reader.getEnd() != words.end()) {
                return;
            }
        } else if (visitRequest || visitResult) {
            if (phase != ContractHandshakePhase::PairedPortal || !_handshakeComplete.load() ||
                _pairedPortalServerSide.load() != visitRequest || _contractTransportClosed.load(std::memory_order_acquire) ||
                wireBytes.size() > MAX_VISIT_FRAME_BYTES || reader.getEnd() != words.end()) {
                return;
            }
        } else if (kind != Protocol::PlatformMessage::HANDSHAKE && kind != Protocol::PlatformMessage::HANDSHAKE_RESPONSE) {
            if (phase == ContractHandshakePhase::Complete) {
                if (kind != Protocol::PlatformMessage::HEARTBEAT && kind != Protocol::PlatformMessage::HEARTBEAT_RESPONSE) {
                    return;
                }
            } else if (phase != ContractHandshakePhase::Idle && phase != ContractHandshakePhase::PairedPortal) {
                return;
            } else if (!_handshakeComplete) {
                std::lock_guard<std::mutex> lock(_mutex);
                if (_portalPairingRequired.load() || _handshakeExchangeHandler ||
                    _contractHandshakePhase.load() != ContractHandshakePhase::Idle) {
                    return;
                }
            }
        }

        // Dispatch based on message type
        switch (kind) {
            case Protocol::PlatformMessage::VISIT_SCENE_REQUEST: {
                const auto wire = message.getVisitSceneRequest();
                const auto toString = [](capnp::Text::Reader value) { return std::string(value.begin(), value.size()); };
                VisitSceneRequest request{{toString(wire.getAppId()), wire.getOperationId(), toString(wire.getResource()), toString(wire.getAudience())}, wire.getRequestId()};
                if (!request.requestId || !validVisitSceneScope(request.scope)) {
                    return;
                }
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                VisitSceneRequestCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _visitSceneRequestCallback;
                    }
                }
                if (callback) {
                    callback(std::move(request));
                }
                break;
            }
            case Protocol::PlatformMessage::VISIT_SCENE_SNAPSHOT: {
                const auto wire = message.getVisitSceneSnapshot();
                const auto request = wire.getRequest();
                const auto toString = [](capnp::Text::Reader value) { return std::string(value.begin(), value.size()); };
                VisitSceneSnapshot snapshot;
                snapshot.scope = {toString(request.getAppId()), request.getOperationId(), toString(request.getResource()), toString(request.getAudience())};
                snapshot.requestId = request.getRequestId();
                snapshot.revision = wire.getRevision();
                snapshot.removed = wire.getRemoved();
                snapshot.publicationGeneration = wire.getPublicationGeneration();
                snapshot.schemaDigest = toString(wire.getSchemaDigest());
                snapshot.permission = toString(wire.getPermission());
                snapshot.nativeId = wire.getNativeId();
                snapshot.label = toString(wire.getLabel());
                const auto uuid = wire.getUuid();
                const auto translation = wire.getTranslation();
                const auto rotation = wire.getRotation();
                const auto scale = wire.getScale();
                const auto mesh = wire.getMesh();
                const auto meshField = wire.getMeshField();
                if ((!snapshot.removed && (uuid.size() != 16 || translation.size() != 3 || rotation.size() != 4 || scale.size() != 3)) ||
                    (snapshot.removed && (uuid.size() || translation.size() || rotation.size() || scale.size() || mesh.size())) ||
                    (mesh.size() && mesh.size() != 32) || meshField.size() > MAX_CONTRACT_ASSET_FIELD_DEPTH) {
                    return;
                }

                for (const auto ordinal : meshField) {
                    snapshot.meshField.push_back(ordinal);
                }

                if (!snapshot.removed) {
                    std::copy(uuid.begin(), uuid.end(), snapshot.uuid.begin());
                    std::copy(translation.begin(), translation.end(), snapshot.translation.begin());
                    std::copy(rotation.begin(), rotation.end(), snapshot.rotation.begin());
                    std::copy(scale.begin(), scale.end(), snapshot.scale.begin());
                    if (mesh.size()) {
                        snapshot.mesh.emplace();
                        std::copy(mesh.begin(), mesh.end(), snapshot.mesh->begin());
                    }
                }
                if (!readVisitCommands(wire, snapshot.commands, false) || !validVisitSceneSnapshot(snapshot)) {
                    return;
                }
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                VisitSceneSnapshotCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _visitSceneSnapshotCallback;
                    }
                }
                if (callback) {
                    callback(std::move(snapshot));
                }
                break;
            }
            case Protocol::PlatformMessage::VISIT_SCENE_PUBLICATION: {
                const auto wire = message.getVisitScenePublication();
                const auto toString = [](capnp::Text::Reader value) { return std::string(value.begin(), value.size()); };
                const auto meshField = wire.getMeshField();
                VisitScenePublication publication{
                    wire.getNativeId(), wire.getOperationId(), toString(wire.getResource()),
                    toString(wire.getAudience()), wire.getRemoved(), {}
                };
                if (!publication.nativeId || !publication.operationId ||
                    meshField.size() > MAX_CONTRACT_ASSET_FIELD_DEPTH ||
                    !readVisitCommands(wire, publication.commands, true) ||
                    (publication.removed && (meshField.size() != 0 || !publication.commands.empty())) ||
                    !validContractStateSnapshot(publication.resource, publication.audience, sizeof(capnp::word))) {
                    return;
                }

                for (const auto ordinal : meshField) {
                    publication.meshField.push_back(ordinal);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                VisitScenePublicationCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _visitScenePublicationCallback;
                    }
                }
                if (callback) {
                    callback(std::move(publication));
                }
                break;
            }
            case Protocol::PlatformMessage::PORTAL_VISIT_REQUEST: {
                const auto frame = message.getPortalVisitRequest();
                const auto venue = frame.getVenueId();
                const std::string_view venueId(venue.begin(), venue.size());
                if (frame.getRequestId() == 0 || !isValidVisitVenueId(venueId)) {
                    return;
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                VisitRequestCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _visitRequestCallback;
                    }
                }

                if (callback) {
                    callback(frame.getRequestId(), std::string(venueId));
                }

                break;
            }
            case Protocol::PlatformMessage::PORTAL_VISIT_RESULT: {
                const auto frame = message.getPortalVisitResult();
                const auto venue = frame.getVenueId();
                const auto resultDetail = frame.getDetail();
                const std::string_view venueId(venue.begin(), venue.size());
                const std::string_view detail(resultDetail.begin(), resultDetail.size());
                if (frame.getRequestId() == 0 || !isValidVisitVenueId(venueId) || !validVisitText(detail, MAX_VISIT_DETAIL_BYTES)) {
                    return;
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                VisitResultCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _visitResultCallback;
                    }
                }

                if (callback) {
                    callback(frame.getRequestId(), std::string(venueId), frame.getAccepted(), std::string(detail));
                }

                break;
            }
            case Protocol::PlatformMessage::CONTRACT_COMMAND: {
                const auto wire = message.getContractCommand();
                const auto textView = [](capnp::Text::Reader value) {
                    return std::string_view(value.begin(), value.size());
                };
                const auto commandKind = static_cast<ContractCommandKind>(wire.getKind());
                const auto status = static_cast<ContractCommandStatus>(wire.getStatus());
                const auto targetCanvas = textView(wire.getTargetCanvas());
                const auto targetApp = textView(wire.getTargetApp());
                const auto schemaDigest = textView(wire.getSchemaDigest());
                const auto resource = textView(wire.getResource());
                const auto audience = textView(wire.getAudience());
                const auto originCanvas = textView(wire.getOriginCanvas());
                const auto callerApp = textView(wire.getCallerApp());
                const auto callerPrincipal = textView(wire.getCallerPrincipal());
                const auto callerInstance = textView(wire.getCallerInstance());
                const auto payload = wire.getPayload();
                const auto callerDigest = textView(wire.getCallerDigest());
                const auto callerSignature = wire.getCallerSignature();
                const auto callerPublisher = textView(wire.getCallerPublisher());
                const auto actor = static_cast<ContractCommandActor>(wire.getActor());
                const auto uuid = wire.getEntityUuid();
                std::optional<InputState> input;
                if (wire.hasInput()) {
                    const auto state = wire.getInput();
                    if ((!state.getButtonsKnown() && state.getButtons()) ||
                        (!state.getModifiersKnown() && state.getModifiers())) {
                        return;
                    }

                    input.emplace();
                    if (state.hasPosition()) {
                        const auto position = state.getPosition();
                        input->position = glm::vec3(position.getX(), position.getY(), position.getZ());
                    }
                    input->method = static_cast<InputMethod>(state.getMethod());
                    input->phase = static_cast<InputPhase>(state.getPhase());
                    if (const auto button = state.getChangedButton()) {
                        input->changedButton = static_cast<InputButton>(button);
                    }
                    if (state.getButtonsKnown()) {
                        input->buttons = state.getButtons();
                    }
                    if (state.getModifiersKnown()) {
                        input->modifiers = state.getModifiers();
                    }

                    if (state.hasRightTrigger()) {
                        input->rightTrigger = state.getRightTrigger().getValue();
                    }
                }
                const auto inputGrantId = wire.getInputGrantId();
                const auto inputKind = static_cast<InputKind>(wire.getInputKind());
                if (!allowsContractCommand(actor, commandKind, status, false) ||
                    !validContractCommand(commandKind, status, wire.getRequestId(), wire.getOperationId(),
                                          wire.getExpiresAtUnixMs(), payload.size(),
                                          {targetCanvas, targetApp, resource, audience}, schemaDigest,
                                          {originCanvas, callerApp, callerPrincipal}, callerInstance,
                                          callerDigest, callerSignature.size(), callerPublisher, wire.getRetryAfterMs(),
                                          actor, wire.getStateOperationId(), wire.getNativeId(), wire.getPublicationGeneration(),
                                          {uuid.begin(), uuid.size()}, input, inputGrantId, inputKind)) {
                    return;
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                ContractCommandCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _contractCommandCallback;
                    }
                }

                if (callback && (payload.size() == 0 || received->retain(_retainedFrameBytes))) {
                    std::array<uint8_t, 16> entityUuid{};
                    std::copy(uuid.begin(), uuid.end(), entityUuid.begin());
                    callback({
                        .kind = commandKind,
                        .status = status,
                        .requestId = wire.getRequestId(),
                        .operationId = wire.getOperationId(),
                        .targetCanvas = std::string(targetCanvas),
                        .targetApp = std::string(targetApp),
                        .schemaDigest = std::string(schemaDigest),
                        .resource = std::string(resource),
                        .audience = std::string(audience),
                        .originCanvas = std::string(originCanvas),
                        .callerApp = std::string(callerApp),
                        .callerPrincipal = std::string(callerPrincipal),
                        .callerInstance = std::string(callerInstance),
                        .payload = ContractPayload(received, {payload.begin(), payload.size()}),
                        .callerDigest = std::string(callerDigest),
                        .callerSignature = std::vector<uint8_t>(callerSignature.begin(), callerSignature.end()),
                        .callerPublisher = std::string(callerPublisher),
                        .retryAfterMs = wire.getRetryAfterMs(),
                        .expiresAtUnixMs = wire.getExpiresAtUnixMs(),
                        .actor = actor,
                        .stateOperationId = wire.getStateOperationId(),
                        .nativeId = wire.getNativeId(),
                        .publicationGeneration = wire.getPublicationGeneration(),
                        .entityUuid = entityUuid,
                        .input = std::move(input),
                        .inputGrantId = inputGrantId,
                        .inputKind = inputKind
                    });
                }

                break;
            }

            case Protocol::PlatformMessage::CONTRACT_ASSET_REQUEST: {
                const auto frame = message.getContractAssetRequest();
                const auto resource = frame.getResource();
                const auto audience = frame.getAudience();
                const auto field = frame.getField();
                const auto assetId = frame.getAssetId();
                if (!frame.getRequestId() || field.size() == 0 || field.size() > MAX_CONTRACT_ASSET_FIELD_DEPTH ||
                    assetId.size() != 32 || !validContractStateSnapshot(
                        std::string_view(resource.begin(), resource.size()), std::string_view(audience.begin(), audience.size()), sizeof(capnp::word))) {
                    return;
                }
                ContractAssetRequest request{frame.getRequestId(), frame.getOperationId(),
                    std::string(resource.begin(), resource.size()), std::string(audience.begin(), audience.size()), {}, {}, frame.getOffset()};
                for (auto value : field) {
                    request.field.push_back(value);
                }
                std::copy(assetId.begin(), assetId.end(), request.assetId.begin());
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                ContractAssetRequestCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _contractAssetRequestCallback;
                    }
                }
                if (callback) {
                    callback(std::move(request));
                }
                break;
            }
            case Protocol::PlatformMessage::PORTAL_ASSET_RANGE_REQUEST: {
                const auto frame = message.getPortalAssetRangeRequest();
                const auto textView = [](capnp::Text::Reader value) {
                    return std::string_view(value.begin(), value.size());
                };
                const auto origin = textView(frame.getOrigin());
                const auto appId = textView(frame.getAppId());
                const auto schemaDigest = textView(frame.getSchemaDigest());
                const auto resource = textView(frame.getResource());
                const auto audience = textView(frame.getAudience());
                const auto field = frame.getField();
                const auto assetId = frame.getAssetId();
                const auto byId = frame.getById();
                const auto publicationGeneration = frame.getPublicationGeneration();
                if (!validPortalAssetRangeRequest(frame.getRequestId(), frame.getOperationId(), origin, appId,
                                                  schemaDigest, resource, audience, field.size(),
                                                  {assetId.begin(), assetId.size()}, byId, publicationGeneration,
                                                  phase == ContractHandshakePhase::CanvasVisit)) {
                    return;
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                PortalAssetRangeRequestCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _portalAssetRangeRequestCallback;
                    }
                }

                if (callback) {
                    PortalAssetRangeRequest request;
                    request.share.origin = origin;
                    request.share.appId = appId;
                    request.share.schemaDigest = schemaDigest;
                    request.share.resource = resource;
                    request.share.audience = audience;
                    request.share.operationId = frame.getOperationId();
                    request.share.publicationGeneration = publicationGeneration;
                    request.share.field.reserve(field.size());
                    for (auto ordinal : field) {
                        request.share.field.push_back(ordinal);
                    }

                    std::copy(assetId.begin(), assetId.end(), request.assetId.begin());
                    request.requestId = frame.getRequestId();
                    request.offset = frame.getOffset();
                    request.byId = byId;
                    callback(std::move(request));
                }

                break;
            }

            case Protocol::PlatformMessage::CONTRACT_ASSET_RESPONSE:
            case Protocol::PlatformMessage::PORTAL_ASSET_RANGE_RESPONSE: {
                Protocol::ContractAssetResponse::Reader frame;
                if (portalAsset) {
                    frame = message.getPortalAssetRangeResponse();
                } else {
                    frame = message.getContractAssetResponse();
                }

                const auto requestId = frame.getRequestId();
                const auto found = frame.getFound();
                const auto totalSize = frame.getTotalSize();
                const auto data = frame.getData();
                const bool valid = validContractAssetRangeResponse(requestId, found, totalSize, data.size());
                if (!valid && (!portalAsset || requestId == 0)) {
                    return;
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                ContractAssetResponseCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        if (portalAsset) {
                            callback = _portalAssetRangeResponseCallback;
                        } else {
                            callback = _contractAssetResponseCallback;
                        }
                    }
                }

                if (callback) {
                    ContractAssetResponse response{requestId, false, 0, {}};
                    if (valid) {
                        response.found = found;
                        response.totalSize = totalSize;
                        response.data.assign(data.begin(), data.end());
                    }

                    callback(std::move(response));
                }

                break;
            }
            case Protocol::PlatformMessage::CONTRACT_RELAY_STREAM: {
                const auto wire = message.getContractRelayStream();

                const auto resource = wire.getResource();
                const auto audience = wire.getAudience();
                const auto payload = wire.getPayload();
                const std::string_view resourceView(resource.begin(), resource.size());
                const std::string_view audienceView(audience.begin(), audience.size());
                const auto streamKind = static_cast<ContractStateStreamKind>(wire.getKind());
                if (!wire.getOperationId() || !validContractStateStream(streamKind, wire.getGeneration(), wire.getRevision(), wire.getRequestId(),
                                              resourceView, audienceView, payload.size()) || wire.hasRelay() != contractRelay) {
                    return;
                }

                const auto binding = wire.getRelay();
                const auto origin = binding.getOrigin();
                const auto broadcaster = binding.getBroadcaster();
                const auto destination = binding.getDestination();
                const auto challenge = binding.getChallenge();
                const auto signature = binding.getSignature();
                const auto fields = binding.getFields();
                const std::string_view originView(origin.begin(), origin.size());
                const std::string_view broadcasterView(broadcaster.begin(), broadcaster.size());
                const std::string_view destinationView(destination.begin(), destination.size());
                if (contractRelay &&
                    (!validContractRelayBinding(streamKind, wire.getRequestId(), {originView, broadcasterView, destinationView},
                                                {challenge.begin(), challenge.size()}, signature.size(), binding.getExpiresAtUnixMs(),
                                                fields.size()) || !validContractRelayFields(fields))) {
                    return;
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                ContractStateStreamCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _contractStateStreamCallback;
                    }
                }

                if (callback && (payload.size() == 0 || received->retain(_retainedFrameBytes))) {
                    bool removed = streamKind == ContractStateStreamKind::Remove || streamKind == ContractStateStreamKind::Withdraw;
                    if (streamKind == ContractStateStreamKind::Baseline && payload.size() == 0) {
                        removed = true;
                    }

                    ContractStateSnapshot state{wire.getOperationId(), std::string(resourceView), std::string(audienceView),
                                                ContractPayload(received, {payload.begin(), payload.size()}), removed,
                                                wire.getGeneration(), wire.getRevision()};
                    ContractStateStreamFrame frame{std::move(state), streamKind, wire.getGeneration(), wire.getRevision(),
                                                   wire.getRequestId(), std::nullopt};
                    if (contractRelay) {
                        frame.relay = ContractRelayBinding{
                            std::string(originView), std::string(broadcasterView), std::string(destinationView),
                            std::vector<uint8_t>(challenge.begin(), challenge.end()),
                            std::vector<uint8_t>(signature.begin(), signature.end()), binding.getExpiresAtUnixMs()};
                        frame.relay->fields.reserve(fields.size());
                        for (const auto field : fields) {
                            auto& path = frame.relay->fields.emplace_back();
                            path.reserve(field.size());
                            for (const auto ordinal : field) {
                                path.push_back(ordinal);
                            }
                        }
                    }

                    callback(std::move(frame));
                }

                break;
            }

            case Protocol::PlatformMessage::ENTITY_CREATED:
            {
                auto entityCreated = message.getEntityCreated();

                // Extract component groups with their properties
                std::vector<ComponentGroupData> componentGroups;
                auto componentsReader = entityCreated.getComponents();
                bool receivedCommandTarget = false;

                // Build ComponentGroupData for each component
                for (auto compGroup : componentsReader) {
                    ComponentGroupData groupData;

                    // Get component type hash
                    if (compGroup.hasTypeHash()) {
                        auto thReader = compGroup.getTypeHash();
                        groupData.typeHash = ComponentTypeHash{thReader.getHigh(), thReader.getLow()};
                    }

                    // Get component name
                    if (compGroup.hasComponentName()) {
                        groupData.componentName = compGroup.getComponentName().cStr();
                    }

                    if (compGroup.hasAssetShare()) {
                        const auto wire = compGroup.getAssetShare();
                        const auto textView = [](capnp::Text::Reader value) {
                            return std::string_view(value.begin(), value.size());
                        };
                        const auto origin = textView(wire.getOrigin());
                        const auto appId = textView(wire.getAppId());
                        const auto schemaDigest = textView(wire.getSchemaDigest());
                        const auto resource = textView(wire.getResource());
                        const auto audience = textView(wire.getAudience());
                        const auto field = wire.getField();
                        const auto publicationGeneration = wire.getPublicationGeneration();
                        if (!publicationGeneration ||
                            !validPortalAssetShare(wire.getOperationId(), origin, appId, schemaDigest, resource,
                                                   audience, field.size())) {
                            return;
                        }

                        auto& share = groupData.assetShare.emplace();
                        share.origin = origin;
                        share.appId = appId;
                        share.schemaDigest = schemaDigest;
                        share.resource = resource;
                        share.audience = audience;
                        share.operationId = wire.getOperationId();
                        share.publicationGeneration = publicationGeneration;
                        for (const auto ordinal : field) {
                            share.field.push_back(ordinal);
                        }
                    }

                    if (compGroup.hasCommandTarget()) {
                        if (receivedCommandTarget || phase != ContractHandshakePhase::PairedPortal ||
                            _pairedPortalServerSide.load()) {
                            return;
                        }

                        const auto wire = compGroup.getCommandTarget();
                        const auto uuid = wire.getEntityUuid();
                        if (uuid.size() != 16 || wire.getNativeId() != entityCreated.getEntityId() ||
                            wire.getOrigin().size() > MAX_CONTRACT_IDENTIFIER_SIZE || wire.getAppId().size() > MAX_CONTRACT_IDENTIFIER_SIZE ||
                            wire.getResource().size() > MAX_CONTRACT_IDENTIFIER_SIZE || wire.getAudience().size() > MAX_CONTRACT_IDENTIFIER_SIZE ||
                            wire.getSchemaDigest().size() != 64) {
                            return;
                        }

                        const auto toString = [](capnp::Text::Reader value) {
                            return std::string(value.begin(), value.size());
                        };
                        auto& target = groupData.commandTarget.emplace();
                        target.origin = toString(wire.getOrigin());
                        target.appId = toString(wire.getAppId());
                        target.schemaDigest = toString(wire.getSchemaDigest());
                        target.resource = toString(wire.getResource());
                        target.audience = toString(wire.getAudience());
                        target.stateOperationId = wire.getStateOperationId();
                        target.nativeId = wire.getNativeId();
                        target.publicationGeneration = wire.getPublicationGeneration();
                        std::copy(uuid.begin(), uuid.end(), target.entityUuid.begin());
                        if (!readVisitCommands(wire, target.commands, false) || !validVisitCommandTarget(target)) {
                            return;
                        }

                        receivedCommandTarget = true;
                    }

                    // Validate component schema if registry is available
                    if (_schemaRegistry && !groupData.typeHash.isNull()) {
                        if (!_schemaRegistry->isRegistered(groupData.typeHash)) {
                            handleUnknownSchema(groupData.typeHash);
                        }
                    }

                    // Extract properties from this component group
                    auto propsReader = compGroup.getProperties();
                    for (auto prop : propsReader) {
                        PropertyMetadata metadata;

                        // Extract property hash
                        if (prop.hasPropertyHash()) {
                            auto hashReader = prop.getPropertyHash();
                            metadata.hash = PropertyHash{hashReader.getHigh(), hashReader.getLow()};
                        }

                        // Extract entity ID
                        metadata.entityId = prop.getEntityId();

                        // Use component type from the group
                        metadata.componentType = groupData.typeHash;

                        // Extract property name
                        if (prop.hasPropertyName()) {
                            metadata.propertyName = prop.getPropertyName().cStr();
                        }

                        // Extract property type
                        metadata.type = fromCapnpPropertyType(static_cast<uint16_t>(prop.getType()));

                        groupData.properties.push_back(std::move(metadata));
                    }

                    componentGroups.push_back(std::move(groupData));
                }

                // Invoke callback with component groups
                // Application layer decides how to handle entities with unknown schemas
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _entityCreatedCallback) {
                    std::string entityName;
                    if (entityCreated.hasEntityName()) {
                        entityName = entityCreated.getEntityName().cStr();
                    }
                    _entityCreatedCallback(entityCreated.getEntityId(), std::string(entityCreated.getAppId().cStr()),
                                           std::string(entityCreated.getTypeName().cStr()), entityCreated.getParentId(),
                                           componentGroups, entityCreated.getTargetSceneId(), entityName,
                                           std::string(entityCreated.getEntityUuid().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ENTITY_DESTROYED:
            {
                auto entityDestroyed = message.getEntityDestroyed();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _entityDestroyedCallback) {
                    _entityDestroyedCallback(entityDestroyed.getEntityId(), entityDestroyed.getActionNumber());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::COMPONENT_ADDED:
            {
                auto componentAdded = message.getComponentAdded();

                ComponentGroupData groupData;
                auto compGroup = componentAdded.getComponent();

                if (compGroup.hasAssetShare()) {
                    return;
                }

                if (compGroup.hasTypeHash()) {
                    auto thReader = compGroup.getTypeHash();
                    groupData.typeHash = ComponentTypeHash{thReader.getHigh(), thReader.getLow()};
                }

                if (compGroup.hasComponentName()) {
                    groupData.componentName = compGroup.getComponentName().cStr();
                }

                // Validate component schema if registry is available
                if (_schemaRegistry && !groupData.typeHash.isNull()) {
                    if (!_schemaRegistry->isRegistered(groupData.typeHash)) {
                        handleUnknownSchema(groupData.typeHash);
                    }
                }

                auto propsReader = compGroup.getProperties();
                for (auto prop : propsReader) {
                    PropertyMetadata metadata;

                    if (prop.hasPropertyHash()) {
                        auto hashReader = prop.getPropertyHash();
                        metadata.hash = PropertyHash{hashReader.getHigh(), hashReader.getLow()};
                    }

                    metadata.entityId = prop.getEntityId();
                    metadata.componentType = groupData.typeHash;

                    if (prop.hasPropertyName()) {
                        metadata.propertyName = prop.getPropertyName().cStr();
                    }

                    metadata.type = fromCapnpPropertyType(static_cast<uint16_t>(prop.getType()));

                    groupData.properties.push_back(std::move(metadata));
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire)) {
                    if (componentAdded.getActionNumber() != 0) {
                        if (_componentAddedRequestCallback) {
                            _componentAddedRequestCallback(componentAdded.getEntityId(), groupData,
                                                           componentAdded.getActionNumber());
                        }
                    } else if (_componentAddedStateCallback) {
                        _componentAddedStateCallback(componentAdded.getEntityId(), groupData, componentAdded.getComponentRevision());
                    } else if (_componentAddedCallback) {
                        _componentAddedCallback(componentAdded.getEntityId(), groupData);
                    }
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::COMPONENT_REMOVED:
            {
                auto componentRemoved = message.getComponentRemoved();

                ComponentTypeHash typeHash;
                if (componentRemoved.hasTypeHash()) {
                    auto thReader = componentRemoved.getTypeHash();
                    typeHash = ComponentTypeHash{thReader.getHigh(), thReader.getLow()};
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire)) {
                    if (componentRemoved.getActionNumber() != 0) {
                        if (_componentRemovedRequestCallback) {
                            _componentRemovedRequestCallback(componentRemoved.getEntityId(), typeHash,
                                                             componentRemoved.getActionNumber());
                        }
                    } else if (_componentRemovedStateCallback) {
                        _componentRemovedStateCallback(componentRemoved.getEntityId(), typeHash, componentRemoved.getComponentRevision());
                    } else if (_componentRemovedCallback) {
                        _componentRemovedCallback(componentRemoved.getEntityId(), typeHash);
                    }
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::CREATE_NODE_RESPONSE:
            {
                auto createNodeResponse = message.getCreateNodeResponse();
                std::string errorMessage = createNodeResponse.hasErrorMessage()
                                               ? std::string(createNodeResponse.getErrorMessage().cStr())
                                               : std::string();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _createNodeResponseCallback) {
                    _createNodeResponseCallback(createNodeResponse.getRequestId(), createNodeResponse.getNodeId(),
                                                createNodeResponse.getSuccess(), errorMessage,
                                                std::string(createNodeResponse.getEntityUuid().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::PROPERTY_UPDATE_BATCH:
            {
                auto batch = message.getPropertyUpdateBatch();
                uint32_t seq = batch.getSequence();

                // Atomically check and update sequence number to avoid race conditions
                // Use retry limit to prevent livelock under extreme contention
                constexpr int MAX_CAS_RETRIES = 100;
                bool updateSucceeded = false;
                for (int retry = 0; retry < MAX_CAS_RETRIES; ++retry) {
                    uint32_t last = _lastReceivedSequence.load(std::memory_order_relaxed);

                    // Track packet loss before attempting CAS
                    bool isGap = (seq > last + 1);
                    if (isGap) {
                        _packetLossEvents.fetch_add(1, std::memory_order_relaxed);
                    }

                    // Atomically update if still valid
                    if (_lastReceivedSequence.compare_exchange_weak(last, seq, std::memory_order_relaxed,
                                                                    std::memory_order_relaxed)) {
                        updateSucceeded = true;
                        break;
                    }

                    // CAS failed - verify if packet is truly a duplicate
                    uint32_t current = _lastReceivedSequence.load(std::memory_order_relaxed);
                    if (seq <= current) {
                        // Packet is genuinely old/duplicate relative to current state
                        _duplicatePacketsReceived.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    // Otherwise, another thread raced ahead - retry with new value
                }

                // Track CAS retry exhaustion for diagnostics
                if (!updateSucceeded) {
                    _sequenceUpdateFailures.fetch_add(1, std::memory_order_relaxed);
                    // Packet dropped - do not invoke callback
                    return;
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));

                if (!_shuttingDown.load(std::memory_order_acquire)) {
                    const auto callback = _propertyUpdateCallback.load();

                    if (callback) {
                        if (const auto* raw = std::get_if<PropertyUpdateCallback>(callback.get())) {
                            (*raw)(wireBytes);
                        } else {
                            std::get<PropertyUpdateReaderCallback>(*callback)(capnp::AnyStruct::Reader(batch));
                        }
                    }
                }

                break;
            }

            case Protocol::PlatformMessage::SCENE_SNAPSHOT_CHUNK:
            {
                ENTROPY_LOG_INFO(std::format("NetworkSession: Received SCENE_SNAPSHOT_CHUNK ({} bytes), callback={}",
                                             wireBytes.size(), _sceneSnapshotCallback ? "set" : "null"));
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _sceneSnapshotCallback) {
                    _sceneSnapshotCallback(wireBytes);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::HANDSHAKE:
            {
                // Server-side handshake handling: automatically respond
                _pairedPortalServerSide.store(true);
                auto handshake = message.getHandshake();
                if ((_portalPairingRequired.load() && std::string_view(handshake.getClientType().cStr()) == "portal") ||
                    _contractHandshakePhase.load() == ContractHandshakePhase::PairedPortal) {
                    disconnect();
                    return;
                }
                const auto offeredVersion = handshake.getProtocolVersion();
                bool contract = offeredVersion == CONTRACT_PROTOCOL_VERSION || handshake.hasContractExchange();
                if (contract) {
                    failContractHandshake(true, "Contract handshake requires the session protocol");
                    return;
                }
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    contract = contract || _contractHandshakePhase.load() != ContractHandshakePhase::Idle;
                    if (!contract && offeredVersion == SESSION_PROTOCOL_VERSION) {
                        _legacyHandshakeReceived = true;
                    }
                }

                if (contract) {
                    handleContractHandshake(capnp::AnyStruct::Reader(handshake), wireBytes.size());
                    break;
                }

                const auto offeredDigest = handshake.getCoreDescriptorDigest();
                const bool requestedCore = offeredDigest.size() != 0;
                const bool matchedCore = requestedCore &&
                                         std::string_view(offeredDigest.begin(), offeredDigest.size()) ==
                                             _coreDescriptorDigest;
                std::string refusal;
                if (offeredVersion != SESSION_PROTOCOL_VERSION) {
                    refusal = std::format("Unsupported session protocol version {} (expected {})",
                                          offeredVersion, SESSION_PROTOCOL_VERSION);
                } else if (requestedCore && !matchedCore) {
                    refusal = "BuiltInGlobal descriptor digest does not match";
                }

                std::string clientType = handshake.getClientType().cStr();
                std::string clientId = handshake.getClientId().cStr();
                std::string manifestText = handshake.getManifest().cStr();
                auto presentedLaunchId = handshake.getLaunchId();
                std::vector<uint8_t> launchId(presentedLaunchId.begin(), presentedLaunchId.end());

                std::vector<uint8_t> instanceToken;
                auto presentedToken = handshake.getInstanceToken();

                if (refusal.empty()) {
                    if (presentedToken.size() == kInstanceTokenSize) {
                        instanceToken.assign(presentedToken.begin(), presentedToken.end());
                    } else {
                        std::random_device randomDevice;
                        instanceToken.resize(kInstanceTokenSize);

                        for (uint8_t& tokenByte : instanceToken) {
                            tokenByte = static_cast<uint8_t>(randomDevice());
                        }
                    }
                }

                try {
                    capnp::MallocMessageBuilder builder;
                    auto msg = Protocol::PlatformMessage::init(builder);
                    auto response = msg.initHandshakeResponse();

                    response.setSuccess(refusal.empty());
                    response.setServerId(_sessionId);  // Use session ID as server ID

                    if (!refusal.empty()) {
                        response.setErrorMessage(refusal);
                    }

                    if (refusal.empty() && matchedCore) {
                        response.setCoreDescriptorDigest(_coreDescriptorDigest);
                    }

                    // Echo capability support back to client
                    response.setSupportsSchemaMetadata(handshake.getSupportsSchemaMetadata());
                    response.setSupportsSchemaAck(handshake.getSupportsSchemaAck());
                    response.setSupportsSchemaAdvert(handshake.getSupportsSchemaAdvert());
                    response.setInstanceToken(kj::arrayPtr(instanceToken.data(), instanceToken.size()));

                    auto serialized = serialize(builder);
                    ENTROPY_LOG_DEBUG(std::format("Handshake serialized, success={}", serialized.success()));
                    if (serialized.success()) {
                        ENTROPY_LOG_DEBUG("Sending HANDSHAKE_RESPONSE");
                        const auto sent = _connection->send(serialized.value);
                        if (sent.failed()) {
                            ENTROPY_LOG_WARNING_CAT(
                                "NetworkSession", std::format("Failed to send handshake response: {}", sent.errorMessage));
                            break;
                        }

                        ENTROPY_LOG_DEBUG("HANDSHAKE_RESPONSE sent");

                        if (!refusal.empty()) {
                            break;
                        }

                        _handshakeComplete = true;

                        // Auto-send all public schemas to newly connected client
                        if (_schemaRegistry) {
                            auto publicSchemas = _schemaRegistry->getPublicSchemas();
                            for (const auto& schema : publicSchemas) {
                                // Send schema advertisement for each public schema
                                auto result = sendSchemaAdvertisement(schema.typeHash, schema.appId,
                                                                      schema.componentName, schema.schemaVersion);

                                // Log errors but continue with other schemas
                                if (result.failed()) {
                                    ENTROPY_LOG_WARNING_CAT(
                                        "NetworkSession",
                                        std::format("Failed to auto-send schema {}.{}: {}", schema.appId,
                                                    schema.componentName, result.errorMessage));
                                }
                            }
                        }

                        // Notify application that handshake is complete
                        // Copy callback under mutex to avoid race with setHandshakeCallback
                        HandshakeCallback callback;
                        {
                            std::lock_guard<std::mutex> lock(_mutex);
                            callback = _handshakeCallback;
                        }

                        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                        if (!_shuttingDown.load(std::memory_order_acquire) && callback) {
                            callback(clientType, clientId, launchId, instanceToken, manifestText);
                        }
                        _activeCallbacks.fetch_sub(1, std::memory_order_release);
                    } else {
                        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                        if (!_shuttingDown.load(std::memory_order_acquire) && _errorCallback) {
                            _errorCallback(NetworkError::SerializationFailed, serialized.errorMessage);
                        }
                        _activeCallbacks.fetch_sub(1, std::memory_order_release);
                    }
                } catch (const std::exception& e) {
                    _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                    if (!_shuttingDown.load(std::memory_order_acquire) && _errorCallback) {
                        _errorCallback(NetworkError::SerializationFailed, e.what());
                    }
                    _activeCallbacks.fetch_sub(1, std::memory_order_release);
                }
                break;
            }

            case Protocol::PlatformMessage::HANDSHAKE_RESPONSE:
            {
                auto resp = message.getHandshakeResponse();
                ContractHandshakePhase responsePhase;
                bool requested;
                {
                    std::lock_guard<std::mutex> lock(_mutex);
                    responsePhase = _contractHandshakePhase.load();
                    requested = _handshakeRequested;
                }

                if (responsePhase == ContractHandshakePhase::ServerHello || responsePhase == ContractHandshakePhase::ServerProof) {
                    failContractHandshake(true, "Peer sent a handshake response during the server contract handshake");
                    break;
                }

                if (responsePhase != ContractHandshakePhase::Idle) {
                    handleContractHandshakeResponse(capnp::AnyStruct::Reader(resp), wireBytes.size());
                    break;
                }

                if (!requested) {
                    break;
                }

                if (resp.hasContractExchange()) {
                    failContractHandshake(false, "Unexpected contract response to an ordinary client handshake request");
                    break;
                }

                ENTROPY_LOG_DEBUG("Received HANDSHAKE_RESPONSE");
                const auto receivedDigest = resp.getCoreDescriptorDigest();
                const bool compatibleCore = std::string_view(receivedDigest.begin(), receivedDigest.size()) ==
                                                _coreDescriptorDigest;

                if (resp.getSuccess() && compatibleCore) {
                    _handshakeComplete = true;
                    ENTROPY_LOG_DEBUG("Handshake marked complete, checking callback...");

                    auto responseToken = resp.getInstanceToken();
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        _instanceToken.assign(responseToken.begin(), responseToken.end());
                    }

                    // Copy callback under mutex to avoid race with setHandshakeCallback
                    HandshakeCallback callback;
                    {
                        std::lock_guard<std::mutex> lock(_mutex);
                        callback = _handshakeCallback;
                    }

                    bool hasCallback = static_cast<bool>(callback);
                    bool shuttingDown = _shuttingDown.load(std::memory_order_acquire);
                    ENTROPY_LOG_DEBUG(std::format("hasCallback={}, shuttingDown={}", hasCallback, shuttingDown));

                    // Notify application that handshake is complete (client-side)
                    _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                    if (!_shuttingDown.load(std::memory_order_acquire) && callback) {
                        ENTROPY_LOG_DEBUG("About to invoke handshake callback");
                        callback(_clientType, _clientId, _launchId, _instanceToken, _manifest);
                        ENTROPY_LOG_DEBUG("Handshake callback invoked");
                    } else {
                        ENTROPY_LOG_DEBUG("Skipping callback invocation");
                    }
                    _activeCallbacks.fetch_sub(1, std::memory_order_release);
                } else {
                    std::string errorMessage = resp.getErrorMessage().cStr();
                    if (resp.getSuccess() && !compatibleCore) {
                        errorMessage = "Canvas did not confirm the requested BuiltInGlobal descriptor digest";
                    }

                    _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                    if (!_shuttingDown.load(std::memory_order_acquire) && _errorCallback) {
                        _errorCallback(NetworkError::HandshakeFailed, errorMessage);
                    }
                    _activeCallbacks.fetch_sub(1, std::memory_order_release);
                    disconnect();
                }
                break;
            }

            case Protocol::PlatformMessage::REGISTER_SCHEMA_RESPONSE:
            {
                auto resp = message.getRegisterSchemaResponse();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _registerSchemaResponseCallback) {
                    _registerSchemaResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::QUERY_PUBLIC_SCHEMAS_RESPONSE:
            {
                auto resp = message.getQueryPublicSchemasResponse();
                auto schemasReader = resp.getSchemas();

                std::vector<ComponentSchema> schemas;
                schemas.reserve(schemasReader.size());

                for (auto schemaReader : schemasReader) {
                    auto result = deserializeComponentSchema(schemaReader);
                    if (result.success()) {
                        schemas.push_back(std::move(result.value));
                    } else {
                        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                        if (!_shuttingDown.load(std::memory_order_acquire) && _errorCallback) {
                            _errorCallback(result.error, result.errorMessage);
                        }
                        _activeCallbacks.fetch_sub(1, std::memory_order_release);
                    }
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _queryPublicSchemasResponseCallback) {
                    _queryPublicSchemasResponseCallback(schemas);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::PUBLISH_SCHEMA_RESPONSE:
            {
                auto resp = message.getPublishSchemaResponse();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _publishSchemaResponseCallback) {
                    _publishSchemaResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::UNPUBLISH_SCHEMA_RESPONSE:
            {
                auto resp = message.getUnpublishSchemaResponse();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _unpublishSchemaResponseCallback) {
                    _unpublishSchemaResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SCHEMA_NACK:
            {
                auto nack = message.getSchemaNack();
                auto typeHashReader = nack.getTypeHash();
                ComponentTypeHash typeHash{typeHashReader.getHigh(), typeHashReader.getLow()};
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _schemaNackCallback) {
                    _schemaNackCallback(typeHash, std::string(nack.getReason().cStr()), nack.getTimestamp());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SCHEMA_ADVERTISEMENT:
            {
                auto advert = message.getSchemaAdvertisement();
                auto typeHashReader = advert.getTypeHash();
                ComponentTypeHash typeHash{typeHashReader.getHigh(), typeHashReader.getLow()};
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _schemaAdvertisementCallback) {
                    _schemaAdvertisementCallback(typeHash, std::string(advert.getAppId().cStr()),
                                                 std::string(advert.getComponentName().cStr()),
                                                 advert.getSchemaVersion());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::HEARTBEAT:
            {
                handleHeartbeat(message.getHeartbeat().getTimestamp());
                break;
            }

            case Protocol::PlatformMessage::HEARTBEAT_RESPONSE:
            {
                auto response = message.getHeartbeatResponse();
                handleHeartbeatResponse(response.getTimestamp(), response.getServerTime());
                break;
            }

                // ========================================================================
                // Asset System Messages
                // ========================================================================

            case Protocol::PlatformMessage::ASSET_ADVERTISE_REQUEST:
            {
                auto req = message.getAssetAdvertiseRequest();
                std::string appId(req.getAppId().cStr());
                uint64_t requestId = req.getRequestId();
                auto entriesReader = req.getEntries();

                std::vector<AssetEntryData> entries;
                entries.reserve(entriesReader.size());
                for (auto src : entriesReader) {
                    entries.push_back(readAssetEntry(src));
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetAdvertiseCallback) {
                    _assetAdvertiseCallback(appId, entries, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_ADVERTISE_RESPONSE:
            {
                auto resp = message.getAssetAdvertiseResponse();
                uint64_t requestId = resp.getRequestId();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetAdvertiseResponseCallback) {
                    _assetAdvertiseResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()),
                                                    requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_WITHDRAW_REQUEST:
            {
                auto req = message.getAssetWithdrawRequest();
                uint64_t requestId = req.getRequestId();
                auto idsReader = req.getAssetIds();

                std::vector<std::array<uint8_t, 32>> assetIds;
                assetIds.reserve(idsReader.size());
                for (auto idData : idsReader) {
                    if (idData.size() == 32) {
                        std::array<uint8_t, 32> id;
                        std::memcpy(id.data(), idData.begin(), 32);
                        assetIds.push_back(id);
                    }
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetWithdrawCallback) {
                    _assetWithdrawCallback(assetIds, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_WITHDRAW_RESPONSE:
            {
                auto resp = message.getAssetWithdrawResponse();
                uint64_t requestId = resp.getRequestId();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetWithdrawResponseCallback) {
                    _assetWithdrawResponseCallback(resp.getSuccess(), resp.getRemovedCount(),
                                                   std::string(resp.getErrorMessage().cStr()), requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_WITHDRAW_ALL_REQUEST:
            {
                auto req = message.getAssetWithdrawAllRequest();
                std::string appId(req.getAppId().cStr());
                uint64_t requestId = req.getRequestId();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetWithdrawAllCallback) {
                    _assetWithdrawAllCallback(appId, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_WITHDRAW_ALL_RESPONSE:
            {
                auto resp = message.getAssetWithdrawAllResponse();
                uint64_t requestId = resp.getRequestId();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetWithdrawAllResponseCallback) {
                    _assetWithdrawAllResponseCallback(resp.getSuccess(), resp.getRemovedCount(),
                                                      std::string(resp.getErrorMessage().cStr()), requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_RESOLVE_REQUEST:
            {
                auto req = message.getAssetResolveRequest();
                auto idData = req.getAssetId();
                uint64_t requestId = req.getRequestId();

                std::array<uint8_t, 32> assetId{};
                if (idData.size() == 32) {
                    std::memcpy(assetId.data(), idData.begin(), 32);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetResolveCallback) {
                    _assetResolveCallback(assetId, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_RESOLVE_RESPONSE:
            {
                auto resp = message.getAssetResolveResponse();

                AssetResolveResponseData responseData;
                responseData.found = resp.getFound();
                responseData.deliveryMethod = resp.getDeliveryMethod();
                responseData.requestId = resp.getRequestId();

                if (resp.getFound()) {
                    responseData.entry = readAssetEntry(resp.getEntry());
                }

                responseData.hasKey = resp.getHasKey();
                if (resp.getHasKey()) {
                    auto keyData = resp.getKey();
                    if (keyData.size() == 32) {
                        std::memcpy(responseData.key.data(), keyData.begin(), 32);
                    }
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetResolveResponseCallback) {
                    _assetResolveResponseCallback(responseData);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_RESOLVE_BATCH_REQUEST:
            {
                auto req = message.getAssetResolveBatchRequest();
                uint64_t requestId = req.getRequestId();
                auto idsReader = req.getAssetIds();

                std::vector<std::array<uint8_t, 32>> assetIds;
                assetIds.reserve(idsReader.size());
                for (auto idData : idsReader) {
                    if (idData.size() == 32) {
                        std::array<uint8_t, 32> id;
                        std::memcpy(id.data(), idData.begin(), 32);
                        assetIds.push_back(id);
                    }
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetResolveBatchCallback) {
                    _assetResolveBatchCallback(assetIds, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_RESOLVE_BATCH_RESPONSE:
            {
                auto resp = message.getAssetResolveBatchResponse();
                uint64_t requestId = resp.getRequestId();
                auto responsesReader = resp.getResponses();

                std::vector<AssetResolveResponseData> responses;
                responses.reserve(responsesReader.size());

                for (auto src : responsesReader) {
                    AssetResolveResponseData responseData;
                    responseData.found = src.getFound();
                    responseData.deliveryMethod = src.getDeliveryMethod();

                    if (src.getFound()) {
                        responseData.entry = readAssetEntry(src.getEntry());
                    }

                    responseData.hasKey = src.getHasKey();
                    if (src.getHasKey()) {
                        auto keyData = src.getKey();
                        if (keyData.size() == 32) {
                            std::memcpy(responseData.key.data(), keyData.begin(), 32);
                        }
                    }

                    responses.push_back(std::move(responseData));
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetResolveBatchResponseCallback) {
                    _assetResolveBatchResponseCallback(responses, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_PROVIDE_KEY_REQUEST:
            {
                auto req = message.getAssetProvideKeyRequest();
                auto idData = req.getAssetId();
                auto keyData = req.getKey();
                uint64_t requestId = req.getRequestId();

                std::array<uint8_t, 32> assetId{};
                std::array<uint8_t, 32> key{};

                if (idData.size() == 32) {
                    std::memcpy(assetId.data(), idData.begin(), 32);
                }
                if (keyData.size() == 32) {
                    std::memcpy(key.data(), keyData.begin(), 32);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetProvideKeyCallback) {
                    _assetProvideKeyCallback(assetId, key, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_PROVIDE_KEY_RESPONSE:
            {
                auto resp = message.getAssetProvideKeyResponse();
                uint64_t requestId = resp.getRequestId();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetProvideKeyResponseCallback) {
                    _assetProvideKeyResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()),
                                                     requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_REQUEST:
            {
                auto req = message.getAssetUploadRequest();
                std::string appId(req.getAppId().cStr());
                auto dataReader = req.getData();
                std::vector<uint8_t> data(dataReader.begin(), dataReader.end());
                uint8_t contentType = req.getContentType();
                bool persistent = req.getPersistent();
                uint64_t requestId = req.getRequestId();

                AssetMetadataData metadata;
                if (req.hasMetadata()) {
                    metadata = readAssetMetadata(req.getMetadata());
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadCallback) {
                    _assetUploadCallback(appId, data, contentType, persistent, requestId, metadata);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_RESPONSE:
            {
                auto resp = message.getAssetUploadResponse();
                auto idData = resp.getAssetId();
                uint64_t requestId = resp.getRequestId();

                std::array<uint8_t, 32> assetId{};
                if (idData.size() == 32) {
                    std::memcpy(assetId.data(), idData.begin(), 32);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadResponseCallback) {
                    _assetUploadResponseCallback(resp.getSuccess(), assetId, std::string(resp.getUri().cStr()),
                                                 std::string(resp.getErrorMessage().cStr()), requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_FETCH_REQUEST:
            {
                auto req = message.getAssetFetchRequest();
                auto idData = req.getAssetId();
                uint64_t requestId = req.getRequestId();

                std::array<uint8_t, 32> assetId{};
                if (idData.size() == 32) {
                    std::memcpy(assetId.data(), idData.begin(), 32);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetFetchCallback) {
                    _assetFetchCallback(assetId, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_FETCH_RESPONSE:
            {
                auto resp = message.getAssetFetchResponse();
                auto dataReader = resp.getData();
                std::vector<uint8_t> data(dataReader.begin(), dataReader.end());
                uint64_t requestId = resp.getRequestId();

                ENTROPY_LOG_DEBUG(std::format(
                    "handleReceivedMessage: ASSET_FETCH_RESPONSE requestId={} found={} dataSize={} callbackSet={}",
                    requestId, resp.getFound(), data.size(), _assetFetchResponseCallback != nullptr));

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetFetchResponseCallback) {
                    _assetFetchResponseCallback(resp.getFound(), data, std::string(resp.getErrorMessage().cStr()),
                                                requestId);
                } else {
                    ENTROPY_LOG_WARNING(std::format(
                        "handleReceivedMessage: ASSET_FETCH_RESPONSE dropped (shutting_down={}, callback={})",
                        _shuttingDown.load(std::memory_order_relaxed), _assetFetchResponseCallback != nullptr));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

                // ================================================================
                // Chunked Download Messages
                // ================================================================

            case Protocol::PlatformMessage::ASSET_FETCH_BEGIN:
            {
                auto begin = message.getAssetFetchBegin();
                uint64_t requestId = begin.getRequestId();
                uint64_t totalSize = begin.getTotalSize();
                uint32_t chunkCount = begin.getChunkCount();

                ENTROPY_LOG_DEBUG(
                    std::format("handleReceivedMessage: ASSET_FETCH_BEGIN requestId={} totalSize={} chunkCount={}",
                                requestId, totalSize, chunkCount));

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetFetchBeginCallback) {
                    _assetFetchBeginCallback(requestId, totalSize, chunkCount);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_FETCH_CHUNK:
            {
                auto chunkMsg = message.getAssetFetchChunk();
                uint64_t requestId = chunkMsg.getRequestId();
                uint32_t sequence = chunkMsg.getSequence();
                auto dataReader = chunkMsg.getData();
                std::vector<uint8_t> data(dataReader.begin(), dataReader.end());

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetFetchChunkCallback) {
                    _assetFetchChunkCallback(requestId, sequence, data);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

                // ================================================================
                // Chunked Upload Messages
                // ================================================================

            case Protocol::PlatformMessage::ASSET_UPLOAD_BEGIN_REQUEST:
            {
                auto req = message.getAssetUploadBeginRequest();
                AssetUploadBeginData data;
                data.appId = std::string(req.getAppId().cStr());
                data.totalSize = req.getTotalSize();
                data.contentType = req.getContentType();
                data.persistent = req.getPersistent();
                data.chunkSize = req.getChunkSize();
                data.encrypted = req.getEncrypted();
                auto hashData = req.getPlaintextHash();
                if (hashData.size() == 32) {
                    std::memcpy(data.plaintextHash.data(), hashData.begin(), 32);
                }
                data.requestId = req.getRequestId();

                if (req.hasMetadata()) {
                    data.metadata = readAssetMetadata(req.getMetadata());
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadBeginCallback) {
                    _assetUploadBeginCallback(data);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_BEGIN_RESPONSE:
            {
                auto resp = message.getAssetUploadBeginResponse();
                AssetUploadBeginResponseData data;
                data.success = resp.getSuccess();
                auto uploadIdData = resp.getUploadId();
                if (uploadIdData.size() == 16) {
                    std::memcpy(data.uploadId.data(), uploadIdData.begin(), 16);
                }
                data.chunkSize = resp.getChunkSize();
                data.errorMessage = std::string(resp.getErrorMessage().cStr());
                data.requestId = resp.getRequestId();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadBeginResponseCallback) {
                    _assetUploadBeginResponseCallback(data);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_CHUNK_REQUEST:
            {
                auto req = message.getAssetUploadChunkRequest();
                AssetUploadChunkData data;
                auto uploadIdData = req.getUploadId();
                if (uploadIdData.size() == 16) {
                    std::memcpy(data.uploadId.data(), uploadIdData.begin(), 16);
                }
                data.offset = req.getOffset();
                auto chunkData = req.getData();
                data.data.assign(chunkData.begin(), chunkData.end());
                data.sequence = req.getSequence();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadChunkCallback) {
                    _assetUploadChunkCallback(data);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_CHUNK_RESPONSE:
            {
                auto resp = message.getAssetUploadChunkResponse();
                AssetUploadChunkResponseData data;
                data.success = resp.getSuccess();
                auto uploadIdData = resp.getUploadId();
                if (uploadIdData.size() == 16) {
                    std::memcpy(data.uploadId.data(), uploadIdData.begin(), 16);
                }
                data.bytesReceived = resp.getBytesReceived();
                data.errorMessage = std::string(resp.getErrorMessage().cStr());

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadChunkResponseCallback) {
                    _assetUploadChunkResponseCallback(data);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_COMPLETE_REQUEST:
            {
                auto req = message.getAssetUploadCompleteRequest();
                AssetUploadCompleteData data;
                auto uploadIdData = req.getUploadId();
                if (uploadIdData.size() == 16) {
                    std::memcpy(data.uploadId.data(), uploadIdData.begin(), 16);
                }
                data.totalChunks = req.getTotalChunks();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadCompleteCallback) {
                    _assetUploadCompleteCallback(data);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_COMPLETE_RESPONSE:
            {
                auto resp = message.getAssetUploadCompleteResponse();
                AssetUploadCompleteResponseData data;
                data.success = resp.getSuccess();
                auto assetIdData = resp.getAssetId();
                if (assetIdData.size() == 32) {
                    std::memcpy(data.assetId.data(), assetIdData.begin(), 32);
                }
                data.uri = std::string(resp.getUri().cStr());
                data.bytesStored = resp.getBytesStored();
                data.errorMessage = std::string(resp.getErrorMessage().cStr());
                auto uploadIdData = resp.getUploadId();
                if (uploadIdData.size() == 16) {
                    std::memcpy(data.uploadId.data(), uploadIdData.begin(), 16);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadCompleteResponseCallback) {
                    _assetUploadCompleteResponseCallback(data);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_CANCEL_REQUEST:
            {
                auto req = message.getAssetUploadCancelRequest();
                std::array<uint8_t, 16> uploadId{};
                auto uploadIdData = req.getUploadId();
                if (uploadIdData.size() == 16) {
                    std::memcpy(uploadId.data(), uploadIdData.begin(), 16);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadCancelCallback) {
                    _assetUploadCancelCallback(uploadId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ASSET_UPLOAD_CANCEL_RESPONSE:
            {
                auto resp = message.getAssetUploadCancelResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _assetUploadCancelResponseCallback) {
                    _assetUploadCancelResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

                // ================================================================
                // Scene Management Messages
                // ================================================================

            case Protocol::PlatformMessage::CREATE_SCENE_REQUEST:
            {
                auto req = message.getCreateSceneRequest();
                std::string sceneName(req.getSceneName().cStr());
                bool transient = req.getTransient();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _createSceneCallback) {
                    _createSceneCallback(sceneName, transient);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::CREATE_SCENE_RESPONSE:
            {
                auto resp = message.getCreateSceneResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _createSceneResponseCallback) {
                    _createSceneResponseCallback(resp.getSuccess(), resp.getSceneId(),
                                                 std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::DESTROY_SCENE_REQUEST:
            {
                auto req = message.getDestroySceneRequest();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _destroySceneCallback) {
                    _destroySceneCallback(req.getSceneId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::DESTROY_SCENE_RESPONSE:
            {
                auto resp = message.getDestroySceneResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _destroySceneResponseCallback) {
                    _destroySceneResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LIST_APPS_REQUEST: {
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _listAppsCallback) {
                    _listAppsCallback();
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LIST_APPS_RESPONSE: {
                auto resp = message.getListAppsResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _listAppsResponseCallback) {
                    NetworkSession::CanvasStatsData canvas;
                    canvas.cpuPercent = resp.getCanvasCpuPercent();
                    canvas.memoryBytes = resp.getCanvasMemoryBytes();
                    canvas.statsAvailable = resp.getCanvasStatsAvailable();
                    _listAppsResponseCallback(resp.getSuccess(), readSessionInfoList(resp.getSessions()), canvas,
                                              std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LIST_CLIENTS_REQUEST: {
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _listClientsCallback) {
                    _listClientsCallback();
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LIST_CLIENTS_RESPONSE: {
                auto resp = message.getListClientsResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _listClientsResponseCallback) {
                    _listClientsResponseCallback(resp.getSuccess(), readSessionInfoList(resp.getSessions()),
                                                 std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::DISCONNECT_SESSION_REQUEST: {
                auto req = message.getDisconnectSessionRequest();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _disconnectSessionCallback) {
                    _disconnectSessionCallback(req.getSessionId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::DISCONNECT_SESSION_RESPONSE: {
                auto resp = message.getDisconnectSessionResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _disconnectSessionResponseCallback) {
                    _disconnectSessionResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SESSION_CONNECTED: {
                auto event = message.getSessionConnected();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _sessionConnectedCallback) {
                    _sessionConnectedCallback(readSessionInfo(event.getSession()), event.getIsPortal());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SESSION_DISCONNECTED: {
                auto event = message.getSessionDisconnected();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _sessionDisconnectedCallback) {
                    _sessionDisconnectedCallback(readSessionInfo(event.getSession()), event.getIsPortal());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LIST_SCENES_REQUEST: {
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _listScenesCallback) {
                    _listScenesCallback();
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LIST_SCENES_RESPONSE: {
                auto resp = message.getListScenesResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _listScenesResponseCallback) {
                    _listScenesResponseCallback(resp.getSuccess(), readSceneInfoList(resp.getScenes()),
                                                std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SUBSCRIBE_LOGS_REQUEST: {
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _subscribeLogsCallback) {
                    _subscribeLogsCallback();
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SUBSCRIBE_LOGS_RESPONSE: {
                auto resp = message.getSubscribeLogsResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _subscribeLogsResponseCallback) {
                    _subscribeLogsResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LOG_ENTRIES: {
                auto batch = message.getLogEntries();

                std::vector<LogEntryData> entries;
                entries.reserve(batch.getEntries().size());

                for (auto entry : batch.getEntries()) {
                    LogEntryData data;
                    data.level = entry.getLevel();
                    data.category = entry.getCategory().cStr();
                    data.message = entry.getMessage().cStr();
                    data.timestampUnixMs = entry.getTimestampUnixMs();
                    entries.push_back(std::move(data));
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _logEntriesCallback) {
                    _logEntriesCallback(entries);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::CLOSE_REQUESTED: {
                auto event = message.getCloseRequested();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _closeRequestedCallback) {
                    _closeRequestedCallback(std::string(event.getReason().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::KILL_SESSION_REQUEST: {
                auto req = message.getKillSessionRequest();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _killSessionCallback) {
                    _killSessionCallback(req.getSessionId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::KILL_SESSION_RESPONSE: {
                auto resp = message.getKillSessionResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _killSessionResponseCallback) {
                    _killSessionResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ACTION_OUTCOME:
            {
                auto outcomeReader = message.getActionOutcome();
                auto result = fromProtocolActionResult(outcomeReader.getResult());

                if (!result.has_value()) {
                    ENTROPY_LOG_WARNING(std::format(
                        "handleReceivedMessage: dropped ActionOutcome for action {} with unknown result {}",
                        outcomeReader.getActionNumber(), static_cast<uint16_t>(outcomeReader.getResult())));
                    break;
                }

                ActionOutcomeData outcome;
                outcome.actionNumber = outcomeReader.getActionNumber();
                outcome.ownAction = outcomeReader.getOwnAction();
                outcome.kind = fromProtocolActionKind(outcomeReader.getKind());
                outcome.entityId = outcomeReader.getEntityId();
                outcome.propertyHash = readPropertyHash(outcomeReader.getPropertyHash());
                auto componentHash = outcomeReader.getComponentTypeHash();
                outcome.componentTypeHash = ComponentTypeHash{componentHash.getHigh(), componentHash.getLow()};
                outcome.hasComponentPresence = outcomeReader.getHasComponentPresence();
                outcome.componentPresent = outcomeReader.getComponentPresent();
                outcome.result = result.value();
                outcome.revision = outcomeReader.getRevision();
                outcome.hasValue = outcomeReader.getHasValue();
                outcome.expectedType = fromCapnpPropertyType(static_cast<uint16_t>(outcomeReader.getExpectedType()));

                if (outcome.hasValue) {
                    outcome.value = deserializePropertyValue(outcomeReader.getValue());
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);

                if (!_shuttingDown.load(std::memory_order_acquire) && _actionOutcomeCallback) {
                    _actionOutcomeCallback(outcome);
                }

                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ACTION_STATUS_REQUEST:
            {
                auto requestReader = message.getActionStatusRequest();
                ActionStatusRequestData request;
                request.actionNumber = requestReader.getActionNumber();
                request.kind = fromProtocolActionKind(requestReader.getKind());
                request.entityId = requestReader.getEntityId();
                request.propertyHash = readPropertyHash(requestReader.getPropertyHash());
                auto componentHash = requestReader.getComponentTypeHash();
                request.componentTypeHash = ComponentTypeHash{componentHash.getHigh(), componentHash.getLow()};

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);

                if (!_shuttingDown.load(std::memory_order_acquire) && _actionStatusRequestCallback) {
                    _actionStatusRequestCallback(request);
                }

                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::VOTE_REQUEST:
            {
                auto requestReader = message.getVoteRequest();
                VoteRequestData request;
                request.voteId = requestReader.getVoteId();
                request.kind = fromProtocolActionKind(requestReader.getKind());
                request.entityId = requestReader.getEntityId();
                request.propertyHash = readPropertyHash(requestReader.getPropertyHash());
                request.revision = requestReader.getRevision();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);

                if (!_shuttingDown.load(std::memory_order_acquire) && _voteRequestCallback) {
                    _voteRequestCallback(request);
                }

                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::VOTE_ANSWER:
            {
                auto answer = message.getVoteAnswer();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);

                if (!_shuttingDown.load(std::memory_order_acquire) && _voteAnswerCallback) {
                    _voteAnswerCallback(answer.getVoteId(), answer.getPossible());
                }

                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::PROPERTY_REVISION_SNAPSHOT:
            {
                auto revisionList = message.getPropertyRevisionSnapshot().getRevisions();
                std::vector<PropertyRevisionData> revisions;
                revisions.reserve(revisionList.size());

                for (auto entry : revisionList) {
                    PropertyRevisionData revision;
                    revision.propertyHash = readPropertyHash(entry.getPropertyHash());
                    revision.revision = entry.getRevision();
                    revisions.push_back(revision);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);

                if (!_shuttingDown.load(std::memory_order_acquire) && _propertyRevisionSnapshotCallback) {
                    _propertyRevisionSnapshotCallback(revisions);
                }

                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SCENE_EDIT_PERMISSION_RESPONSE:
            {
                auto response = message.getSceneEditPermissionResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);

                if (!_shuttingDown.load(std::memory_order_acquire) && _sceneEditPermissionResponseCallback) {
                    _sceneEditPermissionResponseCallback(response.getRequestId(), response.getRespondingSessionId(),
                                                         response.getGranted(), response.getIsNewGrant());
                }

                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SET_SCENE_ENABLED_REQUEST:
            {
                auto req = message.getSetSceneEnabledRequest();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _setSceneEnabledCallback) {
                    _setSceneEnabledCallback(req.getSceneId(), req.getEnabled());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::SET_SCENE_ENABLED_RESPONSE:
            {
                auto resp = message.getSetSceneEnabledResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _setSceneEnabledResponseCallback) {
                    _setSceneEnabledResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ADD_ENTITY_TO_SCENE_REQUEST:
            {
                auto req = message.getAddEntityToSceneRequest();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _addEntityToSceneCallback) {
                    _addEntityToSceneCallback(req.getEntityId(), req.getSceneId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::ADD_ENTITY_TO_SCENE_RESPONSE:
            {
                auto resp = message.getAddEntityToSceneResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _addEntityToSceneResponseCallback) {
                    _addEntityToSceneResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

                // ============================================================================
                // Material System Messages
                // ============================================================================

            case Protocol::PlatformMessage::CREATE_MATERIAL_REQUEST:
            {
                auto req = message.getCreateMaterialRequest();
                MaterialAssetData material;
                deserializeMaterialAssetData(req.getMaterial(), material);

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _createMaterialCallback) {
                    _createMaterialCallback(material, req.getRequestId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::CREATE_MATERIAL_RESPONSE:
            {
                auto resp = message.getCreateMaterialResponse();
                std::array<uint8_t, 32> materialId{};
                auto idData = resp.getMaterialId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), materialId.begin());
                }
                uint64_t requestId = resp.getRequestId();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _createMaterialResponseCallback) {
                    _createMaterialResponseCallback(resp.getSuccess(), materialId,
                                                    std::string(resp.getErrorMessage().cStr()), requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::UPDATE_MATERIAL_PROPERTY_REQUEST:
            {
                auto req = message.getUpdateMaterialPropertyRequest();
                std::array<uint8_t, 32> materialId{};
                auto idData = req.getMaterialId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), materialId.begin());
                }

                PropertyValue value = deserializePropertyValue(req.getValue());

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _updateMaterialPropertyCallback) {
                    _updateMaterialPropertyCallback(materialId, std::string(req.getPropertyName().cStr()), value,
                                                    req.getRequestId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::UPDATE_MATERIAL_PROPERTY_RESPONSE:
            {
                auto resp = message.getUpdateMaterialPropertyResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _updateMaterialPropertyResponseCallback) {
                    _updateMaterialPropertyResponseCallback(resp.getSuccess(), resp.getNewVersion(),
                                                            std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::UPDATE_MATERIAL_PROPERTIES_BATCH_REQUEST:
            {
                auto req = message.getUpdateMaterialPropertiesBatchRequest();
                std::array<uint8_t, 32> materialId{};
                auto idData = req.getMaterialId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), materialId.begin());
                }

                std::vector<MaterialPropertyData> properties;
                for (auto propReader : req.getProperties()) {
                    MaterialPropertyData prop;
                    prop.name = propReader.getName().cStr();
                    prop.value = deserializePropertyValue(propReader.getValue());
                    properties.push_back(std::move(prop));
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _updateMaterialPropertiesBatchCallback) {
                    _updateMaterialPropertiesBatchCallback(materialId, properties, req.getRequestId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::UPDATE_MATERIAL_PROPERTIES_BATCH_RESPONSE:
            {
                auto resp = message.getUpdateMaterialPropertiesBatchResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _updateMaterialPropertiesBatchResponseCallback) {
                    _updateMaterialPropertiesBatchResponseCallback(resp.getSuccess(), resp.getNewVersion(),
                                                                   std::string(resp.getErrorMessage().cStr()),
                                                                   resp.getRequestId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MATERIAL_PROPERTY_UPDATE:
            {
                auto update = message.getMaterialPropertyUpdate();
                std::array<uint8_t, 32> materialId{};
                auto idData = update.getMaterialId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), materialId.begin());
                }

                PropertyValue value = deserializePropertyValue(update.getValue());

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _materialPropertyUpdateCallback) {
                    _materialPropertyUpdateCallback(materialId, std::string(update.getPropertyName().cStr()), value,
                                                    update.getVersion(), update.getOriginSessionId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MATERIAL_SUBSCRIBE_REQUEST:
            {
                auto req = message.getMaterialSubscribeRequest();
                std::array<uint8_t, 32> materialId{};
                auto idData = req.getMaterialId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), materialId.begin());
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _materialSubscribeCallback) {
                    _materialSubscribeCallback(materialId, req.getRequestId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MATERIAL_SUBSCRIBE_RESPONSE:
            {
                auto resp = message.getMaterialSubscribeResponse();

                MaterialAssetData material;
                if (resp.getSuccess() && resp.hasMaterial()) {
                    deserializeMaterialAssetData(resp.getMaterial(), material);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _materialSubscribeResponseCallback) {
                    _materialSubscribeResponseCallback(resp.getSuccess(), material,
                                                       std::string(resp.getErrorMessage().cStr()), resp.getRequestId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MATERIAL_UNSUBSCRIBE_REQUEST:
            {
                auto req = message.getMaterialUnsubscribeRequest();
                std::array<uint8_t, 32> materialId{};
                auto idData = req.getMaterialId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), materialId.begin());
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _materialUnsubscribeCallback) {
                    _materialUnsubscribeCallback(materialId, req.getRequestId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MATERIAL_UNSUBSCRIBE_RESPONSE:
            {
                auto resp = message.getMaterialUnsubscribeResponse();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _materialUnsubscribeResponseCallback) {
                    _materialUnsubscribeResponseCallback(resp.getSuccess(), std::string(resp.getErrorMessage().cStr()));
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::GET_MATERIAL_REQUEST:
            {
                auto req = message.getGetMaterialRequest();
                std::array<uint8_t, 32> materialId{};
                auto idData = req.getMaterialId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), materialId.begin());
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _getMaterialCallback) {
                    _getMaterialCallback(materialId, req.getRequestId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::GET_MATERIAL_RESPONSE:
            {
                auto resp = message.getGetMaterialResponse();

                MaterialAssetData material;
                if (resp.getFound() && resp.hasMaterial()) {
                    deserializeMaterialAssetData(resp.getMaterial(), material);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _getMaterialResponseCallback) {
                    // Note: Cap'n Proto schema has requestId but callback expects errorMessage
                    // Pass empty error message when found, generic error when not found
                    std::string errorMessage = resp.getFound() ? "" : "Material not found";
                    _getMaterialResponseCallback(resp.getFound(), material, errorMessage);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MATERIAL_RESOLVED:
            {
                auto resolved = message.getMaterialResolved();
                std::array<uint8_t, 32> materialId{};
                auto idData = resolved.getMaterialId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), materialId.begin());
                }

                MaterialAssetData material;
                if (resolved.hasMaterial()) {
                    deserializeMaterialAssetData(resolved.getMaterial(), material);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _materialResolvedCallback) {
                    _materialResolvedCallback(materialId, material);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MESH_MATERIAL_BINDING_REQUEST:
            {
                auto request = message.getMeshMaterialBindingRequest();
                uint64_t entityId = request.getEntityId();
                uint64_t requestId = request.getRequestId();

                std::vector<std::array<uint8_t, 32>> materialIds;
                for (auto matIdData : request.getMaterialIds()) {
                    std::array<uint8_t, 32> matId{};
                    if (matIdData.size() == 32) {
                        std::copy(matIdData.begin(), matIdData.end(), matId.begin());
                    }
                    materialIds.push_back(matId);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _meshMaterialBindingCallback) {
                    _meshMaterialBindingCallback(entityId, materialIds, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MESH_MATERIAL_BINDING_RESPONSE:
            {
                auto response = message.getMeshMaterialBindingResponse();
                bool success = response.getSuccess();
                std::string errorMessage = response.getErrorMessage().cStr();
                uint64_t requestId = response.getRequestId();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _meshMaterialBindingResponseCallback) {
                    _meshMaterialBindingResponseCallback(success, errorMessage, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::MESH_MATERIAL_BINDING_UPDATE:
            {
                auto update = message.getMeshMaterialBindingUpdate();
                uint64_t entityId = update.getEntityId();
                uint64_t originSessionId = update.getOriginSessionId();

                std::vector<std::array<uint8_t, 32>> materialIds;
                for (auto matIdData : update.getMaterialIds()) {
                    std::array<uint8_t, 32> matId{};
                    if (matIdData.size() == 32) {
                        std::copy(matIdData.begin(), matIdData.end(), matId.begin());
                    }
                    materialIds.push_back(matId);
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _meshMaterialBindingUpdateCallback) {
                    _meshMaterialBindingUpdateCallback(entityId, materialIds, originSessionId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

                // ==================================================================
                // Shader Protocol Messages
                // ==================================================================

            case Protocol::PlatformMessage::GET_SHADER_REQUEST:
            {
                auto request = message.getGetShaderRequest();
                uint64_t requestId = request.getRequestId();

                std::array<uint8_t, 32> shaderAssetId{};
                auto idData = request.getShaderAssetId();
                if (idData.size() == 32) {
                    std::copy(idData.begin(), idData.end(), shaderAssetId.begin());
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _getShaderCallback) {
                    _getShaderCallback(shaderAssetId, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::GET_SHADER_RESPONSE:
            {
                auto response = message.getGetShaderResponse();
                uint64_t requestId = response.getRequestId();

                GetShaderResponseData data;
                data.found = response.getFound();
                data.isBuiltin = response.getIsBuiltin();
                data.mainSource = response.getMainSource().cStr();

                // Modules
                for (auto mod : response.getModules()) {
                    ShaderModuleData moduleData;
                    moduleData.moduleName = mod.getModuleName().cStr();
                    moduleData.source = mod.getSource().cStr();
                    data.modules.push_back(std::move(moduleData));
                }

                // Metadata (native typed)
                auto meta = response.getMetadata();
                data.metadata.name = meta.getName().cStr();
                data.metadata.description = meta.getDescription().cStr();
                data.metadata.renderQueue = meta.getRenderQueue();  // int32_t
                data.metadata.castsShadows = meta.getCastsShadows();
                data.metadata.transparent = meta.getTransparent();
                data.metadata.author = meta.getAuthor().cStr();

                for (auto kw : meta.getKeywords()) {
                    data.metadata.keywords.push_back(kw.cStr());
                }

                for (auto param : meta.getParameters()) {
                    ShaderParameterDefData paramData;
                    paramData.name = param.getName().cStr();
                    paramData.displayName = param.getDisplayName().cStr();
                    paramData.type = fromCapnpPropertyType(static_cast<uint16_t>(param.getType()));
                    // Deserialize defaultValue if present
                    if (param.hasDefaultValue()) {
                        paramData.defaultValue = deserializePropertyValue(param.getDefaultValue());
                    }
                    // Parse KeyValue attributes
                    for (auto attr : param.getAttributes()) {
                        paramData.attributes[attr.getKey().cStr()] = attr.getValue().cStr();
                    }
                    data.metadata.parameters.push_back(std::move(paramData));
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _getShaderResponseCallback) {
                    _getShaderResponseCallback(data, requestId);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

                // ==================================================================
                // Permission System Messages
                // ==================================================================

            case Protocol::PlatformMessage::PERMISSION_REQUEST:
            {
                auto request = message.getPermissionRequest();
                uint64_t requestId = request.getRequestId();
                uint64_t requestingSessionId = request.getRequestingSessionId();
                std::string appId = request.getRequestingAppId().cStr();
                auto keyReader = request.getKey();
                PermissionKey key{keyReader.getCategory(), keyReader.getPermission()};
                std::string reason = request.getReason().cStr();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _permissionRequestCallback) {
                    _permissionRequestCallback(requestId, requestingSessionId, appId, key, reason);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::HEAD_POSE_PERMISSION_RESPONSE:
            {
                auto response = message.getHeadPosePermissionResponse();
                uint64_t requestId = response.getRequestId();
                uint64_t respondingSessionId = response.getRespondingSessionId();
                bool granted = response.getGranted();
                uint64_t grantToken = response.getGrantToken();
                bool isNewGrant = response.getIsNewGrant();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _headPosePermissionResponseCallback) {
                    _headPosePermissionResponseCallback(requestId, respondingSessionId, granted, grantToken,
                                                        isNewGrant);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::IDENTITY_PERMISSION_RESPONSE:
            {
                auto response = message.getIdentityPermissionResponse();
                uint64_t requestId = response.getRequestId();
                uint64_t respondingSessionId = response.getRespondingSessionId();
                bool granted = response.getGranted();
                uint64_t grantToken = response.getGrantToken();
                bool isNewGrant = response.getIsNewGrant();
                std::string identityHash = response.getIdentityHash().cStr();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _identityPermissionResponseCallback) {
                    _identityPermissionResponseCallback(requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                                        identityHash);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::USERNAME_PERMISSION_RESPONSE:
            {
                auto response = message.getUsernamePermissionResponse();
                uint64_t requestId = response.getRequestId();
                uint64_t respondingSessionId = response.getRespondingSessionId();
                bool granted = response.getGranted();
                uint64_t grantToken = response.getGrantToken();
                bool isNewGrant = response.getIsNewGrant();
                std::string username = response.getUsername().cStr();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _usernamePermissionResponseCallback) {
                    _usernamePermissionResponseCallback(requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                                        username);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::HOSTNAME_PERMISSION_RESPONSE:
            {
                auto response = message.getHostnamePermissionResponse();
                uint64_t requestId = response.getRequestId();
                uint64_t respondingSessionId = response.getRespondingSessionId();
                bool granted = response.getGranted();
                uint64_t grantToken = response.getGrantToken();
                bool isNewGrant = response.getIsNewGrant();
                std::string hostname = response.getHostname().cStr();

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _hostnamePermissionResponseCallback) {
                    _hostnamePermissionResponseCallback(requestId, respondingSessionId, granted, grantToken, isNewGrant,
                                                        hostname);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::PERMISSION_REVOKED:
            {
                auto revoked = message.getPermissionRevoked();
                uint64_t portalSessionId = revoked.getPortalSessionId();
                auto keyReader = revoked.getKey();
                PermissionKey key{keyReader.getCategory(), keyReader.getPermission()};

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _permissionRevokedCallback) {
                    _permissionRevokedCallback(portalSessionId, key);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::PERMISSION_REQUEST_CANCELLED:
            {
                auto cancelled = message.getPermissionRequestCancelled();
                uint64_t requestId = cancelled.getRequestId();
                auto keyReader = cancelled.getKey();
                PermissionKey key{keyReader.getCategory(), keyReader.getPermission()};

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _permissionRequestCancelledCallback) {
                    _permissionRequestCancelledCallback(requestId, key);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::REGISTER_LANDMARK_REQUEST: {
                const auto request = message.getRegisterLandmarkRequest();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                KJ_DEFER(_activeCallbacks.fetch_sub(1, std::memory_order_release));
                RegisterLandmarkRequestCallback callback;
                {
                    const std::lock_guard lock(_mutex);
                    if (!_shuttingDown.load(std::memory_order_acquire)) {
                        callback = _registerLandmarkRequestCallback;
                    }
                }

                if (!callback) {
                    break;
                }

                using DefinitionResult = Result<EntropyShared::Spatial::TrackableDefinition>;
                DefinitionResult definition;
                try {
                    definition = DefinitionResult::ok(deserializeTrackableDefinition(request.getDefinition()));
                } catch (const std::exception& error) {
                    definition = DefinitionResult::err(NetworkError::DeserializationFailed, error.what());
                }

                callback(request.getRequestId(), std::move(definition));
                break;
            }

            case Protocol::PlatformMessage::REGISTER_LANDMARK_RESPONSE:
            {
                auto resp = message.getRegisterLandmarkResponse();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _registerLandmarkResponseCallback) {
                    _registerLandmarkResponseCallback(resp.getRequestId(), resp.getSuccess(), resp.getLandmarkId(),
                                                      resp.getErrorMessage());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LANDMARK_OBSERVATION:
            {
                auto obs = message.getLandmarkObservation();
                LandmarkPose lmPose;
                if (obs.hasPose()) {
                    auto pose = obs.getPose();
                    auto pos = pose.getPosition();
                    lmPose.posX = pos.getX();
                    lmPose.posY = pos.getY();
                    lmPose.posZ = pos.getZ();
                    auto orient = pose.getOrientation();
                    lmPose.oriX = orient.getX();
                    lmPose.oriY = orient.getY();
                    lmPose.oriZ = orient.getZ();
                    lmPose.oriW = orient.getW();
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _landmarkObservationCallback) {
                    _landmarkObservationCallback(obs.getLandmarkId(), obs.getObserverSessionId(), obs.getDetected(),
                                                 lmPose, obs.getConfidence(), obs.getTimestamp());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LANDMARK_STATE_UPDATE:
            {
                auto update = message.getLandmarkStateUpdate();
                LandmarkPose lmPose;
                if (update.hasPose()) {
                    auto pose = update.getPose();
                    auto pos = pose.getPosition();
                    lmPose.posX = pos.getX();
                    lmPose.posY = pos.getY();
                    lmPose.posZ = pos.getZ();
                    auto orient = pose.getOrientation();
                    lmPose.oriX = orient.getX();
                    lmPose.oriY = orient.getY();
                    lmPose.oriZ = orient.getZ();
                    lmPose.oriW = orient.getW();
                }

                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _landmarkStateUpdateCallback) {
                    _landmarkStateUpdateCallback(update.getLandmarkId(), static_cast<uint8_t>(update.getState()),
                                                 lmPose, update.getObserverCount());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::UNREGISTER_LANDMARK_REQUEST:
            {
                auto req = message.getUnregisterLandmarkRequest();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _unregisterLandmarkRequestCallback) {
                    _unregisterLandmarkRequestCallback(req.getRequestId(), req.getLandmarkId());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::UNREGISTER_LANDMARK_RESPONSE:
            {
                auto resp = message.getUnregisterLandmarkResponse();
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _unregisterLandmarkResponseCallback) {
                    _unregisterLandmarkResponseCallback(resp.getRequestId(), resp.getSuccess(), resp.getErrorMessage());
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            case Protocol::PlatformMessage::LANDMARK_SNAPSHOT:
            {
                // Pass raw message data to callback (consumer will deserialize)
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _landmarkSnapshotCallback) {
                    _landmarkSnapshotCallback(wireBytes);
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
            }

            default:
                // Unknown or unhandled message type
                ENTROPY_LOG_WARNING(std::format("handleReceivedMessage: Unknown message type (which={})",
                                                static_cast<uint16_t>(message.which())));
                _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
                if (!_shuttingDown.load(std::memory_order_acquire) && _errorCallback) {
                    _errorCallback(NetworkError::InvalidMessage, "Unknown message type");
                }
                _activeCallbacks.fetch_sub(1, std::memory_order_release);
                break;
        }

    } catch (const std::exception& e) {
        ENTROPY_LOG_ERROR(
            std::format("handleReceivedMessage: Exception processing {} bytes: {}", wireBytes.size(), e.what()));
        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
        if (!_shuttingDown.load(std::memory_order_acquire) && _errorCallback) {
            _errorCallback(NetworkError::DeserializationFailed, e.what());
        }
        _activeCallbacks.fetch_sub(1, std::memory_order_release);
    } catch (...) {
        ENTROPY_LOG_ERROR(std::format("handleReceivedMessage: Unknown exception processing {} bytes", wireBytes.size()));
    }
}

// Property update batching methods

void NetworkSession::setBatchingEnabled(bool enabled) {
    _batchingEnabled.store(enabled, std::memory_order_relaxed);
}

Result<void> NetworkSession::flushPropertyUpdates() {
    auto allowed = checkOrdinarySend();
    if (allowed.failed()) {
        return allowed;
    }

    // Move pending updates out of accumulator
    std::unordered_map<PropertyHash, PendingPropertyUpdate> updates;
    {
        std::lock_guard<std::mutex> lock(_pendingUpdatesMutex);
        if (_pendingPropertyUpdates.empty()) {
            return Result<void>::ok();  // Nothing to flush
        }
        updates = std::move(_pendingPropertyUpdates);
        _pendingPropertyUpdates.clear();
    }

    if (!_connection || !_connection->isConnected()) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (!_handshakeComplete) {
        return Result<void>::err(NetworkError::HandshakeFailed, "Handshake not complete");
    }

    try {
        // Build Cap'n Proto PropertyUpdateBatch
        capnp::MallocMessageBuilder builder;
        auto message = Protocol::PlatformMessage::init(builder);
        auto batch = message.initPropertyUpdateBatch();

        // Set timestamp and sequence
        batch.setTimestamp(getCurrentTimestampMicros());
        batch.setSequence(_batchSequenceNumber.fetch_add(1, std::memory_order_relaxed));

        // Add all updates
        auto updatesList = batch.initUpdates(updates.size());
        size_t index = 0;
        for (const auto& [hash, pending] : updates) {
            writePropertyUpdate(updatesList[index++], {hash, pending.type, pending.value, pending.revision},
                                pending.actionNumber, pending.preview);
        }

        // Serialize
        auto serialized = serialize(builder);
        if (serialized.failed()) {
            return Result<void>::err(serialized.error, serialized.errorMessage);
        }

        // Send on unreliable channel
        auto result = sendLegacyMessage(serialized.value, LegacyDelivery::Unreliable);

        // Update statistics
        std::lock_guard<std::mutex> lock(_batchStatsMutex);
        if (result.success()) {
            _batchStats.totalBatchesSent++;
            _batchStats.totalUpdatesSent += updates.size();
            _batchStats.averageBatchSize =
                _batchStats.totalUpdatesSent / std::max(_batchStats.totalBatchesSent, static_cast<uint64_t>(1));
        }

        return result;

    } catch (const std::exception& e) {
        return Result<void>::err(NetworkError::SerializationFailed, e.what());
    }
}

NetworkSession::PropertyBatchStats NetworkSession::getPropertyBatchStats() const {
    std::lock_guard<std::mutex> lock(_batchStatsMutex);
    return _batchStats;
}

size_t NetworkSession::getPendingPropertyUpdateCount() const {
    std::lock_guard<std::mutex> lock(_pendingUpdatesMutex);
    return _pendingPropertyUpdates.size();
}

// ============================================================================
// EntityBuilder Implementation
// ============================================================================

NetworkSession::EntityBuilder::EntityBuilder(NetworkSession& session, uint64_t entityId, const std::string& appId,
                                             const std::string& typeName, uint64_t parentId)
    : _session(session), _entityId(entityId), _appId(appId), _typeName(typeName), _parentId(parentId) {}

NetworkSession::ComponentHandle NetworkSession::EntityBuilder::attach(const ComponentSchema& schema) {
    return ComponentHandle(*this, schema);
}

Result<void> NetworkSession::EntityBuilder::sync() {
    if (_synced) {
        return Result<void>::err(NetworkError::AlreadyExists, "Entity already synced");
    }
    _synced = true;

    // Group properties by component type
    std::unordered_map<ComponentTypeHash, ComponentGroupData> componentGroups;

    for (const auto& prop : _properties) {
        auto& group = componentGroups[prop.componentType];
        if (group.typeHash.isNull()) {
            group.typeHash = prop.componentType;
            // Try to get component name from schema registry
            if (_session._schemaRegistry) {
                auto schema = _session._schemaRegistry->getSchema(prop.componentType);
                if (schema.has_value()) {
                    group.componentName = schema->componentName;
                } else {
                    group.componentName = "Unknown";
                }
            } else {
                group.componentName = "Unknown";
            }
        }
        group.properties.push_back(prop);
    }

    // Convert to vector
    std::vector<ComponentGroupData> components;
    components.reserve(componentGroups.size());
    for (auto& [hash, group] : componentGroups) {
        components.push_back(std::move(group));
    }

    // Send EntityCreated with component groups
    auto result = _session.sendEntityCreated(_entityId, _appId, _typeName, _parentId, components);
    if (result.failed()) {
        return result;
    }

    // Send pending property updates
    for (const auto& [hash, type, value] : _pendingUpdates) {
        auto updateResult = _session.sendPropertyUpdate(hash, type, value, 0, 0, false);
        if (updateResult.failed()) {
            ENTROPY_LOG_WARNING(std::format("Failed to send property update: {}", updateResult.errorMessage));
        }
    }

    return Result<void>::ok();
}

NetworkSession::EntityBuilder NetworkSession::createEntity(const std::string& typeName, const std::string& appId,
                                                           uint64_t parentId) {
    return EntityBuilder(*this, nextEntityId(), appId, typeName, parentId);
}

// ============================================================================
// ComponentHandle Implementation
// ============================================================================

NetworkSession::ComponentHandle::ComponentHandle(EntityBuilder& entity, const ComponentSchema& schema)
    : _entity(entity), _schema(schema) {}

template <typename T>
NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set(const std::string& propertyName, const T& value) {
    // Find property in schema
    for (const auto& propDef : _schema.properties) {
        if (propDef.name == propertyName) {
            // Compute property hash
            auto hash = computePropertyHash(_entity._entityId, _schema.typeHash, propertyName);

            // Create PropertyMetadata for registration
            PropertyMetadata meta;
            meta.hash = hash;
            meta.entityId = _entity._entityId;
            meta.componentType = _schema.typeHash;
            meta.propertyName = propertyName;
            meta.type = propDef.type;
            meta.registeredAt = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();

            _entity._properties.push_back(meta);

            // Queue property update
            _entity._pendingUpdates.emplace_back(hash, propDef.type, PropertyValue(value));
            return *this;
        }
    }

    ENTROPY_LOG_WARNING(std::format("Property '{}' not found in schema '{}'", propertyName, _schema.componentName));
    return *this;
}

// Explicit template instantiations for common types
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<int32_t>(const std::string&,
                                                                                        const int32_t&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<int64_t>(const std::string&,
                                                                                        const int64_t&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<float>(const std::string&, const float&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<double>(const std::string&,
                                                                                       const double&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<Vec2>(const std::string&, const Vec2&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<Vec3>(const std::string&, const Vec3&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<Vec4>(const std::string&, const Vec4&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<Quat>(const std::string&, const Quat&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<std::string>(const std::string&,
                                                                                            const std::string&);
template NetworkSession::ComponentHandle& NetworkSession::ComponentHandle::set<bool>(const std::string&, const bool&);

}  // namespace EntropyEngine::Networking
