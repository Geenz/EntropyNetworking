/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

/**
 * @file SchemaGenerationExampleTypes.h
 * @brief Marked components for the schema generation example
 *
 * ENTROPY_CLASS() and ENTROPY_FIELD() mark what entropy-reflect records in the generated
 * ExampleTransformReflectedType, ExamplePlayerReflectedType and ExampleLightReflectedType tables.
 */

#pragma once

#include <Networking/Core/NetworkTypes.h>
#include <TypeSystem/Annotations.h>

#include <cstdint>
#include <string>

// ============================================================================
// Example 1: Basic component with EntropyNetworking types
// ============================================================================

/**
 * @brief Transform component using built-in Vec3 and Quat types
 */
struct ENTROPY_CLASS() Transform {
    ENTROPY_FIELD()
    EntropyEngine::Networking::Vec3 position = { 0.0f, 0.0f, 0.0f };
    ENTROPY_FIELD()
    EntropyEngine::Networking::Quat rotation = { 0.0f, 0.0f, 0.0f, 1.0f };
    ENTROPY_FIELD()
    EntropyEngine::Networking::Vec3 scale = { 1.0f, 1.0f, 1.0f };
};

// ============================================================================
// Example 2: Component with various property types
// ============================================================================

/**
 * @brief Player component demonstrating multiple property types
 */
struct ENTROPY_CLASS() Player {
    ENTROPY_FIELD()
    int32_t id = 0;
    ENTROPY_FIELD()
    std::string name = "Player";
    ENTROPY_FIELD()
    float health = 100.0f;
    ENTROPY_FIELD()
    bool isAlive = true;
    ENTROPY_FIELD()
    EntropyEngine::Networking::Vec3 velocity = { 0.0f, 0.0f, 0.0f };
};

// ============================================================================
// Example 3: Component with enum (requires custom mapping)
// ============================================================================

/**
 * @brief Light type enumeration
 */
enum class LightType : uint32_t {
    Point = 0,
    Directional = 1,
    Spot = 2
};

/**
 * @brief Light component with enum field
 */
struct ENTROPY_CLASS() Light {
    ENTROPY_FIELD()
    LightType lightType = LightType::Point;
    ENTROPY_FIELD()
    EntropyEngine::Networking::Vec3 color = { 1.0f, 1.0f, 1.0f };
    ENTROPY_FIELD()
    float intensity = 1.0f;
    ENTROPY_FIELD()
    float range = 10.0f;
};
