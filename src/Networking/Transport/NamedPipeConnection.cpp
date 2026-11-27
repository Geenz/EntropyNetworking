/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#ifdef _WIN32

#include "NamedPipeConnection.h"

#include <Crypto/SHA256.h>
#include <Logging/Logger.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <memory>

#include "../Core/ConnectionTypes.h"

namespace EntropyEngine::Networking
{

static constexpr size_t FRAME_HEADER_SIZE = sizeof(uint32_t);

NamedPipeConnection::NamedPipeConnection(std::string pipeName) : _pipeName(normalizePipeName(std::move(pipeName))) {}

NamedPipeConnection::NamedPipeConnection(std::string pipeName, const ConnectionConfig* cfg)
    : _pipeName(normalizePipeName(std::move(pipeName))) {
    if (cfg) {
        _connectTimeoutMs = cfg->connectTimeoutMs;
        _sendPollTimeoutMs = cfg->sendPollTimeoutMs;
        _sendMaxPolls = cfg->sendMaxPolls;
        _recvIdlePollMs = cfg->recvIdlePollMs;
        _maxMessageSize = cfg->maxMessageSize;
    }
}

std::string NamedPipeConnection::normalizePipeName(std::string name) const {
    // If already in Windows pipe format, return as-is
    if (name.starts_with("\\\\.\\pipe\\") || name.starts_with("\\\\?\\pipe\\")) {
        return name;
    }

    // Extract basename from Unix-style path (e.g., "/tmp/foo.sock" -> "foo.sock")
    size_t lastSlash = name.find_last_of("/\\");
    if (lastSlash != std::string::npos) {
        name = name.substr(lastSlash + 1);
    }

    // Remove file extension if present (e.g., "foo.sock" -> "foo")
    size_t lastDot = name.find_last_of('.');
    if (lastDot != std::string::npos) {
        name = name.substr(0, lastDot);
    }

    // Convert to Windows named pipe format
    return "\\\\.\\pipe\\" + name;
}

NamedPipeConnection::NamedPipeConnection(HANDLE connectedPipe, std::string /*peerInfo*/, bool rejectsRemoteClients)
    : _pipe(connectedPipe) {
    _state = ConnectionState::Connected;

    auto now = std::chrono::system_clock::now();
    _connectTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                       std::memory_order_release);
    _lastActivityTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                            std::memory_order_release);

    // NOTE: Receive thread NOT started here!
    // ConnectionManager::adoptConnection() will call startReceiving() AFTER setting callbacks.
    // This prevents race conditions where messages arrive before handlers are registered.

    ULONG clientProcessId = 0;

    if (!GetNamedPipeClientProcessId(connectedPipe, &clientProcessId)) {
        ENTROPY_LOG_WARNING(std::format("NamedPipeConnection: GetNamedPipeClientProcessId failed: {}", GetLastError()));
        return;
    }

    if (rejectsRemoteClients) {
        _contractPeerPid.store(clientProcessId, std::memory_order_relaxed);
    }

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, clientProcessId);

    if (process == nullptr) {
        ENTROPY_LOG_WARNING(std::format("NamedPipeConnection: OpenProcess failed: {}", GetLastError()));
        return;
    }

    // The client still holding the pipe proves the opened process is not a reused id
    if (!PeekNamedPipe(connectedPipe, nullptr, 0, nullptr, nullptr, nullptr)) {
        ENTROPY_LOG_WARNING(std::format("NamedPipeConnection: PeekNamedPipe failed: {}", GetLastError()));
        CloseHandle(process);
        return;
    }

    std::wstring widePath(32768, L'\0');
    DWORD length = static_cast<DWORD>(widePath.size());

    if (!QueryFullProcessImageNameW(process, 0, widePath.data(), &length)) {
        ENTROPY_LOG_WARNING(std::format("NamedPipeConnection: QueryFullProcessImageNameW failed: {}", GetLastError()));
        CloseHandle(process);
        return;
    }

    CloseHandle(process);
    widePath.resize(length);

    std::string path;
    int utf8Size = WideCharToMultiByte(CP_UTF8, 0, widePath.c_str(), -1, nullptr, 0, nullptr, nullptr);

    if (utf8Size > 0) {
        path.resize(static_cast<size_t>(utf8Size - 1));
        WideCharToMultiByte(CP_UTF8, 0, widePath.c_str(), -1, path.data(), utf8Size, nullptr, nullptr);
    }

    if (path.empty()) {
        ENTROPY_LOG_WARNING(std::format("NamedPipeConnection: WideCharToMultiByte failed: {}", GetLastError()));
        return;
    }

    _peerProcess = PeerProcess{static_cast<uint32_t>(clientProcessId), std::move(path)};
}

