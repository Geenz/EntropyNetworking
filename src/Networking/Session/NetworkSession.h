/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#pragma once

#include <EntropyCore.h>
#include <Spatial/TrackableDefinition.h>
#include <capnp/any.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <compare>
#include <deque>
#include <functional>
#include <initializer_list>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include "../Core/ComponentSchemaRegistry.h"
#include "../Core/ErrorCodes.h"
#include "../Core/PermissionTypes.h"
#include "../Core/PropertyRegistry.h"
#include "../Core/SchemaNackPolicy.h"
#include "../Core/SchemaNackTracker.h"
#include "../Protocol/MessageSerializer.h"
#include "../Protocol/SessionProtocolCodec.h"
#include "../Transport/NetworkConnection.h"

namespace EntropyEngine::Networking
{

/// Compact pose for landmark network messages.
/// Avoids decomposed float parameters that invite transposition bugs.
struct LandmarkPose
{
    float posX = 0, posY = 0, posZ = 0;
    float oriX = 0, oriY = 0, oriZ = 0, oriW = 1;

    /// Construct from glm types (quat component order: w,x,y,z)
    static LandmarkPose fromGlm(const glm::vec3& pos, const glm::quat& ori) {
        return {pos.x, pos.y, pos.z, ori.x, ori.y, ori.z, ori.w};
    }

    [[nodiscard]] glm::vec3 position() const {
        return {posX, posY, posZ};
    }
    [[nodiscard]] glm::quat orientation() const {
        return {oriW, oriX, oriY, oriZ};
    }
};

/**
 * NetworkSession - High-level session that manages a peer connection
 *
 * Wraps a NetworkConnection and provides protocol-level functionality:
 * - Message serialization/deserialization
 * - Automatic routing (reliable vs unreliable channels)
 * - Property registry management
 * - Protocol message callbacks
 */
class NetworkSession : public Core::EntropyObject
{
    friend class SessionManager;  // Allow SessionManager to register callbacks via fan-out
public:
    /**
     * Property registration info passed with EntityCreated callback.
     * Contains all the metadata needed to reconstruct property deltas from hashes.
     */
    struct PropertyRegistrationInfo
    {
        PropertyHash propertyHash;                // 128-bit hash for this property
        uint64_t entityId = 0;                    // Entity this property belongs to
        ComponentTypeHash componentType;          // Component type hash
        std::string propertyName;                 // Property name (e.g., "position")
        PropertyType type = PropertyType::Int32;  // Property type (default to Int32)
    };

    /// An immutable app payload. Copying this handle retains its backing frame;
    /// clearing the last handle releases the frame's receive-budget reservation.
    class ContractPayload {
    public:
        ContractPayload() = default;
        ContractPayload(std::vector<uint8_t> bytes);
        ContractPayload(std::initializer_list<uint8_t> bytes) : ContractPayload(std::vector<uint8_t>(bytes)) {}

        const uint8_t* data() const {
            return _data.get();
        }
        size_t size() const {
            return _data ? _size : 0;
        }
        bool empty() const {
            return size() == 0;
        }
        const uint8_t* begin() const {
            return data();
        }
        const uint8_t* end() const {
            return empty() ? data() : data() + _size;
        }
        const uint8_t& operator[](size_t index) const {
            return data()[index];
        }
        void clear() {
            _data.reset();
        }
        /// Detach just the payload for mutation or long-lived storage.
        [[nodiscard]] std::vector<uint8_t> copyBytes() const {
            return std::vector<uint8_t>(begin(), end());
        }
        bool operator==(const ContractPayload& other) const;
        bool operator==(const std::vector<uint8_t>& other) const;

    private:
        friend class NetworkSession;
        ContractPayload(const std::shared_ptr<const void>& owner, std::span<const uint8_t> bytes);
        std::shared_ptr<const uint8_t> _data;
        size_t _size = 0;
    };

    struct VisitCommandBinding {
        uint64_t operationId = 0;
        ContractPayload payload;
        std::string permission;
        bool operator==(const VisitCommandBinding&) const = default;
    };

    struct VisitCommandTarget {
        std::string origin;
        std::string appId;
        std::string schemaDigest;
        std::string resource;
        std::string audience;
        uint64_t stateOperationId = 0;
        uint64_t nativeId = 0;
        uint64_t publicationGeneration = 0;
        std::array<uint8_t, 16> entityUuid{};
        std::vector<VisitCommandBinding> commands;
        bool operator==(const VisitCommandTarget&) const = default;
    };

    struct PortalAssetShare {
        std::string origin;
        std::string appId;
        std::string schemaDigest;
        std::string resource;
        std::string audience;
        uint64_t operationId = 0;
        std::vector<uint16_t> field;
        uint64_t publicationGeneration = 0;
        auto operator<=>(const PortalAssetShare&) const = default;
    };

    /**
     * Component group data for wire protocol - groups properties under a component.
     */
    struct ComponentGroupData
    {
        ComponentTypeHash typeHash;                // ComponentTypeHash
        std::string componentName;                 // Human-readable name (e.g., "Transform")
        std::vector<PropertyMetadata> properties;  // Properties within this component
        std::optional<PortalAssetShare> assetShare;
        std::optional<VisitCommandTarget> commandTarget;
    };

    enum class ActionKind : uint8_t
    {
        SetProperty,
        DestroyEntity,
        AddComponent,
        RemoveComponent
    };

    enum class ActionResult : uint8_t
    {
        Accepted,
        Lost,
        Rejected,
        Refused,
        NeverArrived,
        Pending
    };

    /// Destroy keys use a zero property hash.
    struct ActionKey {
        ActionKind kind = ActionKind::SetProperty;
        uint64_t entityId = 0;
        PropertyHash propertyHash;
        ComponentTypeHash componentTypeHash;

        bool operator==(const ActionKey&) const = default;
    };

    struct ActionKeyHash {
        size_t operator()(const ActionKey& key) const noexcept;
    };

    struct ActionOutcomeData
    {
        uint64_t actionNumber = 0;
        bool ownAction = false;
        ActionKind kind = ActionKind::SetProperty;
        uint64_t entityId = 0;
        PropertyHash propertyHash;
        ActionResult result = ActionResult::Accepted;
        uint64_t revision = 0;
        bool hasValue = false;
        PropertyType expectedType = PropertyType::Int32;
        PropertyValue value;
        ComponentTypeHash componentTypeHash;
        bool hasComponentPresence = false;
        bool componentPresent = false;
    };

    struct ActionStatusRequestData
    {
        uint64_t actionNumber = 0;
        ActionKind kind = ActionKind::SetProperty;
        uint64_t entityId = 0;
        PropertyHash propertyHash;
        ComponentTypeHash componentTypeHash;
    };

    struct VoteRequestData
    {
        uint64_t voteId = 0;
        ActionKind kind = ActionKind::SetProperty;
        uint64_t entityId = 0;
        PropertyHash propertyHash;
        uint64_t revision = 0;
    };

    struct PropertyRevisionData
    {
        PropertyHash propertyHash;
        uint64_t revision = 0;
    };

    // Message type callbacks
    using EntityCreatedCallback = std::function<void(
        uint64_t entityId, const std::string& appId, const std::string& typeName, uint64_t parentId,
        const std::vector<ComponentGroupData>& components, uint64_t targetSceneId, const std::string& entityName,
        const std::string& entityUuid)>;
    using EntityDestroyedCallback = std::function<void(uint64_t entityId, uint64_t actionNumber)>;
    using ComponentAddedCallback = std::function<void(uint64_t entityId, const ComponentGroupData& component)>;
    using ComponentRemovedCallback = std::function<void(uint64_t entityId, ComponentTypeHash typeHash)>;
    using ComponentAddedRequestCallback = std::function<void(uint64_t, const ComponentGroupData&, uint64_t)>;
    using ComponentAddedStateCallback = std::function<void(uint64_t, const ComponentGroupData&, uint64_t)>;
    using ComponentRemovedRequestCallback = std::function<void(uint64_t, ComponentTypeHash, uint64_t)>;
    using ComponentRemovedStateCallback = std::function<void(uint64_t, ComponentTypeHash, uint64_t)>;
    using CreateNodeResponseCallback =
        std::function<void(uint32_t requestId, uint64_t nodeId, bool success, const std::string& errorMessage,
                           const std::string& entityUuid)>;
    using PropertyUpdateCallback = std::function<void(const std::vector<uint8_t>& data)>;
    using PropertyUpdateReaderCallback = std::function<void(capnp::AnyStruct::Reader batch)>;
    using SceneSnapshotCallback = std::function<void(const std::vector<uint8_t>& data)>;
    using HandshakeCallback = std::function<void(const std::string& clientType, const std::string& clientId,
                                                 const std::vector<uint8_t>& launchId,
                                                 const std::vector<uint8_t>& instanceToken,
                                                 const std::string& manifest)>;

    struct HandshakeExchangeContext {
        bool serverSide = false;
        std::string clientType;
        std::string clientId;
        std::vector<uint8_t> launchId;
        std::vector<uint8_t> instanceToken;
        std::string manifest;
        std::string coreDescriptorDigest;
        std::array<uint8_t, 32> channelBinding{};
    };

    struct HandshakeExchangeStep {
        std::vector<uint8_t> reply;
        bool complete = false;
        bool pairedPortal = false;
        bool canvasVisit = false;
    };

    using HandshakeExchangeHandler =
        std::function<Result<HandshakeExchangeStep>(std::span<const uint8_t>, const HandshakeExchangeContext&)>;
    using HandshakeAdmissionCallback = std::function<Result<void>(const HandshakeExchangeContext&)>;

    struct ContractStateSnapshot {
        uint64_t operationId = 0;
        std::string resource;
        std::string audience;
        ContractPayload payload;
        bool removed = false;
        uint64_t streamGeneration = 0;
        uint64_t revision = 0;
    };
    enum class ContractStateStreamKind { Renew, Baseline, Upsert, Remove, Withdraw };
    struct ContractRelayBinding {
        std::string origin;
        std::string broadcaster;
        std::string destination;
        std::vector<uint8_t> challenge;
        std::vector<uint8_t> signature;
        uint64_t expiresAtUnixMs = 0;
        std::vector<std::vector<uint16_t>> fields{};
    };
    struct ContractStateStreamFrame {
        ContractStateSnapshot state;
        ContractStateStreamKind kind = ContractStateStreamKind::Renew;
        uint64_t generation = 0;
        uint64_t revision = 0;
        uint64_t requestId = 0;
        std::optional<ContractRelayBinding> relay = std::nullopt;
    };
    using ContractStateStreamCallback = std::function<void(ContractStateStreamFrame)>;

