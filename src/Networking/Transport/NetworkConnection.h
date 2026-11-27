/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

/**
 * @file NetworkConnection.h
 * @brief Base interface for network connections
 *
 * This file contains NetworkConnection, the abstract interface for all connection
 * backends (Unix sockets, named pipes, WebRTC, XPC).
 */

#pragma once

#include <EntropyCore.h>

#include <array>
#include <atomic>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../Core/ConnectionTypes.h"
#include "../Core/ErrorCodes.h"
#include "../Core/NetworkTypes.h"

namespace EntropyEngine::Networking
{

/**
 * @brief Abstract base interface for network connections
 *
 * NetworkConnection defines the interface that all connection backends must implement.
 * Derives from EntropyObject for type system integration. Connections are created by
 * ConnectionManager and accessed via ConnectionHandle.
 *
 * Implementations:
 * - UnixSocketConnection (Linux/macOS local IPC)
 * - NamedPipeConnection (Windows local IPC)
 * - WebRTCConnection (all platforms, remote)
 * - XPCConnection (macOS, local IPC)
 *
 * Thread Safety: All methods are thread-safe unless documented otherwise.
 * Callbacks are invoked with reference-counted guards to prevent use-after-free.
 */
class NetworkConnection : public Core::EntropyObject
{
public:
    using MessageCallback = std::function<void(std::vector<uint8_t>)>;  ///< Callback receiving ownership of message bytes
    using StateCallback = std::function<void(ConnectionState)>;                ///< Callback for state changes
    using ChannelMessageCallback = std::function<void(const std::string& channel, const std::vector<uint8_t>&)>;

    /// Well-known channel names
    static constexpr const char* CHANNEL_CONTROL = "control";                ///< Default control/protocol channel
    static constexpr const char* CHANNEL_ASSET_UPLOAD = "asset-upload";      ///< Bulk asset uploads
    static constexpr const char* CHANNEL_ASSET_DOWNLOAD = "asset-download";  ///< Bulk asset downloads

    virtual ~NetworkConnection() = default;

    /**
     * @brief Initiates connection to endpoint
     * @return Result indicating success or failure
     */
    virtual Result<void> connect() = 0;

    /**
     * @brief Disconnects from endpoint
     * @return Result indicating success or failure
     */
    virtual Result<void> disconnect() = 0;

    /**
     * @brief Checks if connection is established
     * @return true if state is Connected
     */
    virtual bool isConnected() const = 0;
    /**
     * @brief Sends data over the reliable channel
     *
     * Thread-Safety: All send operations are serialized through a per-connection
     * mutex. For high-throughput scenarios with large messages, this can become
     * a bottleneck. Consider:
     * - Using sendUnreliable for non-critical data
     * - Batching multiple small messages into larger payloads
     * - Using multiple connections for parallel sends
     *
     * @param data Bytes to send
     * @return Result indicating success or failure reason
     */
    virtual Result<void> send(const std::vector<uint8_t>& data) = 0;

    /**
     * @brief Sends data over the unreliable channel (if available)
     *
     * Falls back to reliable channel if unreliable is not supported.
     * Thread-Safety: Same mutex contention considerations as send().
     *
     * @param data Bytes to send
     * @return Result indicating success or failure reason
     */
    virtual Result<void> sendUnreliable(const std::vector<uint8_t>& data) = 0;

    /**
     * @brief Non-blocking send with backpressure detection
     * @param data Bytes to send
     * @return Result with WouldBlock error if backpressured, or InvalidParameter if not supported
     */
    virtual Result<void> trySend(const std::vector<uint8_t>& data) {
        (void)data;
        return Result<void>::err(NetworkError::InvalidParameter, "trySend not supported by this backend");
    }

    /**
     * @brief Reports the process on the other end of an accepted local connection
     * @return Process id and executable path, or nullopt when the backend cannot tell
     */
    virtual std::optional<PeerProcess> getPeerProcess() const {
        return std::nullopt;
    }

    /// Derives an admission binding from connected transport identities, ordered presenter then receiver.
    [[nodiscard]] virtual Result<std::array<uint8_t, 32>> contractChannelBinding(bool /*localIsPresenter*/) const {
        return Result<std::array<uint8_t, 32>>::err(NetworkError::HandshakeFailed,
                                                    "Transport provides no contract channel binding");
    }

    // =========================================================================
    // Named Channel Support (for bulk data isolation)
    // =========================================================================

