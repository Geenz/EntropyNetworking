/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#if defined(__unix__) || defined(__APPLE__)

#include "UnixSocketConnection.h"

#include <Crypto/SHA256.h>
#include <Logging/Logger.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "../Core/ConnectionTypes.h"

namespace EntropyEngine::Networking
{

// Message framing: [4-byte length][payload]
static constexpr size_t FRAME_HEADER_SIZE = sizeof(uint32_t);
static constexpr size_t MAX_MESSAGE_SIZE = 16 * 1024 * 1024;  // 16MB

static uint32_t unixSocketPeerPid(int socket) {
#if defined(__linux__)
    struct ucred credentials{};
    socklen_t length = sizeof(credentials);

    if (::getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &credentials, &length) == 0 &&
        length == sizeof(credentials) && credentials.pid > 0) {
        return static_cast<uint32_t>(credentials.pid);
    }
#elif defined(__APPLE__) && defined(LOCAL_PEERPID)
    pid_t pid = 0;
    socklen_t length = sizeof(pid);

    if (::getsockopt(socket, SOL_LOCAL, LOCAL_PEERPID, &pid, &length) == 0 && length == sizeof(pid) && pid > 0) {
        return static_cast<uint32_t>(pid);
    }
#else
    (void)socket;
#endif

    return 0;
}

#if defined(__linux__)
namespace
{

struct HeldDescriptor
{
    explicit HeldDescriptor(int heldDescriptor) : descriptor(heldDescriptor) {}

    ~HeldDescriptor() {
        close(descriptor);
    }

    HeldDescriptor(const HeldDescriptor&) = delete;
    HeldDescriptor& operator=(const HeldDescriptor&) = delete;

    int descriptor;
};

}  // namespace
#endif

UnixSocketConnection::UnixSocketConnection(std::string socketPath) : _socketPath(std::move(socketPath)) {}

UnixSocketConnection::UnixSocketConnection(std::string socketPath, const ConnectionConfig* cfg)
    : _socketPath(std::move(socketPath)) {
    if (cfg) {
        _connectTimeoutMs = cfg->connectTimeoutMs;
        _sendPollTimeoutMs = cfg->sendPollTimeoutMs;
        _sendMaxPolls = cfg->sendMaxPolls;
        _recvIdlePollMs = cfg->recvIdlePollMs;
        _maxMessageSize = cfg->maxMessageSize;
        _socketSendBuf = cfg->socketSendBuf;
        _socketRecvBuf = cfg->socketRecvBuf;
    }
}

UnixSocketConnection::UnixSocketConnection(int connectedSocketFd, std::string peerInfo)
    : _socketPath(std::move(peerInfo)), _socket(connectedSocketFd) {
    // Socket is already connected - set it up for our use

    // Set non-blocking and preserve FD flags (CLOEXEC)
    int flags = fcntl(_socket, F_GETFL, 0);
    if (flags != -1) {
        (void)fcntl(_socket, F_SETFL, flags | O_NONBLOCK);
    }
    int fdflags = fcntl(_socket, F_GETFD, 0);
    if (fdflags != -1) {
        (void)fcntl(_socket, F_SETFD, fdflags | FD_CLOEXEC);
    }

#ifdef SO_NOSIGPIPE
    // macOS: prevent SIGPIPE on this socket
    int set = 1;
    setsockopt(_socket, SOL_SOCKET, SO_NOSIGPIPE, &set, sizeof(set));
#endif

    _contractPeerPid.store(unixSocketPeerPid(_socket), std::memory_order_relaxed);

    // Mark as connected (manager adoption will publish state)
    _state = ConnectionState::Connected;

    // Record connection time
    auto now = std::chrono::system_clock::now();
    _connectTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                       std::memory_order_release);
    _lastActivityTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                            std::memory_order_release);

    // NOTE: Receive thread NOT started here!
    // ConnectionManager::adoptConnection() will call startReceiving() AFTER setting callbacks.
    // This prevents race conditions where messages arrive before handlers are registered.

