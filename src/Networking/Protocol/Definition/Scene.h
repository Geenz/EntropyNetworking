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
    VOLARY_PLATFORM_MEMBER(PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(PropertyType, expectedType);
    VOLARY_PLATFORM_MEMBER(PropertyValue, value);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, revision);  // Client to canvas: base revision; canvas to client: revision at send
    VOLARY_PLATFORM_MEMBER(std::uint64_t, actionNumber);  // Client to canvas: 0 for a set or preview; canvas to client: 0
    VOLARY_PLATFORM_MEMBER(bool, preview);  // A drag preview value
};

struct VOLARY_PLATFORM_RECORD PropertyUpdateBatch {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, timestamp);  // Microseconds since Unix epoch (1970-01-01 00:00:00 UTC)
    VOLARY_PLATFORM_MEMBER(std::uint32_t, sequence);  // Monotonic sequence number
    VOLARY_PLATFORM_MEMBER(List<PropertyUpdate>, updates);
};

struct VOLARY_PLATFORM_RECORD PropertyRegistration {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(PropertyHash128, componentType);  // ComponentTypeHash from ComponentSchema
    VOLARY_PLATFORM_MEMBER(Text, propertyName);  // e.g., "position", "health"
    VOLARY_PLATFORM_MEMBER(PropertyType, type);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, registeredAt);  // Microseconds since Unix epoch (1970-01-01 00:00:00 UTC)
};

struct VOLARY_PLATFORM_RECORD VisitCommandBinding {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(Data, payload);
    VOLARY_PLATFORM_MEMBER(Text, permission);
};

struct VOLARY_PLATFORM_RECORD VisitCommandTarget {
    VOLARY_PLATFORM_MEMBER(Text, origin);
    VOLARY_PLATFORM_MEMBER(Text, appId);
    VOLARY_PLATFORM_MEMBER(Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(Text, resource);
    VOLARY_PLATFORM_MEMBER(Text, audience);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, stateOperationId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, nativeId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, publicationGeneration);
    VOLARY_PLATFORM_MEMBER(Data, entityUuid);
    VOLARY_PLATFORM_MEMBER(List<VisitCommandBinding>, commands);
};

struct VOLARY_PLATFORM_RECORD PortalAssetShare {
    VOLARY_PLATFORM_MEMBER(Text, origin);
    VOLARY_PLATFORM_MEMBER(Text, appId);
    VOLARY_PLATFORM_MEMBER(Text, schemaDigest);
    VOLARY_PLATFORM_MEMBER(Text, resource);
    VOLARY_PLATFORM_MEMBER(Text, audience);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, operationId);
    VOLARY_PLATFORM_MEMBER(List<std::uint16_t>, field);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, publicationGeneration);
};

struct VOLARY_PLATFORM_RECORD ComponentGroup {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, typeHash);  // ComponentTypeHash
    VOLARY_PLATFORM_MEMBER(Text, componentName);  // Human-readable name (e.g., "Transform")
    VOLARY_PLATFORM_MEMBER(List<PropertyRegistration>, properties);  // Properties within this component
    VOLARY_PLATFORM_MEMBER(PortalAssetShare, assetShare);
    VOLARY_PLATFORM_MEMBER(VisitCommandTarget, commandTarget);
};

struct VOLARY_PLATFORM_RECORD EntityCreated {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(Text, appId);
    VOLARY_PLATFORM_MEMBER(Text, typeName);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, parentId);  // 0 = root
    VOLARY_PLATFORM_MEMBER(List<ComponentGroup>, components);  // Properties grouped by component
    VOLARY_PLATFORM_MEMBER(std::uint64_t, targetSceneId);  // Scene to add entity to (0 = use default)
    VOLARY_PLATFORM_MEMBER(Text, entityName);  // Flecs entity name for client-side identification
    VOLARY_PLATFORM_MEMBER(Text, entityUuid);  // Canvas-issued UUIDv4, empty on client requests
};

struct VOLARY_PLATFORM_RECORD ComponentAdded {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(ComponentGroup, component);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, actionNumber);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, componentRevision);  // Canvas revision of this presence transition
};

struct VOLARY_PLATFORM_RECORD ComponentRemoved {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(PropertyHash128, typeHash);  // Which component was removed
    VOLARY_PLATFORM_MEMBER(std::uint64_t, actionNumber);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, componentRevision);  // Canvas revision of this presence transition
};

