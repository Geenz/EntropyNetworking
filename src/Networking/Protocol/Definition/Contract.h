/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Scene.h"

namespace Volary::PlatformWire {

struct VOLARY_PLATFORM_RECORD ContractRelayBinding {
    VOLARY_PLATFORM_MEMBER(Text, origin);
    VOLARY_PLATFORM_MEMBER(Text, broadcaster);
    VOLARY_PLATFORM_MEMBER(Text, destination);
    VOLARY_PLATFORM_MEMBER(Data, challenge);
    VOLARY_PLATFORM_MEMBER(Data, signature);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, expiresAtUnixMs);
    VOLARY_PLATFORM_MEMBER(List<List<std::uint16_t>>, fields);
};

struct VOLARY_PLATFORM_RECORD ContractStateStream {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(Text, resource);
    VOLARY_PLATFORM_MEMBER(Text, audience);
    VOLARY_PLATFORM_MEMBER(Data, payload);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, kind);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, generation);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, revision);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(ContractRelayBinding, relay);
};

struct VOLARY_PLATFORM_RECORD ControllerTrigger {
    VOLARY_PLATFORM_MEMBER(float, value);
};

struct VOLARY_PLATFORM_RECORD InputState {
    VOLARY_PLATFORM_MEMBER(Vec3, position);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, method);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, changedButton);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, buttons);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, modifiers);
    VOLARY_PLATFORM_MEMBER(bool, buttonsKnown);
    VOLARY_PLATFORM_MEMBER(bool, modifiersKnown);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, phase);
    VOLARY_PLATFORM_MEMBER(ControllerTrigger, rightTrigger);
};

struct VOLARY_PLATFORM_RECORD ContractCommand {
    VOLARY_PLATFORM_MEMBER(std::uint16_t, kind);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, status);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(Text, targetCanvas);
    VOLARY_PLATFORM_MEMBER(Text, targetApp);
    VOLARY_PLATFORM_MEMBER(Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(Text, resource);
    VOLARY_PLATFORM_MEMBER(Text, audience);
    VOLARY_PLATFORM_MEMBER(Text, originCanvas);
    VOLARY_PLATFORM_MEMBER(Text, callerApp);
    VOLARY_PLATFORM_MEMBER(Text, callerPrincipal);
    VOLARY_PLATFORM_MEMBER(Text, callerInstance);
    VOLARY_PLATFORM_MEMBER(Data, payload);
    VOLARY_PLATFORM_MEMBER(Text, callerDigest);
    VOLARY_PLATFORM_MEMBER(Data, callerSignature);
    VOLARY_PLATFORM_MEMBER(Text, callerPublisher);
    VOLARY_PLATFORM_MEMBER(std::uint32_t, retryAfterMs);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, expiresAtUnixMs);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, actor);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, stateOperationId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, nativeId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, publicationGeneration);
    VOLARY_PLATFORM_MEMBER(Data, entityUuid);
    VOLARY_PLATFORM_MEMBER(InputState, input);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, inputGrantId);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, inputKind);
};

struct VOLARY_PLATFORM_RECORD ContractAssetRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(Text, resource);
    VOLARY_PLATFORM_MEMBER(Text, audience);
    VOLARY_PLATFORM_MEMBER(List<std::uint16_t>, field);
    VOLARY_PLATFORM_MEMBER(Data, assetId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, offset);
};

struct VOLARY_PLATFORM_RECORD ContractAssetResponse {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(bool, found);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, totalSize);
    VOLARY_PLATFORM_MEMBER(Data, data);
};

struct VOLARY_PLATFORM_RECORD PortalAssetRangeRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(Text, origin);
    VOLARY_PLATFORM_MEMBER(Text, appId);
    VOLARY_PLATFORM_MEMBER(Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(Text, resource);
    VOLARY_PLATFORM_MEMBER(Text, audience);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(List<std::uint16_t>, field);
    VOLARY_PLATFORM_MEMBER(Data, assetId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, offset);
    VOLARY_PLATFORM_DEFAULT(bool, byId, false);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, publicationGeneration);
};

struct VOLARY_PLATFORM_RECORD PortalVisitRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(Text, venueId);
    VOLARY_PLATFORM_DEFAULT(bool, leave, false);
};

struct VOLARY_PLATFORM_RECORD PortalVisitResult {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(Text, venueId);
    VOLARY_PLATFORM_MEMBER(bool, accepted);
    VOLARY_PLATFORM_MEMBER(Text, detail);
    VOLARY_PLATFORM_DEFAULT(bool, leave, false);
};

struct VOLARY_PLATFORM_RECORD VisitSceneRequest {
    VOLARY_PLATFORM_MEMBER(Text, appId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(Text, resource);
    VOLARY_PLATFORM_MEMBER(Text, audience);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
};

struct VOLARY_PLATFORM_RECORD VisitSceneSnapshot {
    VOLARY_PLATFORM_MEMBER(VisitSceneRequest, request);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, revision);
    VOLARY_PLATFORM_MEMBER(bool, removed);
    VOLARY_PLATFORM_MEMBER(Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(Text, permission);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, nativeId);
    VOLARY_PLATFORM_MEMBER(Data, uuid);
    VOLARY_PLATFORM_MEMBER(Text, label);
    VOLARY_PLATFORM_MEMBER(List<float>, translation);
    VOLARY_PLATFORM_MEMBER(List<float>, rotation);
    VOLARY_PLATFORM_MEMBER(List<float>, scale);
    VOLARY_PLATFORM_MEMBER(Data, mesh);
    VOLARY_PLATFORM_MEMBER(List<std::uint16_t>, meshField);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, publicationGeneration);
    VOLARY_PLATFORM_MEMBER(List<VisitCommandBinding>, commands);
};

struct VOLARY_PLATFORM_RECORD VisitScenePublication {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, nativeId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(Text, resource);
    VOLARY_PLATFORM_MEMBER(Text, audience);
    VOLARY_PLATFORM_MEMBER(bool, removed);
    VOLARY_PLATFORM_MEMBER(List<std::uint16_t>, meshField);
    VOLARY_PLATFORM_MEMBER(List<VisitCommandBinding>, commands);
};

struct VOLARY_PLATFORM_OPERATIONS ContractOperations {
    VOLARY_PLATFORM_MEMBER(ContractAssetRequest, contractAssetRequest);
    VOLARY_PLATFORM_MEMBER(ContractAssetResponse, contractAssetResponse);
    VOLARY_PLATFORM_MEMBER(ContractCommand, contractCommand);
    VOLARY_PLATFORM_MEMBER(ContractStateStream, contractRelayStream);
    VOLARY_PLATFORM_MEMBER(PortalAssetRangeRequest, portalAssetRangeRequest);
    VOLARY_PLATFORM_MEMBER(ContractAssetResponse, portalAssetRangeResponse);
    VOLARY_PLATFORM_MEMBER(PortalVisitRequest, portalVisitRequest);
    VOLARY_PLATFORM_MEMBER(PortalVisitResult, portalVisitResult);
    VOLARY_PLATFORM_MEMBER(VisitSceneRequest, visitSceneRequest);
    VOLARY_PLATFORM_MEMBER(VisitSceneSnapshot, visitSceneSnapshot);
    VOLARY_PLATFORM_MEMBER(VisitScenePublication, visitScenePublication);
};

}  // namespace Volary::PlatformWire