#if defined(__linux__)
    struct ucred credentials{};
    socklen_t credentialsLength = sizeof(credentials);
    int credentialsResult = ::getsockopt(_socket, SOL_SOCKET, SO_PEERCRED, &credentials, &credentialsLength);

    if (credentialsResult != 0 || credentialsLength != sizeof(credentials) || credentials.pid <= 0) {
        ENTROPY_LOG_WARNING(std::format("UnixSocketConnection: peer credentials unavailable for {} (result {}, pid {})",
                                        _socketPath, credentialsResult, credentials.pid));
        return;
    }

    int processDescriptor = -1;
#if defined(SO_PEERPIDFD)
    socklen_t processDescriptorLength = sizeof(processDescriptor);

    if (::getsockopt(_socket, SOL_SOCKET, SO_PEERPIDFD, &processDescriptor, &processDescriptorLength) != 0) {
        processDescriptor = -1;
    }
#endif

    int executableDescriptor = ::open(std::format("/proc/{}/exe", credentials.pid).c_str(), O_RDONLY | O_CLOEXEC);

    if (executableDescriptor < 0) {
        ENTROPY_LOG_WARNING(std::format("UnixSocketConnection: cannot open the executable of peer process {}: {}",
                                        credentials.pid, strerror(errno)));

        if (processDescriptor >= 0) {
            close(processDescriptor);
        }

        return;
    }

    auto executableHold = std::make_shared<const HeldDescriptor>(executableDescriptor);
    bool sameProcess = false;

    if (processDescriptor >= 0) {
        // The pidfd names the process that called connect(); still alive after the open
        // means its pid was not recycled, so the opened file is that process's executable.
        pollfd processEntry{processDescriptor, POLLIN, 0};
        sameProcess = ::poll(&processEntry, 1, 0) == 0;
        close(processDescriptor);
    } else {
        pollfd socketEntry{_socket, POLLRDHUP, 0};
        sameProcess = ::poll(&socketEntry, 1, 0) == 0;
    }

    if (!sameProcess) {
        ENTROPY_LOG_WARNING(std::format("UnixSocketConnection: peer process {} exited before it could be identified",
                                        credentials.pid));
        return;
    }

    std::string heldExecutablePath = std::format("/proc/self/fd/{}", executableDescriptor);
    std::error_code linkError;
    std::filesystem::path displayPath = std::filesystem::read_symlink(heldExecutablePath, linkError);

    if (linkError) {
        ENTROPY_LOG_WARNING(std::format("UnixSocketConnection: cannot resolve the executable of peer process {}: {}",
                                        credentials.pid, linkError.message()));
        return;
    }

    _peerProcess = PeerProcess{static_cast<uint32_t>(credentials.pid), displayPath.string(),
                               std::move(heldExecutablePath), std::move(executableHold)};
    ENTROPY_LOG_DEBUG(std::format("UnixSocketConnection: peer process {} runs {}", credentials.pid,
                                  _peerProcess->executablePath));
#endif
}

UnixSocketConnection::~UnixSocketConnection() {
    shutdownCallbacks();
    disconnect();
}