struct VOLARY_PLATFORM_RECORD EntityDestroyed {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, actionNumber);  // Client to canvas: required action number; canvas to client: 0
};

struct VOLARY_PLATFORM_RECORD PropertySnapshot {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(PropertyValue, value);
};

struct VOLARY_PLATFORM_RECORD RegisterPropertiesRequest {
    VOLARY_PLATFORM_MEMBER(List<PropertyRegistration>, properties);
};

struct VOLARY_PLATFORM_RECORD RegisterPropertiesResponse {
    VOLARY_PLATFORM_MEMBER(List<PropertyHash128>, succeeded);
    VOLARY_PLATFORM_MEMBER(List<PropertyHash128>, failed);
    VOLARY_PLATFORM_MEMBER(List<Text>, errors);  // Error message for each failed hash
};

struct VOLARY_PLATFORM_RECORD UnregisterEntityRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
};

struct VOLARY_PLATFORM_RECORD UnregisterEntityResponse {
    VOLARY_PLATFORM_MEMBER(List<PropertyHash128>, removedHashes);
};

struct VOLARY_PLATFORM_RECORD PropertyDefinitionData {
    VOLARY_PLATFORM_MEMBER(Text, name);  // Property name (e.g., "position", "health")
    VOLARY_PLATFORM_MEMBER(PropertyType, type);  // Property type
    VOLARY_PLATFORM_MEMBER(std::uint64_t, offset);  // Byte offset within component struct
    VOLARY_PLATFORM_MEMBER(std::uint64_t, size);  // Size in bytes
    VOLARY_PLATFORM_DEFAULT(bool, required, true);  // Whether this property must be present (default: true)
    VOLARY_PLATFORM_MEMBER(PropertyValue, defaultValue);  // Optional default value (check hasDefaultValue)
    VOLARY_PLATFORM_DEFAULT(bool, hasDefaultValue, false);  // Whether defaultValue is set
};

struct VOLARY_PLATFORM_RECORD ComponentSchemaData {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, typeHash);  // Unique component type identifier
    VOLARY_PLATFORM_MEMBER(Text, appId);  // Originating application ID
    VOLARY_PLATFORM_MEMBER(Text, componentName);  // Human-readable component name
    VOLARY_PLATFORM_MEMBER(std::uint32_t, schemaVersion);  // Schema version for evolution
    VOLARY_PLATFORM_MEMBER(PropertyHash128, structuralHash);  // Hash of field names, types and order
    VOLARY_PLATFORM_MEMBER(List<PropertyDefinitionData>, properties);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, totalSize);  // Total component size in bytes
    VOLARY_PLATFORM_MEMBER(bool, isPublic);  // Whether schema is published for discovery
};

struct VOLARY_PLATFORM_RECORD RegisterSchemaRequest {
    VOLARY_PLATFORM_MEMBER(ComponentSchemaData, schema);
};

struct VOLARY_PLATFORM_RECORD RegisterSchemaResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(PropertyHash128, typeHash);  // ComponentTypeHash on success
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);  // Error message on failure
};

struct VOLARY_PLATFORM_RECORD QueryPublicSchemasRequest {};

struct VOLARY_PLATFORM_RECORD QueryPublicSchemasResponse {
    VOLARY_PLATFORM_MEMBER(List<ComponentSchemaData>, schemas);
};

struct VOLARY_PLATFORM_RECORD PublishSchemaRequest {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, typeHash);  // ComponentTypeHash to publish
};

struct VOLARY_PLATFORM_RECORD PublishSchemaResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD UnpublishSchemaRequest {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, typeHash);  // ComponentTypeHash to unpublish
};

struct VOLARY_PLATFORM_RECORD UnpublishSchemaResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD SchemaNack {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, typeHash);  // Unknown ComponentTypeHash that triggered the NACK
    VOLARY_PLATFORM_MEMBER(Text, reason);  // Human-readable reason (e.g., "Schema not found in registry")
    VOLARY_PLATFORM_MEMBER(std::uint64_t, timestamp);  // When the NACK occurred (microseconds since epoch)
};

struct VOLARY_PLATFORM_RECORD SchemaAdvertisement {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, typeHash);  // ComponentTypeHash being advertised
    VOLARY_PLATFORM_MEMBER(Text, appId);  // Application ID
    VOLARY_PLATFORM_MEMBER(Text, componentName);  // Component name
    VOLARY_PLATFORM_MEMBER(std::uint32_t, schemaVersion);  // Schema version
};

