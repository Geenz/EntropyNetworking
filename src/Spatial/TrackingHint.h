/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

/**
 * @file TrackingHint.h
 * @brief Tracking hint type enumerations for spatial anchoring
 */

#pragma once

#include <cstdint>

namespace EntropyShared::Spatial {

enum class TrackingHintType : uint8_t {
    ImageLandmark,
    FiducialMarker,
    QRCode,
    Custom
};

enum class FiducialFamily : uint8_t {
    AprilTag36h11,
    ArUco6x6_250,
    ArUco4x4_50
};

}  // namespace EntropyShared::Spatial
