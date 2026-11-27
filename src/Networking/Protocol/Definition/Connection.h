/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"

namespace Volary::PlatformWire {

struct VOLARY_PLATFORM_RECORD Handshake {
    VOLARY_PLATFORM_MEMBER(0, std::uint32_t, protocolVersion);
    VOLARY_PLATFORM_MEMBER(1, Text, clientType);  // "portal", "paint", "canvas"
    VOLARY_PLATFORM_MEMBER(2, Text, clientId);
    VOLARY_PLATFORM_DEFAULT(3, bool, supportsSchemaMetadata, false);  // Supports required/defaultValue in PropertyDefinitionData
    VOLARY_PLATFORM_DEFAULT(4, bool, supportsSchemaAck, false);  // Supports acknowledgment of schema registration
    VOLARY_PLATFORM_DEFAULT(5, bool, supportsSchemaAdvert, false);  // Supports schema advertisement/discovery
    VOLARY_PLATFORM_MEMBER(6, Data, instanceToken);  // 32 bytes saved from an earlier HandshakeResponse; empty asks the canvas to mint one
    VOLARY_PLATFORM_MEMBER(7, Text, manifest);  // App manifest JSON; empty for portals
    VOLARY_PLATFORM_MEMBER(8, Data, launchId);  // 16 random bytes the SDK mints once per process; the canvas refuses any other size
    VOLARY_PLATFORM_MEMBER(9, Text, coreDescriptorDigest);
    VOLARY_PLATFORM_MEMBER(10, Data, contractExchange);
};

struct VOLARY_PLATFORM_RECORD HandshakeResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, serverId);
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_DEFAULT(3, bool, supportsSchemaMetadata, false);
    VOLARY_PLATFORM_DEFAULT(4, bool, supportsSchemaAck, false);
    VOLARY_PLATFORM_DEFAULT(5, bool, supportsSchemaAdvert, false);
    VOLARY_PLATFORM_MEMBER(6, Data, instanceToken);  // The echoed or minted 32-byte instance token
    VOLARY_PLATFORM_MEMBER(7, Text, coreDescriptorDigest);
    VOLARY_PLATFORM_MEMBER(8, Data, contractExchange);
    VOLARY_PLATFORM_DEFAULT(9, bool, retryableCapacity, false);
};

struct VOLARY_PLATFORM_RECORD Heartbeat {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, timestamp);
};

struct VOLARY_PLATFORM_RECORD HeartbeatResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, timestamp);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, serverTime);
};

struct VOLARY_PLATFORM_OPERATIONS ConnectionOperations {
    VOLARY_PLATFORM_MEMBER(0, Handshake, handshake);
    VOLARY_PLATFORM_MEMBER(1, HandshakeResponse, handshakeResponse);
    VOLARY_PLATFORM_MEMBER(2, Heartbeat, heartbeat);
    VOLARY_PLATFORM_MEMBER(3, HeartbeatResponse, heartbeatResponse);
};

}  // namespace Volary::PlatformWire
