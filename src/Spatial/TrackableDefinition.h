/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

/**
 * @file TrackableDefinition.h
 * @brief Definition of a trackable landmark for spatial anchoring
 */

#pragma once

#include <Networking/Core/AssetId.h>
#include <Spatial/TrackingHint.h>

#include <cstdint>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <string>
#include <vector>

namespace EntropyShared::Spatial {

struct TrackableDefinition {
    std::string name;
    TrackingHintType hintType = TrackingHintType::ImageLandmark;

    /// Content-addressed AssetId for reference image
    EntropyEngine::Networking::AssetId referenceAssetId{};
    float physicalWidthMeters = 0.1f;

    /// Pose within canvas coordinate space
    glm::vec3 canvasPosition{0.0f};
    glm::quat canvasOrientation{1.0f, 0.0f, 0.0f, 0.0f};

    /// Fiducial-specific fields
    FiducialFamily fiducialFamily = FiducialFamily::AprilTag36h11;
    uint32_t fiducialMarkerId = 0;

    /// QR-specific
    std::string qrContent;

    /// Custom hint
    std::string customTypeUri;
    std::vector<uint8_t> customPayload;
};

}  // namespace EntropyShared::Spatial
