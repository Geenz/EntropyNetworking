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
    VOLARY_PLATFORM_MEMBER(Data, referenceAssetId);  // 32-byte AssetId
    VOLARY_PLATFORM_MEMBER(float, physicalWidthM);
};

struct VOLARY_PLATFORM_RECORD TrackingHintFiducialMarker {
    VOLARY_PLATFORM_MEMBER(FiducialFamily, family);
    VOLARY_PLATFORM_MEMBER(std::uint32_t, markerId);
    VOLARY_PLATFORM_MEMBER(float, physicalWidthM);
};

struct VOLARY_PLATFORM_RECORD TrackingHintQrCode {
    VOLARY_PLATFORM_MEMBER(Text, content);
    VOLARY_PLATFORM_MEMBER(float, physicalWidthM);
};

struct VOLARY_PLATFORM_RECORD TrackingHintCustom {
    VOLARY_PLATFORM_MEMBER(Text, typeUri);
    VOLARY_PLATFORM_MEMBER(Data, payload);
};

struct VOLARY_PLATFORM_RECORD TrackingHint {
    VOLARY_PLATFORM_MEMBER(std::uint8_t, priority);
    VOLARY_PLATFORM_ALTERNATIVE(TrackingHintImageLandmark, imageLandmark, "imageLandmark", "hint");
    VOLARY_PLATFORM_ALTERNATIVE(TrackingHintFiducialMarker, fiducialMarker, "fiducialMarker", "hint");
    VOLARY_PLATFORM_ALTERNATIVE(TrackingHintQrCode, qrCode, "qrCode", "hint");
    VOLARY_PLATFORM_ALTERNATIVE(TrackingHintCustom, custom, "custom", "hint");
};

struct VOLARY_PLATFORM_RECORD TrackableDefinitionMsg {
    VOLARY_PLATFORM_MEMBER(Text, name);
    VOLARY_PLATFORM_MEMBER(List<TrackingHint>, hints);
    VOLARY_PLATFORM_MEMBER(Pose3D, canvasPose);
};

struct VOLARY_PLATFORM_RECORD RegisterLandmarkRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(TrackableDefinitionMsg, definition);
};

struct VOLARY_PLATFORM_RECORD RegisterLandmarkResponse {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, landmarkId);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD LandmarkObservation {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, landmarkId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, observerSessionId);
    VOLARY_PLATFORM_MEMBER(bool, detected);
    VOLARY_PLATFORM_MEMBER(Pose3D, pose);
    VOLARY_PLATFORM_MEMBER(float, confidence);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, timestamp);
};

enum class VOLARY_PLATFORM_ENUM TrackingStateEnum : std::uint16_t {
    unavailable = 0,
    searching = 1,
    tracking = 2,
    limited = 3
};

struct VOLARY_PLATFORM_RECORD LandmarkStateUpdate {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, landmarkId);
    VOLARY_PLATFORM_MEMBER(TrackingStateEnum, state);
    VOLARY_PLATFORM_MEMBER(Pose3D, pose);
    VOLARY_PLATFORM_MEMBER(std::uint16_t, observerCount);
};

struct VOLARY_PLATFORM_RECORD UnregisterLandmarkRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, landmarkId);
};

struct VOLARY_PLATFORM_RECORD UnregisterLandmarkResponse {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD LandmarkSnapshotEntry {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, landmarkId);
    VOLARY_PLATFORM_MEMBER(TrackableDefinitionMsg, definition);
    VOLARY_PLATFORM_MEMBER(TrackingStateEnum, state);
};

struct VOLARY_PLATFORM_RECORD LandmarkSnapshot {
    VOLARY_PLATFORM_MEMBER(List<LandmarkSnapshotEntry>, landmarks);
};

struct VOLARY_PLATFORM_OPERATIONS LandmarksOperations {
    VOLARY_PLATFORM_MEMBER(RegisterLandmarkRequest, registerLandmarkRequest);
    VOLARY_PLATFORM_MEMBER(RegisterLandmarkResponse, registerLandmarkResponse);
    VOLARY_PLATFORM_MEMBER(LandmarkObservation, landmarkObservation);
    VOLARY_PLATFORM_MEMBER(LandmarkStateUpdate, landmarkStateUpdate);
    VOLARY_PLATFORM_MEMBER(UnregisterLandmarkRequest, unregisterLandmarkRequest);
    VOLARY_PLATFORM_MEMBER(UnregisterLandmarkResponse, unregisterLandmarkResponse);
    VOLARY_PLATFORM_MEMBER(LandmarkSnapshot, landmarkSnapshot);
};

}  // namespace Volary::PlatformWire
