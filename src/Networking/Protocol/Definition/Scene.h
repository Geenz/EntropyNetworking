/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"
#include "Values.h"

namespace Volary::PlatformWire {

struct VOLARY_PLATFORM_RECORD PropertyUpdate {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(1, PropertyType, expectedType);
    VOLARY_PLATFORM_MEMBER(2, PropertyValue, value);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, revision);  // Client to canvas: base revision; canvas to client: revision at send
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, actionNumber);  // Client to canvas: 0 for a set or preview; canvas to client: 0
    VOLARY_PLATFORM_MEMBER(5, bool, preview);  // A drag preview value
};

struct VOLARY_PLATFORM_RECORD PropertyUpdateBatch {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, timestamp);  // Microseconds since Unix epoch (1970-01-01 00:00:00 UTC)
    VOLARY_PLATFORM_MEMBER(1, std::uint32_t, sequence);  // Monotonic sequence number
    VOLARY_PLATFORM_MEMBER(2, List<PropertyUpdate>, updates);
};

struct VOLARY_PLATFORM_RECORD PropertyRegistration {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(2, PropertyHash128, componentType);  // ComponentTypeHash from ComponentSchema
    VOLARY_PLATFORM_MEMBER(3, Text, propertyName);  // e.g., "position", "health"
    VOLARY_PLATFORM_MEMBER(4, PropertyType, type);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, registeredAt);  // Microseconds since Unix epoch (1970-01-01 00:00:00 UTC)
};

struct VOLARY_PLATFORM_RECORD VisitCommandBinding {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(1, Data, payload);
    VOLARY_PLATFORM_MEMBER(2, Text, permission);
};

struct VOLARY_PLATFORM_RECORD VisitCommandTarget {
    VOLARY_PLATFORM_MEMBER(0, Text, origin);
    VOLARY_PLATFORM_MEMBER(1, Text, appId);
    VOLARY_PLATFORM_MEMBER(2, Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(3, Text, resource);
    VOLARY_PLATFORM_MEMBER(4, Text, audience);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, stateOperationId);
    VOLARY_PLATFORM_MEMBER(6, std::uint64_t, nativeId);
    VOLARY_PLATFORM_MEMBER(7, std::uint64_t, publicationGeneration);
    VOLARY_PLATFORM_MEMBER(8, Data, entityUuid);
    VOLARY_PLATFORM_MEMBER(9, List<VisitCommandBinding>, commands);
};

struct VOLARY_PLATFORM_RECORD PortalAssetShare {
    VOLARY_PLATFORM_MEMBER(0, Text, origin);
    VOLARY_PLATFORM_MEMBER(1, Text, appId);
    VOLARY_PLATFORM_MEMBER(2, Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(3, Text, resource);
    VOLARY_PLATFORM_MEMBER(4, Text, audience);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(6, List<std::uint16_t>, field);
    VOLARY_PLATFORM_MEMBER(7, std::uint64_t, publicationGeneration);
};

struct VOLARY_PLATFORM_RECORD ComponentGroup {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, typeHash);  // ComponentTypeHash
    VOLARY_PLATFORM_MEMBER(1, Text, componentName);  // Human-readable name (e.g., "Transform")
    VOLARY_PLATFORM_MEMBER(2, List<PropertyRegistration>, properties);  // Properties within this component
    VOLARY_PLATFORM_MEMBER(3, PortalAssetShare, assetShare);
    VOLARY_PLATFORM_MEMBER(4, VisitCommandTarget, commandTarget);
};

struct VOLARY_PLATFORM_RECORD EntityCreated {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(1, Text, appId);
    VOLARY_PLATFORM_MEMBER(2, Text, typeName);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, parentId);  // 0 = root
    VOLARY_PLATFORM_MEMBER(4, List<ComponentGroup>, components);  // Properties grouped by component
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, targetSceneId);  // Scene to add entity to (0 = use default)
    VOLARY_PLATFORM_MEMBER(6, Text, entityName);  // Flecs entity name for client-side identification
    VOLARY_PLATFORM_MEMBER(7, Text, entityUuid);  // Canvas-issued UUIDv4, empty on client requests
};

struct VOLARY_PLATFORM_RECORD ComponentAdded {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(1, ComponentGroup, component);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, actionNumber);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, componentRevision);  // Canvas revision of this presence transition
};

struct VOLARY_PLATFORM_RECORD ComponentRemoved {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(1, PropertyHash128, typeHash);  // Which component was removed
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, actionNumber);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, componentRevision);  // Canvas revision of this presence transition
};

struct VOLARY_PLATFORM_RECORD EntityDestroyed {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, actionNumber);  // Client to canvas: required action number; canvas to client: 0
};