    enum class InputMethod : uint16_t { Unspecified, Mouse, Touch, Pen, Hand, Keyboard, Controller };
    enum class InputButton : uint16_t { Primary = 1, Secondary = 2, Auxiliary = 4 };
    enum class InputModifier : uint16_t { Shift = 1, Control = 2, Alt = 4, Meta = 8 };
    enum class InputKind : uint16_t { Activation, Movement, Controller, Gaze };
    enum class InputPhase : uint16_t { None, Entered, Moved, Exited };
    static constexpr size_t INPUT_KIND_COUNT = static_cast<size_t>(InputKind::Gaze) + 1;
    static constexpr uint32_t INPUT_SAMPLE_LIFETIME_MS = 2000;
    static constexpr uint32_t INPUT_MOVEMENT_LIFETIME_MS = INPUT_SAMPLE_LIFETIME_MS;

    [[nodiscard]] static constexpr bool isContinuousInput(InputKind kind) {
        return kind == InputKind::Movement || kind == InputKind::Controller || kind == InputKind::Gaze;
    }

    struct InputState {
        // A hit point in the published target's local frame at the time of input.
        std::optional<glm::vec3> position;
        std::optional<InputButton> changedButton;
        // An absent set is undisclosed or unavailable. A present zero is a known empty set.
        std::optional<uint16_t> buttons;
        std::optional<uint16_t> modifiers;
        InputMethod method = InputMethod::Unspecified;
        InputPhase phase = InputPhase::None;
        // The normalized right trigger, including zero on release.
        std::optional<float> rightTrigger;

        bool operator==(const InputState&) const = default;
    };
    [[nodiscard]] static bool isActivationPermission(std::string_view appId, std::string_view permission);
    [[nodiscard]] static bool isMovementPermission(std::string_view appId, std::string_view permission);
    [[nodiscard]] static bool isControllerPermission(std::string_view appId, std::string_view permission);
    [[nodiscard]] static bool isGazePermission(std::string_view appId, std::string_view permission);

    enum class ContractCommandActor { App, Visitor };
    enum class ContractCommandKind { Call, Invoke, Reply, GrantInput, RevokeInput, Cancel, CancelAck };
    enum class ContractCommandStatus {
        Pending, Applied, Denied, Unavailable, Conflict, Throttled, InputPermissionRequired, Canceled, AlreadyDispatched
    };
    struct ContractCommandFrame {
        ContractCommandKind kind = ContractCommandKind::Call;
        ContractCommandStatus status = ContractCommandStatus::Pending;
        uint64_t requestId = 0;
        uint64_t operationId = 0;
        std::string targetCanvas;
        std::string targetApp;
        std::string schemaDigest;
        std::string resource;
        std::string audience;
        std::string originCanvas;
        std::string callerApp;
        std::string callerPrincipal;
        std::string callerInstance;
        ContractPayload payload;
        std::string callerDigest;
        std::vector<uint8_t> callerSignature;
        std::string callerPublisher;
        uint32_t retryAfterMs = 0;
        uint64_t expiresAtUnixMs = defaultExpiryUnixMs();

        ContractCommandActor actor = ContractCommandActor::App;
        uint64_t stateOperationId = 0;
        uint64_t nativeId = 0;
        uint64_t publicationGeneration = 0;
        std::array<uint8_t, 16> entityUuid{};
        std::optional<InputState> input = std::nullopt;
        uint64_t inputGrantId = 0;
        InputKind inputKind = InputKind::Activation;

        static uint64_t defaultExpiryUnixMs();
    };
    using ContractCommandCallback = std::function<void(ContractCommandFrame)>;

    struct ContractAssetRequest {
        uint64_t requestId;
        uint64_t operationId;
        std::string resource;
        std::string audience;
        std::vector<uint16_t> field;
        std::array<uint8_t, 32> assetId;
        uint64_t offset;
    };
    static constexpr size_t CONTRACT_ASSET_RANGE_BYTES = 64 * 1024;
    struct ContractAssetResponse {
        uint64_t requestId;
        bool found;
        uint64_t totalSize;
        std::vector<uint8_t> data;
    };
    using ContractAssetRequestCallback = std::function<void(ContractAssetRequest)>;
    using ContractAssetResponseCallback = std::function<void(ContractAssetResponse)>;

    struct PortalAssetRangeRequest {
        PortalAssetShare share;
        std::array<uint8_t, 32> assetId{};
        uint64_t requestId = 0;
        uint64_t offset = 0;
        bool byId = false;
    };

    using PortalAssetRangeRequestCallback = std::function<void(PortalAssetRangeRequest)>;
    using PortalAssetRangeResponseCallback = ContractAssetResponseCallback;
    static constexpr size_t MAX_VISIT_VENUE_ID_BYTES = 256;
    [[nodiscard]] static bool isValidVisitVenueId(std::string_view venueId);
    using VisitRequestCallback = std::function<void(uint64_t, const std::string&, bool)>;
    using VisitResultCallback = std::function<void(uint64_t, const std::string&, bool, const std::string&, bool)>;

    struct VisitSceneScope {
        std::string appId;
        uint64_t operationId = 0;
        std::string resource;
        std::string audience;
        auto operator<=>(const VisitSceneScope&) const = default;
    };

    struct VisitSceneRequest {
        VisitSceneScope scope;
        uint64_t requestId = 0;
    };

    struct VisitSceneSnapshot {
        VisitSceneScope scope;
        uint64_t requestId = 0;
        uint64_t revision = 0;
        bool removed = false;
        std::string schemaDigest;
        std::string permission;
        uint64_t nativeId = 0;
        std::array<uint8_t, 16> uuid{};
        std::string label;
        std::array<float, 3> translation{};
        std::array<float, 4> rotation{0, 0, 0, 1};
        std::array<float, 3> scale{1, 1, 1};
        std::optional<std::array<uint8_t, 32>> mesh;
        std::vector<uint16_t> meshField;
        uint64_t publicationGeneration = 0;
        std::vector<VisitCommandBinding> commands{};
        bool operator==(const VisitSceneSnapshot&) const = default;
    };

    struct VisitScenePublication {
        uint64_t nativeId = 0;
        uint64_t operationId = 0;
        std::string resource;
        std::string audience;
        bool removed = false;
        std::vector<uint16_t> meshField;
        std::vector<VisitCommandBinding> commands{};
    };

    using VisitSceneRequestCallback = std::function<void(VisitSceneRequest)>;
    using VisitSceneSnapshotCallback = std::function<void(VisitSceneSnapshot)>;
    using VisitScenePublicationCallback = std::function<void(VisitScenePublication)>;

    class ContractStateAccumulator {
    public:
        using SnapshotPtr = std::shared_ptr<const ContractStateSnapshot>;

        [[nodiscard]] Result<void> stage(ContractStateSnapshot snapshot);
        [[nodiscard]] bool empty() const;
        [[nodiscard]] bool contains(uint64_t operationId, std::string_view resource, std::string_view audience) const;
        [[nodiscard]] SnapshotPtr takeNext();
        [[nodiscard]] const std::deque<SnapshotPtr>& pending() const;
        void erase(const SnapshotPtr& snapshot);
        void clear();

    private:
        std::deque<SnapshotPtr> _pending;
        size_t _payloadBytes = 0;
    };

    using ContractStateSnapshotCallback = std::function<void(ContractStateSnapshot)>;
    using ErrorCallback = std::function<void(NetworkError error, const std::string& message)>;
    using HeartbeatCallback = std::function<void(uint64_t timestamp)>;
    using HeartbeatResponseCallback = std::function<void(uint64_t clientTimestamp, uint64_t serverTime)>;
    using DisconnectCallback = std::function<void(ConnectionState state, const std::string& reason)>;

    // Schema message callbacks
    using RegisterSchemaResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;
    using QueryPublicSchemasResponseCallback = std::function<void(const std::vector<ComponentSchema>& schemas)>;
    using PublishSchemaResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;
    using UnpublishSchemaResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;
    using SchemaNackCallback =
        std::function<void(ComponentTypeHash typeHash, const std::string& reason, uint64_t timestamp)>;
    using SchemaAdvertisementCallback = std::function<void(ComponentTypeHash typeHash, const std::string& appId,
                                                           const std::string& componentName, uint32_t schemaVersion)>;

    // =========================================================================
    // Asset Metadata Data Structures
    // =========================================================================

    // Shader parameter definition for metadata
    struct ShaderParameterDefData
    {
        std::string name;
        std::string displayName;
        PropertyType type = PropertyType::Float32;
        std::optional<PropertyValue> defaultValue;
        std::map<std::string, std::string> attributes;  // key -> value
    };

    // Shader metadata
    struct ShaderMetadataData
    {
        std::string name;
        std::string description;
        std::vector<std::string> keywords;
        std::vector<ShaderParameterDefData> parameters;
        int32_t renderQueue = 2000;
        bool castsShadows = true;
        bool transparent = false;
        std::string author;
    };

    // Texture metadata (mirrors TextureMetadata in SDK)
    struct TextureMetadataData
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depth = 1;
        uint32_t mipLevels = 1;
        uint32_t arrayLayers = 1;
        uint8_t textureType = 1;  // TextureType enum
        uint8_t format = 3;       // TextureFormat enum (RGBA8 = 3)
        uint8_t colorSpace = 1;   // ColorSpace enum (sRGB = 1)
        bool generateMips = false;
        std::string sourceFile;
    };

    // Asset metadata variant - supports shader and texture metadata
    enum class AssetMetadataType : uint8_t
    {
        None = 0,
        Shader = 1,
        Texture = 2
    };

    struct AssetMetadataData
    {
        AssetMetadataType type = AssetMetadataType::None;
        std::optional<ShaderMetadataData> shaderMetadata;
        std::optional<TextureMetadataData> textureMetadata;
    };

    // Asset entry data structure (mirrors AssetEntry in PlatformTypes.capnp)
    struct AssetEntryData
    {
        std::array<uint8_t, 32> id{};
        std::string uri;
        uint8_t contentType = 0;
        uint64_t sizeBytes = 0;
        bool encrypted = false;
        std::array<uint8_t, 32> plaintextHash{};
        std::string appId;
        bool persistent = false;
        AssetMetadataData metadata;  // Type-specific metadata
    };

    // Asset resolve response data structure
    struct AssetResolveResponseData
    {
        bool found = false;
        AssetEntryData entry;
        bool hasKey = false;
        std::array<uint8_t, 32> key{};
        uint8_t deliveryMethod = 0;
        uint64_t requestId = 0;  // For response correlation
    };

