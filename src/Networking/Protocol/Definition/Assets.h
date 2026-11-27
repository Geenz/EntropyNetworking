/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "Field.h"
#include "Rendering.h"

namespace Volary::PlatformWire {

struct VOLARY_PLATFORM_RECORD AssetEntry {
    VOLARY_PLATFORM_MEMBER(0, Data, id);  // 32-byte AssetId (content-addressed lookup key)
    VOLARY_PLATFORM_MEMBER(1, Text, uri);  // Location: file://, http://, https://
    VOLARY_PLATFORM_MEMBER(2, std::uint8_t, contentType);  // ContentType enum
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, sizeBytes);  // Asset size for progress/allocation
    VOLARY_PLATFORM_MEMBER(4, bool, encrypted);  // True if AES-256-GCM encrypted
    VOLARY_PLATFORM_MEMBER(5, Data, plaintextHash);  // 32-byte verification hash (if encrypted)
    VOLARY_PLATFORM_MEMBER(6, Text, appId);  // Owning app (empty = canvas-owned)
    VOLARY_PLATFORM_MEMBER(7, bool, persistent);  // Survives app disconnect
    VOLARY_PLATFORM_MEMBER(8, AssetMetadata, metadata);  // Type-specific metadata (shader, texture, etc.)
};

struct VOLARY_PLATFORM_RECORD AssetAdvertiseRequest {
    VOLARY_PLATFORM_MEMBER(0, Text, appId);
    VOLARY_PLATFORM_MEMBER(1, List<AssetEntry>, entries);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetAdvertiseResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetWithdrawRequest {
    VOLARY_PLATFORM_MEMBER(0, List<Data>, assetIds);  // List of 32-byte AssetIds
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetWithdrawResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, std::uint32_t, removedCount);
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetWithdrawAllRequest {
    VOLARY_PLATFORM_MEMBER(0, Text, appId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetWithdrawAllResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, std::uint32_t, removedCount);
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetResolveRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, assetId);  // 32-byte AssetId
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetResolveResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, found);
    VOLARY_PLATFORM_MEMBER(1, AssetEntry, entry);
    VOLARY_PLATFORM_MEMBER(2, bool, hasKey);
    VOLARY_PLATFORM_MEMBER(3, Data, key);  // 32-byte AES key (if hasKey)
    VOLARY_PLATFORM_MEMBER(4, std::uint8_t, deliveryMethod);  // DeliveryMethod enum
    VOLARY_PLATFORM_MEMBER(5, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetResolveBatchRequest {
    VOLARY_PLATFORM_MEMBER(0, List<Data>, assetIds);  // List of 32-byte AssetIds
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetResolveBatchResponse {
    VOLARY_PLATFORM_MEMBER(0, List<AssetResolveResponse>, responses);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetProvideKeyRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, assetId);  // 32-byte AssetId
    VOLARY_PLATFORM_MEMBER(1, Data, key);  // 32-byte AES-256 key
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetProvideKeyResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetUploadRequest {
    VOLARY_PLATFORM_MEMBER(0, Text, appId);
    VOLARY_PLATFORM_MEMBER(1, Data, data);  // Asset content
    VOLARY_PLATFORM_MEMBER(2, std::uint8_t, contentType);  // ContentType enum
    VOLARY_PLATFORM_MEMBER(3, bool, persistent);
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, requestId);  // For response correlation
    VOLARY_PLATFORM_MEMBER(5, AssetMetadata, metadata);  // Type-specific metadata (shader, texture, etc.)
};

struct VOLARY_PLATFORM_RECORD AssetUploadResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Data, assetId);  // 32-byte AssetId of stored content
    VOLARY_PLATFORM_MEMBER(2, Text, uri);  // Generated URI for the asset
    VOLARY_PLATFORM_MEMBER(3, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetFetchRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, assetId);  // 32-byte AssetId
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, requestId);  // For response correlation
};

struct VOLARY_PLATFORM_RECORD AssetFetchResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, found);
    VOLARY_PLATFORM_MEMBER(1, Data, data);  // Asset content
    VOLARY_PLATFORM_MEMBER(2, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetUploadBeginRequest {
    VOLARY_PLATFORM_MEMBER(0, Text, appId);
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, totalSize);  // Total size in bytes for allocation/progress
    VOLARY_PLATFORM_MEMBER(2, std::uint8_t, contentType);  // ContentType enum
    VOLARY_PLATFORM_MEMBER(3, bool, persistent);
    VOLARY_PLATFORM_MEMBER(4, std::uint32_t, chunkSize);  // Preferred chunk size (server may adjust)
    VOLARY_PLATFORM_MEMBER(5, bool, encrypted);  // Will the final asset be encrypted?
    VOLARY_PLATFORM_MEMBER(6, Data, plaintextHash);  // 32-byte hash for verification (if encrypted)
    VOLARY_PLATFORM_MEMBER(7, std::uint64_t, requestId);  // For response correlation
    VOLARY_PLATFORM_MEMBER(8, AssetMetadata, metadata);  // Type-specific metadata (shader, texture, etc.)
};

struct VOLARY_PLATFORM_RECORD AssetUploadBeginResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Data, uploadId);  // 16-byte UUID for this upload session
    VOLARY_PLATFORM_MEMBER(2, std::uint32_t, chunkSize);  // Actual chunk size to use
    VOLARY_PLATFORM_MEMBER(3, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(4, std::uint64_t, requestId);  // Echo back for correlation
};

struct VOLARY_PLATFORM_RECORD AssetUploadChunkRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, uploadId);  // 16-byte upload session ID
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, offset);  // Byte offset in the complete asset
    VOLARY_PLATFORM_MEMBER(2, Data, data);  // Chunk data
    VOLARY_PLATFORM_MEMBER(3, std::uint32_t, sequence);  // Chunk sequence number (for ordering)
};