struct VOLARY_PLATFORM_RECORD PropertySnapshot {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(1, PropertyValue, value);
};

struct VOLARY_PLATFORM_RECORD RegisterPropertiesRequest {
    VOLARY_PLATFORM_MEMBER(0, List<PropertyRegistration>, properties);
};

struct VOLARY_PLATFORM_RECORD RegisterPropertiesResponse {
    VOLARY_PLATFORM_MEMBER(0, List<PropertyHash128>, succeeded);
    VOLARY_PLATFORM_MEMBER(1, List<PropertyHash128>, failed);
    VOLARY_PLATFORM_MEMBER(2, List<Text>, errors);  // Error message for each failed hash
};

struct VOLARY_PLATFORM_RECORD UnregisterEntityRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);
};

struct VOLARY_PLATFORM_RECORD UnregisterEntityResponse {
    VOLARY_PLATFORM_MEMBER(0, List<PropertyHash128>, removedHashes);
};

struct VOLARY_PLATFORM_RECORD PropertyDefinitionData {
    VOLARY_PLATFORM_MEMBER(0, Text, name);  // Property name (e.g., "position", "health")
    VOLARY_PLATFORM_MEMBER(1, PropertyType, type);  // Property type
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, offset);  // Byte offset within component struct
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, size);  // Size in bytes
    VOLARY_PLATFORM_DEFAULT(4, bool, required, true);  // Whether this property must be present (default: true)
    VOLARY_PLATFORM_MEMBER(5, PropertyValue, defaultValue);  // Optional default value (check hasDefaultValue)
    VOLARY_PLATFORM_DEFAULT(6, bool, hasDefaultValue, false);  // Whether defaultValue is set
};

struct VOLARY_PLATFORM_RECORD ComponentSchemaData {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, typeHash);  // Unique component type identifier
    VOLARY_PLATFORM_MEMBER(1, Text, appId);  // Originating application ID
    VOLARY_PLATFORM_MEMBER(2, Text, componentName);  // Human-readable component name
    VOLARY_PLATFORM_MEMBER(3, std::uint32_t, schemaVersion);  // Schema version for evolution
    VOLARY_PLATFORM_MEMBER(4, PropertyHash128, structuralHash);  // Hash of field names, types and order
    VOLARY_PLATFORM_MEMBER(5, List<PropertyDefinitionData>, properties);
    VOLARY_PLATFORM_MEMBER(6, std::uint64_t, totalSize);  // Total component size in bytes
    VOLARY_PLATFORM_MEMBER(7, bool, isPublic);  // Whether schema is published for discovery
};

struct VOLARY_PLATFORM_RECORD RegisterSchemaRequest {
    VOLARY_PLATFORM_MEMBER(0, ComponentSchemaData, schema);
};

struct VOLARY_PLATFORM_RECORD RegisterSchemaResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, PropertyHash128, typeHash);  // ComponentTypeHash on success
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);  // Error message on failure
};

struct VOLARY_PLATFORM_RECORD QueryPublicSchemasRequest {};

struct VOLARY_PLATFORM_RECORD QueryPublicSchemasResponse {
    VOLARY_PLATFORM_MEMBER(0, List<ComponentSchemaData>, schemas);
};

struct VOLARY_PLATFORM_RECORD PublishSchemaRequest {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, typeHash);  // ComponentTypeHash to publish
};

struct VOLARY_PLATFORM_RECORD PublishSchemaResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD UnpublishSchemaRequest {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, typeHash);  // ComponentTypeHash to unpublish
};

struct VOLARY_PLATFORM_RECORD UnpublishSchemaResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD SchemaNack {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, typeHash);  // Unknown ComponentTypeHash that triggered the NACK
    VOLARY_PLATFORM_MEMBER(1, Text, reason);  // Human-readable reason (e.g., "Schema not found in registry")
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, timestamp);  // When the NACK occurred (microseconds since epoch)
};

struct VOLARY_PLATFORM_RECORD SchemaAdvertisement {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, typeHash);  // ComponentTypeHash being advertised
    VOLARY_PLATFORM_MEMBER(1, Text, appId);  // Application ID
    VOLARY_PLATFORM_MEMBER(2, Text, componentName);  // Component name
    VOLARY_PLATFORM_MEMBER(3, std::uint32_t, schemaVersion);  // Schema version
};

struct VOLARY_PLATFORM_RECORD CreateNodeRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint32_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, Text, appId);
    VOLARY_PLATFORM_MEMBER(2, Text, typeName);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, parentId);
};