    // Asset message callbacks (requestId added for correlation)
    using AssetAdvertiseCallback =
        std::function<void(const std::string& appId, const std::vector<AssetEntryData>& entries, uint64_t requestId)>;
    using AssetAdvertiseResponseCallback =
        std::function<void(bool success, const std::string& errorMessage, uint64_t requestId)>;
    using AssetWithdrawCallback =
        std::function<void(const std::vector<std::array<uint8_t, 32>>& assetIds, uint64_t requestId)>;
    using AssetWithdrawResponseCallback =
        std::function<void(bool success, uint32_t removedCount, const std::string& errorMessage, uint64_t requestId)>;
    using AssetWithdrawAllCallback = std::function<void(const std::string& appId, uint64_t requestId)>;
    using AssetWithdrawAllResponseCallback =
        std::function<void(bool success, uint32_t removedCount, const std::string& errorMessage, uint64_t requestId)>;
    using AssetResolveCallback = std::function<void(const std::array<uint8_t, 32>& assetId, uint64_t requestId)>;
    using AssetResolveResponseCallback =
        std::function<void(const AssetResolveResponseData& response)>;  // requestId in data struct
    using AssetResolveBatchCallback =
        std::function<void(const std::vector<std::array<uint8_t, 32>>& assetIds, uint64_t requestId)>;
    using AssetResolveBatchResponseCallback =
        std::function<void(const std::vector<AssetResolveResponseData>& responses, uint64_t requestId)>;
    using AssetProvideKeyCallback = std::function<void(const std::array<uint8_t, 32>& assetId,
                                                       const std::array<uint8_t, 32>& key, uint64_t requestId)>;
    using AssetProvideKeyResponseCallback =
        std::function<void(bool success, const std::string& errorMessage, uint64_t requestId)>;
    using AssetUploadCallback =
        std::function<void(const std::string& appId, const std::vector<uint8_t>& data, uint8_t contentType,
                           bool persistent, uint64_t requestId, const AssetMetadataData& metadata)>;
    using AssetUploadResponseCallback =
        std::function<void(bool success, const std::array<uint8_t, 32>& assetId, const std::string& uri,
                           const std::string& errorMessage, uint64_t requestId)>;
    using AssetFetchCallback = std::function<void(const std::array<uint8_t, 32>& assetId, uint64_t requestId)>;
    using AssetFetchResponseCallback = std::function<void(bool found, const std::vector<uint8_t>& data,
                                                          const std::string& errorMessage, uint64_t requestId)>;

    // Chunked download callbacks
    using AssetFetchBeginCallback = std::function<void(uint64_t requestId, uint64_t totalSize, uint32_t chunkCount)>;
    using AssetFetchChunkCallback =
        std::function<void(uint64_t requestId, uint32_t sequence, const std::vector<uint8_t>& data)>;

    // Asset metadata callbacks
    using AssetMetadataCallback = std::function<void(const std::array<uint8_t, 32>& assetId, uint64_t requestId)>;
    using AssetMetadataResponseCallback =
        std::function<void(bool found, const AssetMetadataData& metadata, uint64_t requestId)>;

    // Chunked upload data structures
    struct AssetUploadBeginData
    {
        std::string appId;
        uint64_t totalSize = 0;
        uint8_t contentType = 0;
        bool persistent = false;
        uint32_t chunkSize = 0;
        bool encrypted = false;
        std::array<uint8_t, 32> plaintextHash{};
        uint64_t requestId = 0;      // For response correlation
        AssetMetadataData metadata;  // Type-specific metadata
    };

    struct AssetUploadBeginResponseData
    {
        bool success = false;
        std::array<uint8_t, 16> uploadId{};
        uint32_t chunkSize = 0;
        std::string errorMessage;
        uint64_t requestId = 0;  // Echo back for correlation
    };

    struct AssetUploadChunkData
    {
        std::array<uint8_t, 16> uploadId{};
        uint64_t offset = 0;
        std::vector<uint8_t> data;
        uint32_t sequence = 0;
    };

    struct AssetUploadChunkResponseData
    {
        bool success = false;
        std::array<uint8_t, 16> uploadId{};
        uint64_t bytesReceived = 0;
        std::string errorMessage;
    };

    struct AssetUploadCompleteData
    {
        std::array<uint8_t, 16> uploadId{};
        uint32_t totalChunks = 0;
    };

    struct AssetUploadCompleteResponseData
    {
        bool success = false;
        std::array<uint8_t, 32> assetId{};
        std::string uri;
        uint64_t bytesStored = 0;
        std::string errorMessage;
        std::array<uint8_t, 16> uploadId{};  // For correlation with pending uploads
    };

    // Chunked upload callbacks
    using AssetUploadBeginCallback = std::function<void(const AssetUploadBeginData& data)>;
    using AssetUploadBeginResponseCallback = std::function<void(const AssetUploadBeginResponseData& data)>;
    using AssetUploadChunkCallback = std::function<void(const AssetUploadChunkData& data)>;
    using AssetUploadChunkResponseCallback = std::function<void(const AssetUploadChunkResponseData& data)>;
    using AssetUploadCompleteCallback = std::function<void(const AssetUploadCompleteData& data)>;
    using AssetUploadCompleteResponseCallback = std::function<void(const AssetUploadCompleteResponseData& data)>;
    using AssetUploadCancelCallback = std::function<void(const std::array<uint8_t, 16>& uploadId)>;
    using AssetUploadCancelResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;

    // Scene management callbacks
    using CreateSceneCallback = std::function<void(const std::string& sceneName, bool transient)>;
    using CreateSceneResponseCallback =
        std::function<void(bool success, uint64_t sceneId, const std::string& errorMessage)>;
    using DestroySceneCallback = std::function<void(uint64_t sceneId)>;
    using DestroySceneResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;

    /// @brief Who started a session; every session is User today.
    enum class Launcher : uint8_t
    {
        User,
        System
    };

    /// @brief One connected session as listed to a system app.
    struct SessionInfoData
    {
        uint64_t sessionId = 0;
        std::string appId;
        std::string appKind;
        bool isLocal = false;
        uint64_t connectedAtUnixMs = 0;
        std::string name;
        std::string developer;
        std::string version;
        bool isSigned = false;
        bool manifestValid = false;
        Launcher launcher = Launcher::User;
        std::string location;
        float cpuPercent = 0.0f;
        uint64_t memoryBytes = 0;
        bool statsAvailable = false;
        uint64_t entityCount = 0;
    };

    /// @brief The canvas process's own CPU and memory, sent with a list apps answer.
    struct CanvasStatsData
    {
        float cpuPercent = 0.0f;
        uint64_t memoryBytes = 0;
        bool statsAvailable = false;
    };

    /// @brief One scene no connected session owns.
    struct SceneInfoData
    {
        uint64_t sceneId = 0;
        std::string name;
        uint64_t entityCount = 0;
        uint64_t assetBytes = 0;
        uint64_t triangleCount = 0;
    };

    /// @brief One canvas log line.
    struct LogEntryData
    {
        uint8_t level = 0;
        std::string category;
        std::string message;
        uint64_t timestampUnixMs = 0;
    };

    using ListAppsCallback = std::function<void()>;
    using ListAppsResponseCallback = std::function<void(bool success, const std::vector<SessionInfoData>& sessions,
                                                        const CanvasStatsData& canvas, const std::string& errorMessage)>;
    using ListClientsCallback = std::function<void()>;
    using ListClientsResponseCallback =
        std::function<void(bool success, const std::vector<SessionInfoData>& sessions, const std::string& errorMessage)>;
    using DisconnectSessionCallback = std::function<void(uint64_t targetSessionId)>;
    using DisconnectSessionResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;
    using SessionConnectedCallback = std::function<void(const SessionInfoData& session, bool isPortal)>;
    using SessionDisconnectedCallback = std::function<void(const SessionInfoData& session, bool isPortal)>;
    using ListScenesCallback = std::function<void()>;
    using ListScenesResponseCallback =
        std::function<void(bool success, const std::vector<SceneInfoData>& scenes, const std::string& errorMessage)>;
    using SubscribeLogsCallback = std::function<void()>;
    using SubscribeLogsResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;
    using LogEntriesCallback = std::function<void(const std::vector<LogEntryData>& entries)>;
    using CloseRequestedCallback = std::function<void(const std::string& reason)>;
    using KillSessionCallback = std::function<void(uint64_t targetSessionId)>;
    using KillSessionResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;

    using SetSceneEnabledCallback = std::function<void(uint64_t sceneId, bool enabled)>;
    using SetSceneEnabledResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;
    using AddEntityToSceneCallback = std::function<void(uint64_t entityId, uint64_t sceneId)>;
    using AddEntityToSceneResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;

    // Material system callbacks
    struct MaterialPropertyData
    {
        std::string name;
        PropertyValue value;
    };

    struct SamplerOverrideData
    {
        std::string slotName;
        std::array<uint8_t, 32> samplerAssetId{};
    };

    struct MaterialXTextureData
    {
        std::string file;
        std::array<uint8_t, 32> textureAssetId{};
    };

    /// Blend-state mirror carried over the wire with MaterialAssetData.
    /// Factor codes match MTLBlendFactor / VkBlendFactor values; op codes:
    /// 0=Add, 1=Subtract, 2=ReverseSubtract, 3=Min, 4=Max.
    struct BlendStateData
    {
        bool enabled = false;
        uint32_t srcColor = 1;  // One
        uint32_t dstColor = 0;  // Zero
        uint32_t srcAlpha = 1;  // One
        uint32_t dstAlpha = 0;  // Zero
        uint32_t colorOp = 0;   // Add
        uint32_t alphaOp = 0;   // Add
    };

    struct MaterialAssetData
    {
        std::string name;
        std::array<uint8_t, 32> shaderAssetId{};
        std::vector<MaterialPropertyData> properties;
        int32_t renderQueue = 2000;
        bool renderQueueAuthored = false;
        bool castsShadows = true;
        bool receivesShadows = true;
        bool depthWrite = true;
        bool depthWriteAuthored = false;
        std::string depthCompare;
        uint32_t cullMode = 0;
        uint64_t creatorSessionId = 0;
        uint64_t version = 0;
        uint64_t modifiedAt = 0;
        std::string appId;
        std::vector<std::string> enabledKeywords;
        std::vector<SamplerOverrideData> samplerOverrides;
        bool useOIT = false;
        bool useOITAuthored = false;
        BlendStateData blendState;
        bool blendStateAuthored = false;
        std::array<uint8_t, 32> materialXDocumentId{};
        std::string materialXElement;
        std::string materialXAlphaMode;
        float materialXAlphaCutoff = 0.5f;
        float materialXPreviewOpacityThreshold = 0.0f;
        std::vector<MaterialXTextureData> materialXTextures;
    };

    using CreateMaterialCallback = std::function<void(const MaterialAssetData& material, uint64_t requestId)>;
    using CreateMaterialResponseCallback = std::function<void(bool success, const std::array<uint8_t, 32>& materialId,
                                                              const std::string& errorMessage, uint64_t requestId)>;

    using UpdateMaterialPropertyCallback =
        std::function<void(const std::array<uint8_t, 32>& materialId, const std::string& propertyName,
                           const PropertyValue& value, uint64_t requestId)>;
    using UpdateMaterialPropertyResponseCallback =
        std::function<void(bool success, uint64_t newVersion, const std::string& errorMessage)>;

    using UpdateMaterialPropertiesBatchCallback =
        std::function<void(const std::array<uint8_t, 32>& materialId,
                           const std::vector<MaterialPropertyData>& properties, uint64_t requestId)>;
    using UpdateMaterialPropertiesBatchResponseCallback =
        std::function<void(bool success, uint64_t newVersion, const std::string& errorMessage, uint64_t requestId)>;

    using MaterialPropertyUpdateCallback =
        std::function<void(const std::array<uint8_t, 32>& materialId, const std::string& propertyName,
                           const PropertyValue& value, uint64_t newVersion, uint64_t originSessionId)>;

