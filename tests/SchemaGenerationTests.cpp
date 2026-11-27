/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#include <Logging/Logger.h>
#include <gtest/gtest.h>

#include "../src/Networking/Core/SchemaGeneration.h"
#include "SchemaGenerationTestTypes.h"
#include "generated/schema_generation_tests.reflect.h"

using namespace EntropyEngine::Networking;

/**
 * NOTE: Enum testing is demonstrated in examples/schema_generation.cpp
 *
 * Testing custom enum mappings requires proper namespace scoping and runtime
 * function overrides, which is better demonstrated in application code.
 * The example shows the complete pattern for extending type mappings.
 */

TEST(SchemaGenerationTests, GenerateSchema_BasicTransform) {
    ENTROPY_LOG_INFO("Testing basic Transform schema generation");

    auto result = generateComponentSchema(SchemaTestTransformReflectedType, "TestApp", 1, true);

    if (!result.success()) {
        ENTROPY_LOG_ERROR("Failed to generate TestTransform schema: " + result.errorMessage);
    }
    ASSERT_TRUE(result.success()) << result.errorMessage;

    const auto& schema = result.value;
    EXPECT_EQ(schema.appId, "TestApp");
    EXPECT_EQ(schema.componentName, "TestTransform");
    EXPECT_EQ(schema.schemaVersion, 1);
    EXPECT_EQ(schema.totalSize, sizeof(TestTransform));
    EXPECT_TRUE(schema.isPublic);
    EXPECT_EQ(schema.properties.size(), 3);

    // Verify property order matches ENTROPY_FIELD order
    EXPECT_EQ(schema.properties[0].name, "position");
    EXPECT_EQ(schema.properties[0].type, PropertyType::Vec3);

    EXPECT_EQ(schema.properties[1].name, "rotation");
    EXPECT_EQ(schema.properties[1].type, PropertyType::Quat);

    EXPECT_EQ(schema.properties[2].name, "scale");
    EXPECT_EQ(schema.properties[2].type, PropertyType::Vec3);

    ENTROPY_LOG_INFO("✓ Basic Transform schema generation passed");
}

TEST(SchemaGenerationTests, GenerateSchema_VariousTypes) {
    auto result = generateComponentSchema(SchemaTestComponentReflectedType, "TestApp", 1, false);

    ASSERT_TRUE(result.success()) << result.errorMessage;

    const auto& schema = result.value;
    EXPECT_EQ(schema.properties.size(), 5);
    EXPECT_FALSE(schema.isPublic);

    // Verify all property types
    EXPECT_EQ(schema.properties[0].type, PropertyType::Int32);    // id
    EXPECT_EQ(schema.properties[1].type, PropertyType::Float32);  // value
    EXPECT_EQ(schema.properties[2].type, PropertyType::Bool);     // enabled
    EXPECT_EQ(schema.properties[3].type, PropertyType::String);   // name
    EXPECT_EQ(schema.properties[4].type, PropertyType::Vec2);     // position2d
}

TEST(SchemaGenerationTests, GenerateSchema_Offsets) {
    auto result = generateComponentSchema(SchemaTestTransformReflectedType, "TestApp", 1, true);

    ASSERT_TRUE(result.success());

    const auto& schema = result.value;

    // Verify offsets are correctly extracted from reflection
    for (const auto& prop : schema.properties) {
        // Offsets should be valid (0 or positive)
        EXPECT_GE(prop.offset, 0u);  // Should be valid offset
        EXPECT_GT(prop.size, 0u);    // Should have non-zero size
    }
}

TEST(SchemaGenerationTests, GenerateSchema_Sizes) {
    auto result = generateComponentSchema(SchemaTestTransformReflectedType, "TestApp", 1, true);

    ASSERT_TRUE(result.success());

    const auto& schema = result.value;

    // Verify sizes match expected types
    for (const auto& prop : schema.properties) {
        if (prop.type == PropertyType::Vec3) {
            EXPECT_EQ(prop.size, sizeof(Vec3));
        } else if (prop.type == PropertyType::Quat) {
            EXPECT_EQ(prop.size, sizeof(Quat));
        }
    }
}

TEST(SchemaGenerationTests, GenerateSchema_DeterministicHash) {
    auto result1 = generateComponentSchema(SchemaTestTransformReflectedType, "TestApp", 1, true);
    auto result2 = generateComponentSchema(SchemaTestTransformReflectedType, "TestApp", 1, true);

    ASSERT_TRUE(result1.success());
    ASSERT_TRUE(result2.success());

    // Same input should produce same hashes
    EXPECT_EQ(result1.value.typeHash, result2.value.typeHash);
    EXPECT_EQ(result1.value.structuralHash, result2.value.structuralHash);
}