Result<void> UnixSocketConnection::connect() {
    if (_state != ConnectionState::Disconnected) {
        return Result<void>::err(NetworkError::InvalidParameter, "Already connected or connecting");
    }

    _state = ConnectionState::Connecting;
    onStateChanged(ConnectionState::Connecting);
    ENTROPY_LOG_INFO(std::string("Connecting to ") + _socketPath);

    // Create socket with non-blocking and close-on-exec flags when available
#if defined(SOCK_NONBLOCK) && defined(SOCK_CLOEXEC)
    _socket = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
#else
    _socket = socket(AF_UNIX, SOCK_STREAM, 0);
#endif

    if (_socket < 0) {
        _state = ConnectionState::Failed;
        onStateChanged(ConnectionState::Failed);
        ENTROPY_LOG_ERROR(std::string("Failed to create socket: ") + strerror(errno));
        return Result<void>::err(NetworkError::ConnectionClosed,
                                 std::string("Failed to create socket: ") + strerror(errno));
    }

#if !defined(SOCK_NONBLOCK) || !defined(SOCK_CLOEXEC)
    // Set non-blocking and close-on-exec if not set at creation
    int flags = fcntl(_socket, F_GETFL, 0);
    fcntl(_socket, F_SETFL, flags | O_NONBLOCK);
    fcntl(_socket, F_SETFD, FD_CLOEXEC);
#endif

#ifdef SO_NOSIGPIPE
    // macOS: prevent SIGPIPE on this socket
    int set = 1;
    setsockopt(_socket, SOL_SOCKET, SO_NOSIGPIPE, &set, sizeof(set));
#endif

    // Optional socket buffer sizing
    if (_socketSendBuf > 0) {
        ::setsockopt(_socket, SOL_SOCKET, SO_SNDBUF, &_socketSendBuf, sizeof(_socketSendBuf));
    }
    if (_socketRecvBuf > 0) {
        ::setsockopt(_socket, SOL_SOCKET, SO_RCVBUF, &_socketRecvBuf, sizeof(_socketRecvBuf));
    }

    // Connect
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;

    // Validate path length
    if (_socketPath.length() >= sizeof(addr.sun_path)) {
        close(_socket);
        _socket = -1;
        _state = ConnectionState::Failed;
        onStateChanged(ConnectionState::Failed);
        return Result<void>::err(NetworkError::InvalidParameter, "Socket path too long");
    }

    strncpy(addr.sun_path, _socketPath.c_str(), sizeof(addr.sun_path) - 1);

    // Use BSD-portable sockaddr length for better portability
    socklen_t addrlen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + std::strlen(addr.sun_path));

    if (::connect(_socket, reinterpret_cast<sockaddr*>(&addr), addrlen) < 0) {
        if (errno == EINPROGRESS) {
            // Wait for connection to complete
            pollfd pfd;
            pfd.fd = _socket;
            pfd.events = POLLOUT;

            int ret = poll(&pfd, 1, _connectTimeoutMs);
            if (ret < 0) {
                close(_socket);
                _socket = -1;
                _state = ConnectionState::Failed;
                onStateChanged(ConnectionState::Failed);
                ENTROPY_LOG_ERROR(std::string("Poll failed during connect: ") + strerror(errno));
                return Result<void>::err(NetworkError::ConnectionClosed,
                                         std::string("Poll failed: ") + strerror(errno));
            }

            if (ret == 0) {
                close(_socket);
                _socket = -1;
                _state = ConnectionState::Failed;
                onStateChanged(ConnectionState::Failed);
                ENTROPY_LOG_WARNING("Unix socket connect timeout");
                return Result<void>::err(NetworkError::Timeout, "Connection timeout");
            }

            // Check if connection succeeded
            int error = 0;
            socklen_t len = sizeof(error);
            if (getsockopt(_socket, SOL_SOCKET, SO_ERROR, &error, &len) < 0) {
                close(_socket);
                _socket = -1;
                _state = ConnectionState::Failed;
                onStateChanged(ConnectionState::Failed);
                ENTROPY_LOG_ERROR(std::string("getsockopt(SO_ERROR) failed: ") + strerror(errno));
                return Result<void>::err(NetworkError::ConnectionClosed,
                                         std::string("getsockopt failed: ") + strerror(errno));
            }

            if (error != 0) {
                close(_socket);
                _socket = -1;
                _state = ConnectionState::Failed;
                onStateChanged(ConnectionState::Failed);
                ENTROPY_LOG_ERROR(std::string("Unix socket connect failed: ") + strerror(error));
                return Result<void>::err(NetworkError::ConnectionClosed,
                                         std::string("Connection failed: ") + strerror(error));
            }
        } else {
            close(_socket);
            _socket = -1;
            _state = ConnectionState::Failed;
            onStateChanged(ConnectionState::Failed);
            ENTROPY_LOG_ERROR(std::string("Failed to connect: ") + strerror(errno));
            return Result<void>::err(NetworkError::ConnectionClosed,
                                     std::string("Failed to connect: ") + strerror(errno));
        }
    }

    _contractPeerPid.store(unixSocketPeerPid(_socket), std::memory_order_relaxed);
    _state = ConnectionState::Connected;
    onStateChanged(ConnectionState::Connected);
    ENTROPY_LOG_INFO(std::string("Connected to ") + _socketPath);

    // Record connection time
    auto now = std::chrono::system_clock::now();
    _connectTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                       std::memory_order_release);
    _lastActivityTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                            std::memory_order_release);

    // Start receive thread
    _shouldStop = false;
    _receiveThread = std::thread([this]() { receiveLoop(); });

    return Result<void>::ok();
}