    using MaterialSubscribeCallback =
        std::function<void(const std::array<uint8_t, 32>& materialId, uint64_t requestId)>;
    using MaterialSubscribeResponseCallback = std::function<void(bool success, const MaterialAssetData& material,
                                                                 const std::string& errorMessage, uint64_t requestId)>;

    using MaterialUnsubscribeCallback =
        std::function<void(const std::array<uint8_t, 32>& materialId, uint64_t requestId)>;
    using MaterialUnsubscribeResponseCallback = std::function<void(bool success, const std::string& errorMessage)>;

    using GetMaterialCallback = std::function<void(const std::array<uint8_t, 32>& materialId, uint64_t requestId)>;
    using GetMaterialResponseCallback =
        std::function<void(bool success, const MaterialAssetData& material, const std::string& errorMessage)>;

    using MaterialResolvedCallback =
        std::function<void(const std::array<uint8_t, 32>& materialId, const MaterialAssetData& material)>;

    // Mesh-material binding callbacks
    using MeshMaterialBindingCallback = std::function<void(
        uint64_t entityId, const std::vector<std::array<uint8_t, 32>>& materialIds, uint64_t requestId)>;
    using MeshMaterialBindingResponseCallback =
        std::function<void(bool success, const std::string& errorMessage, uint64_t requestId)>;
    using MeshMaterialBindingUpdateCallback = std::function<void(
        uint64_t entityId, const std::vector<std::array<uint8_t, 32>>& materialIds, uint64_t originSessionId)>;

    // =========================================================================
    // Shader Protocol Types
    // =========================================================================

    /**
     * @brief Shader module for network transfer
     */
    struct ShaderModuleData
    {
        std::string moduleName;
        std::string source;
    };

    /**
     * @brief Get shader response data
     *
     * Uses ShaderMetadataData (defined above) for native typed metadata.
     */
    struct GetShaderResponseData
    {
        bool found = false;
        bool isBuiltin = false;
        std::string mainSource;
        std::vector<ShaderModuleData> modules;
        ShaderMetadataData metadata;  // Uses native PropertyType-based parameters
    };

    // Get shader callbacks
    using GetShaderCallback = std::function<void(const std::array<uint8_t, 32>& shaderAssetId, uint64_t requestId)>;
    using GetShaderResponseCallback = std::function<void(const GetShaderResponseData& response, uint64_t requestId)>;

    // =========================================================================
    // Per-Permission Response Callbacks
    // =========================================================================

    // Permission system callbacks
    using PermissionRequestCallback =
        std::function<void(uint64_t requestId, uint64_t requestingSessionId, const std::string& appId,
                           PermissionKey key, const std::string& reason)>;

    using HeadPosePermissionResponseCallback = std::function<void(uint64_t requestId, uint64_t respondingSessionId,
                                                                  bool granted, uint64_t grantToken, bool isNewGrant)>;

    using IdentityPermissionResponseCallback =
        std::function<void(uint64_t requestId, uint64_t respondingSessionId, bool granted, uint64_t grantToken,
                           bool isNewGrant, const std::string& identityHash)>;

    using UsernamePermissionResponseCallback =
        std::function<void(uint64_t requestId, uint64_t respondingSessionId, bool granted, uint64_t grantToken,
                           bool isNewGrant, const std::string& username)>;

    using HostnamePermissionResponseCallback =
        std::function<void(uint64_t requestId, uint64_t respondingSessionId, bool granted, uint64_t grantToken,
                           bool isNewGrant, const std::string& hostname)>;

    using PermissionRevokedCallback = std::function<void(uint64_t portalSessionId, PermissionKey key)>;

    using PermissionRequestCancelledCallback = std::function<void(uint64_t requestId, PermissionKey key)>;

    using SceneEditPermissionResponseCallback =
        std::function<void(uint64_t requestId, uint64_t respondingSessionId, bool granted, bool isNewGrant)>;

    // Collaborative edit action callbacks
    using ActionOutcomeCallback = std::function<void(const ActionOutcomeData&)>;
    using ActionStatusRequestCallback = std::function<void(const ActionStatusRequestData&)>;
    using VoteRequestCallback = std::function<void(const VoteRequestData&)>;
    using VoteAnswerCallback = std::function<void(uint64_t voteId, bool possible)>;
    using PropertyRevisionSnapshotCallback = std::function<void(const std::vector<PropertyRevisionData>&)>;

    // Spatial anchoring callbacks
    using RegisterLandmarkRequestCallback =
        std::function<void(uint64_t requestId, Result<EntropyShared::Spatial::TrackableDefinition> definition)>;
    using RegisterLandmarkResponseCallback =
        std::function<void(uint64_t requestId, bool success, uint64_t landmarkId, const std::string& errorMessage)>;
    using LandmarkObservationMsgCallback =
        std::function<void(uint64_t landmarkId, uint64_t observerSessionId, bool detected, const LandmarkPose& pose,
                           float confidence, uint64_t timestamp)>;
    using LandmarkStateUpdateMsgCallback =
        std::function<void(uint64_t landmarkId, uint8_t state, const LandmarkPose& pose, uint16_t observerCount)>;
    using UnregisterLandmarkRequestCallback = std::function<void(uint64_t requestId, uint64_t landmarkId)>;
    using UnregisterLandmarkResponseCallback =
        std::function<void(uint64_t requestId, bool success, const std::string& errorMessage)>;
    using LandmarkSnapshotMsgCallback = std::function<void(const std::vector<uint8_t>& snapshotData)>;

    /**
     * @brief Construct a NetworkSession
     * @param connection Network connection to wrap
     * @param externalRegistry Optional external PropertyRegistry to share across sessions.
     *                        If nullptr, creates an internal registry (for single-session use).
     * @param schemaRegistry Optional ComponentSchemaRegistry for schema operations.
     *                      If nullptr, schema operations will not be available.
     * @param coreDescriptorDigest Exact built-in descriptor digest for handshake negotiation, if supported.
     */
    NetworkSession(NetworkConnection* connection, PropertyRegistry* externalRegistry = nullptr,
                   ComponentSchemaRegistry* schemaRegistry = nullptr, std::string coreDescriptorDigest = {});
    ~NetworkSession() override;

    // Connection management
    Result<void> connect();
    Result<void> disconnect();
    bool isConnected() const;
    ConnectionState getState() const;

    // Multi-channel support (for WebRTC bulk data isolation)
    bool supportsMultipleChannels() const;
    Result<void> openChannel(const std::string& channel);

    /**
     * @brief Set up connection callbacks to route messages to this session
     *
     * This method registers this session's message and state callbacks with the
     * underlying connection and starts processing received messages. Direct users
     * (like tests) must call it manually after construction.
     *
     * @note Must be called before any messages will be received
     */
    void setupCallbacks();

    /**
     * @brief Starts processing received messages; until then they wait in the session's queue
     *
     * SessionManager::startSession calls this once the owner has installed its callbacks.
     */
    void startMessageWorker();

    // Handshake
    Result<void> performHandshake(const std::string& clientType, const std::string& clientId,
                                  const std::vector<uint8_t>& launchId, const std::vector<uint8_t>& instanceToken = {},
                                  const std::string& manifest = {}, const std::vector<uint8_t>& contractExchange = {});
    bool isHandshakeComplete() const {
        return _handshakeComplete;
    }

    [[nodiscard]] Result<void> sendContractStateSnapshot(const ContractStateSnapshot& snapshot);
    [[nodiscard]] Result<void> sendContractStateStream(const ContractStateStreamFrame& frame);
    [[nodiscard]] Result<void> sendContractCommand(const ContractCommandFrame& frame);
    [[nodiscard]] Result<void> sendContractAssetRequest(const ContractAssetRequest& request);
    [[nodiscard]] Result<void> sendContractAssetResponse(const ContractAssetResponse& response);
    [[nodiscard]] Result<void> sendPortalAssetRangeRequest(const PortalAssetRangeRequest& request);
    [[nodiscard]] Result<void> sendPortalAssetRangeResponse(const ContractAssetResponse& response);
    [[nodiscard]] Result<void> sendVisitRequest(uint64_t requestId, const std::string& venueId, bool leave = false);
    [[nodiscard]] Result<void> sendVisitSceneRequest(const VisitSceneRequest& request);
    [[nodiscard]] Result<void> sendVisitSceneSnapshot(const VisitSceneSnapshot& snapshot);
    [[nodiscard]] Result<void> sendVisitScenePublication(const VisitScenePublication& publication);
    [[nodiscard]] Result<void> sendVisitResult(uint64_t requestId, const std::string& venueId, bool accepted,
                                               const std::string& detail, bool leave = false);

    // Diagnostics
    const std::string& getSessionId() const noexcept {
        return _sessionId;
    }

    // Send protocol messages
    Result<void> sendEntityCreated(uint64_t entityId, const std::string& appId, const std::string& typeName,
                                   uint64_t parentId, const std::vector<ComponentGroupData>& components = {},
                                   uint64_t targetSceneId = 0, const std::string& entityName = "",
                                   const std::string& entityUuid = "");
    Result<void> sendEntityDestroyed(uint64_t entityId, uint64_t actionNumber);
    Result<void> sendComponentAdded(uint64_t entityId, const ComponentGroupData& component, uint64_t actionNumber = 0, uint64_t componentRevision = 0);
    Result<void> sendComponentRemoved(uint64_t entityId, ComponentTypeHash typeHash, uint64_t actionNumber = 0, uint64_t componentRevision = 0);
    Result<void> sendCreateNodeResponse(uint32_t requestId, uint64_t nodeId, bool success,
                                        const std::string& errorMessage, const std::string& entityUuid = "");
    Result<void> sendPropertyUpdate(PropertyHash hash, PropertyType type, const PropertyValue& value,
                                    uint64_t revision, uint64_t actionNumber, bool preview);
    struct PropertyUpdateView {
        PropertyHash hash;
        PropertyType type;
        const PropertyValue& value;
        uint64_t revision;
    };

    Result<void> sendPropertyUpdateBatch(const std::vector<uint8_t>& batchData);
    // Sends committed updates synchronously. A partial failure may follow successful submissions.
    [[nodiscard]] Result<void> sendPropertyUpdateBatch(std::span<const PropertyUpdateView> updates,
                                                        const PropertyRegistry* presentationRegistry = nullptr);
    Result<void> sendSceneSnapshot(const std::vector<uint8_t>& snapshotData);

    // =========================================================================
    // ECS-Style Entity API
    // =========================================================================
    //
    // Clean, compositional API for creating entities with components:
    //
    //   auto entity = session.createEntity("Mesh");
    //   entity.attach(transformSchema)
    //         .set("position", Vec3{0, 1, 0})
    //         .set("rotation", Quat{1, 0, 0, 0})
    //         .set("scale", Vec3{1, 1, 1});
    //   entity.sync();
    //
    // Or fluent one-liner:
    //   session.createEntity("Light")
    //          .attach(transformSchema).set("position", Vec3{0, 5, 0})
    //          .sync();