NamedPipeConnection::~NamedPipeConnection() {
    shutdownCallbacks();
    (void)disconnect();
}

std::wstring NamedPipeConnection::toWide(const std::string& s) const {
    if (s.empty()) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring w;
    w.resize(static_cast<size_t>(len - 1));
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), len);
    return w;
}

Result<void> NamedPipeConnection::connect() {
    if (_state != ConnectionState::Disconnected) {
        return Result<void>::err(NetworkError::InvalidParameter, "Already connected or connecting");
    }

    _state = ConnectionState::Connecting;
    onStateChanged(ConnectionState::Connecting);
    ENTROPY_LOG_INFO(std::string("Connecting to pipe ") + _pipeName);

    std::wstring wname = toWide(_pipeName);

    using Clock = std::chrono::steady_clock;
    const bool hasDeadline = _connectTimeoutMs > 0;
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(_connectTimeoutMs, 0));
    DWORD waitError = ERROR_SEM_TIMEOUT;
    HANDLE openedPipe = INVALID_HANDLE_VALUE;
    for (;;) {
        DWORD waitMs = NMPWAIT_WAIT_FOREVER;
        if (hasDeadline) {
            const auto remaining = deadline - Clock::now();
            if (remaining <= Clock::duration::zero()) {
                break;
            }

            waitMs = static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count());
        }

        if (!WaitNamedPipeW(wname.c_str(), waitMs)) {
            waitError = GetLastError();
            break;
        }

        if (hasDeadline && Clock::now() >= deadline) {
            break;
        }

        openedPipe = CreateFileW(wname.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        if (openedPipe != INVALID_HANDLE_VALUE) {
            if (hasDeadline && Clock::now() >= deadline) {
                CloseHandle(openedPipe);
                openedPipe = INVALID_HANDLE_VALUE;
            }

            break;
        }

        const DWORD openError = GetLastError();
        if (openError != ERROR_PIPE_BUSY) {
            _state = ConnectionState::Failed;
            onStateChanged(ConnectionState::Failed);
            ENTROPY_LOG_ERROR(std::format("CreateFileW on pipe failed: {}", openError));
            return Result<void>::err(NetworkError::ConnectionClosed, std::format("CreateFile on pipe failed: {}", openError));
        }

        if (hasDeadline && Clock::now() >= deadline) {
            break;
        }

        ENTROPY_LOG_DEBUG("NamedPipeConnection: Another client claimed the available pipe instance, retrying");
    }

    if (openedPipe == INVALID_HANDLE_VALUE) {
        _state = ConnectionState::Failed;
        onStateChanged(ConnectionState::Failed);
        ENTROPY_LOG_ERROR(std::format("WaitNamedPipeW failed: {}", waitError));
        return Result<void>::err(NetworkError::ConnectionClosed, std::format("WaitNamedPipe failed: {}", waitError));
    }

    _pipe = openedPipe;

    // Set to byte mode and blocking
    DWORD mode = PIPE_READMODE_BYTE | PIPE_WAIT;
    if (!SetNamedPipeHandleState(_pipe, &mode, nullptr, nullptr)) {
        DWORD err = GetLastError();
        CloseHandle(_pipe);
        _pipe = INVALID_HANDLE_VALUE;
        _state = ConnectionState::Failed;
        onStateChanged(ConnectionState::Failed);
        ENTROPY_LOG_ERROR("SetNamedPipeHandleState failed: " + std::to_string(err));
        return Result<void>::err(NetworkError::ConnectionClosed,
                                 "SetNamedPipeHandleState failed: " + std::to_string(err));
    }

    ULONG serverProcessId = 0;

    if (!GetNamedPipeServerProcessId(_pipe, &serverProcessId)) {
        ENTROPY_LOG_WARNING(std::format("NamedPipeConnection: GetNamedPipeServerProcessId failed: {}", GetLastError()));
    }

    _contractPeerPid.store(serverProcessId, std::memory_order_relaxed);
    _state = ConnectionState::Connected;
    onStateChanged(ConnectionState::Connected);

    auto now = std::chrono::system_clock::now();
    _connectTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                       std::memory_order_release);
    _lastActivityTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                            std::memory_order_release);

    _shouldStop = false;
    _receiveThread = std::thread([this]() { receiveLoop(); });

    return Result<void>::ok();
}

