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
    VOLARY_PLATFORM_MEMBER(std::uint64_t, sessionId);
    VOLARY_PLATFORM_MEMBER(Text, appId);
    VOLARY_PLATFORM_MEMBER(Text, appKind);  // headless, spatial or system; empty for portals
    VOLARY_PLATFORM_MEMBER(bool, isLocal);  // false for WebRTC sessions
    VOLARY_PLATFORM_MEMBER(std::uint64_t, connectedAtUnixMs);  // Wall clock at accept, ms since the Unix epoch
    VOLARY_PLATFORM_MEMBER(Text, name);  // manifest app.name; empty for portals and manifest-less admissions
    VOLARY_PLATFORM_MEMBER(Text, developer);  // manifest app.developer
    VOLARY_PLATFORM_MEMBER(Text, version);  // manifest app.version
    VOLARY_PLATFORM_MEMBER(bool, isSigned);  // the local peer executable carries a valid OS code signature
    VOLARY_PLATFORM_MEMBER(bool, manifestValid);  // false for portals and apps admitted without a valid manifest
    VOLARY_PLATFORM_MEMBER(Launcher, launcher);  // who started the session; always user today
    VOLARY_PLATFORM_MEMBER(Text, location);  // executable path for local sessions, signaling address for WebRTC
    VOLARY_PLATFORM_MEMBER(float, cpuPercent);  // share of all cores between the last two samples
    VOLARY_PLATFORM_MEMBER(std::uint64_t, memoryBytes);  // resident memory
    VOLARY_PLATFORM_MEMBER(bool, statsAvailable);  // false for remote sessions and platforms without process sampling
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityCount);  // entities in the scenes the session owns
};

struct VOLARY_PLATFORM_RECORD ListAppsRequest {};

struct VOLARY_PLATFORM_RECORD ListAppsResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(List<SessionInfo>, sessions);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(float, canvasCpuPercent);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, canvasMemoryBytes);
    VOLARY_PLATFORM_MEMBER(bool, canvasStatsAvailable);
};

struct VOLARY_PLATFORM_RECORD ListClientsRequest {};

struct VOLARY_PLATFORM_RECORD ListClientsResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(List<SessionInfo>, sessions);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD DisconnectSessionRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, sessionId);
};

struct VOLARY_PLATFORM_RECORD DisconnectSessionResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD SessionConnected {
    VOLARY_PLATFORM_MEMBER(SessionInfo, session);
    VOLARY_PLATFORM_MEMBER(bool, isPortal);
};

struct VOLARY_PLATFORM_RECORD SessionDisconnected {
    VOLARY_PLATFORM_MEMBER(SessionInfo, session);
    VOLARY_PLATFORM_MEMBER(bool, isPortal);
};

struct VOLARY_PLATFORM_RECORD SceneInfo {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, sceneId);
    VOLARY_PLATFORM_MEMBER(Text, name);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityCount);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, assetBytes);  // catalog size of the distinct mesh and material assets its entities reference
    VOLARY_PLATFORM_MEMBER(std::uint64_t, triangleCount);  // triangles the canvas parsed from the distinct uploaded mesh assets its entities reference
};

struct VOLARY_PLATFORM_RECORD ListScenesRequest {};

struct VOLARY_PLATFORM_RECORD ListScenesResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(List<SceneInfo>, scenes);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD CanvasLogEntry {
    VOLARY_PLATFORM_MEMBER(std::uint8_t, level);  // EntropyCore LogLevel value, 0 trace to 5 fatal
    VOLARY_PLATFORM_MEMBER(Text, category);
    VOLARY_PLATFORM_MEMBER(Text, message);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, timestampUnixMs);
};

struct VOLARY_PLATFORM_RECORD SubscribeLogsRequest {};

struct VOLARY_PLATFORM_RECORD SubscribeLogsResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD LogEntries {
    VOLARY_PLATFORM_MEMBER(List<CanvasLogEntry>, entries);
};

struct VOLARY_PLATFORM_RECORD CloseRequested {
    VOLARY_PLATFORM_MEMBER(Text, reason);
};

struct VOLARY_PLATFORM_RECORD KillSessionRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, sessionId);
};

struct VOLARY_PLATFORM_RECORD KillSessionResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_OPERATIONS AdministrationOperations {
    VOLARY_PLATFORM_MEMBER(ListAppsRequest, listAppsRequest);
    VOLARY_PLATFORM_MEMBER(ListAppsResponse, listAppsResponse);
    VOLARY_PLATFORM_MEMBER(ListClientsRequest, listClientsRequest);
    VOLARY_PLATFORM_MEMBER(ListClientsResponse, listClientsResponse);
    VOLARY_PLATFORM_MEMBER(DisconnectSessionRequest, disconnectSessionRequest);
    VOLARY_PLATFORM_MEMBER(DisconnectSessionResponse, disconnectSessionResponse);
    VOLARY_PLATFORM_MEMBER(SessionConnected, sessionConnected);
    VOLARY_PLATFORM_MEMBER(SessionDisconnected, sessionDisconnected);
    VOLARY_PLATFORM_MEMBER(ListScenesRequest, listScenesRequest);
    VOLARY_PLATFORM_MEMBER(ListScenesResponse, listScenesResponse);
    VOLARY_PLATFORM_MEMBER(SubscribeLogsRequest, subscribeLogsRequest);
    VOLARY_PLATFORM_MEMBER(SubscribeLogsResponse, subscribeLogsResponse);
    VOLARY_PLATFORM_MEMBER(LogEntries, logEntries);
    VOLARY_PLATFORM_MEMBER(CloseRequested, closeRequested);
    VOLARY_PLATFORM_MEMBER(KillSessionRequest, killSessionRequest);
    VOLARY_PLATFORM_MEMBER(KillSessionResponse, killSessionResponse);
};

}  // namespace Volary::PlatformWire