    class EntityBuilder;

    /**
     * @brief Component attachment on an entity, allows setting property values
     */
    class ComponentHandle
    {
    public:
        ComponentHandle(EntityBuilder& entity, const ComponentSchema& schema);

        /**
         * @brief Set a property value on this component
         * @param propertyName Name of the property (must exist in schema)
         * @param value Property value (type must match schema)
         * @return Reference to this handle for chaining
         */
        template <typename T>
        ComponentHandle& set(const std::string& propertyName, const T& value);

        /**
         * @brief Return to entity for attaching more components
         */
        EntityBuilder& done() {
            return _entity;
        }

    private:
        EntityBuilder& _entity;
        const ComponentSchema& _schema;
    };

    /**
     * @brief Builder for creating entities with components in ECS style
     */
    class EntityBuilder
    {
        friend class NetworkSession;
        friend class ComponentHandle;

    public:
        /**
         * @brief Attach a component schema to this entity
         * @param schema Component schema to attach
         * @return ComponentHandle for setting property values
         */
        ComponentHandle attach(const ComponentSchema& schema);

        /**
         * @brief Get the entity ID
         */
        uint64_t id() const {
            return _entityId;
        }

        /**
         * @brief Send entity creation and all pending property updates
         * @return Result indicating success/failure
         */
        Result<void> sync();

    private:
        EntityBuilder(NetworkSession& session, uint64_t entityId, const std::string& appId, const std::string& typeName,
                      uint64_t parentId);

        NetworkSession& _session;
        uint64_t _entityId;
        std::string _appId;
        std::string _typeName;
        uint64_t _parentId;
        std::vector<PropertyMetadata> _properties;
        std::vector<std::tuple<PropertyHash, PropertyType, PropertyValue>> _pendingUpdates;
        bool _synced = false;
    };

    /**
     * @brief Create a new entity with ECS-style API
     * @param typeName Entity type name (e.g., "Mesh", "Light", "Camera")
     * @param appId Application ID (default: "CanvasEngine")
     * @param parentId Parent entity ID (default: 0 = root)
     * @return EntityBuilder for attaching components and setting properties
     */
    EntityBuilder createEntity(const std::string& typeName, const std::string& appId = "CanvasEngine",
                               uint64_t parentId = 0);

    /**
     * @brief Get the next available entity ID
     * @return Unique entity ID for this session
     */
    uint64_t nextEntityId() {
        return _nextEntityId++;
    }

    // Heartbeat protocol
    Result<void> sendHeartbeat();
    Result<void> sendHeartbeat(uint64_t timestamp);
    Result<void> sendHeartbeatResponse(uint64_t clientTimestamp);
    std::chrono::steady_clock::time_point getLastHeartbeatReceived() const;

    // Send schema protocol messages
    Result<void> sendRegisterSchema(const ComponentSchema& schema);
    Result<void> sendQueryPublicSchemas();
    Result<void> sendPublishSchema(ComponentTypeHash typeHash);
    Result<void> sendUnpublishSchema(ComponentTypeHash typeHash);

    /**
     * @brief Send NACK for unknown schema (optional feedback)
     *
     * Sends a SchemaNack message to notify the peer about an unknown ComponentTypeHash.
     * This is OPTIONAL feedback controlled by SchemaNackPolicy:
     * - Only sent when SchemaNackPolicy::instance().isEnabled() == true
     * - Subject to per-schema rate limiting via SchemaNackTracker (default: 1000ms interval)
     * - Uses non-blocking reliable send path (MPSC queue)
     *
     * Typical usage: Called automatically by handleUnknownSchema() when processing
     * ENTITY_CREATED messages with unknown ComponentTypeHash values.
     *
     * @param typeHash Unknown ComponentTypeHash that triggered the NACK
     * @param reason Human-readable reason (e.g., "Schema not found in registry")
     * @return Result indicating success or error (Ok if policy disabled or rate limited)
     */
    Result<void> sendSchemaNack(ComponentTypeHash typeHash, const std::string& reason);

    Result<void> sendSchemaAdvertisement(ComponentTypeHash typeHash, const std::string& appId,
                                         const std::string& componentName, uint32_t schemaVersion);

    // Send asset protocol messages (requestId for correlation)
    Result<void> sendAssetAdvertise(const std::string& appId, const std::vector<AssetEntryData>& entries,
                                    uint64_t requestId = 0);
    Result<void> sendAssetAdvertiseResponse(bool success, const std::string& errorMessage, uint64_t requestId = 0);
    Result<void> sendAssetWithdraw(const std::vector<std::array<uint8_t, 32>>& assetIds, uint64_t requestId = 0);
    Result<void> sendAssetWithdrawResponse(bool success, uint32_t removedCount, const std::string& errorMessage,
                                           uint64_t requestId = 0);
    Result<void> sendAssetWithdrawAll(const std::string& appId, uint64_t requestId = 0);
    Result<void> sendAssetWithdrawAllResponse(bool success, uint32_t removedCount, const std::string& errorMessage,
                                              uint64_t requestId = 0);
    Result<void> sendAssetResolve(const std::array<uint8_t, 32>& assetId, uint64_t requestId = 0);
    Result<void> sendAssetResolveResponse(const AssetResolveResponseData& response);  // requestId in struct
    Result<void> sendAssetResolveBatch(const std::vector<std::array<uint8_t, 32>>& assetIds, uint64_t requestId = 0);
    Result<void> sendAssetResolveBatchResponse(const std::vector<AssetResolveResponseData>& responses,
                                               uint64_t requestId = 0);
    Result<void> sendAssetProvideKey(const std::array<uint8_t, 32>& assetId, const std::array<uint8_t, 32>& key,
                                     uint64_t requestId = 0);
    Result<void> sendAssetProvideKeyResponse(bool success, const std::string& errorMessage, uint64_t requestId = 0);
    Result<void> sendAssetUpload(const std::string& appId, const std::vector<uint8_t>& data, uint8_t contentType,
                                 bool persistent, uint64_t requestId = 0);
    Result<void> sendAssetUpload(const std::string& appId, const std::vector<uint8_t>& data, uint8_t contentType,
                                 bool persistent, uint64_t requestId, const AssetMetadataData& metadata);
    Result<void> sendAssetUploadResponse(bool success, const std::array<uint8_t, 32>& assetId, const std::string& uri,
                                         const std::string& errorMessage, uint64_t requestId = 0);
    Result<void> sendAssetFetch(const std::array<uint8_t, 32>& assetId, uint64_t requestId = 0);
    Result<void> sendAssetFetchResponse(bool found, const std::vector<uint8_t>& data, const std::string& errorMessage,
                                        uint64_t requestId = 0);

    // Chunked download send methods
    Result<void> sendAssetFetchBegin(uint64_t requestId, uint64_t totalSize, uint32_t chunkCount, uint8_t contentType);
    Result<void> sendAssetFetchChunk(uint64_t requestId, uint32_t sequence, const std::vector<uint8_t>& data);

    // Chunked upload send methods
    Result<void> sendAssetUploadBegin(const AssetUploadBeginData& data);
    Result<void> sendAssetUploadBeginResponse(const AssetUploadBeginResponseData& data);
    Result<void> sendAssetUploadChunk(const AssetUploadChunkData& data);
    Result<void> sendAssetUploadChunkResponse(const AssetUploadChunkResponseData& data);
    Result<void> sendAssetUploadComplete(const AssetUploadCompleteData& data);
    Result<void> sendAssetUploadCompleteResponse(const AssetUploadCompleteResponseData& data);
    Result<void> sendAssetUploadCancel(const std::array<uint8_t, 16>& uploadId);
    Result<void> sendAssetUploadCancelResponse(bool success, const std::string& errorMessage);

    // Scene management messages
    Result<void> sendCreateSceneRequest(const std::string& sceneName, bool transient);
    Result<void> sendCreateSceneResponse(bool success, uint64_t sceneId, const std::string& errorMessage);
    Result<void> sendDestroySceneRequest(uint64_t sceneId);
    Result<void> sendDestroySceneResponse(bool success, const std::string& errorMessage);
    Result<void> sendListAppsRequest();
    Result<void> sendListAppsResponse(bool success, const std::vector<SessionInfoData>& sessions,
                                      const CanvasStatsData& canvas, const std::string& errorMessage);
    Result<void> sendListClientsRequest();
    Result<void> sendListClientsResponse(bool success, const std::vector<SessionInfoData>& sessions,
                                         const std::string& errorMessage);
    Result<void> sendDisconnectSessionRequest(uint64_t targetSessionId);
    Result<void> sendDisconnectSessionResponse(bool success, const std::string& errorMessage);
    Result<void> sendSessionConnected(const SessionInfoData& session, bool isPortal);
    Result<void> sendSessionDisconnected(const SessionInfoData& session, bool isPortal);
    Result<void> sendListScenesRequest();
    Result<void> sendListScenesResponse(bool success, const std::vector<SceneInfoData>& scenes,
                                        const std::string& errorMessage);
    Result<void> sendSubscribeLogsRequest();
    Result<void> sendSubscribeLogsResponse(bool success, const std::string& errorMessage);
    Result<void> sendLogEntries(const std::vector<LogEntryData>& entries);
    Result<void> sendCloseRequested(const std::string& reason);
    Result<void> sendKillSessionRequest(uint64_t targetSessionId);
    Result<void> sendKillSessionResponse(bool success, const std::string& errorMessage);
    Result<void> sendSetSceneEnabledRequest(uint64_t sceneId, bool enabled);
    Result<void> sendSetSceneEnabledResponse(bool success, const std::string& errorMessage);
    Result<void> sendAddEntityToSceneRequest(uint64_t entityId, uint64_t sceneId);
    Result<void> sendAddEntityToSceneResponse(bool success, const std::string& errorMessage);

    // Material system messages
    Result<void> sendCreateMaterialRequest(const MaterialAssetData& material, uint64_t requestId = 0);
    Result<void> sendCreateMaterialResponse(bool success, const std::array<uint8_t, 32>& materialId,
                                            const std::string& errorMessage, uint64_t requestId = 0);
    Result<void> sendUpdateMaterialPropertyRequest(const std::array<uint8_t, 32>& materialId,
                                                   const std::string& propertyName, const PropertyValue& value,
                                                   uint64_t requestId = 0);
    Result<void> sendUpdateMaterialPropertyResponse(bool success, uint64_t newVersion, const std::string& errorMessage);
    Result<void> sendUpdateMaterialPropertiesBatchRequest(const std::array<uint8_t, 32>& materialId,
                                                          const std::vector<MaterialPropertyData>& properties,
                                                          uint64_t requestId = 0);
    Result<void> sendUpdateMaterialPropertiesBatchResponse(bool success, uint64_t newVersion,
                                                           const std::string& errorMessage, uint64_t requestId = 0);
    Result<void> sendMaterialPropertyUpdate(const std::array<uint8_t, 32>& materialId, const std::string& propertyName,
                                            const PropertyValue& value, uint64_t newVersion, uint64_t originSessionId);
    Result<void> sendMaterialSubscribeRequest(const std::array<uint8_t, 32>& materialId, uint64_t requestId = 0);
    Result<void> sendMaterialSubscribeResponse(bool success, const MaterialAssetData& material,
                                               const std::string& errorMessage, uint64_t requestId = 0);
    Result<void> sendMaterialUnsubscribeRequest(const std::array<uint8_t, 32>& materialId, uint64_t requestId = 0);
    Result<void> sendMaterialUnsubscribeResponse(bool success, const std::string& errorMessage);
    Result<void> sendGetMaterialRequest(const std::array<uint8_t, 32>& materialId, uint64_t requestId = 0);
    Result<void> sendGetMaterialResponse(bool success, const MaterialAssetData& material,
                                         const std::string& errorMessage);
    Result<void> sendMaterialResolved(const std::array<uint8_t, 32>& materialId, const MaterialAssetData& material);