Result<std::array<uint8_t, 32>> NamedPipeConnection::contractChannelBinding(bool localIsPresenter) const {
    if (!isConnected()) {
        return Result<std::array<uint8_t, 32>>::err(NetworkError::ConnectionClosed, "Named pipe is not connected");
    }

    uint32_t presenterPid = GetCurrentProcessId();
    uint32_t receiverPid = _contractPeerPid.load(std::memory_order_relaxed);

    if (receiverPid == 0) {
        return Result<std::array<uint8_t, 32>>::err(NetworkError::HandshakeFailed, "Local named pipe peer PID unavailable");
    }

    if (!localIsPresenter) {
        std::swap(presenterPid, receiverPid);
    }

    Core::Crypto::SHA256 binding(std::format("Volary contract channel v1:windows-named-pipe:{}:{}",
                                             presenterPid, receiverPid));
    return Result<std::array<uint8_t, 32>>::ok(binding.getDigest());
}

Result<void> NamedPipeConnection::disconnect() {
    _shouldStop = true;

    // Cancel any blocking I/O operations to allow receive thread to exit
    if (_pipe != INVALID_HANDLE_VALUE) {
        CancelIoEx(_pipe, nullptr);
    }

    if (_receiveThread.joinable()) {
        _receiveThread.join();
    }

    if (_state == ConnectionState::Disconnected) {
        if (_pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(_pipe);
            _pipe = INVALID_HANDLE_VALUE;
        }
        return Result<void>::ok();
    }

    _state = ConnectionState::Disconnecting;
    onStateChanged(ConnectionState::Disconnecting);

    if (_pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(_pipe);
        _pipe = INVALID_HANDLE_VALUE;
    }

    _state = ConnectionState::Disconnected;
    onStateChanged(ConnectionState::Disconnected);
    return Result<void>::ok();
}

void NamedPipeConnection::startReceiving() {
    // Only start if not already running and we're connected
    if (_receiveThread.joinable() || _state != ConnectionState::Connected) {
        return;
    }

    _shouldStop = false;
    _receiveThread = std::thread([this]() { receiveLoop(); });
}

Result<void> NamedPipeConnection::send(const std::vector<uint8_t>& data) {
    return sendInternal(data);
}

Result<void> NamedPipeConnection::sendUnreliable(const std::vector<uint8_t>& data) {
    // Named pipes are reliable; same as send
    return sendInternal(data);
}

Result<void> NamedPipeConnection::trySend(const std::vector<uint8_t>& data) {
    if (_state != ConnectionState::Connected) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (data.size() > _maxMessageSize) {
        return Result<void>::err(NetworkError::InvalidParameter, "Message too large");
    }
    return Result<void>::err(NetworkError::WouldBlock, "Non-blocking send not yet supported for NamedPipeConnection");
}