struct VOLARY_PLATFORM_RECORD AssetUploadChunkResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Data, uploadId);  // Echo back for correlation
    VOLARY_PLATFORM_MEMBER(2, std::uint64_t, bytesReceived);  // Total bytes received so far
    VOLARY_PLATFORM_MEMBER(3, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD AssetUploadCompleteRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, uploadId);  // 16-byte upload session ID
    VOLARY_PLATFORM_MEMBER(1, std::uint32_t, totalChunks);  // Expected total chunks for verification
};

struct VOLARY_PLATFORM_RECORD AssetUploadCompleteResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Data, assetId);  // 32-byte AssetId of assembled content
    VOLARY_PLATFORM_MEMBER(2, Text, uri);  // Generated URI for the asset
    VOLARY_PLATFORM_MEMBER(3, std::uint64_t, bytesStored);  // Actual bytes stored
    VOLARY_PLATFORM_MEMBER(4, Text, errorMessage);
    VOLARY_PLATFORM_MEMBER(5, Data, uploadId);  // 16-byte upload session ID for correlation
};

struct VOLARY_PLATFORM_RECORD AssetUploadCancelRequest {
    VOLARY_PLATFORM_MEMBER(0, Data, uploadId);  // 16-byte upload session ID
};

struct VOLARY_PLATFORM_RECORD AssetUploadCancelResponse {
    VOLARY_PLATFORM_MEMBER(0, bool, success);
    VOLARY_PLATFORM_MEMBER(1, Text, errorMessage);
};

struct VOLARY_PLATFORM_RECORD AssetFetchBegin {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);  // Correlates with original AssetFetchRequest
    VOLARY_PLATFORM_MEMBER(1, std::uint64_t, totalSize);  // Total payload bytes for pre-allocation
    VOLARY_PLATFORM_MEMBER(2, std::uint32_t, chunkCount);  // Expected number of ASSET_FETCH_CHUNK messages
    VOLARY_PLATFORM_MEMBER(3, std::uint8_t, contentType);  // ContentType enum (informational)
};

struct VOLARY_PLATFORM_RECORD AssetFetchChunk {
    VOLARY_PLATFORM_MEMBER(0, std::uint64_t, requestId);  // Same requestId as AssetFetchBegin
    VOLARY_PLATFORM_MEMBER(1, std::uint32_t, sequence);  // 0-indexed chunk sequence number
    VOLARY_PLATFORM_MEMBER(2, Data, data);  // Chunk payload (up to 128 KiB)
};

struct VOLARY_PLATFORM_OPERATIONS AssetsOperations {
    VOLARY_PLATFORM_MEMBER(0, AssetAdvertiseRequest, assetAdvertiseRequest);
    VOLARY_PLATFORM_MEMBER(1, AssetAdvertiseResponse, assetAdvertiseResponse);
    VOLARY_PLATFORM_MEMBER(2, AssetWithdrawRequest, assetWithdrawRequest);
    VOLARY_PLATFORM_MEMBER(3, AssetWithdrawResponse, assetWithdrawResponse);
    VOLARY_PLATFORM_MEMBER(4, AssetWithdrawAllRequest, assetWithdrawAllRequest);
    VOLARY_PLATFORM_MEMBER(5, AssetWithdrawAllResponse, assetWithdrawAllResponse);
    VOLARY_PLATFORM_MEMBER(6, AssetResolveRequest, assetResolveRequest);
    VOLARY_PLATFORM_MEMBER(7, AssetResolveResponse, assetResolveResponse);
    VOLARY_PLATFORM_MEMBER(8, AssetResolveBatchRequest, assetResolveBatchRequest);
    VOLARY_PLATFORM_MEMBER(9, AssetResolveBatchResponse, assetResolveBatchResponse);
    VOLARY_PLATFORM_MEMBER(10, AssetProvideKeyRequest, assetProvideKeyRequest);
    VOLARY_PLATFORM_MEMBER(11, AssetProvideKeyResponse, assetProvideKeyResponse);
    VOLARY_PLATFORM_MEMBER(12, AssetUploadRequest, assetUploadRequest);
    VOLARY_PLATFORM_MEMBER(13, AssetUploadResponse, assetUploadResponse);
    VOLARY_PLATFORM_MEMBER(14, AssetFetchRequest, assetFetchRequest);
    VOLARY_PLATFORM_MEMBER(15, AssetFetchResponse, assetFetchResponse);
    VOLARY_PLATFORM_MEMBER(16, AssetUploadBeginRequest, assetUploadBeginRequest);
    VOLARY_PLATFORM_MEMBER(17, AssetUploadBeginResponse, assetUploadBeginResponse);
    VOLARY_PLATFORM_MEMBER(18, AssetUploadChunkRequest, assetUploadChunkRequest);
    VOLARY_PLATFORM_MEMBER(19, AssetUploadChunkResponse, assetUploadChunkResponse);
    VOLARY_PLATFORM_MEMBER(20, AssetUploadCompleteRequest, assetUploadCompleteRequest);
    VOLARY_PLATFORM_MEMBER(21, AssetUploadCompleteResponse, assetUploadCompleteResponse);
    VOLARY_PLATFORM_MEMBER(22, AssetUploadCancelRequest, assetUploadCancelRequest);
    VOLARY_PLATFORM_MEMBER(23, AssetUploadCancelResponse, assetUploadCancelResponse);
    VOLARY_PLATFORM_MEMBER(24, AssetFetchBegin, assetFetchBegin);
    VOLARY_PLATFORM_MEMBER(25, AssetFetchChunk, assetFetchChunk);
};

}  // namespace Volary::PlatformWire