TEST(SchemaGenerationTests, GenerateSchema_DifferentVersionsDifferentHash) {
    auto result1 = generateComponentSchema(SchemaTestTransformReflectedType, "TestApp", 1, true);
    auto result2 = generateComponentSchema(SchemaTestTransformReflectedType, "TestApp", 2, true);

    ASSERT_TRUE(result1.success());
    ASSERT_TRUE(result2.success());

    // Different versions should produce different type hashes
    EXPECT_NE(result1.value.typeHash, result2.value.typeHash);

    // But same structural hash (same fields)
    EXPECT_EQ(result1.value.structuralHash, result2.value.structuralHash);
}

TEST(SchemaGenerationTests, TypeMapping_FundamentalTypes) {
    // Verify fundamental types are mapped correctly
    EXPECT_EQ(TypeToPropertyType<int32_t>::value, PropertyType::Int32);
    EXPECT_EQ(TypeToPropertyType<int64_t>::value, PropertyType::Int64);
    EXPECT_EQ(TypeToPropertyType<float>::value, PropertyType::Float32);
    EXPECT_EQ(TypeToPropertyType<double>::value, PropertyType::Float64);
    EXPECT_EQ(TypeToPropertyType<bool>::value, PropertyType::Bool);
    EXPECT_EQ(TypeToPropertyType<std::string>::value, PropertyType::String);
}

TEST(SchemaGenerationTests, TypeMapping_VectorTypes) {
    // Verify vector types are mapped correctly
    EXPECT_EQ(TypeToPropertyType<Vec2>::value, PropertyType::Vec2);
    EXPECT_EQ(TypeToPropertyType<Vec3>::value, PropertyType::Vec3);
    EXPECT_EQ(TypeToPropertyType<Vec4>::value, PropertyType::Vec4);
    EXPECT_EQ(TypeToPropertyType<Quat>::value, PropertyType::Quat);
}

TEST(SchemaGenerationTests, TypeMapping_ArrayTypes) {
    // Verify array types are mapped correctly
    EXPECT_EQ(TypeToPropertyType<std::vector<uint8_t>>::value, PropertyType::Bytes);
    EXPECT_EQ(TypeToPropertyType<std::vector<int32_t>>::value, PropertyType::Int32Array);
    EXPECT_EQ(TypeToPropertyType<std::vector<float>>::value, PropertyType::Float32Array);
    EXPECT_EQ(TypeToPropertyType<std::vector<Vec3>>::value, PropertyType::Vec3Array);
}

TEST(SchemaGenerationTests, RuntimeMapping_FundamentalTypes) {
    // Verify runtime type spelling mapping works
    EXPECT_EQ(mapReflectedTypeToPropertyType("int32_t"), PropertyType::Int32);
    EXPECT_EQ(mapReflectedTypeToPropertyType("float"), PropertyType::Float32);
    EXPECT_EQ(mapReflectedTypeToPropertyType("bool"), PropertyType::Bool);
    EXPECT_EQ(mapReflectedTypeToPropertyType("std::string"), PropertyType::String);
}

TEST(SchemaGenerationTests, RuntimeMapping_VectorTypes) {
    // Verify runtime type spelling mapping for vectors
    EXPECT_EQ(mapReflectedTypeToPropertyType("EntropyEngine::Networking::Vec3"), PropertyType::Vec3);
    EXPECT_EQ(mapReflectedTypeToPropertyType("EntropyEngine::Networking::Quat"), PropertyType::Quat);
}

TEST(SchemaGenerationTests, RuntimeMapping_UnknownType) {
    // A spelling no mapping covers
    auto result = mapReflectedTypeToPropertyType("UnmappedType");

    EXPECT_FALSE(result.has_value());
}

TEST(SchemaGenerationTests, FieldSizeMapping) {
    // Verify the table's field sizes are correct
    ASSERT_EQ(SchemaTestTransformReflectedType.fieldCount, 3u);
    ASSERT_EQ(SchemaTestComponentReflectedType.fieldCount, 5u);

    EXPECT_EQ(SchemaTestComponentReflectedType.fields[0].size, sizeof(int32_t));
    EXPECT_EQ(SchemaTestComponentReflectedType.fields[1].size, sizeof(float));
    EXPECT_EQ(SchemaTestTransformReflectedType.fields[0].size, sizeof(Vec3));
    EXPECT_EQ(SchemaTestTransformReflectedType.fields[1].size, sizeof(Quat));
    EXPECT_EQ(SchemaTestComponentReflectedType.fields[3].size, sizeof(std::string));
}

TEST(SchemaGenerationTests, GenerateSchema_BitFieldRejected) {
    auto result = generateComponentSchema(SchemaTestBitFieldsReflectedType, "TestApp", 1, true);

    EXPECT_FALSE(result.success());
    EXPECT_NE(result.errorMessage.find("bit-field"), std::string::npos);
}