Result<void> NamedPipeConnection::sendInternal(const std::vector<uint8_t>& data) {
    if (_state != ConnectionState::Connected) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Not connected");
    }
    if (data.size() > _maxMessageSize) {
        return Result<void>::err(NetworkError::InvalidParameter, "Message too large");
    }

    std::lock_guard<std::mutex> lock(_sendMutex);

    const auto closeEvent = [](void* handle) {
        CloseHandle(handle);
    };
    std::unique_ptr<void, decltype(closeEvent)> event(CreateEventW(nullptr, TRUE, FALSE, nullptr), closeEvent);

    if (!event) {
        const DWORD error = GetLastError();
        return Result<void>::err(NetworkError::ConnectionClosed,
                                 "CreateEvent failed for pipe write: " + std::to_string(error));
    }

    // Build frame header (native byte order - local IPC only)
    uint32_t len = static_cast<uint32_t>(data.size());

    // Write header with overlapped I/O
    OVERLAPPED ovh{};
    ovh.hEvent = event.get();

    DWORD written = 0;
    BOOL ok = WriteFile(_pipe, &len, sizeof(len), &written, &ovh);
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            DWORD bytes = 0;
            if (!GetOverlappedResult(_pipe, &ovh, &bytes, TRUE)) {
                DWORD e2 = GetLastError();
                if (e2 == ERROR_BROKEN_PIPE || e2 == ERROR_OPERATION_ABORTED) {
                    if (_state.exchange(ConnectionState::Disconnected) != ConnectionState::Disconnected) {
                        onStateChanged(ConnectionState::Disconnected);
                    }
                }
                return Result<void>::err(NetworkError::ConnectionClosed, "Header write failed: " + std::to_string(e2));
            }
            written = bytes;
        } else {
            if (err == ERROR_BROKEN_PIPE || err == ERROR_OPERATION_ABORTED) {
                if (_state.exchange(ConnectionState::Disconnected) != ConnectionState::Disconnected) {
                    onStateChanged(ConnectionState::Disconnected);
                }
            }
            return Result<void>::err(NetworkError::ConnectionClosed, "Write header failed: " + std::to_string(err));
        }
    }
    if (written != sizeof(len)) {
        return Result<void>::err(NetworkError::ConnectionClosed, "Short header write");
    }

    // Write body in chunks with overlapped I/O
    size_t total = 0;
    const uint8_t* ptr = data.data();
    while (total < data.size()) {
        DWORD toWrite = static_cast<DWORD>(std::min<size_t>(data.size() - total, 64 * 1024));
        OVERLAPPED ov{};
        ov.hEvent = event.get();
        written = 0;
        ok = WriteFile(_pipe, ptr + total, toWrite, &written, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                DWORD bytes = 0;
                if (!GetOverlappedResult(_pipe, &ov, &bytes, TRUE)) {
                    DWORD e2 = GetLastError();
                    if (e2 == ERROR_BROKEN_PIPE || e2 == ERROR_OPERATION_ABORTED) {
                        if (_state.exchange(ConnectionState::Disconnected) != ConnectionState::Disconnected) {
                            onStateChanged(ConnectionState::Disconnected);
                        }
                    }
                    return Result<void>::err(NetworkError::ConnectionClosed,
                                             "Body write failed: " + std::to_string(e2));
                }
                written = bytes;
            } else {
                if (err == ERROR_BROKEN_PIPE || err == ERROR_OPERATION_ABORTED) {
                    if (_state.exchange(ConnectionState::Disconnected) != ConnectionState::Disconnected) {
                        onStateChanged(ConnectionState::Disconnected);
                    }
                }
                return Result<void>::err(NetworkError::ConnectionClosed, "Write body failed: " + std::to_string(err));
            }
        }
        if (written == 0) {
            return Result<void>::err(NetworkError::ConnectionClosed, "Zero bytes written to pipe body");
        }
        total += written;
    }

    auto now = std::chrono::system_clock::now();
    _lastActivityTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                            std::memory_order_release);
    _bytesSent.fetch_add(sizeof(len) + data.size(), std::memory_order_relaxed);
    _messagesSent.fetch_add(1, std::memory_order_relaxed);

    return Result<void>::ok();
}