    /**
     * @brief Sends data on a named channel
     *
     * For backends that support multiple channels (WebRTC), this sends on the
     * specified channel. For single-channel backends (Unix socket, named pipe),
     * this falls back to the default channel.
     *
     * @param channel Channel name (use CHANNEL_* constants)
     * @param data Bytes to send
     * @return Result indicating success or failure
     */
    virtual Result<void> sendOnChannel(const std::string& channel, const std::vector<uint8_t>& data) {
        (void)channel;
        return send(data);  // Default: fall back to main channel
    }

    /**
     * @brief Checks if a named channel is open and ready for data
     *
     * @param channel Channel name
     * @return true if channel is open (or backend doesn't support channels)
     */
    virtual bool isChannelOpen(const std::string& channel) const {
        (void)channel;
        return isConnected();  // Default: channel is open if connection is open
    }

    /**
     * @brief Opens a named channel (creates if needed)
     *
     * For WebRTC, this creates a new data channel. For other backends,
     * this is a no-op since they use a single channel.
     *
     * @param channel Channel name
     * @return Result indicating success or failure
     */
    virtual Result<void> openChannel(const std::string& channel) {
        (void)channel;
        return Result<void>::ok();  // Default: no-op
    }

    /**
     * @brief Sets callback for messages received on a specific channel
     *
     * @param channel Channel name
     * @param callback Function called when messages arrive on this channel
     */
    virtual void setChannelMessageCallback(const std::string& channel, MessageCallback callback) {
        std::lock_guard<std::mutex> lock(_cbMutex);
        if (callback) {
            _channelCallbacks[channel] = std::move(callback);
        } else {
            _channelCallbacks.erase(channel);
        }
    }

    /**
     * @brief Checks if this backend supports multiple channels
     * @return true if sendOnChannel uses separate channels
     */
    virtual bool supportsMultipleChannels() const {
        return false;  // Most backends are single-channel
    }

    /**
     * @brief Gets current connection state
     * @return Connection state (Disconnected, Connecting, Connected, etc.)
     */
    virtual ConnectionState getState() const = 0;

    /**
     * @brief Gets connection type (Local or Remote)
     * @return Connection type determined at creation
     */
    virtual ConnectionType getType() const = 0;

    /**
     * @brief Gets connection statistics
     * @return Stats with bytes/messages sent/received
     */
    virtual ConnectionStats getStats() const = 0;

    /**
     * @brief Starts the receive thread for adopted connections
     *
     * For connections created via accept(), the receive thread must NOT start
     * in the constructor. Instead, ConnectionManager calls this after setting
     * up callbacks to avoid race conditions where messages arrive before
     * handlers are registered.
     *
     * For client-side connections (via connect()), receive thread starts
     * automatically in connect() - this method is a no-op.
     */
    virtual void startReceiving() {}

    /**
     * @brief Sets callback for incoming messages
     *
     * Thread-safe: Can be called from any thread.
     * @param callback Function called when messages arrive
     */
    void setMessageCallback(MessageCallback callback) noexcept {
        std::lock_guard<std::mutex> lock(_cbMutex);
        _messageCallback = std::move(callback);
    }

    /**
     * @brief Sets callback for state changes
     *
     * Thread-safe: Can be called from any thread.
     * @param callback Function called when connection state changes
     */
    void setStateCallback(StateCallback callback) noexcept {
        std::lock_guard<std::mutex> lock(_cbMutex);
        _stateCallback = std::move(callback);
    }

    /**
     * @brief Check if callbacks are being shut down (safe for use in static callbacks)
     *
     * @return true if shutdownCallbacks() has been called
     */
    bool isShuttingDown() const noexcept {
        return _callbacksShutdown.load(std::memory_order_acquire);
    }

protected:
    NetworkConnection() = default;

    /**
     * @brief Invokes message callback with lifetime guards
     *
     * Called by derived classes when messages arrive. Uses RAII guard and shutdown
     * flag to prevent use-after-free during destruction.
     * @param data Received message bytes
     */
    void onMessageReceived(std::vector<uint8_t> data) noexcept {
        // Check shutdown flag first (fast path)
        // Hot path: removed per-message DEBUG logging (was killing throughput at scale)
        bool shutdown1 = _callbacksShutdown.load(std::memory_order_acquire);
        if (shutdown1) {
            ENTROPY_LOG_DEBUG("NetworkConnection::onMessageReceived: Ignoring message (shutdown flag set)");
            return;
        }

        // Increment active callback counter (RAII guard ensures decrement)
        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
        struct CallbackGuard
        {
            std::atomic<int>& counter;
            ~CallbackGuard() {
                counter.fetch_sub(1, std::memory_order_release);
            }
        } guard{_activeCallbacks};

        // Double-check shutdown flag after incrementing counter
        bool shutdown2 = _callbacksShutdown.load(std::memory_order_acquire);
        if (shutdown2) {
            ENTROPY_LOG_DEBUG(
                "NetworkConnection::onMessageReceived: Ignoring message (shutdown flag set after increment)");
            return;  // Bail early if shutting down
        }

        MessageCallback cb;
        {
            std::lock_guard<std::mutex> lock(_cbMutex);
            cb = _messageCallback;  // copy under lock
        }

        if (cb) {
            cb(std::move(data));  // invoke outside lock
        }

        // Counter decrements here via RAII, ensuring destructor waits
        // until we're completely done with the mutex
    }