Result<std::array<uint8_t, 32>> UnixSocketConnection::contractChannelBinding(bool localIsPresenter) const {
    if (!isConnected()) {
        return Result<std::array<uint8_t, 32>>::err(NetworkError::ConnectionClosed, "Unix socket is not connected");
    }

    uint32_t presenterPid = static_cast<uint32_t>(::getpid());
    uint32_t receiverPid = _contractPeerPid.load(std::memory_order_relaxed);

    if (receiverPid == 0) {
        return Result<std::array<uint8_t, 32>>::err(NetworkError::HandshakeFailed, "Local Unix socket peer PID unavailable");
    }

    if (!localIsPresenter) {
        std::swap(presenterPid, receiverPid);
    }

    Core::Crypto::SHA256 binding(std::format("Volary contract channel v1:unix-socket:{}:{}",
                                             presenterPid, receiverPid));
    return Result<std::array<uint8_t, 32>>::ok(binding.getDigest());
}

Result<void> UnixSocketConnection::disconnect() {
    // Always ensure the receive thread is joined to avoid std::terminate on destruction
    _shouldStop = true;
    if (_receiveThread.joinable()) {
        _receiveThread.join();
    }

    if (_state == ConnectionState::Disconnected) {
        // Ensure socket is closed if any
        if (_socket >= 0) {
            ::shutdown(_socket, SHUT_RDWR);
            close(_socket);
            _socket = -1;
        }
        return Result<void>::ok();
    }

    _state = ConnectionState::Disconnecting;
    onStateChanged(ConnectionState::Disconnecting);
    ENTROPY_LOG_INFO("Disconnecting Unix socket");

    // Gracefully shutdown and close socket
    if (_socket >= 0) {
        // shutdown() helps unblock any pending operations
        ::shutdown(_socket, SHUT_RDWR);
        close(_socket);
        _socket = -1;
    }

    _state = ConnectionState::Disconnected;
    onStateChanged(ConnectionState::Disconnected);

    return Result<void>::ok();
}

void UnixSocketConnection::startReceiving() {
    // Only start if not already running and we're connected
    if (_receiveThread.joinable() || _state != ConnectionState::Connected) {
        return;
    }

    _shouldStop = false;
    _receiveThread = std::thread([this]() { receiveLoop(); });
}

Result<void> UnixSocketConnection::send(const std::vector<uint8_t>& data) {
    return sendInternal(data);
}

Result<void> UnixSocketConnection::sendUnreliable(const std::vector<uint8_t>& data) {
    // Unix sockets are always reliable, so this is the same as send()
    return sendInternal(data);
}

Result<void> UnixSocketConnection::trySend(const std::vector<uint8_t>& data) {
    // Conservative non-blocking API: to avoid partial frame corruption without an internal send queue,
    // we currently do not attempt partial writes. Always report backpressure unless fully supported.
    if (_state != ConnectionState::Connected) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (data.size() > _maxMessageSize) {
        return Result<void>::err(NetworkError::InvalidParameter, "Message too large");
    }
    return Result<void>::err(NetworkError::WouldBlock, "Non-blocking send not yet supported for UnixSocketConnection");
}

Result<void> UnixSocketConnection::sendInternal(const std::vector<uint8_t>& data) {
    if (_state != ConnectionState::Connected) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }

    if (data.size() > _maxMessageSize) {
        return Result<void>::err(NetworkError::InvalidParameter, "Message too large");
    }

    std::lock_guard<std::mutex> lock(_sendMutex);

    // Send flags: use MSG_NOSIGNAL on Linux to prevent SIGPIPE
    int sendFlags = 0;
#ifdef MSG_NOSIGNAL
    sendFlags |= MSG_NOSIGNAL;