    // Mesh-material binding messages
    Result<void> sendMeshMaterialBindingRequest(uint64_t entityId,
                                                const std::vector<std::array<uint8_t, 32>>& materialIds,
                                                uint64_t requestId = 0);
    Result<void> sendMeshMaterialBindingResponse(bool success, const std::string& errorMessage, uint64_t requestId = 0);
    Result<void> sendMeshMaterialBindingUpdate(uint64_t entityId,
                                               const std::vector<std::array<uint8_t, 32>>& materialIds,
                                               uint64_t originSessionId);

    // Shader messages
    Result<void> sendGetShaderRequest(const std::array<uint8_t, 32>& shaderAssetId, uint64_t requestId = 0);
    Result<void> sendGetShaderResponse(const GetShaderResponseData& response, uint64_t requestId = 0);

    // Permission system messages
    Result<void> sendPermissionRequest(uint64_t requestId, uint64_t requestingSessionId, const std::string& appId,
                                       PermissionKey key, const std::string& reason);

    Result<void> sendHeadPosePermissionResponse(uint64_t requestId, uint64_t respondingSessionId, bool granted,
                                                uint64_t grantToken = 0, bool isNewGrant = false);

    Result<void> sendIdentityPermissionResponse(uint64_t requestId, uint64_t respondingSessionId, bool granted,
                                                uint64_t grantToken = 0, bool isNewGrant = false,
                                                const std::string& identityHash = "");

    Result<void> sendUsernamePermissionResponse(uint64_t requestId, uint64_t respondingSessionId, bool granted,
                                                uint64_t grantToken = 0, bool isNewGrant = false,
                                                const std::string& username = "");

    Result<void> sendHostnamePermissionResponse(uint64_t requestId, uint64_t respondingSessionId, bool granted,
                                                uint64_t grantToken = 0, bool isNewGrant = false,
                                                const std::string& hostname = "");

    Result<void> sendPermissionRevoked(uint64_t portalSessionId, PermissionKey key);

    Result<void> sendPermissionRequestCancelled(uint64_t requestId, PermissionKey key);

    Result<void> sendSceneEditPermissionResponse(uint64_t requestId, uint64_t respondingSessionId, bool granted,
                                                 bool isNewGrant);

    // Collaborative edit action messages (reliable)
    Result<void> sendActionOutcome(const ActionOutcomeData& outcome);
    Result<void> sendActionStatusRequest(const ActionStatusRequestData& request);
    Result<void> sendVoteRequest(const VoteRequestData& request);
    Result<void> sendVoteAnswer(uint64_t voteId, bool possible);
    Result<void> sendPropertyRevisionSnapshot(const std::vector<PropertyRevisionData>& revisions);

    // Spatial anchoring messages
    Result<void> sendRegisterLandmarkRequest(uint64_t requestId,
                                             const EntropyShared::Spatial::TrackableDefinition& definition);
    Result<void> sendRegisterLandmarkResponse(uint64_t requestId, bool success, uint64_t landmarkId,
                                              const std::string& errorMessage = "");
    Result<void> sendLandmarkObservation(uint64_t landmarkId, uint64_t observerSessionId, bool detected,
                                         const LandmarkPose& pose, float confidence, uint64_t timestamp);
    Result<void> sendLandmarkStateUpdate(uint64_t landmarkId, uint8_t state, const LandmarkPose& pose,
                                         uint16_t observerCount);
    Result<void> sendUnregisterLandmarkRequest(uint64_t requestId, uint64_t landmarkId);
    Result<void> sendUnregisterLandmarkResponse(uint64_t requestId, bool success, const std::string& errorMessage = "");
    Result<void> sendLandmarkSnapshot(const std::vector<uint8_t>& snapshotData);

    // Message callbacks
    void setEntityCreatedCallback(EntityCreatedCallback callback);
    void setEntityDestroyedCallback(EntityDestroyedCallback callback);
    void setComponentAddedCallback(ComponentAddedCallback callback);
    void setComponentRemovedCallback(ComponentRemovedCallback callback);
    void setComponentAddedRequestCallback(ComponentAddedRequestCallback callback);
    void setComponentAddedStateCallback(ComponentAddedStateCallback callback);
    void setComponentRemovedRequestCallback(ComponentRemovedRequestCallback callback);
    void setComponentRemovedStateCallback(ComponentRemovedStateCallback callback);
    void setCreateNodeResponseCallback(CreateNodeResponseCallback callback);
    void setPropertyUpdateCallback(PropertyUpdateCallback callback);
    /// Replaces the property callback with a read-only batch view valid until the callback returns.
    void setPropertyUpdateReaderCallback(PropertyUpdateReaderCallback callback);
    void setSceneSnapshotCallback(SceneSnapshotCallback callback);
    void setHandshakeCallback(HandshakeCallback callback);
    void setHandshakeExchangeHandler(HandshakeExchangeHandler handler,
                                     std::shared_ptr<const SessionProtocolCodec> codec = {});
    void setHandshakeAdmissionCallback(HandshakeAdmissionCallback callback);
    void setPortalPairingRequired(bool required, bool onlyPairedPortal = false);
    void setContractStateSnapshotCallback(ContractStateSnapshotCallback callback);
    void setContractStateStreamCallback(ContractStateStreamCallback callback);
    void setContractCommandCallback(ContractCommandCallback callback);
    void setContractAssetRequestCallback(ContractAssetRequestCallback callback);
    void setContractAssetResponseCallback(ContractAssetResponseCallback callback);
    void setPortalAssetRangeRequestCallback(PortalAssetRangeRequestCallback callback);
    void setPortalAssetRangeResponseCallback(PortalAssetRangeResponseCallback callback);
    void setVisitRequestCallback(VisitRequestCallback callback);
    void setVisitSceneRequestCallback(VisitSceneRequestCallback callback);
    void setVisitSceneSnapshotCallback(VisitSceneSnapshotCallback callback);
    void setVisitScenePublicationCallback(VisitScenePublicationCallback callback);
    void setVisitResultCallback(VisitResultCallback callback);
    void setErrorCallback(ErrorCallback callback);
    void setHeartbeatCallback(HeartbeatCallback callback);
    void setHeartbeatResponseCallback(HeartbeatResponseCallback callback);
    void setDisconnectCallback(DisconnectCallback callback);

    // Schema message callbacks
    void setRegisterSchemaResponseCallback(RegisterSchemaResponseCallback callback);
    void setQueryPublicSchemasResponseCallback(QueryPublicSchemasResponseCallback callback);
    void setPublishSchemaResponseCallback(PublishSchemaResponseCallback callback);
    void setUnpublishSchemaResponseCallback(UnpublishSchemaResponseCallback callback);
    void setSchemaNackCallback(SchemaNackCallback callback);
    void setSchemaAdvertisementCallback(SchemaAdvertisementCallback callback);

    // Asset message callbacks
    void setAssetAdvertiseCallback(AssetAdvertiseCallback callback);
    void setAssetAdvertiseResponseCallback(AssetAdvertiseResponseCallback callback);
    void setAssetWithdrawCallback(AssetWithdrawCallback callback);
    void setAssetWithdrawResponseCallback(AssetWithdrawResponseCallback callback);
    void setAssetWithdrawAllCallback(AssetWithdrawAllCallback callback);
    void setAssetWithdrawAllResponseCallback(AssetWithdrawAllResponseCallback callback);
    void setAssetResolveCallback(AssetResolveCallback callback);
    void setAssetResolveResponseCallback(AssetResolveResponseCallback callback);
    void setAssetResolveBatchCallback(AssetResolveBatchCallback callback);
    void setAssetResolveBatchResponseCallback(AssetResolveBatchResponseCallback callback);
    void setAssetProvideKeyCallback(AssetProvideKeyCallback callback);
    void setAssetProvideKeyResponseCallback(AssetProvideKeyResponseCallback callback);
    void setAssetUploadCallback(AssetUploadCallback callback);
    void setAssetUploadResponseCallback(AssetUploadResponseCallback callback);
    void setAssetFetchCallback(AssetFetchCallback callback);
    void setAssetFetchResponseCallback(AssetFetchResponseCallback callback);
    void setAssetFetchBeginCallback(AssetFetchBeginCallback callback);
    void setAssetFetchChunkCallback(AssetFetchChunkCallback callback);

    // Asset metadata callbacks
    void setAssetMetadataCallback(AssetMetadataCallback callback);
    void setAssetMetadataResponseCallback(AssetMetadataResponseCallback callback);

    // Chunked upload callbacks
    void setAssetUploadBeginCallback(AssetUploadBeginCallback callback);
    void setAssetUploadBeginResponseCallback(AssetUploadBeginResponseCallback callback);
    void setAssetUploadChunkCallback(AssetUploadChunkCallback callback);
    void setAssetUploadChunkResponseCallback(AssetUploadChunkResponseCallback callback);
    void setAssetUploadCompleteCallback(AssetUploadCompleteCallback callback);
    void setAssetUploadCompleteResponseCallback(AssetUploadCompleteResponseCallback callback);
    void setAssetUploadCancelCallback(AssetUploadCancelCallback callback);
    void setAssetUploadCancelResponseCallback(AssetUploadCancelResponseCallback callback);

    // Scene management callbacks
    void setCreateSceneCallback(CreateSceneCallback callback);
    void setCreateSceneResponseCallback(CreateSceneResponseCallback callback);
    void setDestroySceneCallback(DestroySceneCallback callback);
    void setDestroySceneResponseCallback(DestroySceneResponseCallback callback);
    void setListAppsCallback(ListAppsCallback callback);
    void setListAppsResponseCallback(ListAppsResponseCallback callback);
    void setListClientsCallback(ListClientsCallback callback);
    void setListClientsResponseCallback(ListClientsResponseCallback callback);
    void setDisconnectSessionCallback(DisconnectSessionCallback callback);
    void setDisconnectSessionResponseCallback(DisconnectSessionResponseCallback callback);
    void setSessionConnectedCallback(SessionConnectedCallback callback);
    void setSessionDisconnectedCallback(SessionDisconnectedCallback callback);
    void setListScenesCallback(ListScenesCallback callback);
    void setListScenesResponseCallback(ListScenesResponseCallback callback);
    void setSubscribeLogsCallback(SubscribeLogsCallback callback);
    void setSubscribeLogsResponseCallback(SubscribeLogsResponseCallback callback);
    void setLogEntriesCallback(LogEntriesCallback callback);
    void setCloseRequestedCallback(CloseRequestedCallback callback);
    void setKillSessionCallback(KillSessionCallback callback);
    void setKillSessionResponseCallback(KillSessionResponseCallback callback);
    void setSetSceneEnabledCallback(SetSceneEnabledCallback callback);
    void setSetSceneEnabledResponseCallback(SetSceneEnabledResponseCallback callback);
    void setAddEntityToSceneCallback(AddEntityToSceneCallback callback);
    void setAddEntityToSceneResponseCallback(AddEntityToSceneResponseCallback callback);