struct VOLARY_PLATFORM_RECORD CreateNodeRequest {
    VOLARY_PLATFORM_MEMBER(std::uint32_t, requestId);
    VOLARY_PLATFORM_MEMBER(Text, appId);
    VOLARY_PLATFORM_MEMBER(Text, typeName);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, parentId);
};

struct VOLARY_PLATFORM_RECORD CreateNodeResponse {
    VOLARY_PLATFORM_MEMBER(std::uint32_t, requestId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, nodeId);
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);  // Empty if success
    VOLARY_PLATFORM_MEMBER(Text, entityUuid);
};

struct VOLARY_PLATFORM_RECORD DestroyNodeRequest {
    VOLARY_PLATFORM_MEMBER(std::uint32_t, requestId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, nodeId);
};

struct VOLARY_PLATFORM_RECORD DestroyNodeResponse {
    VOLARY_PLATFORM_MEMBER(std::uint32_t, requestId);
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD SceneManifest {
    VOLARY_PLATFORM_MEMBER(std::uint32_t, totalNodes);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, estimatedChunks);
    VOLARY_PLATFORM_MEMBER(List<Text>, activeApps);
    VOLARY_PLATFORM_MEMBER(bool, compressed);
};

struct VOLARY_PLATFORM_RECORD NodeState {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(Text, appId);
    VOLARY_PLATFORM_MEMBER(Text, typeName);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, parentId);
    VOLARY_PLATFORM_MEMBER(List<PropertySnapshot>, properties);
};

struct VOLARY_PLATFORM_RECORD SceneSnapshotChunk {
    VOLARY_PLATFORM_MEMBER(std::uint16_t, chunkIndex);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, totalChunks);
    VOLARY_PLATFORM_MEMBER(bool, compressed);
    VOLARY_PLATFORM_MEMBER(List<NodeState>, nodes);
};

struct VOLARY_PLATFORM_RECORD CreateSceneRequest {
    VOLARY_PLATFORM_MEMBER(Text, sceneName);  // Human-readable scene name
    VOLARY_PLATFORM_MEMBER(bool, transient);  // If true, scene is deleted when owning session disconnects
};

struct VOLARY_PLATFORM_RECORD CreateSceneResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, sceneId);  // Unique scene identifier
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD DestroySceneRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, sceneId);
};

struct VOLARY_PLATFORM_RECORD DestroySceneResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD SetSceneEnabledRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, sceneId);
    VOLARY_PLATFORM_MEMBER(bool, enabled);
};

struct VOLARY_PLATFORM_RECORD SetSceneEnabledResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD AddEntityToSceneRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, sceneId);
};

struct VOLARY_PLATFORM_RECORD AddEntityToSceneResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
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
    VOLARY_PLATFORM_MEMBER(std::uint64_t, actionNumber);
    VOLARY_PLATFORM_MEMBER(bool, ownAction);
    VOLARY_PLATFORM_MEMBER(ActionKind, kind);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(ActionResult, result);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, revision);
    VOLARY_PLATFORM_MEMBER(bool, hasValue);
    VOLARY_PLATFORM_MEMBER(PropertyType, expectedType);
    VOLARY_PLATFORM_MEMBER(PropertyValue, value);
    VOLARY_PLATFORM_MEMBER(PropertyHash128, componentTypeHash);
    VOLARY_PLATFORM_MEMBER(bool, hasComponentPresence);
    VOLARY_PLATFORM_MEMBER(bool, componentPresent);
};

struct VOLARY_PLATFORM_RECORD ActionStatusRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, actionNumber);
    VOLARY_PLATFORM_MEMBER(ActionKind, kind);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(PropertyHash128, componentTypeHash);
};

struct VOLARY_PLATFORM_RECORD VoteRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, voteId);
    VOLARY_PLATFORM_MEMBER(ActionKind, kind);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);
    VOLARY_PLATFORM_MEMBER(PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, revision);
};

struct VOLARY_PLATFORM_RECORD VoteAnswer {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, voteId);
    VOLARY_PLATFORM_MEMBER(bool, possible);
};

struct VOLARY_PLATFORM_RECORD PropertyRevision {
    VOLARY_PLATFORM_MEMBER(PropertyHash128, propertyHash);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, revision);
};

struct VOLARY_PLATFORM_RECORD PropertyRevisionSnapshot {
    VOLARY_PLATFORM_MEMBER(List<PropertyRevision>, revisions);
};

