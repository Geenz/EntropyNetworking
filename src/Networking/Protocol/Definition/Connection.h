/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"

namespace Volary::PlatformWire {

struct VOLARY_PLATFORM_RECORD Handshake {
    VOLARY_PLATFORM_MEMBER(std::uint32_t, protocolVersion);
    VOLARY_PLATFORM_MEMBER(Text, clientType);  // "portal", "paint", "canvas"
    VOLARY_PLATFORM_MEMBER(Text, clientId);
    VOLARY_PLATFORM_DEFAULT(bool, supportsSchemaMetadata, false);  // Supports required/defaultValue in PropertyDefinitionData
    VOLARY_PLATFORM_DEFAULT(bool, supportsSchemaAck, false);  // Supports acknowledgment of schema registration
    VOLARY_PLATFORM_DEFAULT(bool, supportsSchemaAdvert, false);  // Supports schema advertisement/discovery
    VOLARY_PLATFORM_MEMBER(Data, instanceToken);  // 32 bytes saved from an earlier HandshakeResponse; empty asks the canvas to mint one
    VOLARY_PLATFORM_MEMBER(Text, manifest);  // App manifest JSON; empty for portals
    VOLARY_PLATFORM_MEMBER(Data, launchId);  // 16 random bytes the SDK mints once per process; the canvas refuses any other size
    VOLARY_PLATFORM_MEMBER(Text, coreDescriptorDigest);
    VOLARY_PLATFORM_MEMBER(Data, contractExchange);
};

struct VOLARY_PLATFORM_RECORD HandshakeResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, serverId);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
    VOLARY_PLATFORM_DEFAULT(bool, supportsSchemaMetadata, false);
    VOLARY_PLATFORM_DEFAULT(bool, supportsSchemaAck, false);
    VOLARY_PLATFORM_DEFAULT(bool, supportsSchemaAdvert, false);
    VOLARY_PLATFORM_MEMBER(Data, instanceToken);  // The echoed or minted 32-byte instance token
    VOLARY_PLATFORM_MEMBER(Text, coreDescriptorDigest);
    VOLARY_PLATFORM_MEMBER(Data, contractExchange);
    VOLARY_PLATFORM_DEFAULT(bool, retryableCapacity, false);
};

struct VOLARY_PLATFORM_RECORD Heartbeat {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, timestamp);
};

struct VOLARY_PLATFORM_RECORD HeartbeatResponse {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, timestamp);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, serverTime);
};

struct VOLARY_PLATFORM_OPERATIONS ConnectionOperations {
    VOLARY_PLATFORM_MEMBER(Handshake, handshake);
    VOLARY_PLATFORM_MEMBER(HandshakeResponse, handshakeResponse);
    VOLARY_PLATFORM_MEMBER(Heartbeat, heartbeat);
    VOLARY_PLATFORM_MEMBER(HeartbeatResponse, heartbeatResponse);
};

}  // namespace Volary::PlatformWire
