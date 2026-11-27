/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <Networking/Protocol/PlatformTypes.capnp.h>
#include <Spatial/TrackableDefinition.h>

namespace EntropyEngine::Networking {

void serializeTrackableDefinition(const EntropyShared::Spatial::TrackableDefinition& definition,
                                  Protocol::TrackableDefinitionMsg::Builder builder);
EntropyShared::Spatial::TrackableDefinition deserializeTrackableDefinition(Protocol::TrackableDefinitionMsg::Reader reader);
Protocol::FiducialFamily toWireFiducialFamily(EntropyShared::Spatial::FiducialFamily family);
EntropyShared::Spatial::FiducialFamily fromWireFiducialFamily(Protocol::FiducialFamily family);

}  // namespace EntropyEngine::Networking
