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
    VOLARY_PLATFORM_MEMBER(Text, name);
    VOLARY_PLATFORM_MEMBER(PropertyValue, value);
};

struct VOLARY_PLATFORM_RECORD BlendState {
    VOLARY_PLATFORM_DEFAULT(bool, enabled, false);
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, srcColor, 1);  // One
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, dstColor, 0);  // Zero
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, srcAlpha, 1);  // One
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, dstAlpha, 0);  // Zero
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, colorOp, 0);  // Add
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, alphaOp, 0);  // Add
};

struct VOLARY_PLATFORM_RECORD MaterialAssetData {
    VOLARY_PLATFORM_MEMBER(Text, name);
    VOLARY_PLATFORM_MEMBER(Data, shaderAssetId);  // 32-byte shader AssetId
    VOLARY_PLATFORM_MEMBER(List<MaterialProperty>, properties);
    VOLARY_PLATFORM_MEMBER(List<Text>, enabledKeywords);  // Enabled shader keywords
    VOLARY_PLATFORM_DEFAULT(std::int32_t, renderQueue, 2000);  // Default: Geometry queue
    VOLARY_PLATFORM_DEFAULT(bool, castsShadows, true);
    VOLARY_PLATFORM_DEFAULT(bool, receivesShadows, true);
    VOLARY_PLATFORM_DEFAULT(bool, depthWrite, true);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, creatorSessionId);  // Session that created this material
    VOLARY_PLATFORM_MEMBER(std::uint64_t, version);  // Monotonic version for change tracking
    VOLARY_PLATFORM_MEMBER(std::uint64_t, modifiedAt);  // Timestamp of last modification (microseconds)
    VOLARY_PLATFORM_MEMBER(Text, appId);  // Creating application identifier
    VOLARY_PLATFORM_MEMBER(List<SamplerOverride>, samplerOverrides);  // Custom sampler overrides per slot
    VOLARY_PLATFORM_DEFAULT(bool, useOIT, false);  // Opt-in: request order-independent transparency (k-buffer) when supported
    VOLARY_PLATFORM_MEMBER(BlendState, blendState);  // Blend factors + ops driving the pipeline blend state
    VOLARY_PLATFORM_MEMBER(Text, depthCompare);  // Depth compare token (never..always); empty = shader default
    VOLARY_PLATFORM_MEMBER(Data, materialXDocumentId);  // 32-byte MaterialX document AssetId; empty = not MaterialX
    VOLARY_PLATFORM_MEMBER(Text, materialXElement);  // Material element in the document; empty = first renderable
    VOLARY_PLATFORM_MEMBER(Text, materialXAlphaMode);  // Authored alpha mode: "", "opaque", "mask", "blend"
    VOLARY_PLATFORM_DEFAULT(float, materialXAlphaCutoff, 0.5);
    VOLARY_PLATFORM_DEFAULT(float, materialXPreviewOpacityThreshold, 0.0);
    VOLARY_PLATFORM_MEMBER(List<MaterialXTexture>, materialXTextures);
    VOLARY_PLATFORM_DEFAULT(bool, renderQueueAuthored, false);  // Authored on the material; overrides the shader default
    VOLARY_PLATFORM_DEFAULT(bool, depthWriteAuthored, false);
    VOLARY_PLATFORM_DEFAULT(bool, blendStateAuthored, false);
    VOLARY_PLATFORM_DEFAULT(bool, useOITAuthored, false);
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, cullMode, 0);  // Material cull mode: 0=Surface, 1=Back, 2=Front
};

struct VOLARY_PLATFORM_RECORD MaterialXTexture {
    VOLARY_PLATFORM_MEMBER(Text, file);
    VOLARY_PLATFORM_MEMBER(Data, textureAssetId);  // 32-byte texture AssetId
};

struct VOLARY_PLATFORM_RECORD SamplerOverride {
    VOLARY_PLATFORM_MEMBER(Text, slotName);  // Shader SamplerState name
    VOLARY_PLATFORM_MEMBER(Data, samplerAssetId);  // 32-byte sampler AssetId
};

