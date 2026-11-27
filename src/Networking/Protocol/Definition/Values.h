/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"

namespace Volary::PlatformWire {

struct VOLARY_PLATFORM_RECORD PropertyHash128 {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, high);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, low);
};

enum class VOLARY_PLATFORM_ENUM PropertyType : std::uint16_t {
    int32 = 0,
    int64 = 1,
    float32 = 2,
    float64 = 3,
    vec2 = 4,
    vec3 = 5,
    vec4 = 6,
    quat = 7,
    string = 8,
    bool_ = 9,
    bytes = 10,
    int32Array = 11,
    int64Array = 12,
    float32Array = 13,
    float64Array = 14,
    vec2Array = 15,
    vec3Array = 16,
    vec4Array = 17,
    quatArray = 18,
    assetId = 19,
    assetIdArray = 29,
    mat3 = 20,
    mat4 = 21,
    texture1D = 22,
    texture2D = 23,
    texture3D = 24,
    textureCube = 25,
    texture2DArray = 26,
    textureCubeArray = 27,
    sampler = 28
};

struct VOLARY_PLATFORM_RECORD Vec2 {
    VOLARY_PLATFORM_MEMBER(0, float, x);
    VOLARY_PLATFORM_MEMBER(1, float, y);
};

struct VOLARY_PLATFORM_RECORD Vec3 {
    VOLARY_PLATFORM_MEMBER(0, float, x);
    VOLARY_PLATFORM_MEMBER(1, float, y);
    VOLARY_PLATFORM_MEMBER(2, float, z);
};

struct VOLARY_PLATFORM_RECORD Vec4 {
    VOLARY_PLATFORM_MEMBER(0, float, x);
    VOLARY_PLATFORM_MEMBER(1, float, y);
    VOLARY_PLATFORM_MEMBER(2, float, z);
    VOLARY_PLATFORM_MEMBER(3, float, w);
};

struct VOLARY_PLATFORM_RECORD Quat {
    VOLARY_PLATFORM_MEMBER(0, float, x);
    VOLARY_PLATFORM_MEMBER(1, float, y);
    VOLARY_PLATFORM_MEMBER(2, float, z);
    VOLARY_PLATFORM_MEMBER(3, float, w);
};

struct VOLARY_PLATFORM_RECORD Mat3 {
    VOLARY_PLATFORM_MEMBER(0, Vec3, col0);
    VOLARY_PLATFORM_MEMBER(1, Vec3, col1);
    VOLARY_PLATFORM_MEMBER(2, Vec3, col2);
};

struct VOLARY_PLATFORM_RECORD Mat4 {
    VOLARY_PLATFORM_MEMBER(0, Vec4, col0);
    VOLARY_PLATFORM_MEMBER(1, Vec4, col1);
    VOLARY_PLATFORM_MEMBER(2, Vec4, col2);
    VOLARY_PLATFORM_MEMBER(3, Vec4, col3);
};

struct VOLARY_PLATFORM_RECORD Pose3D {
    VOLARY_PLATFORM_MEMBER(0, Vec3, position);
    VOLARY_PLATFORM_MEMBER(1, Quat, orientation);
};

struct VOLARY_PLATFORM_RECORD KeyValue {
    VOLARY_PLATFORM_MEMBER(0, Text, key);
    VOLARY_PLATFORM_MEMBER(1, Text, value);
};

struct VOLARY_PLATFORM_RECORD PropertyValue {
    VOLARY_PLATFORM_ALTERNATIVE(0, std::int32_t, int32, "int32", "*");
    VOLARY_PLATFORM_ALTERNATIVE(1, std::int64_t, int64, "int64", "*");
    VOLARY_PLATFORM_ALTERNATIVE(2, float, float32, "float32", "*");
    VOLARY_PLATFORM_ALTERNATIVE(3, double, float64, "float64", "*");
    VOLARY_PLATFORM_ALTERNATIVE(4, Vec2, vec2, "vec2", "*");
    VOLARY_PLATFORM_ALTERNATIVE(5, Vec3, vec3, "vec3", "*");
    VOLARY_PLATFORM_ALTERNATIVE(6, Vec4, vec4, "vec4", "*");
    VOLARY_PLATFORM_ALTERNATIVE(7, Quat, quat, "quat", "*");
    VOLARY_PLATFORM_ALTERNATIVE(8, Text, string, "string", "*");
    VOLARY_PLATFORM_ALTERNATIVE(9, bool, bool_, "bool", "*");
    VOLARY_PLATFORM_ALTERNATIVE(10, Data, bytes, "bytes", "*");
    VOLARY_PLATFORM_ALTERNATIVE(11, Data, assetId, "assetId", "*");  // 32-byte SHA-256 asset identifier
    VOLARY_PLATFORM_ALTERNATIVE(12, Mat3, mat3, "mat3", "*");
    VOLARY_PLATFORM_ALTERNATIVE(13, Mat4, mat4, "mat4", "*");
    VOLARY_PLATFORM_ALTERNATIVE(14, List<Data>, assetIdArray, "assetIdArray", "*");  // List of 32-byte AssetIds
};

}  // namespace Volary::PlatformWire
