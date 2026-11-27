/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"
#include "Values.h"

namespace Volary::PlatformWire {

struct SamplerOverride;
struct MaterialXTexture;

struct VOLARY_PLATFORM_RECORD MaterialProperty {
    VOLARY_PLATFORM_MEMBER(0, Text, name);
    VOLARY_PLATFORM_MEMBER(1, PropertyValue, value);
};

struct VOLARY_PLATFORM_RECORD BlendState {
    VOLARY_PLATFORM_DEFAULT(0, bool, enabled, false);
    VOLARY_PLATFORM_DEFAULT(1, std::uint32_t, srcColor, 1);  // One
    VOLARY_PLATFORM_DEFAULT(2, std::uint32_t, dstColor, 0);  // Zero
    VOLARY_PLATFORM_DEFAULT(3, std::uint32_t, srcAlpha, 1);  // One
    VOLARY_PLATFORM_DEFAULT(4, std::uint32_t, dstAlpha, 0);  // Zero
    VOLARY_PLATFORM_DEFAULT(5, std::uint32_t, colorOp, 0);  // Add
    VOLARY_PLATFORM_DEFAULT(6, std::uint32_t, alphaOp, 0);  // Add
};

struct VOLARY_PLATFORM_RECORD MaterialAssetData {
    VOLARY_PLATFORM_MEMBER(0, Text, name);
    VOLARY_PLATFORM_MEMBER(1, Data, shaderAssetId);  // 32-byte shader AssetId
    VOLARY_PLATFORM_MEMBER(2, List<MaterialProperty>, properties);
    VOLARY_PLATFORM_MEMBER(3, List<Text>, enabledKeywords);  // Enabled shader keywords
    VOLARY_PLATFORM_DEFAULT(4, std::int32_t, renderQueue, 2000);  // Default: Geometry queue
    VOLARY_PLATFORM_DEFAULT(5, bool, castsShadows, true);
    VOLARY_PLATFORM_DEFAULT(6, bool, receivesShadows, true);
    VOLARY_PLATFORM_DEFAULT(7, bool, depthWrite, true);
    VOLARY_PLATFORM_MEMBER(8, std::uint64_t, creatorSessionId);  // Session that created this material
    VOLARY_PLATFORM_MEMBER(9, std::uint64_t, version);  // Monotonic version for change tracking
    VOLARY_PLATFORM_MEMBER(10, std::uint64_t, modifiedAt);  // Timestamp of last modification (microseconds)
    VOLARY_PLATFORM_MEMBER(11, Text, appId);  // Creating application identifier
    VOLARY_PLATFORM_MEMBER(12, List<SamplerOverride>, samplerOverrides);  // Custom sampler overrides per slot
    VOLARY_PLATFORM_DEFAULT(13, bool, useOIT, false);  // Opt-in: request order-independent transparency (k-buffer) when supported
    VOLARY_PLATFORM_MEMBER(14, BlendState, blendState);  // Blend factors + ops driving the pipeline blend state
    VOLARY_PLATFORM_MEMBER(15, Text, depthCompare);  // Depth compare token (never..always); empty = shader default
    VOLARY_PLATFORM_MEMBER(16, Data, materialXDocumentId);  // 32-byte MaterialX document AssetId; empty = not MaterialX
    VOLARY_PLATFORM_MEMBER(17, Text, materialXElement);  // Material element in the document; empty = first renderable
    VOLARY_PLATFORM_MEMBER(18, Text, materialXAlphaMode);  // Authored alpha mode: "", "opaque", "mask", "blend"
    VOLARY_PLATFORM_DEFAULT(19, float, materialXAlphaCutoff, 0.5);
    VOLARY_PLATFORM_DEFAULT(20, float, materialXPreviewOpacityThreshold, 0.0);
    VOLARY_PLATFORM_MEMBER(21, List<MaterialXTexture>, materialXTextures);
    VOLARY_PLATFORM_DEFAULT(22, bool, renderQueueAuthored, false);  // Authored on the material; overrides the shader default
    VOLARY_PLATFORM_DEFAULT(23, bool, depthWriteAuthored, false);
    VOLARY_PLATFORM_DEFAULT(24, bool, blendStateAuthored, false);
    VOLARY_PLATFORM_DEFAULT(25, bool, useOITAuthored, false);
    VOLARY_PLATFORM_DEFAULT(26, std::uint32_t, cullMode, 0);  // Material cull mode: 0=Surface, 1=Back, 2=Front
};

struct VOLARY_PLATFORM_RECORD MaterialXTexture {
    VOLARY_PLATFORM_MEMBER(0, Text, file);
    VOLARY_PLATFORM_MEMBER(1, Data, textureAssetId);  // 32-byte texture AssetId
};

struct VOLARY_PLATFORM_RECORD SamplerOverride {
    VOLARY_PLATFORM_MEMBER(0, Text, slotName);  // Shader SamplerState name
    VOLARY_PLATFORM_MEMBER(1, Data, samplerAssetId);  // 32-byte sampler AssetId
};

struct VOLARY_PLATFORM_RECORD CreateMaterialRequest {
    VOLARY_PLATFORM_MEMBER(0, MaterialAssetData, material);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD CreateMaterialResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Data, materialId);  // 32-byte assigned AssetId
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD UpdateMaterialPropertyRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(1, Text, propertyName);
    VOLARY_PLATFORM_MEMBER(2, PropertyValue, value);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD UpdateMaterialPropertyResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, newVersion);  // Updated version number
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD UpdateMaterialPropertiesBatchRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(1, List<MaterialProperty>, properties);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD UpdateMaterialPropertiesBatchResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, newVersion);  // Updated version number
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MaterialPropertyUpdate {
    VOLARY_PLATFORM_MEMBER(0, Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(1, Text, propertyName);
    VOLARY_PLATFORM_MEMBER(2, PropertyValue, value);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, version);  // New version number
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, originSessionId);  // Session that made the change (for echo filtering)
};