struct VOLARY_PLATFORM_RECORD CreateMaterialRequest {
    VOLARY_PLATFORM_MEMBER(MaterialAssetData, material);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD CreateMaterialResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Data, materialId);  // 32-byte assigned AssetId
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD UpdateMaterialPropertyRequest {
    VOLARY_PLATFORM_MEMBER(Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(Text, propertyName);
    VOLARY_PLATFORM_MEMBER(PropertyValue, value);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD UpdateMaterialPropertyResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, newVersion);  // Updated version number
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD UpdateMaterialPropertiesBatchRequest {
    VOLARY_PLATFORM_MEMBER(Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(List<MaterialProperty>, properties);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD UpdateMaterialPropertiesBatchResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, newVersion);  // Updated version number
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MaterialPropertyUpdate {
    VOLARY_PLATFORM_MEMBER(Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(Text, propertyName);
    VOLARY_PLATFORM_MEMBER(PropertyValue, value);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, version);  // New version number
    VOLARY_PLATFORM_MEMBER(std::uint64_t, originSessionId);  // Session that made the change (for echo filtering)
};

struct VOLARY_PLATFORM_RECORD MaterialSubscribeRequest {
    VOLARY_PLATFORM_MEMBER(Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD MaterialSubscribeResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(MaterialAssetData, material);  // Current material state (if success)
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MaterialUnsubscribeRequest {
    VOLARY_PLATFORM_MEMBER(Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD MaterialUnsubscribeResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD GetMaterialRequest {
    VOLARY_PLATFORM_MEMBER(Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD GetMaterialResponse {
    VOLARY_PLATFORM_MEMBER(bool, found);
    VOLARY_PLATFORM_MEMBER(MaterialAssetData, material);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MaterialResolved {
    VOLARY_PLATFORM_MEMBER(Data, materialId);  // 32-byte material AssetId
    VOLARY_PLATFORM_MEMBER(MaterialAssetData, material);
};

struct VOLARY_PLATFORM_RECORD ShaderParameterDef {
    VOLARY_PLATFORM_MEMBER(Text, name);
    VOLARY_PLATFORM_MEMBER(Text, displayName);
    VOLARY_PLATFORM_MEMBER(PropertyType, type);  // Native PropertyType enum
    VOLARY_PLATFORM_MEMBER(PropertyValue, defaultValue);  // Native typed default
    VOLARY_PLATFORM_MEMBER(List<KeyValue>, attributes);  // UI attributes like "[Range(0,1)]"
};

struct VOLARY_PLATFORM_RECORD ShaderMetadataData {
    VOLARY_PLATFORM_MEMBER(Text, name);
    VOLARY_PLATFORM_MEMBER(Text, description);
    VOLARY_PLATFORM_MEMBER(List<Text>, keywords);  // Declared keywords
    VOLARY_PLATFORM_MEMBER(List<ShaderParameterDef>, parameters);
    VOLARY_PLATFORM_DEFAULT(std::int32_t, renderQueue, 2000);  // Default render queue (int, not string)
    VOLARY_PLATFORM_DEFAULT(bool, castsShadows, true);
    VOLARY_PLATFORM_DEFAULT(bool, transparent, false);
    VOLARY_PLATFORM_MEMBER(Text, author);
};

struct VOLARY_PLATFORM_RECORD TextureMetadata {
    VOLARY_PLATFORM_MEMBER(std::uint32_t, width);
    VOLARY_PLATFORM_MEMBER(std::uint32_t, height);
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, depth, 1);
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, mipLevels, 1);
    VOLARY_PLATFORM_DEFAULT(std::uint32_t, arrayLayers, 1);
    VOLARY_PLATFORM_MEMBER(std::uint8_t, textureType);  // TextureType enum
    VOLARY_PLATFORM_MEMBER(std::uint8_t, format);  // TextureFormat enum
    VOLARY_PLATFORM_MEMBER(std::uint8_t, colorSpace);  // ColorSpace enum
    VOLARY_PLATFORM_DEFAULT(bool, generateMips, false);
    VOLARY_PLATFORM_MEMBER(Text, sourceFile);
};

struct VOLARY_PLATFORM_RECORD AssetMetadata {
    VOLARY_PLATFORM_ALTERNATIVE(Void, none, "none", "*");
    VOLARY_PLATFORM_ALTERNATIVE(ShaderMetadataData, shader, "shader", "*");
    VOLARY_PLATFORM_ALTERNATIVE(TextureMetadata, texture, "texture", "*");
};

struct VOLARY_PLATFORM_RECORD ShaderModuleData {
    VOLARY_PLATFORM_MEMBER(Text, moduleName);  // Module name (as in import statement)
    VOLARY_PLATFORM_MEMBER(Text, source);  // Module source code
};

struct VOLARY_PLATFORM_RECORD GetShaderRequest {
    VOLARY_PLATFORM_MEMBER(Data, shaderAssetId);  // 32-byte shader AssetId
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD GetShaderResponse {
    VOLARY_PLATFORM_MEMBER(bool, found);
    VOLARY_PLATFORM_MEMBER(bool, isBuiltin);  // True if this is a built-in shader
    VOLARY_PLATFORM_MEMBER(Text, mainSource);  // Main shader source (empty if builtin)
    VOLARY_PLATFORM_MEMBER(List<ShaderModuleData>, modules);  // Bundled modules (empty if builtin)
    VOLARY_PLATFORM_MEMBER(ShaderMetadataData, metadata);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetMetadataRequest {
    VOLARY_PLATFORM_MEMBER(Data, assetId);  // 32-byte AssetId
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetMetadataResponse {
    VOLARY_PLATFORM_MEMBER(bool, found);
    VOLARY_PLATFORM_MEMBER(AssetMetadata, metadata);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MeshMaterialBindingRequest {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);  // Entity with Mesh component
    VOLARY_PLATFORM_MEMBER(List<Data>, materialIds);  // List of 32-byte material AssetIds (one per submesh)
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD MeshMaterialBindingResponse {
    VOLARY_PLATFORM_MEMBER(bool, success);
    VOLARY_PLATFORM_MEMBER(Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD MeshMaterialBindingUpdate {
    VOLARY_PLATFORM_MEMBER(std::uint64_t, entityId);  // Entity with Mesh component
    VOLARY_PLATFORM_MEMBER(List<Data>, materialIds);  // List of 32-byte material AssetIds
    VOLARY_PLATFORM_MEMBER(std::uint64_t, originSessionId);  // Session that made the change
};

struct VOLARY_PLATFORM_OPERATIONS RenderingOperations {
    VOLARY_PLATFORM_MEMBER(CreateMaterialRequest, createMaterialRequest);
    VOLARY_PLATFORM_MEMBER(CreateMaterialResponse, createMaterialResponse);
    VOLARY_PLATFORM_MEMBER(UpdateMaterialPropertyRequest, updateMaterialPropertyRequest);
    VOLARY_PLATFORM_MEMBER(UpdateMaterialPropertyResponse, updateMaterialPropertyResponse);
    VOLARY_PLATFORM_MEMBER(UpdateMaterialPropertiesBatchRequest, updateMaterialPropertiesBatchRequest);
    VOLARY_PLATFORM_MEMBER(UpdateMaterialPropertiesBatchResponse, updateMaterialPropertiesBatchResponse);
    VOLARY_PLATFORM_MEMBER(MaterialPropertyUpdate, materialPropertyUpdate);
    VOLARY_PLATFORM_MEMBER(MaterialSubscribeRequest, materialSubscribeRequest);
    VOLARY_PLATFORM_MEMBER(MaterialSubscribeResponse, materialSubscribeResponse);
    VOLARY_PLATFORM_MEMBER(MaterialUnsubscribeRequest, materialUnsubscribeRequest);
    VOLARY_PLATFORM_MEMBER(MaterialUnsubscribeResponse, materialUnsubscribeResponse);
    VOLARY_PLATFORM_MEMBER(GetMaterialRequest, getMaterialRequest);
    VOLARY_PLATFORM_MEMBER(GetMaterialResponse, getMaterialResponse);
    VOLARY_PLATFORM_MEMBER(MaterialResolved, materialResolved);
    VOLARY_PLATFORM_MEMBER(GetShaderRequest, getShaderRequest);
    VOLARY_PLATFORM_MEMBER(GetShaderResponse, getShaderResponse);
    VOLARY_PLATFORM_MEMBER(MeshMaterialBindingRequest, meshMaterialBindingRequest);
    VOLARY_PLATFORM_MEMBER(MeshMaterialBindingResponse, meshMaterialBindingResponse);
    VOLARY_PLATFORM_MEMBER(MeshMaterialBindingUpdate, meshMaterialBindingUpdate);
    VOLARY_PLATFORM_MEMBER(AssetMetadataRequest, assetMetadataRequest);
    VOLARY_PLATFORM_MEMBER(AssetMetadataResponse, assetMetadataResponse);
};

}  // namespace Volary::PlatformWire
