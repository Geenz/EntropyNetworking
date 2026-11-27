/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Scene.h"

namespace Volary::PlatformWire {

struct VOLARY_PLATFORM_RECORD ContractRelayBinding {
    VOLARY_PLATFORM_MEMBER(0, Text, origin);
    VOLARY_PLATFORM_MEMBER(1, Text, broadcaster);
    VOLARY_PLATFORM_MEMBER(2, Text, destination);
    VOLARY_PLATFORM_MEMBER(3, Data, challenge);
    VOLARY_PLATFORM_MEMBER(4, Data, signature);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, expiresAtUnixMs);
    VOLARY_PLATFORM_MEMBER(6, List<List<std::uint16_t>>, fields);
};

struct VOLARY_PLATFORM_RECORD ContractStateStream {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(1, Text, resource);
    VOLARY_PLATFORM_MEMBER(2, Text, audience);
    VOLARY_PLATFORM_MEMBER(3, Data, payload);
    VOLARY_PLATFORM_MEMBER(4, std::uint16_t, kind);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, generation);
    VOLARY_PLATFORM_MEMBER(6, std::uint64_t, revision);
    VOLARY_PLATFORM_MEMBER(7, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(8, ContractRelayBinding, relay);
};

struct VOLARY_PLATFORM_RECORD ControllerTrigger {
    VOLARY_PLATFORM_MEMBER(0, float, value);
};

struct VOLARY_PLATFORM_RECORD InputState {
    VOLARY_PLATFORM_MEMBER(0, Vec3, position);
    VOLARY_PLATFORM_MEMBER(1, std::uint16_t, method);
    VOLARY_PLATFORM_MEMBER(2, std::uint16_t, changedButton);
    VOLARY_PLATFORM_MEMBER(3, std::uint16_t, buttons);
    VOLARY_PLATFORM_MEMBER(4, std::uint16_t, modifiers);
    VOLARY_PLATFORM_MEMBER(5, bool, buttonsKnown);
    VOLARY_PLATFORM_MEMBER(6, bool, modifiersKnown);
    VOLARY_PLATFORM_MEMBER(7, std::uint16_t, phase);
    VOLARY_PLATFORM_MEMBER(8, ControllerTrigger, rightTrigger);
};

struct VOLARY_PLATFORM_RECORD ContractCommand {
    VOLARY_PLATFORM_MEMBER(0, std::uint16_t, kind);
    VOLARY_PLATFORM_MEMBER(1, std::uint16_t, status);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(4, Text, targetCanvas);
    VOLARY_PLATFORM_MEMBER(5, Text, targetApp);
    VOLARY_PLATFORM_MEMBER(6, Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(7, Text, resource);
    VOLARY_PLATFORM_MEMBER(8, Text, audience);
    VOLARY_PLATFORM_MEMBER(9, Text, originCanvas);
    VOLARY_PLATFORM_MEMBER(10, Text, callerApp);
    VOLARY_PLATFORM_MEMBER(11, Text, callerPrincipal);
    VOLARY_PLATFORM_MEMBER(12, Text, callerInstance);
    VOLARY_PLATFORM_MEMBER(13, Data, payload);
    VOLARY_PLATFORM_MEMBER(14, Text, callerDigest);
    VOLARY_PLATFORM_MEMBER(15, Data, callerSignature);
    VOLARY_PLATFORM_MEMBER(16, Text, callerPublisher);
    VOLARY_PLATFORM_MEMBER(17, std::uint32_t, retryAfterMs);
    VOLARY_PLATFORM_MEMBER(18, std::uint64_t, expiresAtUnixMs);
    VOLARY_PLATFORM_MEMBER(19, std::uint16_t, actor);
    VOLARY_PLATFORM_MEMBER(20, std::uint64_t, stateOperationId);
    VOLARY_PLATFORM_MEMBER(21, std::uint64_t, nativeId);
    VOLARY_PLATFORM_MEMBER(22, std::uint64_t, publicationGeneration);
    VOLARY_PLATFORM_MEMBER(23, Data, entityUuid);
    VOLARY_PLATFORM_MEMBER(24, InputState, input);
    VOLARY_PLATFORM_MEMBER(25, std::uint64_t, inputGrantId);
    VOLARY_PLATFORM_MEMBER(26, std::uint16_t, inputKind);
};

struct VOLARY_PLATFORM_RECORD ContractAssetRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(2, Text, resource);
    VOLARY_PLATFORM_MEMBER(3, Text, audience);
    VOLARY_PLATFORM_MEMBER(4, List<std::uint16_t>, field);
    VOLARY_PLATFORM_MEMBER(5, Data, assetId);
    VOLARY_PLATFORM_MEMBER(6, std::uint64_t, offset);
};