    // Material system callbacks
    void setCreateMaterialCallback(CreateMaterialCallback callback);
    void setCreateMaterialResponseCallback(CreateMaterialResponseCallback callback);
    void setUpdateMaterialPropertyCallback(UpdateMaterialPropertyCallback callback);
    void setUpdateMaterialPropertyResponseCallback(UpdateMaterialPropertyResponseCallback callback);
    void setUpdateMaterialPropertiesBatchCallback(UpdateMaterialPropertiesBatchCallback callback);
    void setUpdateMaterialPropertiesBatchResponseCallback(UpdateMaterialPropertiesBatchResponseCallback callback);
    void setMaterialPropertyUpdateCallback(MaterialPropertyUpdateCallback callback);
    void setMaterialSubscribeCallback(MaterialSubscribeCallback callback);
    void setMaterialSubscribeResponseCallback(MaterialSubscribeResponseCallback callback);
    void setMaterialUnsubscribeCallback(MaterialUnsubscribeCallback callback);
    void setMaterialUnsubscribeResponseCallback(MaterialUnsubscribeResponseCallback callback);
    void setGetMaterialCallback(GetMaterialCallback callback);
    void setGetMaterialResponseCallback(GetMaterialResponseCallback callback);
    void setMaterialResolvedCallback(MaterialResolvedCallback callback);

    // Mesh-material binding callbacks
    void setMeshMaterialBindingCallback(MeshMaterialBindingCallback callback);
    void setMeshMaterialBindingResponseCallback(MeshMaterialBindingResponseCallback callback);
    void setMeshMaterialBindingUpdateCallback(MeshMaterialBindingUpdateCallback callback);

    // Shader callbacks
    void setGetShaderCallback(GetShaderCallback callback);
    void setGetShaderResponseCallback(GetShaderResponseCallback callback);

    // Permission system callbacks
    void setPermissionRequestCallback(PermissionRequestCallback callback);
    void setHeadPosePermissionResponseCallback(HeadPosePermissionResponseCallback callback);
    void setIdentityPermissionResponseCallback(IdentityPermissionResponseCallback callback);
    void setUsernamePermissionResponseCallback(UsernamePermissionResponseCallback callback);
    void setHostnamePermissionResponseCallback(HostnamePermissionResponseCallback callback);
    void setPermissionRevokedCallback(PermissionRevokedCallback callback);
    void setPermissionRequestCancelledCallback(PermissionRequestCancelledCallback callback);
    void setSceneEditPermissionResponseCallback(SceneEditPermissionResponseCallback callback);

    // Collaborative edit action callbacks
    void setActionOutcomeCallback(ActionOutcomeCallback callback);
    void setActionStatusRequestCallback(ActionStatusRequestCallback callback);
    void setVoteRequestCallback(VoteRequestCallback callback);
    void setVoteAnswerCallback(VoteAnswerCallback callback);
    void setPropertyRevisionSnapshotCallback(PropertyRevisionSnapshotCallback callback);

    // Spatial anchoring callbacks
    void setRegisterLandmarkRequestCallback(RegisterLandmarkRequestCallback callback);
    void setRegisterLandmarkResponseCallback(RegisterLandmarkResponseCallback callback);
    void setLandmarkObservationCallback(LandmarkObservationMsgCallback callback);
    void setLandmarkStateUpdateCallback(LandmarkStateUpdateMsgCallback callback);
    void setUnregisterLandmarkRequestCallback(UnregisterLandmarkRequestCallback callback);
    void setUnregisterLandmarkResponseCallback(UnregisterLandmarkResponseCallback callback);
    void setLandmarkSnapshotCallback(LandmarkSnapshotMsgCallback callback);

    /**
     * @brief Clears all callbacks to prevent invocation during/after destruction
     *
     * Called by SessionManager::destroySession before returning slot to free list.
     */
    void clearCallbacks();

    // Property registry access (always valid after construction)
    PropertyRegistry& getPropertyRegistry() {
        return *_propertyRegistry;
    }
    const PropertyRegistry& getPropertyRegistry() const {
        return *_propertyRegistry;
    }

    // Schema registry access (may be nullptr if not configured)
    ComponentSchemaRegistry* getSchemaRegistry() {
        return _schemaRegistry;
    }
    const ComponentSchemaRegistry* getSchemaRegistry() const {
        return _schemaRegistry;
    }

    // Statistics
    ConnectionStats getStats() const;

    // Network diagnostics
    uint64_t getDuplicatePacketCount() const {
        return _duplicatePacketsReceived.load(std::memory_order_relaxed);
    }
    uint64_t getPacketLossEventCount() const {
        return _packetLossEvents.load(std::memory_order_relaxed);
    }
    uint64_t getSequenceUpdateFailureCount() const {
        return _sequenceUpdateFailures.load(std::memory_order_relaxed);
    }
    uint64_t getUnknownSchemaDropCount() const {
        return _unknownSchemaDrops.load(std::memory_order_relaxed);
    }

    // Property update batching
    void setBatchingEnabled(bool enabled);
    bool isBatchingEnabled() const {
        return _batchingEnabled.load(std::memory_order_relaxed);
    }
    Result<void> flushPropertyUpdates();

    struct PropertyBatchStats
    {
        uint64_t totalBatchesSent{0};
        uint64_t totalUpdatesSent{0};
        uint64_t updatesDeduped{0};
        uint64_t averageBatchSize{0};
    };
    PropertyBatchStats getPropertyBatchStats() const;
    size_t getPendingPropertyUpdateCount() const;

private:
    static std::string generateSessionId();

    enum class ContractHandshakePhase {
        Idle,
        ClientSending,
        ClientChallenge,
        ClientFinal,
        ServerHello,
        ServerProof,
        Complete,
        PairedPortal,
        CanvasVisit,
        Failed
    };

    enum class LegacyDelivery {
        Reliable,
        Unreliable,
        AssetUpload,
        AssetDownload
    };

    bool allowsContractCommand(ContractCommandActor actor, ContractCommandKind kind, ContractCommandStatus status,
                               bool sending) const;
    Result<void> checkOrdinarySend() const;
    Result<void> sendLegacyMessage(const std::vector<uint8_t>& data,
                                   LegacyDelivery delivery = LegacyDelivery::Reliable) const;

    Result<void> sendHandshakeRequest(const std::string& clientType, const std::string& clientId,
                                      const std::vector<uint8_t>& launchId, const std::vector<uint8_t>& instanceToken,
                                      const std::string& manifest, const std::vector<uint8_t>& contractExchange);
    void handleContractHandshake(capnp::AnyStruct::Reader message, size_t frameSize);
    void handleContractHandshakeResponse(capnp::AnyStruct::Reader message, size_t frameSize);
    Result<void> sendContractHandshakeResponse(const std::vector<uint8_t>& reply, bool complete,
                                               const std::string& refusal, bool retryableCapacity = false);
    void failContractHandshake(bool serverSide, const std::string& reason,
                               NetworkError error = NetworkError::HandshakeFailed);
    void completeContractHandshake(bool pairedPortal, bool canvasVisit);

    struct ReceiveFrame;
    void onMessageReceived(std::vector<uint8_t> data);
    void onConnectionStateChanged(ConnectionState state);
    void handleReceivedMessage(const std::shared_ptr<ReceiveFrame>& frame);
    void handleHeartbeat(uint64_t timestamp);
    void handleHeartbeatResponse(uint64_t timestamp, uint64_t serverTime);
    void handleUnknownSchema(ComponentTypeHash typeHash);

    NetworkConnection* _connection;  // Not owned, managed by ConnectionManager

    // Registry ownership model: external (non-owning) or internal (owned)
    PropertyRegistry* _propertyRegistry{nullptr};
    std::unique_ptr<PropertyRegistry> _ownedRegistry;  // used when no external provided

    // Schema registry: external (non-owning), optional
    ComponentSchemaRegistry* _schemaRegistry{nullptr};
    const std::string _coreDescriptorDigest;

    // NACK tracking
    SchemaNackTracker _nackTracker;

    // Unknown schema logging rate limiter
    struct LogRateLimiter
    {
        std::unordered_map<ComponentTypeHash, std::chrono::steady_clock::time_point> lastLogTimes;
        std::mutex mutex;

