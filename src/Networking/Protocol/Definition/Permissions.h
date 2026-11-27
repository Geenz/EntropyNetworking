/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"

namespace Volary::PlatformWire {

struct VOLARY_PLATFORM_RECORD PermissionKey {
    VOLARY_PLATFORM_MEMBER(0, std::uint16_t, category);  // Category index (meaning defined by consumers)
    VOLARY_PLATFORM_MEMBER(1, std::uint16_t, permission);  // Permission index within category
};

struct VOLARY_PLATFORM_RECORD PermissionRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);  // Correlation ID
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestingSessionId);  // App or canvas session
    VOLARY_PLATFORM_MEMBER(2, Text, requestingAppId);  // Human-readable name ("Sculpt Tool")
    VOLARY_PLATFORM_MEMBER(3, PermissionKey, key);  // What permission
    VOLARY_PLATFORM_MEMBER(4, Text, reason);  // "To show your avatar to other users"
};

struct VOLARY_PLATFORM_RECORD HeadPosePermissionResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, respondingSessionId);
    VOLARY_PLATFORM_MEMBER(2, bool, granted);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, grantToken);  // Opaque per-viewer token (non-deterministic, privacy-safe)
    VOLARY_PLATFORM_MEMBER(4, bool, isNewGrant);
};

struct VOLARY_PLATFORM_RECORD IdentityPermissionResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, respondingSessionId);
    VOLARY_PLATFORM_MEMBER(2, bool, granted);
    VOLARY_PLATFORM_MEMBER(3, bool, isNewGrant);
    VOLARY_PLATFORM_MEMBER(4, Text, identityHash);  // SHA-256 hex of salted "username@hostname"
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, grantToken);
};

struct VOLARY_PLATFORM_RECORD UsernamePermissionResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, respondingSessionId);
    VOLARY_PLATFORM_MEMBER(2, bool, granted);
    VOLARY_PLATFORM_MEMBER(3, bool, isNewGrant);
    VOLARY_PLATFORM_MEMBER(4, Text, username);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, grantToken);
};

struct VOLARY_PLATFORM_RECORD HostnamePermissionResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, respondingSessionId);
    VOLARY_PLATFORM_MEMBER(2, bool, granted);
    VOLARY_PLATFORM_MEMBER(3, bool, isNewGrant);
    VOLARY_PLATFORM_MEMBER(4, Text, hostname);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, grantToken);
};

struct VOLARY_PLATFORM_RECORD PermissionRevoked {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, portalSessionId);  // Portal that disconnected
    VOLARY_PLATFORM_MEMBER(1, PermissionKey, key);  // Which permission is revoked
};

struct VOLARY_PLATFORM_RECORD PermissionRequestCancelled {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);  // Which request was cancelled
    VOLARY_PLATFORM_MEMBER(1, PermissionKey, key);  // Which permission
};

struct VOLARY_PLATFORM_OPERATIONS PermissionsOperations {
    VOLARY_PLATFORM_MEMBER(0, PermissionRequest, permissionRequest);
    VOLARY_PLATFORM_MEMBER(1, HeadPosePermissionResponse, headPosePermissionResponse);
    VOLARY_PLATFORM_MEMBER(2, PermissionRevoked, permissionRevoked);
    VOLARY_PLATFORM_MEMBER(3, PermissionRequestCancelled, permissionRequestCancelled);
    VOLARY_PLATFORM_MEMBER(4, IdentityPermissionResponse, identityPermissionResponse);
    VOLARY_PLATFORM_MEMBER(5, UsernamePermissionResponse, usernamePermissionResponse);
    VOLARY_PLATFORM_MEMBER(6, HostnamePermissionResponse, hostnamePermissionResponse);
};

}  // namespace Volary::PlatformWire
