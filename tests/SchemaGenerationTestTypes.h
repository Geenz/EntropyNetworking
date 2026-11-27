/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

/**
 * @file SchemaGenerationTestTypes.h
 * @brief Marked components that SchemaGenerationTests builds schemas from
 *
 * entropy-reflect generates a ReflectedType table for each (SchemaTestTransform, SchemaTestComponent, SchemaTestBitFields).
 */

#pragma once

#include <TypeSystem/Annotations.h>

#include <cstdint>
#include <string>

#include "../src/Networking/Core/NetworkTypes.h"

/**
 * @brief Test component using generated reflection
 */
struct ENTROPY_CLASS() TestTransform {
    ENTROPY_FIELD()
    EntropyEngine::Networking::Vec3 position = { 0.0f, 0.0f, 0.0f };
    ENTROPY_FIELD()
    EntropyEngine::Networking::Quat rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
    ENTROPY_FIELD()
    EntropyEngine::Networking::Vec3 scale = { 1.0f, 1.0f, 1.0f };
};

/**
 * @brief Test component with various property types
 */
struct ENTROPY_CLASS() TestComponent {
    ENTROPY_FIELD()
    int32_t id = 0;
    ENTROPY_FIELD()
    float value = 0.0f;
    ENTROPY_FIELD()
    bool enabled = true;
    ENTROPY_FIELD()
    std::string name = "";
    ENTROPY_FIELD()
    EntropyEngine::Networking::Vec2 position2d = { 0.0f, 0.0f };
};

/**
 * @brief Test component with a bit-field, which schema generation rejects
 */
struct ENTROPY_CLASS() TestBitFields {
    ENTROPY_FIELD()
    uint32_t flags : 3 = 0;
    ENTROPY_FIELD()
    int32_t count = 0;
};
