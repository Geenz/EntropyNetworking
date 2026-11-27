/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

/**
 * @file SchemaGeneration.h
 * @brief Auto-generation of ComponentSchema from generated reflection tables
 *
 * Provides utilities to automatically generate ComponentSchema definitions from the
 * ReflectedType tables that entropy-reflect's cpp-reflect set generates for types marked
 * with ENTROPY_CLASS() and ENTROPY_FIELD().
 * Eliminates manual PropertyDefinition boilerplate.
 */

#pragma once

#include <format>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <optional>
#include <string_view>
#include <type_traits>

#include "ComponentSchema.h"
#include "ErrorCodes.h"
#include "NetworkTypes.h"
#include "PropertyTypes.h"

namespace EntropyEngine
{
namespace Networking
{

/**
 * @brief Compile-time mapping from C++ types to PropertyType enum
 *
 * Template specialization pattern for type-safe PropertyType mapping.
 * Primary template intentionally fails for unmapped types with static_assert.
 *
 * Applications can extend this by providing specializations for their own types:
 * @code
 * template<> struct TypeToPropertyType<MyCustomType> {
 *     static constexpr PropertyType value = PropertyType::Int32;
 * };
 * @endcode
 */
template <typename T>
struct TypeToPropertyType
{
    static_assert(!std::is_same_v<std::type_identity_t<T>, T>, "Type not mapped to PropertyType - add specialization");
};

// Fundamental types
template <>
struct TypeToPropertyType<int32_t>
{
    static constexpr PropertyType value = PropertyType::Int32;
};

template <>
struct TypeToPropertyType<int64_t>
{
    static constexpr PropertyType value = PropertyType::Int64;
};

template <>
struct TypeToPropertyType<uint64_t>
{
    static constexpr PropertyType value = PropertyType::Int64;  // Map unsigned to signed for network
};

template <>
struct TypeToPropertyType<float>
{
    static constexpr PropertyType value = PropertyType::Float32;
};

template <>
struct TypeToPropertyType<double>
{
    static constexpr PropertyType value = PropertyType::Float64;
};

template <>
struct TypeToPropertyType<bool>
{
    static constexpr PropertyType value = PropertyType::Bool;
};

template <>
struct TypeToPropertyType<std::string>
{
    static constexpr PropertyType value = PropertyType::String;
};

// EntropyNetworking vector types (from NetworkTypes.h)
template <>
struct TypeToPropertyType<Vec2>
{
    static constexpr PropertyType value = PropertyType::Vec2;
};

template <>
struct TypeToPropertyType<Vec3>
{
    static constexpr PropertyType value = PropertyType::Vec3;
};

template <>
struct TypeToPropertyType<Vec4>
{
    static constexpr PropertyType value = PropertyType::Vec4;
};

template <>
struct TypeToPropertyType<Quat>
{
    static constexpr PropertyType value = PropertyType::Quat;
};

// Note: Vec2/Vec3/Vec4/Quat are type aliases of glm::vec2/vec3/vec4/quat (see NetworkTypes.h)
// so the above specializations already cover GLM types.

// Array types
template <>
struct TypeToPropertyType<std::vector<uint8_t>>
{
    static constexpr PropertyType value = PropertyType::Bytes;
};

template <>
struct TypeToPropertyType<std::vector<int32_t>>
{
    static constexpr PropertyType value = PropertyType::Int32Array;
};

template <>
struct TypeToPropertyType<std::vector<int64_t>>
{
    static constexpr PropertyType value = PropertyType::Int64Array;
};

template <>
struct TypeToPropertyType<std::vector<uint64_t>>
{
    static constexpr PropertyType value = PropertyType::Int64Array;
};

template <>
struct TypeToPropertyType<std::vector<float>>
{
    static constexpr PropertyType value = PropertyType::Float32Array;
};

template <>
struct TypeToPropertyType<std::vector<Vec3>>
{
    static constexpr PropertyType value = PropertyType::Vec3Array;
};

// Generic enum support (all enums map to Int32)
template <typename T>
    requires std::is_enum_v<T>
struct TypeToPropertyType<T>
{
    static constexpr PropertyType value = PropertyType::Int32;
};

/**
 * @brief Runtime mapping from a reflected field's type spelling to PropertyType
 *
 * The spelling is ReflectedField::type, the field type as written in the marked header: an alias
 * keeps its qualified name ("EntropyEngine::Networking::Vec3") and a record is spelled with a
 * leading "::" ("::std::vector<float>"). Enums are not mapped, so a component with an enum
 * field fails generation.
 *
 * Applications that build a schema from a table themselves can wrap this to add their own spellings:
 * @code
 * inline std::optional<PropertyType> mapReflectedTypeToPropertyType(std::string_view type) {
 *     // Check application types first
 *     if (type == "MyApp::MyCustomType") {
 *         return PropertyType::Int32;
 *     }
 *
 *     // Fall back to EntropyNetworking defaults
 *     return ::EntropyEngine::Networking::mapReflectedTypeToPropertyType(type);
 * }
 * @endcode
 *
 * @param type Field type spelling from ReflectedField::type
 * @return PropertyType if mapped, nullopt otherwise
 */
inline std::optional<PropertyType> mapReflectedTypeToPropertyType(std::string_view type) {
    if (type == "int32_t" || type == "int") {
        return PropertyType::Int32;
    }

    if (type == "int64_t" || type == "uint64_t") {
        return PropertyType::Int64;
    }

    if (type == "float") {
        return PropertyType::Float32;
    }

    if (type == "double") {
        return PropertyType::Float64;
    }

    if (type == "bool") {
        return PropertyType::Bool;
    }

    if (type == "std::string") {
        return PropertyType::String;
    }

    // Vec2/Vec3/Vec4/Quat are aliases for glm types
    if (type == "EntropyEngine::Networking::Vec2" || type == "glm::vec2") {
        return PropertyType::Vec2;
    }

    if (type == "EntropyEngine::Networking::Vec3" || type == "glm::vec3") {
        return PropertyType::Vec3;
    }

    if (type == "EntropyEngine::Networking::Vec4" || type == "glm::vec4") {
        return PropertyType::Vec4;
    }

    if (type == "EntropyEngine::Networking::Quat" || type == "glm::quat") {
        return PropertyType::Quat;
    }

    // Array types
    if (type == "::std::vector<uint8_t>") {
        return PropertyType::Bytes;
    }

    if (type == "::std::vector<int32_t>" || type == "::std::vector<int>") {
        return PropertyType::Int32Array;
    }

    if (type == "::std::vector<int64_t>" || type == "::std::vector<uint64_t>") {
        return PropertyType::Int64Array;
    }

    if (type == "::std::vector<float>") {
        return PropertyType::Float32Array;
    }

    if (type == "::std::vector<EntropyEngine::Networking::Vec3>" || type == "::std::vector<glm::vec3>") {
        return PropertyType::Vec3Array;
    }

    return std::nullopt;
}

/**
 * @brief Auto-generate ComponentSchema from a generated reflection table
 *
 * Eliminates manual PropertyDefinition boilerplate by reading the name, size and fields
 * that entropy-reflect's cpp-reflect set recorded for a marked type. Offsets and sizes
 * are the table's, so the schema matches this compiler's layout.
 *
 * Requirements:
 * - Component must be marked with ENTROPY_CLASS()
 * - All reflected fields must be marked with ENTROPY_FIELD()
 * - Reflected fields must not be bit-fields, which have no byte offset
 * - Field type spellings must be mapped by mapReflectedTypeToPropertyType()
 *
 * Example:
 * @code
 * struct ENTROPY_CLASS() Transform {
 *     ENTROPY_FIELD()
 *     Vec3 position = {0.0f, 0.0f, 0.0f};
 *     ENTROPY_FIELD()
 *     Quat rotation = {0.0f, 0.0f, 0.0f, 1.0f};
 *     ENTROPY_FIELD()
 *     Vec3 scale = {1.0f, 1.0f, 1.0f};
 * };
 *
 * auto result = generateComponentSchema(MyAppTransformReflectedType, "MyApp", 1, true);
 * if (result.success()) {
 *     ComponentSchema schema = result.value;
 *     // Register with ComponentSchemaRegistry...
 * }
 * @endcode
 *
 * @tparam ReflectedRecord Generated table type with name, size, fields and fieldCount (ReflectedType)
 * @param type Generated table of the component
 * @param appId Application identifier (e.g., "CanvasEngine")
 * @param schemaVersion Schema version number (increment on breaking changes)
 * @param isPublic Whether to publish for discovery (default: true)
 * @return Result with ComponentSchema on success, error on failure
 */
template <typename ReflectedRecord>
Result<ComponentSchema> generateComponentSchema(const ReflectedRecord& type, const std::string& appId,
                                                uint32_t schemaVersion, bool isPublic = true) {
    std::vector<PropertyDefinition> properties;
    properties.reserve(type.fieldCount);

    for (size_t fieldIndex = 0; fieldIndex < type.fieldCount; ++fieldIndex) {
        const auto& field = type.fields[fieldIndex];

        if (field.bitWidth != 0) {
            return Result<ComponentSchema>::err(
                NetworkError::InvalidParameter,
                std::format("Field '{}' is a bit-field, which has no byte offset", field.name));
        }

        std::optional<PropertyType> propType = mapReflectedTypeToPropertyType(field.type);

        if (!propType.has_value()) {
            return Result<ComponentSchema>::err(
                NetworkError::InvalidParameter,
                std::format("Field '{}' has unmapped type '{}'", field.name, field.type));
        }

        PropertyDefinition def{.name = std::string(field.name),
                               .type = propType.value(),
                               .offset = field.offset,
                               .size = field.size,
                               .required = true,
                               .defaultValue = std::nullopt};

        properties.push_back(std::move(def));
    }

    return ComponentSchema::create(appId, std::string(type.name), schemaVersion, properties, type.size, isPublic);
}

}  // namespace Networking
}  // namespace EntropyEngine