struct VOLARY_PLATFORM_RECORD MaterialSubscribeRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD MaterialSubscribeResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, MaterialAssetData, material);  // Current material state (if success)
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MaterialUnsubscribeRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD MaterialUnsubscribeResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD GetMaterialRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD GetMaterialResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, found);
    VOLARY_PLATFORM_MEMBER(1, MaterialAssetData, material);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MaterialResolved {
    VOLARY_PLATFORM_MEMBER(0, Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(1, MaterialAssetData, material);
};

struct VOLARY_PLATFORM_RECORD ShaderParameterDef {
    VOLARY_PLATFORM_MEMBER(0, Text, name);
    VOLARY_PLATFORM_MEMBER(1, Text, displayName);
    VOLARY_PLATFORM_MEMBER(2, PropertyType, type);  // Native PropertyType enum
    VOLARY_PLATFORM_MEMBER(3, PropertyValue, defaultValue);  // Native typed default
    VOLARY_PLATFORM_MEMBER(4, List<KeyValue>, attributes);  // UI attributes like "[Range(0,1)]"
};

struct VOLARY_PLATFORM_RECORD ShaderMetadataData {
    VOLARY_PLATFORM_MEMBER(0, Text, name);
    VOLARY_PLATFORM_MEMBER(1, Text, description);
    VOLARY_PLATFORM_MEMBER(2, List<Text>, keywords);  // Declared keywords
    VOLARY_PLATFORM_MEMBER(3, List<ShaderParameterDef>, parameters);
    VOLARY_PLATFORM_DEFAULT(4, std::int32_t, renderQueue, 2000);  // Default render queue (int, not string)
    VOLARY_PLATFORM_DEFAULT(5, bool, castsShadows, true);
    VOLARY_PLATFORM_DEFAULT(6, bool, transparent, false);
    VOLARY_PLATFORM_MEMBER(7, Text, author);
};

struct VOLARY_PLATFORM_RECORD TextureMetadata {
    VOLARY_PLATFORM_MEMBER(0, std::uint32_t, width);
    VOLARY_PLATFORM_MEMBER(1, std::uint32_t, height);
    VOLARY_PLATFORM_DEFAULT(2, std::uint32_t, depth, 1);
    VOLARY_PLATFORM_DEFAULT(3, std::uint32_t, mipLevels, 1);
    VOLARY_PLATFORM_DEFAULT(4, std::uint32_t, arrayLayers, 1);
    VOLARY_PLATFORM_MEMBER(5, std::uint8_t, textureType);  // TextureType enum
    VOLARY_PLATFORM_MEMBER(6, std::uint8_t, format);  // TextureFormat enum
    VOLARY_PLATFORM_MEMBER(7, std::uint8_t, colorSpace);  // ColorSpace enum
    VOLARY_PLATFORM_DEFAULT(8, bool, generateMips, false);
    VOLARY_PLATFORM_MEMBER(9, Text, sourceFile);
};

struct VOLARY_PLATFORM_RECORD AssetMetadata {
    VOLARY_PLATFORM_ALTERNATIVE(0, Void, none, "none", "*");
    VOLARY_PLATFORM_ALTERNATIVE(1, ShaderMetadataData, shader, "shader", "*");
    VOLARY_PLATFORM_ALTERNATIVE(2, TextureMetadata, texture, "texture", "*");
};

struct VOLARY_PLATFORM_RECORD ShaderModuleData {
    VOLARY_PLATFORM_MEMBER(0, Text, moduleName);  // Module name (as in import statement)
    VOLARY_PLATFORM_MEMBER(1, Text, source);  // Module source code
};

struct VOLARY_PLATFORM_RECORD GetShaderRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, shaderAssetId);  // 32-byte shader AssetId
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD GetShaderResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, found);
    VOLARY_PLATFORM_MEMBER(1, bool, isBuiltin);  // True if this is a built-in shader
    VOLARY_PLATFORM_MEMBER(2, Text, mainSource);  // Main shader source (empty if builtin)
    VOLARY_PLATFORM_MEMBER(3, List<ShaderModuleData>, modules);  // Bundled modules (empty if builtin)
    VOLARY_PLATFORM_MEMBER(4, ShaderMetadataData, metadata);
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetMetadataRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, assetId);  // 32-byte AssetId
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetMetadataResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, found);
    VOLARY_PLATFORM_MEMBER(1, AssetMetadata, metadata);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MeshMaterialBindingRequest {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);  // Entity with Mesh component
    VOLARY_PLATFORM_MEMBER(1, List<Data>, materialIds);  // List of 32-byte material AssetIds (one per submesh)
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD MeshMaterialBindingResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MeshMaterialBindingUpdate {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, entityId);  // Entity with Mesh component
    VOLARY_PLATFORM_MEMBER(1, List<Data>, materialIds);  // List of 32-byte material AssetIds
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, originSessionId);  // Session that made the change
};