    /**
     * @brief Invokes state callback with lifetime guards
     *
     * Called by derived classes when state changes. Uses RAII guard and shutdown
     * flag to prevent use-after-free during destruction.
     * @param state New connection state
     */
    void onStateChanged(ConnectionState state) noexcept {
        // Check shutdown flag first (fast path)
        if (_callbacksShutdown.load(std::memory_order_acquire)) {
            return;
        }

        // Increment active callback counter (RAII guard ensures decrement)
        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
        struct CallbackGuard
        {
            std::atomic<int>& counter;
            ~CallbackGuard() {
                counter.fetch_sub(1, std::memory_order_release);
            }
        } guard{_activeCallbacks};

        // Double-check shutdown flag after incrementing counter
        if (_callbacksShutdown.load(std::memory_order_acquire)) {
            return;  // Bail early if shutting down
        }

        StateCallback cb;
        {
            std::lock_guard<std::mutex> lock(_cbMutex);
            cb = _stateCallback;  // copy under lock
        }

        if (cb) {
            cb(state);  // invoke outside lock
        }

        // Counter decrements here via RAII, ensuring destructor waits
        // until we're completely done with the mutex
    }

    /**
     * @brief Invokes channel-specific message callback with lifetime guards
     *
     * Called by derived classes when messages arrive on named channels.
     * @param channel Channel name the message arrived on
     * @param data Received message bytes
     */
    void onChannelMessageReceived(const std::string& channel, std::vector<uint8_t> data) noexcept {
        if (_callbacksShutdown.load(std::memory_order_acquire)) {
            return;
        }

        _activeCallbacks.fetch_add(1, std::memory_order_relaxed);
        struct CallbackGuard
        {
            std::atomic<int>& counter;
            ~CallbackGuard() {
                counter.fetch_sub(1, std::memory_order_release);
            }
        } guard{_activeCallbacks};

        if (_callbacksShutdown.load(std::memory_order_acquire)) {
            return;
        }

        MessageCallback cb;
        {
            std::lock_guard<std::mutex> lock(_cbMutex);
            auto it = _channelCallbacks.find(channel);
            if (it != _channelCallbacks.end()) {
                cb = it->second;
            }
        }

        if (cb) {
            ENTROPY_LOG_DEBUG(
                std::format("onChannelMessageReceived: Dispatching '{}' ({} bytes) to callback", channel, data.size()));
            cb(std::move(data));
        } else {
            ENTROPY_LOG_WARNING(
                std::format("onChannelMessageReceived: No callback registered for channel '{}' ({} bytes dropped)",
                            channel, data.size()));
        }
    }

    /**
     * @brief Shuts down callbacks and waits for in-flight invocations
     *
     * Sets shutdown flag and spin-waits for active callbacks to complete.
     * Call this from derived class destructor BEFORE base destructor runs.
     */
    void shutdownCallbacks() noexcept {
        // Set shutdown flag to prevent new callbacks from proceeding
        _callbacksShutdown.store(true, std::memory_order_release);

        // Spin-wait for active callbacks to finish (they're short-lived)
        while (_activeCallbacks.load(std::memory_order_acquire) > 0) {
            // Yield to allow callback threads to complete
            std::this_thread::yield();
        }
    }

private:
    mutable std::mutex _cbMutex;                                         ///< Protects callback access
    MessageCallback _messageCallback;                                    ///< User message callback
    StateCallback _stateCallback;                                        ///< User state callback
    std::unordered_map<std::string, MessageCallback> _channelCallbacks;  ///< Per-channel callbacks
    std::atomic<int> _activeCallbacks{0};                                ///< Count of active callback invocations
    std::atomic<bool> _callbacksShutdown{false};                         ///< Shutdown flag for destructor
};

}  // namespace EntropyEngine::Networking
