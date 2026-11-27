/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "TrackableDefinitionSerializer.h"

namespace EntropyEngine::Networking {

using EntropyShared::Spatial::FiducialFamily;
using EntropyShared::Spatial::TrackableDefinition;
using EntropyShared::Spatial::TrackingHintType;

void serializeTrackableDefinition(const TrackableDefinition& definition,
                                  Protocol::TrackableDefinitionMsg::Builder builder) {
    builder.setName(definition.name);

    // Canvas pose
    auto pose = builder.initCanvasPose();
    auto position = pose.initPosition();
    position.setX(definition.canvasPosition.x);
    position.setY(definition.canvasPosition.y);
    position.setZ(definition.canvasPosition.z);
    auto orientation = pose.initOrientation();
    orientation.setX(definition.canvasOrientation.x);
    orientation.setY(definition.canvasOrientation.y);
    orientation.setZ(definition.canvasOrientation.z);
    orientation.setW(definition.canvasOrientation.w);

    // Build hints list (single hint based on hintType)
    auto hints = builder.initHints(1);
    auto hint = hints[0];
    hint.setPriority(0);

    switch (definition.hintType) {
        case TrackingHintType::ImageLandmark: {
            auto image = hint.getHint().initImageLandmark();
            image.setReferenceAssetId(kj::arrayPtr(definition.referenceAssetId.hash.data(), definition.referenceAssetId.hash.size()));
            image.setPhysicalWidthM(definition.physicalWidthMeters);
            break;
        }
        case TrackingHintType::FiducialMarker: {
            auto fiducial = hint.getHint().initFiducialMarker();
            fiducial.setFamily(toWireFiducialFamily(definition.fiducialFamily));
            fiducial.setMarkerId(definition.fiducialMarkerId);
            fiducial.setPhysicalWidthM(definition.physicalWidthMeters);
            break;
        }
        case TrackingHintType::QRCode: {
            auto qr = hint.getHint().initQrCode();
            qr.setContent(definition.qrContent);
            qr.setPhysicalWidthM(definition.physicalWidthMeters);
            break;
        }
        case TrackingHintType::Custom: {
            auto custom = hint.getHint().initCustom();
            custom.setTypeUri(definition.customTypeUri);
            custom.setPayload(kj::arrayPtr(definition.customPayload.data(), definition.customPayload.size()));
            break;
        }
    }
}

TrackableDefinition deserializeTrackableDefinition(Protocol::TrackableDefinitionMsg::Reader reader) {
    TrackableDefinition definition;
    definition.name = reader.getName();

    if (reader.hasCanvasPose()) {
        auto pose = reader.getCanvasPose();
        auto position = pose.getPosition();
        definition.canvasPosition = glm::vec3(position.getX(), position.getY(), position.getZ());
        auto orientation = pose.getOrientation();
        definition.canvasOrientation = glm::quat(orientation.getW(), orientation.getX(), orientation.getY(), orientation.getZ());
    }

    if (reader.hasHints() && reader.getHints().size() > 0) {
        auto hint = reader.getHints()[0];
        auto hintData = hint.getHint();

        switch (hintData.which()) {
            case Protocol::TrackingHint::Hint::IMAGE_LANDMARK: {
                definition.hintType = TrackingHintType::ImageLandmark;
                auto image = hintData.getImageLandmark();
                auto assetData = image.getReferenceAssetId();
                if (assetData.size() == 32) {
                    definition.referenceAssetId = EntropyEngine::Networking::AssetId::fromBytes(assetData.begin());
                }
                definition.physicalWidthMeters = image.getPhysicalWidthM();
                break;
            }
            case Protocol::TrackingHint::Hint::FIDUCIAL_MARKER: {
                definition.hintType = TrackingHintType::FiducialMarker;
                auto fiducial = hintData.getFiducialMarker();
                definition.fiducialFamily = fromWireFiducialFamily(fiducial.getFamily());
                definition.fiducialMarkerId = fiducial.getMarkerId();
                definition.physicalWidthMeters = fiducial.getPhysicalWidthM();
                break;
            }
            case Protocol::TrackingHint::Hint::QR_CODE: {
                definition.hintType = TrackingHintType::QRCode;
                auto qr = hintData.getQrCode();
                definition.qrContent = qr.getContent();
                definition.physicalWidthMeters = qr.getPhysicalWidthM();
                break;
            }
            case Protocol::TrackingHint::Hint::CUSTOM: {
                definition.hintType = TrackingHintType::Custom;
                auto custom = hintData.getCustom();
                definition.customTypeUri = custom.getTypeUri();
                auto payload = custom.getPayload();
                definition.customPayload.assign(payload.begin(), payload.end());
                break;
            }
        }
    }

    return definition;
}

Protocol::FiducialFamily toWireFiducialFamily(FiducialFamily family) {
    switch (family) {
        case FiducialFamily::AprilTag36h11:
            return Protocol::FiducialFamily::APRIL_TAG36H11;
        case FiducialFamily::ArUco6x6_250:
            return Protocol::FiducialFamily::ARUCO6X6250;
        case FiducialFamily::ArUco4x4_50:
            return Protocol::FiducialFamily::ARUCO4X450;
    }

    return Protocol::FiducialFamily::APRIL_TAG36H11;
}

FiducialFamily fromWireFiducialFamily(Protocol::FiducialFamily family) {
    switch (family) {
        case Protocol::FiducialFamily::APRIL_TAG36H11:
            return FiducialFamily::AprilTag36h11;
        case Protocol::FiducialFamily::ARUCO6X6250:
            return FiducialFamily::ArUco6x6_250;
        case Protocol::FiducialFamily::ARUCO4X450:
            return FiducialFamily::ArUco4x4_50;
    }

    return FiducialFamily::AprilTag36h11;
}

}  // namespace EntropyEngine::Networking