struct VOLARY_PLATFORM_RECORD ContractAssetResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, bool, found);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, totalSize);
    VOLARY_PLATFORM_MEMBER(3, Data, data);
};

struct VOLARY_PLATFORM_RECORD PortalAssetRangeRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, Text, origin);
    VOLARY_PLATFORM_MEMBER(2, Text, appId);
    VOLARY_PLATFORM_MEMBER(3, Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(4, Text, resource);
    VOLARY_PLATFORM_MEMBER(5, Text, audience);
    VOLARY_PLATFORM_MEMBER(6, std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(7, List<std::uint16_t>, field);
    VOLARY_PLATFORM_MEMBER(8, Data, assetId);
    VOLARY_PLATFORM_MEMBER(9, std::uint64_t, offset);
    VOLARY_PLATFORM_DEFAULT(10, bool, byId, false);
    VOLARY_PLATFORM_MEMBER(11, std::uint64_t, publicationGeneration);
};

struct VOLARY_PLATFORM_RECORD PortalVisitRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, Text, venueId);
};

struct VOLARY_PLATFORM_RECORD PortalVisitResult {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, Text, venueId);
    VOLARY_PLATFORM_MEMBER(2, bool, accepted);
    VOLARY_PLATFORM_MEMBER(3, Text, detail);
};

struct VOLARY_PLATFORM_RECORD VisitSceneRequest {
    VOLARY_PLATFORM_MEMBER(0, Text, appId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(2, Text, resource);
    VOLARY_PLATFORM_MEMBER(3, Text, audience);
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, requestId);
};

struct VOLARY_PLATFORM_RECORD VisitSceneSnapshot {
    VOLARY_PLATFORM_MEMBER(0, VisitSceneRequest, request);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, revision);
    VOLARY_PLATFORM_MEMBER(2, bool, removed);
    VOLARY_PLATFORM_MEMBER(3, Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(4, Text, permission);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, nativeId);
    VOLARY_PLATFORM_MEMBER(6, Data, uuid);
    VOLARY_PLATFORM_MEMBER(7, Text, label);
    VOLARY_PLATFORM_MEMBER(8, List<float>, translation);
    VOLARY_PLATFORM_MEMBER(9, List<float>, rotation);
    VOLARY_PLATFORM_MEMBER(10, List<float>, scale);
    VOLARY_PLATFORM_MEMBER(11, Data, mesh);
    VOLARY_PLATFORM_MEMBER(12, List<std::uint16_t>, meshField);
    VOLARY_PLATFORM_MEMBER(13, std::uint64_t, publicationGeneration);
    VOLARY_PLATFORM_MEMBER(14, List<VisitCommandBinding>, commands);
};

struct VOLARY_PLATFORM_RECORD VisitScenePublication {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, nativeId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(2, Text, resource);
    VOLARY_PLATFORM_MEMBER(3, Text, audience);
    VOLARY_PLATFORM_MEMBER(4, bool, removed);
    VOLARY_PLATFORM_MEMBER(5, List<std::uint16_t>, meshField);
    VOLARY_PLATFORM_MEMBER(6, List<VisitCommandBinding>, commands);
};

struct VOLARY_PLATFORM_OPERATIONS ContractOperations {
    VOLARY_PLATFORM_MEMBER(0, ContractAssetRequest, contractAssetRequest);
    VOLARY_PLATFORM_MEMBER(1, ContractAssetResponse, contractAssetResponse);
    VOLARY_PLATFORM_MEMBER(2, ContractCommand, contractCommand);
    VOLARY_PLATFORM_MEMBER(3, ContractStateStream, contractRelayStream);
    VOLARY_PLATFORM_MEMBER(4, PortalAssetRangeRequest, portalAssetRangeRequest);
    VOLARY_PLATFORM_MEMBER(5, ContractAssetResponse, portalAssetRangeResponse);
    VOLARY_PLATFORM_MEMBER(6, PortalVisitRequest, portalVisitRequest);
    VOLARY_PLATFORM_MEMBER(7, PortalVisitResult, portalVisitResult);
    VOLARY_PLATFORM_MEMBER(8, VisitSceneRequest, visitSceneRequest);
    VOLARY_PLATFORM_MEMBER(9, VisitSceneSnapshot, visitSceneSnapshot);
    VOLARY_PLATFORM_MEMBER(10, VisitScenePublication, visitScenePublication);
};

}  // namespace Volary::PlatformWire
