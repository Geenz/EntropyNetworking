/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"
#include "Values.h"

namespace Volary::PlatformWire {

enum class VOLARY_PLATFORM_ENUM FiducialFamily : std::uint16_t {
    aprilTag36h11 = 0,
    aruco6x6250 = 1,
    aruco4x450 = 2
};

struct VOLARY_PLATFORM_RECORD TrackingHintImageLandmark {
    VOLARY_PLATFORM_MEMBER(0, Data, referenceAssetId);  // 32-byte AssetId
    VOLARY_PLATFORM_MEMBER(1, float, physicalWidthM);
};

struct VOLARY_PLATFORM_RECORD TrackingHintFiducialMarker {
    VOLARY_PLATFORM_MEMBER(0, FiducialFamily, family);
    VOLARY_PLATFORM_MEMBER(1, std::uint32_t, markerId);
    VOLARY_PLATFORM_MEMBER(2, float, physicalWidthM);
};

struct VOLARY_PLATFORM_RECORD TrackingHintQrCode {
    VOLARY_PLATFORM_MEMBER(0, Text, content);
    VOLARY_PLATFORM_MEMBER(1, float, physicalWidthM);
};

struct VOLARY_PLATFORM_RECORD TrackingHintCustom {
    VOLARY_PLATFORM_MEMBER(0, Text, typeUri);
    VOLARY_PLATFORM_MEMBER(1, Data, payload);
};

struct VOLARY_PLATFORM_RECORD TrackingHint {
    VOLARY_PLATFORM_MEMBER(0, std::uint8_t, priority);
    VOLARY_PLATFORM_ALTERNATIVE(1, TrackingHintImageLandmark, imageLandmark, "imageLandmark", "hint");
    VOLARY_PLATFORM_ALTERNATIVE(2, TrackingHintFiducialMarker, fiducialMarker, "fiducialMarker", "hint");
    VOLARY_PLATFORM_ALTERNATIVE(3, TrackingHintQrCode, qrCode, "qrCode", "hint");
    VOLARY_PLATFORM_ALTERNATIVE(4, TrackingHintCustom, custom, "custom", "hint");
};

struct VOLARY_PLATFORM_RECORD TrackableDefinitionMsg {
    VOLARY_PLATFORM_MEMBER(0, Text, name);
    VOLARY_PLATFORM_MEMBER(1, List<TrackingHint>, hints);
    VOLARY_PLATFORM_MEMBER(2, Pose3D, canvasPose);
};

struct VOLARY_PLATFORM_RECORD RegisterLandmarkRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, TrackableDefinitionMsg, definition);
};

struct VOLARY_PLATFORM_RECORD RegisterLandmarkResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, bool, success);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, landmarkId);
    VOLARY_PLATFORM_MEMBER(3, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD LandmarkObservation {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, landmarkId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, observerSessionId);
    VOLARY_PLATFORM_MEMBER(2, bool, detected);
    VOLARY_PLATFORM_MEMBER(3, Pose3D, pose);
    VOLARY_PLATFORM_MEMBER(4, float, confidence);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, timestamp);
};

enum class VOLARY_PLATFORM_ENUM TrackingStateEnum : std::uint16_t {
    unavailable = 0,
    searching = 1,
    tracking = 2,
    limited = 3
};

struct VOLARY_PLATFORM_RECORD LandmarkStateUpdate {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, landmarkId);
    VOLARY_PLATFORM_MEMBER(1, TrackingStateEnum, state);
    VOLARY_PLATFORM_MEMBER(2, Pose3D, pose);
    VOLARY_PLATFORM_MEMBER(3, std::uint16_t, observerCount);
};

struct VOLARY_PLATFORM_RECORD UnregisterLandmarkRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, landmarkId);
};

struct VOLARY_PLATFORM_RECORD UnregisterLandmarkResponse {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(1, bool, success);
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD LandmarkSnapshotEntry {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, landmarkId);
    VOLARY_PLATFORM_MEMBER(1, TrackableDefinitionMsg, definition);
    VOLARY_PLATFORM_MEMBER(2, TrackingStateEnum, state);
};

struct VOLARY_PLATFORM_RECORD LandmarkSnapshot {
    VOLARY_PLATFORM_MEMBER(0, List<LandmarkSnapshotEntry>, landmarks);
};

struct VOLARY_PLATFORM_OPERATIONS LandmarksOperations {
    VOLARY_PLATFORM_MEMBER(0, RegisterLandmarkRequest, registerLandmarkRequest);
    VOLARY_PLATFORM_MEMBER(1, RegisterLandmarkResponse, registerLandmarkResponse);
    VOLARY_PLATFORM_MEMBER(2, LandmarkObservation, landmarkObservation);
    VOLARY_PLATFORM_MEMBER(3, LandmarkStateUpdate, landmarkStateUpdate);
    VOLARY_PLATFORM_MEMBER(4, UnregisterLandmarkRequest, unregisterLandmarkRequest);
    VOLARY_PLATFORM_MEMBER(5, UnregisterLandmarkResponse, unregisterLandmarkResponse);
    VOLARY_PLATFORM_MEMBER(6, LandmarkSnapshot, landmarkSnapshot);
};

}  // namespace Volary::PlatformWire