struct VOLARY_PLATFORM_OPERATIONS RenderingOperations {
    VOLARY_PLATFORM_MEMBER(0, CreateMaterialRequest, createMaterialRequest);
    VOLARY_PLATFORM_MEMBER(1, CreateMaterialResponse, createMaterialResponse);
    VOLARY_PLATFORM_MEMBER(2, UpdateMaterialPropertyRequest, updateMaterialPropertyRequest);
    VOLARY_PLATFORM_MEMBER(3, UpdateMaterialPropertyResponse, updateMaterialPropertyResponse);
    VOLARY_PLATFORM_MEMBER(4, UpdateMaterialPropertiesBatchRequest, updateMaterialPropertiesBatchRequest);
    VOLARY_PLATFORM_MEMBER(5, UpdateMaterialPropertiesBatchResponse, updateMaterialPropertiesBatchResponse);
    VOLARY_PLATFORM_MEMBER(6, MaterialPropertyUpdate, materialPropertyUpdate);
    VOLARY_PLATFORM_MEMBER(7, MaterialSubscribeRequest, materialSubscribeRequest);
    VOLARY_PLATFORM_MEMBER(8, MaterialSubscribeResponse, materialSubscribeResponse);
    VOLARY_PLATFORM_MEMBER(9, MaterialUnsubscribeRequest, materialUnsubscribeRequest);
    VOLARY_PLATFORM_MEMBER(10, MaterialUnsubscribeResponse, materialUnsubscribeResponse);
    VOLARY_PLATFORM_MEMBER(11, GetMaterialRequest, getMaterialRequest);
    VOLARY_PLATFORM_MEMBER(12, GetMaterialResponse, getMaterialResponse);
    VOLARY_PLATFORM_MEMBER(13, MaterialResolved, materialResolved);
    VOLARY_PLATFORM_MEMBER(14, GetShaderRequest, getShaderRequest);
    VOLARY_PLATFORM_MEMBER(15, GetShaderResponse, getShaderResponse);
    VOLARY_PLATFORM_MEMBER(16, MeshMaterialBindingRequest, meshMaterialBindingRequest);
    VOLARY_PLATFORM_MEMBER(17, MeshMaterialBindingResponse, meshMaterialBindingResponse);
    VOLARY_PLATFORM_MEMBER(18, MeshMaterialBindingUpdate, meshMaterialBindingUpdate);
    VOLARY_PLATFORM_MEMBER(19, AssetMetadataRequest, assetMetadataRequest);
    VOLARY_PLATFORM_MEMBER(20, AssetMetadataResponse, assetMetadataResponse);
};

}  // namespace Volary::PlatformWire