void NamedPipeConnection::receiveLoop() {
    const auto closeEvent = [](void* handle) {
        CloseHandle(handle);
    };
    std::unique_ptr<void, decltype(closeEvent)> event(CreateEventW(nullptr, TRUE, FALSE, nullptr), closeEvent);

    if (!event) {
        const DWORD error = GetLastError();
        ENTROPY_LOG_WARNING("CreateEvent failed for pipe read: " + std::to_string(error));
    }

    while (event && !_shouldStop.load(std::memory_order_acquire)) {
        // Read header (native byte order - local IPC only) with overlapped I/O
        uint32_t len = 0;
        OVERLAPPED ovh{};
        ovh.hEvent = event.get();
        DWORD read = 0;
        BOOL ok = ReadFile(_pipe, &len, sizeof(len), &read, &ovh);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                DWORD bytes = 0;
                if (!GetOverlappedResult(_pipe, &ovh, &bytes, TRUE)) {
                    DWORD e2 = GetLastError();
                    if (e2 == ERROR_BROKEN_PIPE) {
                        _state = ConnectionState::Disconnected;
                        onStateChanged(ConnectionState::Disconnected);
                    }
                    break;
                }
                read = bytes;
            } else if (err == ERROR_BROKEN_PIPE) {
                _state = ConnectionState::Disconnected;
                onStateChanged(ConnectionState::Disconnected);
                break;
            } else if (err == ERROR_OPERATION_ABORTED) {
                break;
            } else {
                ENTROPY_LOG_WARNING("ReadFile header failed: " + std::to_string(err));
                break;
            }
        }
        if (read != sizeof(len)) {
            break;
        }

        if (len > _maxMessageSize) {
            ENTROPY_LOG_WARNING("Received message too large on pipe");
            break;
        }

        std::vector<uint8_t> buffer(len);
        size_t total = 0;
        while (total < len) {
            DWORD toRead = static_cast<DWORD>(std::min<size_t>(len - total, 64 * 1024));
            OVERLAPPED ov{};
            ov.hEvent = event.get();
            read = 0;
            ok = ReadFile(_pipe, buffer.data() + total, toRead, &read, &ov);
            if (!ok) {
                DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    DWORD bytes = 0;
                    if (!GetOverlappedResult(_pipe, &ov, &bytes, TRUE)) {
                        DWORD e2 = GetLastError();
                        if (e2 == ERROR_OPERATION_ABORTED) {
                            // shutdown/cancel
                            break;
                        }
                        ENTROPY_LOG_WARNING("ReadFile body failed: " + std::to_string(e2));
                        break;
                    }
                    read = bytes;
                } else if (err == ERROR_OPERATION_ABORTED) {
                    break;
                } else {
                    ENTROPY_LOG_WARNING("ReadFile body failed: " + std::to_string(err));
                    break;
                }
            }
            if (read == 0) {
                break;
            }
            total += read;
        }
        if (total != len) {
            // Incomplete frame; treat as disconnect
            break;
        }

        auto now = std::chrono::system_clock::now();
        _lastActivityTime.store(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count(),
                                std::memory_order_release);
        _bytesReceived.fetch_add(FRAME_HEADER_SIZE + len, std::memory_order_relaxed);
        _messagesReceived.fetch_add(1, std::memory_order_relaxed);

        onMessageReceived(std::move(buffer));
    }

    // Emit Disconnected if we exited abnormally (not via shouldStop)
    if (!_shouldStop.load(std::memory_order_acquire)) {
        _state = ConnectionState::Disconnected;
        onStateChanged(ConnectionState::Disconnected);
    }
}

ConnectionStats NamedPipeConnection::getStats() const {
    ConnectionStats s{};
    s.bytesSent = _bytesSent.load(std::memory_order_relaxed);
    s.bytesReceived = _bytesReceived.load(std::memory_order_relaxed);
    s.messagesSent = _messagesSent.load(std::memory_order_relaxed);
    s.messagesReceived = _messagesReceived.load(std::memory_order_relaxed);
    s.connectTime = _connectTime.load(std::memory_order_relaxed);
    s.lastActivityTime = _lastActivityTime.load(std::memory_order_relaxed);
    return s;
}

}  // namespace EntropyEngine::Networking

#endif  // _WIN32
