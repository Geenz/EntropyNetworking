/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Scene.h"
#include "Connection.h"
#include "Rendering.h"
#include "Assets.h"
#include "Permissions.h"
#include "Landmarks.h"
#include "Administration.h"
#include "Contract.h"

namespace Volary::PlatformWire {

struct Operations {
    SceneOperations scene;
    ConnectionOperations connection;
    RenderingOperations rendering;
    AssetsOperations assets;
    PermissionsOperations permissions;
    LandmarksOperations landmarks;
    AdministrationOperations administration;
    ContractOperations contract;
};

}  // namespace Volary::PlatformWire