struct VOLARY_PLATFORM_RECORD CreateNodeResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint32_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, nodeId);
    VOLARY_PLATFORM_MEMBER(2, bool, success);
    VOLARY_PLATFORM_MEMBER(3, Text, errorMessage);  // Empty if success
    VOLARY_PLATFORM_MEMBER(4, Text, entityUuid);
};

struct VOLARY_PLATFORM_RECORD DestroyNodeRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint32_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, nodeId);
};

struct VOLARY_PLATFORM_RECORD DestroyNodeResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint32_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, bool, success);
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD SceneManifest {
    VOLARY_PLATFORM_MEMBER(0, std::uint32_t, totalNodes);
    VOLARY_PLATFORM_MEMBER(1, std::uint16_t, estimatedChunks);
    VOLARY_PLATFORM_MEMBER(2, List<Text>, activeApps);
    VOLARY_PLATFORM_MEMBER(3, bool, compressed);
};

struct VOLARY_PLATFORM_RECORD NodeState {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(1, Text, appId);
    VOLARY_PLATFORM_MEMBER(2, Text, typeName);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, parentId);
    VOLARY_PLATFORM_MEMBER(4, List<PropertySnapshot>, properties);
};

struct VOLARY_PLATFORM_RECORD SceneSnapshotChunk {
    VOLARY_PLATFORM_MEMBER(0, std::uint16_t, chunkIndex);
    VOLARY_PLATFORM_MEMBER(1, std::uint16_t, totalChunks);
    VOLARY_PLATFORM_MEMBER(2, bool, compressed);
    VOLARY_PLATFORM_MEMBER(3, List<NodeState>, nodes);
};

struct VOLARY_PLATFORM_RECORD CreateSceneRequest {
    VOLARY_PLATFORM_MEMBER(0, Text, sceneName);  // Human-readable scene name
    VOLARY_PLATFORM_MEMBER(1, bool, transient);  // If true, scene is deleted when owning session disconnects
};

struct VOLARY_PLATFORM_RECORD CreateSceneResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, sceneId);  // Unique scene identifier
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD DestroySceneRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, sceneId);
};

struct VOLARY_PLATFORM_RECORD DestroySceneResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD SetSceneEnabledRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, sceneId);
    VOLARY_PLATFORM_MEMBER(1, bool, enabled);
};

struct VOLARY_PLATFORM_RECORD SetSceneEnabledResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD AddEntityToSceneRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, sceneId);
};

struct VOLARY_PLATFORM_RECORD AddEntityToSceneResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

enum class VOLARY_PLATFORM_ENUM ActionKind : std::uint16_t {
    setProperty = 0,
    destroyEntity = 1,
    addComponent = 2,
    removeComponent = 3
};

enum class VOLARY_PLATFORM_ENUM ActionResult : std::uint16_t {
    accepted = 0,
    lost = 1,
    rejected = 2,
    refused = 3,
    neverArrived = 4,
    pending = 5
};

struct VOLARY_PLATFORM_RECORD ActionOutcome {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, actionNumber);
    VOLARY_PLATFORM_MEMBER(1, bool, ownAction);
    VOLARY_PLATFORM_MEMBER(2, ActionKind, kind);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(4, PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(5, ActionResult, result);
    VOLARY_PLATFORM_MEMBER(6, std::uint64_t, revision);
    VOLARY_PLATFORM_MEMBER(7, bool, hasValue);
    VOLARY_PLATFORM_MEMBER(8, PropertyType, expectedType);
    VOLARY_PLATFORM_MEMBER(9, PropertyValue, value);
    VOLARY_PLATFORM_MEMBER(10, PropertyHash128, componentTypeHash);
    VOLARY_PLATFORM_MEMBER(11, bool, hasComponentPresence);
    VOLARY_PLATFORM_MEMBER(12, bool, componentPresent);
};

struct VOLARY_PLATFORM_RECORD ActionStatusRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, actionNumber);
    VOLARY_PLATFORM_MEMBER(1, ActionKind, kind);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(3, PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(4, PropertyHash128, componentTypeHash);
};

struct VOLARY_PLATFORM_RECORD VoteRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, voteId);
    VOLARY_PLATFORM_MEMBER(1, ActionKind, kind);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(3, PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, revision);
};

struct VOLARY_PLATFORM_RECORD VoteAnswer {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, voteId);
    VOLARY_PLATFORM_MEMBER(1, bool, possible);
};

struct VOLARY_PLATFORM_RECORD PropertyRevision {
    VOLARY_PLATFORM_MEMBER(0, PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, revision);
};

struct VOLARY_PLATFORM_RECORD PropertyRevisionSnapshot {
    VOLARY_PLATFORM_MEMBER(0, List<PropertyRevision>, revisions);
};

