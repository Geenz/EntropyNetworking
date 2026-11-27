/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"

namespace Volary::PlatformWire {

enum class VOLARY_PLATFORM_ENUM Launcher : std::uint16_t {
    user = 0,
    system = 1
};

struct VOLARY_PLATFORM_RECORD SessionInfo {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, sessionId);
    VOLARY_PLATFORM_MEMBER(1, Text, appId);
    VOLARY_PLATFORM_MEMBER(2, Text, appKind);  // headless, spatial or system; empty for portals
    VOLARY_PLATFORM_MEMBER(3, bool, isLocal);  // false for WebRTC sessions
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, connectedAtUnixMs);  // Wall clock at accept, ms since the Unix epoch
    VOLARY_PLATFORM_MEMBER(5, Text, name);  // manifest app.name; empty for portals and manifest-less admissions
    VOLARY_PLATFORM_MEMBER(6, Text, developer);  // manifest app.developer
    VOLARY_PLATFORM_MEMBER(7, Text, version);  // manifest app.version
    VOLARY_PLATFORM_MEMBER(8, bool, isSigned);  // the local peer executable carries a valid OS code signature
    VOLARY_PLATFORM_MEMBER(9, bool, manifestValid);  // false for portals and apps admitted without a valid manifest
    VOLARY_PLATFORM_MEMBER(10, Launcher, launcher);  // who started the session; always user today
    VOLARY_PLATFORM_MEMBER(11, Text, location);  // executable path for local sessions, signaling address for WebRTC
    VOLARY_PLATFORM_MEMBER(12, float, cpuPercent);  // share of all cores between the last two samples
    VOLARY_PLATFORM_MEMBER(13, std::uint64_t, memoryBytes);  // resident memory
    VOLARY_PLATFORM_MEMBER(14, bool, statsAvailable);  // false for remote sessions and platforms without process sampling
    VOLARY_PLATFORM_MEMBER(15, std::uint64_t, entityCount);  // entities in the scenes the session owns
};

struct VOLARY_PLATFORM_RECORD ListAppsRequest {};

struct VOLARY_PLATFORM_RECORD ListAppsResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, List<SessionInfo>, sessions);
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(3, float, canvasCpuPercent);
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, canvasMemoryBytes);
    VOLARY_PLATFORM_MEMBER(5, bool, canvasStatsAvailable);
};

struct VOLARY_PLATFORM_RECORD ListClientsRequest {};

struct VOLARY_PLATFORM_RECORD ListClientsResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, List<SessionInfo>, sessions);
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD DisconnectSessionRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, sessionId);
};

struct VOLARY_PLATFORM_RECORD DisconnectSessionResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD SessionConnected {
    VOLARY_PLATFORM_MEMBER(0, SessionInfo, session);
    VOLARY_PLATFORM_MEMBER(1, bool, isPortal);
};

struct VOLARY_PLATFORM_RECORD SessionDisconnected {
    VOLARY_PLATFORM_MEMBER(0, SessionInfo, session);
    VOLARY_PLATFORM_MEMBER(1, bool, isPortal);
};

struct VOLARY_PLATFORM_RECORD SceneInfo {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, sceneId);
    VOLARY_PLATFORM_MEMBER(1, Text, name);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, entityCount);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, assetBytes);  // catalog size of the distinct mesh and material assets its entities reference
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, triangleCount);  // triangles the canvas parsed from the distinct uploaded mesh assets its entities reference
};

struct VOLARY_PLATFORM_RECORD ListScenesRequest {};

struct VOLARY_PLATFORM_RECORD ListScenesResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, List<SceneInfo>, scenes);
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD CanvasLogEntry {
    VOLARY_PLATFORM_MEMBER(0, std::uint8_t, level);  // EntropyCore LogLevel value, 0 trace to 5 fatal
    VOLARY_PLATFORM_MEMBER(1, Text, category);
    VOLARY_PLATFORM_MEMBER(2, Text, message);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, timestampUnixMs);
};

struct VOLARY_PLATFORM_RECORD SubscribeLogsRequest {};

struct VOLARY_PLATFORM_RECORD SubscribeLogsResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD LogEntries {
    VOLARY_PLATFORM_MEMBER(0, List<CanvasLogEntry>, entries);
};

struct VOLARY_PLATFORM_RECORD CloseRequested {
    VOLARY_PLATFORM_MEMBER(0, Text, reason);
};

struct VOLARY_PLATFORM_RECORD KillSessionRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, sessionId);
};

struct VOLARY_PLATFORM_RECORD KillSessionResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

struct VOLARY_PLATFORM_OPERATIONS AdministrationOperations {
    VOLARY_PLATFORM_MEMBER(0, ListAppsRequest, listAppsRequest);
    VOLARY_PLATFORM_MEMBER(1, ListAppsResponse, listAppsResponse);
    VOLARY_PLATFORM_MEMBER(2, ListClientsRequest, listClientsRequest);
    VOLARY_PLATFORM_MEMBER(3, ListClientsResponse, listClientsResponse);
    VOLARY_PLATFORM_MEMBER(4, DisconnectSessionRequest, disconnectSessionRequest);
    VOLARY_PLATFORM_MEMBER(5, DisconnectSessionResponse, disconnectSessionResponse);
    VOLARY_PLATFORM_MEMBER(6, SessionConnected, sessionConnected);
    VOLARY_PLATFORM_MEMBER(7, SessionDisconnected, sessionDisconnected);
    VOLARY_PLATFORM_MEMBER(8, ListScenesRequest, listScenesRequest);
    VOLARY_PLATFORM_MEMBER(9, ListScenesResponse, listScenesResponse);
    VOLARY_PLATFORM_MEMBER(10, SubscribeLogsRequest, subscribeLogsRequest);
    VOLARY_PLATFORM_MEMBER(11, SubscribeLogsResponse, subscribeLogsResponse);
    VOLARY_PLATFORM_MEMBER(12, LogEntries, logEntries);
    VOLARY_PLATFORM_MEMBER(13, CloseRequested, closeRequested);
    VOLARY_PLATFORM_MEMBER(14, KillSessionRequest, killSessionRequest);
    VOLARY_PLATFORM_MEMBER(15, KillSessionResponse, killSessionResponse);
};

}  // namespace Volary::PlatformWire