        bool shouldLog(ComponentTypeHash typeHash, std::chrono::milliseconds interval) {
            std::lock_guard<std::mutex> lock(mutex);
            auto now = std::chrono::steady_clock::now();
            auto it = lastLogTimes.find(typeHash);

            if (it == lastLogTimes.end()) {
                lastLogTimes[typeHash] = now;
                return true;
            }

            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second);
            if (elapsed >= interval) {
                it->second = now;
                return true;
            }
            return false;
        }
    };
    LogRateLimiter _logRateLimiter;

    std::string _sessionId;

    // ECS entity ID generator
    std::atomic<uint64_t> _nextEntityId{1};

    // Callbacks
    EntityCreatedCallback _entityCreatedCallback;
    EntityDestroyedCallback _entityDestroyedCallback;
    ComponentAddedCallback _componentAddedCallback;
    ComponentRemovedCallback _componentRemovedCallback;
    ComponentAddedRequestCallback _componentAddedRequestCallback;
    ComponentAddedStateCallback _componentAddedStateCallback;
    ComponentRemovedRequestCallback _componentRemovedRequestCallback;
    ComponentRemovedStateCallback _componentRemovedStateCallback;
    CreateNodeResponseCallback _createNodeResponseCallback;
    using PropertyUpdateHandler = std::variant<PropertyUpdateCallback, PropertyUpdateReaderCallback>;
    std::atomic<std::shared_ptr<const PropertyUpdateHandler>> _propertyUpdateCallback;
    SceneSnapshotCallback _sceneSnapshotCallback;
    HandshakeCallback _handshakeCallback;
    std::shared_ptr<const HandshakeExchangeHandler> _handshakeExchangeHandler;
    std::shared_ptr<const SessionProtocolCodec> _sessionProtocolCodec;
    HandshakeAdmissionCallback _handshakeAdmissionCallback;
    ContractStateSnapshotCallback _contractStateSnapshotCallback;
    ContractStateStreamCallback _contractStateStreamCallback;
    ContractCommandCallback _contractCommandCallback;
    ContractAssetRequestCallback _contractAssetRequestCallback;
    ContractAssetResponseCallback _contractAssetResponseCallback;
    PortalAssetRangeRequestCallback _portalAssetRangeRequestCallback;
    PortalAssetRangeResponseCallback _portalAssetRangeResponseCallback;
    VisitRequestCallback _visitRequestCallback;
    VisitSceneRequestCallback _visitSceneRequestCallback;
    VisitSceneSnapshotCallback _visitSceneSnapshotCallback;
    VisitScenePublicationCallback _visitScenePublicationCallback;
    VisitResultCallback _visitResultCallback;
    ErrorCallback _errorCallback;

    // Schema callbacks
    RegisterSchemaResponseCallback _registerSchemaResponseCallback;
    QueryPublicSchemasResponseCallback _queryPublicSchemasResponseCallback;
    PublishSchemaResponseCallback _publishSchemaResponseCallback;
    UnpublishSchemaResponseCallback _unpublishSchemaResponseCallback;
    SchemaNackCallback _schemaNackCallback;
    SchemaAdvertisementCallback _schemaAdvertisementCallback;
    HeartbeatCallback _heartbeatCallback;
    HeartbeatResponseCallback _heartbeatResponseCallback;
    DisconnectCallback _disconnectCallback;

    // Asset callbacks
    AssetAdvertiseCallback _assetAdvertiseCallback;
    AssetAdvertiseResponseCallback _assetAdvertiseResponseCallback;
    AssetWithdrawCallback _assetWithdrawCallback;
    AssetWithdrawResponseCallback _assetWithdrawResponseCallback;
    AssetWithdrawAllCallback _assetWithdrawAllCallback;
    AssetWithdrawAllResponseCallback _assetWithdrawAllResponseCallback;
    AssetResolveCallback _assetResolveCallback;
    AssetResolveResponseCallback _assetResolveResponseCallback;
    AssetResolveBatchCallback _assetResolveBatchCallback;
    AssetResolveBatchResponseCallback _assetResolveBatchResponseCallback;
    AssetProvideKeyCallback _assetProvideKeyCallback;
    AssetProvideKeyResponseCallback _assetProvideKeyResponseCallback;
    AssetUploadCallback _assetUploadCallback;
    AssetUploadResponseCallback _assetUploadResponseCallback;
    AssetFetchCallback _assetFetchCallback;
    AssetFetchResponseCallback _assetFetchResponseCallback;
    AssetFetchBeginCallback _assetFetchBeginCallback;
    AssetFetchChunkCallback _assetFetchChunkCallback;

    // Chunked upload callbacks
    AssetUploadBeginCallback _assetUploadBeginCallback;
    AssetUploadBeginResponseCallback _assetUploadBeginResponseCallback;
    AssetUploadChunkCallback _assetUploadChunkCallback;
    AssetUploadChunkResponseCallback _assetUploadChunkResponseCallback;
    AssetUploadCompleteCallback _assetUploadCompleteCallback;
    AssetUploadCompleteResponseCallback _assetUploadCompleteResponseCallback;
    AssetUploadCancelCallback _assetUploadCancelCallback;
    AssetUploadCancelResponseCallback _assetUploadCancelResponseCallback;

    // Scene management callbacks
    CreateSceneCallback _createSceneCallback;
    CreateSceneResponseCallback _createSceneResponseCallback;
    DestroySceneCallback _destroySceneCallback;
    DestroySceneResponseCallback _destroySceneResponseCallback;
    ListAppsCallback _listAppsCallback;
    ListAppsResponseCallback _listAppsResponseCallback;
    ListClientsCallback _listClientsCallback;
    ListClientsResponseCallback _listClientsResponseCallback;
    DisconnectSessionCallback _disconnectSessionCallback;
    DisconnectSessionResponseCallback _disconnectSessionResponseCallback;
    SessionConnectedCallback _sessionConnectedCallback;
    SessionDisconnectedCallback _sessionDisconnectedCallback;
    ListScenesCallback _listScenesCallback;
    ListScenesResponseCallback _listScenesResponseCallback;
    SubscribeLogsCallback _subscribeLogsCallback;
    SubscribeLogsResponseCallback _subscribeLogsResponseCallback;
    LogEntriesCallback _logEntriesCallback;
    CloseRequestedCallback _closeRequestedCallback;
    KillSessionCallback _killSessionCallback;
    KillSessionResponseCallback _killSessionResponseCallback;
    SetSceneEnabledCallback _setSceneEnabledCallback;
    SetSceneEnabledResponseCallback _setSceneEnabledResponseCallback;
    AddEntityToSceneCallback _addEntityToSceneCallback;
    AddEntityToSceneResponseCallback _addEntityToSceneResponseCallback;

    // Material system callbacks
    CreateMaterialCallback _createMaterialCallback;
    CreateMaterialResponseCallback _createMaterialResponseCallback;
    UpdateMaterialPropertyCallback _updateMaterialPropertyCallback;
    UpdateMaterialPropertyResponseCallback _updateMaterialPropertyResponseCallback;
    UpdateMaterialPropertiesBatchCallback _updateMaterialPropertiesBatchCallback;
    UpdateMaterialPropertiesBatchResponseCallback _updateMaterialPropertiesBatchResponseCallback;
    MaterialPropertyUpdateCallback _materialPropertyUpdateCallback;
    MaterialSubscribeCallback _materialSubscribeCallback;
    MaterialSubscribeResponseCallback _materialSubscribeResponseCallback;
    MaterialUnsubscribeCallback _materialUnsubscribeCallback;
    MaterialUnsubscribeResponseCallback _materialUnsubscribeResponseCallback;
    GetMaterialCallback _getMaterialCallback;
    GetMaterialResponseCallback _getMaterialResponseCallback;
    MaterialResolvedCallback _materialResolvedCallback;

    // Mesh-material binding callbacks
    MeshMaterialBindingCallback _meshMaterialBindingCallback;
    MeshMaterialBindingResponseCallback _meshMaterialBindingResponseCallback;
    MeshMaterialBindingUpdateCallback _meshMaterialBindingUpdateCallback;

    // Shader callbacks
    GetShaderCallback _getShaderCallback;
    GetShaderResponseCallback _getShaderResponseCallback;

    // Permission system callbacks
    PermissionRequestCallback _permissionRequestCallback;
    HeadPosePermissionResponseCallback _headPosePermissionResponseCallback;
    IdentityPermissionResponseCallback _identityPermissionResponseCallback;
    UsernamePermissionResponseCallback _usernamePermissionResponseCallback;
    HostnamePermissionResponseCallback _hostnamePermissionResponseCallback;
    PermissionRevokedCallback _permissionRevokedCallback;
    PermissionRequestCancelledCallback _permissionRequestCancelledCallback;
    SceneEditPermissionResponseCallback _sceneEditPermissionResponseCallback;

    // Collaborative edit action callbacks
    ActionOutcomeCallback _actionOutcomeCallback;
    ActionStatusRequestCallback _actionStatusRequestCallback;
    VoteRequestCallback _voteRequestCallback;
    VoteAnswerCallback _voteAnswerCallback;
    PropertyRevisionSnapshotCallback _propertyRevisionSnapshotCallback;

    // Spatial anchoring callbacks
    RegisterLandmarkRequestCallback _registerLandmarkRequestCallback;
    RegisterLandmarkResponseCallback _registerLandmarkResponseCallback;
    LandmarkObservationMsgCallback _landmarkObservationCallback;
    LandmarkStateUpdateMsgCallback _landmarkStateUpdateCallback;
    UnregisterLandmarkRequestCallback _unregisterLandmarkRequestCallback;
    UnregisterLandmarkResponseCallback _unregisterLandmarkResponseCallback;
    LandmarkSnapshotMsgCallback _landmarkSnapshotCallback;

    // Heartbeat tracking
    std::atomic<uint64_t> _lastHeartbeatReceivedMs{0};  // steady_clock ms since epoch

    std::atomic<ConnectionState> _state{ConnectionState::Disconnected};
    std::atomic<uint32_t> _nextSendSequence{0};
    std::atomic<uint32_t> _lastReceivedSequence{0};

    // Network diagnostics counters
    std::atomic<uint64_t> _duplicatePacketsReceived{0};
    std::atomic<uint64_t> _packetLossEvents{0};
    std::atomic<uint64_t> _sequenceUpdateFailures{0};  // CAS retry exhaustion
    std::atomic<uint64_t> _unknownSchemaDrops{0};      // Count of unknown schemas encountered

    // Handshake state
    std::atomic<bool> _handshakeComplete{false};
    std::atomic<ContractHandshakePhase> _contractHandshakePhase{ContractHandshakePhase::Idle};
    std::atomic<bool> _pairedPortalServerSide{false};
    std::atomic<bool> _portalPairingRequired{false};
    std::atomic<bool> _onlyPairedPortal{false};
    std::atomic<bool> _contractTransportClosed{false};
    HandshakeExchangeContext _contractContext;
    std::vector<uint8_t> _contractPresentedToken;
    std::vector<uint8_t> _contractHello;
    uint8_t _contractCapabilities = 0;
    bool _handshakeRequested = false;
    bool _ordinaryHandshakeReceived = false;
    std::string _clientType;
    std::string _clientId;
    std::string _manifest;
    std::vector<uint8_t> _instanceToken;
    std::vector<uint8_t> _launchId;

    // Shutdown coordination
    std::atomic<bool> _shuttingDown{false};
    std::atomic<uint32_t> _activeCallbacks{0};

    // Property update batching
    std::atomic<bool> _batchingEnabled{false};

    struct PendingPropertyUpdate
    {
        PropertyType type;
        PropertyValue value;
        std::chrono::steady_clock::time_point timestamp;
        uint64_t revision = 0;
        uint64_t actionNumber = 0;
        bool preview = false;
    };
    std::unordered_map<PropertyHash, PendingPropertyUpdate> _pendingPropertyUpdates;
    mutable std::mutex _pendingUpdatesMutex;

    std::atomic<uint32_t> _batchSequenceNumber{0};

    // Batch statistics
    mutable std::mutex _batchStatsMutex;
    PropertyBatchStats _batchStats;

    mutable std::mutex _mutex;

    // ========================================================================
    // Async Message Queue (decouples receive thread from callback processing)
    // ========================================================================
    // Receive thread pushes messages to queue, worker thread processes them.
    // This prevents slow callbacks from blocking the receive path and allows
    // heartbeat detection to work correctly even when app is busy.
    // A consumer may finish reading after the session has disconnected.
    std::shared_ptr<size_t> _retainedFrameBytes = std::make_shared<size_t>(0);
    std::deque<std::shared_ptr<ReceiveFrame>> _messageQueue;
    size_t _messageQueueBytes = 0;
    std::mutex _messageQueueMutex;
    std::condition_variable _messageQueueCV;
    std::thread _messageWorkerThread;
    std::atomic<bool> _messageWorkerRunning{false};

    void messageWorkerLoop();
    void stopMessageWorker();
};

}  // namespace EntropyEngine::Networking