struct VOLARY_PLATFORM_RECORD SceneEditPermissionResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, respondingSessionId);
    VOLARY_PLATFORM_MEMBER(2, bool, granted);
    VOLARY_PLATFORM_MEMBER(3, bool, isNewGrant);
};

struct VOLARY_PLATFORM_OPERATIONS SceneOperations {
    VOLARY_PLATFORM_MEMBER(0, PropertyUpdateBatch, propertyUpdateBatch);
    VOLARY_PLATFORM_MEMBER(1, EntityCreated, entityCreated);
    VOLARY_PLATFORM_MEMBER(2, EntityDestroyed, entityDestroyed);
    VOLARY_PLATFORM_MEMBER(3, CreateNodeRequest, createNodeRequest);
    VOLARY_PLATFORM_MEMBER(4, CreateNodeResponse, createNodeResponse);
    VOLARY_PLATFORM_MEMBER(5, DestroyNodeRequest, destroyNodeRequest);
    VOLARY_PLATFORM_MEMBER(6, DestroyNodeResponse, destroyNodeResponse);
    VOLARY_PLATFORM_MEMBER(7, SceneManifest, sceneManifest);
    VOLARY_PLATFORM_MEMBER(8, SceneSnapshotChunk, sceneSnapshotChunk);
    VOLARY_PLATFORM_MEMBER(9, RegisterPropertiesRequest, registerPropertiesRequest);
    VOLARY_PLATFORM_MEMBER(10, RegisterPropertiesResponse, registerPropertiesResponse);
    VOLARY_PLATFORM_MEMBER(11, UnregisterEntityRequest, unregisterEntityRequest);
    VOLARY_PLATFORM_MEMBER(12, UnregisterEntityResponse, unregisterEntityResponse);
    VOLARY_PLATFORM_MEMBER(13, RegisterSchemaRequest, registerSchemaRequest);
    VOLARY_PLATFORM_MEMBER(14, RegisterSchemaResponse, registerSchemaResponse);
    VOLARY_PLATFORM_MEMBER(15, QueryPublicSchemasRequest, queryPublicSchemasRequest);
    VOLARY_PLATFORM_MEMBER(16, QueryPublicSchemasResponse, queryPublicSchemasResponse);
    VOLARY_PLATFORM_MEMBER(17, PublishSchemaRequest, publishSchemaRequest);
    VOLARY_PLATFORM_MEMBER(18, PublishSchemaResponse, publishSchemaResponse);
    VOLARY_PLATFORM_MEMBER(19, UnpublishSchemaRequest, unpublishSchemaRequest);
    VOLARY_PLATFORM_MEMBER(20, UnpublishSchemaResponse, unpublishSchemaResponse);
    VOLARY_PLATFORM_MEMBER(21, SchemaNack, schemaNack);
    VOLARY_PLATFORM_MEMBER(22, SchemaAdvertisement, schemaAdvertisement);
    VOLARY_PLATFORM_MEMBER(23, CreateSceneRequest, createSceneRequest);
    VOLARY_PLATFORM_MEMBER(24, CreateSceneResponse, createSceneResponse);
    VOLARY_PLATFORM_MEMBER(25, DestroySceneRequest, destroySceneRequest);
    VOLARY_PLATFORM_MEMBER(26, DestroySceneResponse, destroySceneResponse);
    VOLARY_PLATFORM_MEMBER(27, SetSceneEnabledRequest, setSceneEnabledRequest);
    VOLARY_PLATFORM_MEMBER(28, SetSceneEnabledResponse, setSceneEnabledResponse);
    VOLARY_PLATFORM_MEMBER(29, AddEntityToSceneRequest, addEntityToSceneRequest);
    VOLARY_PLATFORM_MEMBER(30, AddEntityToSceneResponse, addEntityToSceneResponse);
    VOLARY_PLATFORM_MEMBER(31, ComponentAdded, componentAdded);
    VOLARY_PLATFORM_MEMBER(32, ComponentRemoved, componentRemoved);
    VOLARY_PLATFORM_MEMBER(33, ActionOutcome, actionOutcome);
    VOLARY_PLATFORM_MEMBER(34, ActionStatusRequest, actionStatusRequest);
    VOLARY_PLATFORM_MEMBER(35, VoteRequest, voteRequest);
    VOLARY_PLATFORM_MEMBER(36, VoteAnswer, voteAnswer);
    VOLARY_PLATFORM_MEMBER(37, PropertyRevisionSnapshot, propertyRevisionSnapshot);
    VOLARY_PLATFORM_MEMBER(38, SceneEditPermissionResponse, sceneEditPermissionResponse);
};

}  // namespace Volary::PlatformWire