struct VOLARY_PLATFORM_RECORD SceneEditPermissionResponse {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, respondingSessionId);
    VOLARY_PLATFORM_MEMBER(bool, granted);
    VOLARY_PLATFORM_MEMBER(bool, isNewGrant);
};

struct VOLARY_PLATFORM_OPERATIONS SceneOperations {
    VOLARY_PLATFORM_MEMBER(PropertyUpdateBatch, propertyUpdateBatch);
    VOLARY_PLATFORM_MEMBER(EntityCreated, entityCreated);
    VOLARY_PLATFORM_MEMBER(EntityDestroyed, entityDestroyed);
    VOLARY_PLATFORM_MEMBER(CreateNodeRequest, createNodeRequest);
    VOLARY_PLATFORM_MEMBER(CreateNodeResponse, createNodeResponse);
    VOLARY_PLATFORM_MEMBER(DestroyNodeRequest, destroyNodeRequest);
    VOLARY_PLATFORM_MEMBER(DestroyNodeResponse, destroyNodeResponse);
    VOLARY_PLATFORM_MEMBER(SceneManifest, sceneManifest);
    VOLARY_PLATFORM_MEMBER(SceneSnapshotChunk, sceneSnapshotChunk);
    VOLARY_PLATFORM_MEMBER(RegisterPropertiesRequest, registerPropertiesRequest);
    VOLARY_PLATFORM_MEMBER(RegisterPropertiesResponse, registerPropertiesResponse);
    VOLARY_PLATFORM_MEMBER(UnregisterEntityRequest, unregisterEntityRequest);
    VOLARY_PLATFORM_MEMBER(UnregisterEntityResponse, unregisterEntityResponse);
    VOLARY_PLATFORM_MEMBER(RegisterSchemaRequest, registerSchemaRequest);
    VOLARY_PLATFORM_MEMBER(RegisterSchemaResponse, registerSchemaResponse);
    VOLARY_PLATFORM_MEMBER(QueryPublicSchemasRequest, queryPublicSchemasRequest);
    VOLARY_PLATFORM_MEMBER(QueryPublicSchemasResponse, queryPublicSchemasResponse);
    VOLARY_PLATFORM_MEMBER(PublishSchemaRequest, publishSchemaRequest);
    VOLARY_PLATFORM_MEMBER(PublishSchemaResponse, publishSchemaResponse);
    VOLARY_PLATFORM_MEMBER(UnpublishSchemaRequest, unpublishSchemaRequest);
    VOLARY_PLATFORM_MEMBER(UnpublishSchemaResponse, unpublishSchemaResponse);
    VOLARY_PLATFORM_MEMBER(SchemaNack, schemaNack);
    VOLARY_PLATFORM_MEMBER(SchemaAdvertisement, schemaAdvertisement);
    VOLARY_PLATFORM_MEMBER(CreateSceneRequest, createSceneRequest);
    VOLARY_PLATFORM_MEMBER(CreateSceneResponse, createSceneResponse);
    VOLARY_PLATFORM_MEMBER(DestroySceneRequest, destroySceneRequest);
    VOLARY_PLATFORM_MEMBER(DestroySceneResponse, destroySceneResponse);
    VOLARY_PLATFORM_MEMBER(SetSceneEnabledRequest, setSceneEnabledRequest);
    VOLARY_PLATFORM_MEMBER(SetSceneEnabledResponse, setSceneEnabledResponse);
    VOLARY_PLATFORM_MEMBER(AddEntityToSceneRequest, addEntityToSceneRequest);
    VOLARY_PLATFORM_MEMBER(AddEntityToSceneResponse, addEntityToSceneResponse);
    VOLARY_PLATFORM_MEMBER(ComponentAdded, componentAdded);
    VOLARY_PLATFORM_MEMBER(ComponentRemoved, componentRemoved);
    VOLARY_PLATFORM_MEMBER(ActionOutcome, actionOutcome);
    VOLARY_PLATFORM_MEMBER(ActionStatusRequest, actionStatusRequest);
    VOLARY_PLATFORM_MEMBER(VoteRequest, voteRequest);
    VOLARY_PLATFORM_MEMBER(VoteAnswer, voteAnswer);
    VOLARY_PLATFORM_MEMBER(PropertyRevisionSnapshot, propertyRevisionSnapshot);
    VOLARY_PLATFORM_MEMBER(SceneEditPermissionResponse, sceneEditPermissionResponse);
};

}  // namespace Volary::PlatformWire