#endif

    // Send frame header (message length) with EAGAIN handling
    uint32_t length = static_cast<uint32_t>(data.size());
    uint32_t lengthBE = htonl(length);
    const uint8_t* hdrPtr = reinterpret_cast<const uint8_t*>(&lengthBE);
    size_t hdrSent = 0;
    int retryCount = 0;
    const int MAX_RETRIES = 100;
    ssize_t sent;  // Declare outside both loops

    while (hdrSent < sizeof(lengthBE)) {
        sent = ::send(_socket, hdrPtr + hdrSent, sizeof(lengthBE) - hdrSent, sendFlags);
        if (sent < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // Wait for socket to become writable
                pollfd pfd;
                pfd.fd = _socket;
                pfd.events = POLLOUT;

                int ret = poll(&pfd, 1, _sendPollTimeoutMs);
                if (ret < 0) {
                    return Result<void>::err(NetworkError::ConnectionClosed,
                                             std::string("Poll failed during header send: ") + strerror(errno));
                }
                if (ret == 0) {
                    if (++retryCount > _sendMaxPolls) {
                        ENTROPY_LOG_WARNING("Unix socket send timeout (header)");
                        return Result<void>::err(NetworkError::Timeout, "Send timeout (header)");
                    }
                }
                continue;
            }
            return Result<void>::err(NetworkError::ConnectionClosed,
                                     std::string("Failed to send frame header: ") + strerror(errno));
        }
        hdrSent += static_cast<size_t>(sent);
        retryCount = 0;  // Reset retry count on successful send
    }

    // Send payload with proper EAGAIN handling
    size_t totalSent = 0;
    retryCount = 0;  // Reset for payload send

    while (totalSent < data.size()) {
        sent = ::send(_socket, data.data() + totalSent, data.size() - totalSent, sendFlags);
        if (sent < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // Wait for socket to become writable
                pollfd pfd;
                pfd.fd = _socket;
                pfd.events = POLLOUT;

                int ret = poll(&pfd, 1, _sendPollTimeoutMs);
                if (ret < 0) {
                    ENTROPY_LOG_ERROR(std::string("Poll failed during send: ") + strerror(errno));
                    return Result<void>::err(NetworkError::ConnectionClosed,
                                             std::string("Poll failed during send: ") + strerror(errno));
                }
                if (ret == 0) {
                    if (++retryCount > _sendMaxPolls) {
                        ENTROPY_LOG_WARNING("Unix socket send timeout (payload)");
                        return Result<void>::err(NetworkError::Timeout, "Send timeout");
                    }
                }
                continue;
            }
            ENTROPY_LOG_ERROR(std::string("Failed to send data: ") + strerror(errno));
            return Result<void>::err(NetworkError::ConnectionClosed,
                                     std::string("Failed to send data: ") + strerror(errno));
        }
        totalSent += sent;
        retryCount = 0;  // Reset retry count on successful send
    }

    // Update stats atomically
    _bytesSent.fetch_add(FRAME_HEADER_SIZE + data.size(), std::memory_order_relaxed);
    _messagesSent.fetch_add(1, std::memory_order_relaxed);
    auto now2 = std::chrono::system_clock::now();
    _lastActivityTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now2.time_since_epoch()).count(),
                            std::memory_order_release);

    return Result<void>::ok();
}

void UnixSocketConnection::receiveLoop() {
    std::vector<uint8_t> buffer(65536);
    std::array<uint8_t, FRAME_HEADER_SIZE> header{};
    size_t headerBytesRead = 0;
    std::vector<uint8_t> messageBuffer;
    uint32_t expectedLength = 0;
    bool readingHeader = true;

    while (!_shouldStop && _state == ConnectionState::Connected) {
        ssize_t received = recv(_socket, buffer.data(), buffer.size(), 0);

        if (received < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                // Idle: either no data available yet or interrupted by signal
                if (_recvIdlePollMs >= 0) {
                    // Use poll-based idle strategy if configured
                    pollfd pfd;
                    pfd.fd = _socket;
                    pfd.events = POLLIN;
                    int pret = ::poll(&pfd, 1, _recvIdlePollMs);
                    if (pret < 0) {
                        if (errno == EINTR) {
                            // Interrupted; retry
                            continue;
                        }
                        // Treat other poll errors as transient and retry to avoid spurious failures
                        continue;
                    }
                    // pret == 0: timeout, loop to check stop flag/state; pret > 0: try recv again
                    continue;
                } else {
                    // Default: fixed short sleep to reduce CPU while idle
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
            }
            // Receive error
            _state = ConnectionState::Failed;
            onStateChanged(ConnectionState::Failed);
            return;
        }

        if (received == 0) {
            // Connection closed by peer
            break;
        }

        // Update bytes received atomically
        _bytesReceived.fetch_add(received, std::memory_order_relaxed);
        {
            auto now3 = std::chrono::system_clock::now();
            _lastActivityTime.store(
                std::chrono::duration_cast<std::chrono::milliseconds>(now3.time_since_epoch()).count(),
                std::memory_order_release);
        }

        // Process received data
        size_t offset = 0;
        while (offset < static_cast<size_t>(received)) {
            if (readingHeader) {
                size_t needed = FRAME_HEADER_SIZE - headerBytesRead;
                size_t available = received - offset;
                size_t toCopy = std::min(needed, available);

                memcpy(header.data() + headerBytesRead, buffer.data() + offset, toCopy);
                headerBytesRead += toCopy;
                offset += toCopy;

                if (headerBytesRead == FRAME_HEADER_SIZE) {
                    uint32_t lengthBE;
                    memcpy(&lengthBE, header.data(), sizeof(lengthBE));
                    expectedLength = ntohl(lengthBE);

                    if (expectedLength > _maxMessageSize) {
                        // Invalid message length - protocol error
                        _state = ConnectionState::Failed;
                        onStateChanged(ConnectionState::Failed);
                        return;
                    }

                    headerBytesRead = 0;
                    readingHeader = false;
                }
            } else {
                // Read payload
                size_t needed = expectedLength - messageBuffer.size();
                size_t available = received - offset;
                size_t toCopy = std::min(needed, available);

                if (messageBuffer.empty()) {
                    messageBuffer.reserve(expectedLength);
                }

                messageBuffer.insert(messageBuffer.end(), buffer.begin() + offset, buffer.begin() + offset + toCopy);
                offset += toCopy;

                if (messageBuffer.size() == expectedLength) {
                    // Complete message received
                    _messagesReceived.fetch_add(1, std::memory_order_relaxed);
                    onMessageReceived(std::move(messageBuffer));

                    messageBuffer.clear();
                    readingHeader = true;
                    expectedLength = 0;
                }
            }
        }
    }

    // Connection closed or error
    if (_state == ConnectionState::Connected) {
        _state = ConnectionState::Disconnected;
        onStateChanged(ConnectionState::Disconnected);
    }
}

ConnectionStats UnixSocketConnection::getStats() const {
    // Create snapshot of atomic stats
    ConnectionStats stats;
    stats.bytesSent = _bytesSent.load(std::memory_order_relaxed);
    stats.bytesReceived = _bytesReceived.load(std::memory_order_relaxed);
    stats.messagesSent = _messagesSent.load(std::memory_order_relaxed);
    stats.messagesReceived = _messagesReceived.load(std::memory_order_relaxed);
    stats.connectTime = _connectTime.load(std::memory_order_relaxed);
    stats.lastActivityTime = _lastActivityTime.load(std::memory_order_relaxed);
    return stats;
}

std::optional<PeerProcess> UnixSocketConnection::getPeerProcess() const {
#if defined(__linux__)
    return _peerProcess;
#else
#if defined(__APPLE__)
    // macOS: getsockopt(SOL_LOCAL, LOCAL_PEERPID) on the accepted socket, then proc_pidpath().
    static std::once_flag warnOnce;
    std::call_once(warnOnce, [] {
        ENTROPY_LOG_WARNING(
            "UnixSocketConnection: peer process lookup is not implemented on macOS; system app claims fail closed");
    });
#endif
    return std::nullopt;
#endif
}

}  // namespace EntropyEngine::Networking

#endif  // defined(__unix__) || defined(__APPLE__)
