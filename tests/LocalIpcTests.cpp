/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2025 Jonathan "Geenz" Goodman
 * This file is part of the Entropy Networking project.
 */

#include <gtest/gtest.h>

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#include "../src/Networking/Transport/ConnectionManager.h"
#include "../src/Networking/Transport/LocalServer.h"

#if defined(_WIN32)
#include <windows.h>
#include <aclapi.h>

#include <array>
#include <chrono>
#include <format>
#include <latch>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <system_error>
#endif

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>

using namespace EntropyEngine::Networking;

#if defined(_WIN32)
TEST(LocalIpcOwnerOnly, BothPipeInstancesGrantOnlyCurrentUser) {
    const std::wstring endpoint = L"\\\\.\\pipe\\entropy-owner-" + std::to_wstring(GetCurrentProcessId());
    const std::string narrowEndpoint(endpoint.begin(), endpoint.end());
    LocalServerConfig config;
    config.ownerOnly = true;
    ConnectionManager manager(8);
    auto server = createLocalServer(&manager, narrowEndpoint, config);
    ASSERT_TRUE(server->listen().success());

    HANDLE token = nullptr;
    ASSERT_TRUE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token));
    DWORD tokenSize = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &tokenSize);
    std::vector<unsigned char> tokenBytes(tokenSize);
    ASSERT_TRUE(GetTokenInformation(token, TokenUser, tokenBytes.data(), tokenSize, &tokenSize));
    CloseHandle(token);
    auto* user = reinterpret_cast<TOKEN_USER*>(tokenBytes.data());

    const auto inspect = [&](HANDLE pipe) {
        PACL dacl = nullptr;
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        ASSERT_EQ(GetSecurityInfo(pipe, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl,
                                  nullptr, &descriptor), ERROR_SUCCESS);
        ASSERT_NE(dacl, nullptr);
        ACL_SIZE_INFORMATION info{};
        ASSERT_TRUE(GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation));
        EXPECT_EQ(info.AceCount, 1u);
        void* entry = nullptr;
        ASSERT_TRUE(GetAce(dacl, 0, &entry));
        auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(entry);
        EXPECT_EQ(ace->Header.AceType, ACCESS_ALLOWED_ACE_TYPE);
        EXPECT_TRUE(EqualSid(&ace->SidStart, user->User.Sid));
        LocalFree(descriptor);
    };

    HANDLE first = CreateFileW(endpoint.c_str(), GENERIC_READ | GENERIC_WRITE | READ_CONTROL, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(first, INVALID_HANDLE_VALUE);
    inspect(first);
    auto accepted = server->accept();
    ASSERT_TRUE(accepted.valid());
    HANDLE second = CreateFileW(endpoint.c_str(), GENERIC_READ | GENERIC_WRITE | READ_CONTROL, 0, nullptr,
                                OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(second, INVALID_HANDLE_VALUE);
    inspect(second);
    CloseHandle(first);
    CloseHandle(second);
    accepted.close();
    server->close();
}
#endif

#if defined(__linux__)
TEST(LocalIpcOwnerOnly, PrivateSocketDoesNotReplaceExistingEndpoint) {
    char directory[] = "/tmp/entropy-owner-ipc-XXXXXX";
    ASSERT_NE(::mkdtemp(directory), nullptr);
    const std::string endpoint = std::string(directory) + "/socket";
    LocalServerConfig config;
    config.ownerOnly = true;
    ConnectionManager manager(8);
    auto server = createLocalServer(&manager, endpoint, config);
    ASSERT_TRUE(server->listen().success());
    struct stat info{};
    ASSERT_EQ(::lstat(endpoint.c_str(), &info), 0);
    EXPECT_TRUE(S_ISSOCK(info.st_mode));
    EXPECT_EQ(info.st_mode & 0777, 0600);
    auto second = createLocalServer(&manager, endpoint, config);
    EXPECT_FALSE(second->listen().success());
    ASSERT_EQ(::lstat(endpoint.c_str(), &info), 0);
    EXPECT_TRUE(server->close().success());
    EXPECT_NE(::lstat(endpoint.c_str(), &info), 0);
    EXPECT_EQ(::rmdir(directory), 0);
}
#endif

namespace {

// Connects a client to a local server in this process and reads the peer process from both ends.
bool connectAndReadPeers(const std::string& endpoint,
                         std::optional<PeerProcess>& clientPeer,
                         std::optional<PeerProcess>& acceptedPeer,
                         bool* acceptedPeerFileIsSelf = nullptr) {
    ConnectionManager serverMgr(8);
    auto server = createLocalServer(&serverMgr, endpoint);

    if (!server->listen().success()) {
        return false;
    }

    std::atomic<bool> accepted{false};
    std::atomic<bool> stop{false};
    std::optional<PeerProcess> serverSidePeer;

    std::thread serverThread([&]() {
        auto conn = server->accept();
        if (!conn.valid()) {
            return;
        }

        serverSidePeer = conn.getPeerProcess();

#if defined(__linux__)
        if (acceptedPeerFileIsSelf != nullptr && serverSidePeer.has_value() &&
            !serverSidePeer->verificationPath.empty()) {
            std::error_code error;
            bool equivalent = std::filesystem::equivalent(serverSidePeer->verificationPath, "/proc/self/exe", error);

            if (error) {
                equivalent = false;
            }

            *acceptedPeerFileIsSelf = equivalent;
        }
#endif

        accepted.store(true, std::memory_order_release);

        for (int poll = 0; poll < 500 && !stop.load(std::memory_order_acquire) && conn.isConnected(); ++poll) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        (void)conn.close();
        (void)server->close();
    });

    ConnectionManager clientMgr(8);
    auto client = clientMgr.openLocalConnection(endpoint);
    bool connected = client.valid() && client.connect().success();

    for (int poll = 0; connected && poll < 300 && !client.isConnected(); ++poll) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    for (int poll = 0; connected && poll < 300 && !accepted.load(std::memory_order_acquire); ++poll) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    bool success = connected && client.isConnected() && accepted.load(std::memory_order_acquire);

    if (success) {
        clientPeer = client.getPeerProcess();
        acceptedPeer = serverSidePeer;
    }

    if (client.valid()) {
        (void)client.disconnect();
    }

    stop.store(true, std::memory_order_release);

    if (!success) {
        (void)server->close();
    }

    if (serverThread.joinable()) {
        serverThread.join();
    }

    return success;
}

}  // namespace

// Platform-agnostic integration test for local IPC using LocalServer + ConnectionManager
// Uses Unix domain sockets on Unix/macOS, Named Pipes on Windows
TEST(LocalIpcTests, LocalServerClientEcho) {
    // Platform-agnostic endpoint - normalization handled by implementation
    // Unix: /tmp/entropy_test_local.sock
    // Windows: \\.\pipe\entropy_test_local
    const std::string endpoint = "/tmp/entropy_test_local.sock";

    // Server setup
    ConnectionManager serverMgr(8);
    auto server = createLocalServer(&serverMgr, endpoint);
    auto listenRes = server->listen();
    ASSERT_TRUE(listenRes.success()) << listenRes.errorMessage;

    std::atomic<bool> serverAccepted{false};
    std::atomic<bool> serverStop{false};
#if defined(_WIN32) || defined(__linux__)
    std::optional<Result<std::array<uint8_t, 32>>> serverBinding;
#endif

    std::thread serverThread([&]() {
        auto conn = server->accept();
        if (!conn.valid()) {
            return;  // accept failed
        }

#if defined(_WIN32) || defined(__linux__)
        if (auto* connection = serverMgr.getConnectionPointer(conn)) {
            serverBinding = connection->contractChannelBinding(false);
        }
#endif

        serverAccepted = true;

        // Echo handler
        conn.setMessageCallback([conn](const std::vector<uint8_t>& data) mutable {
            std::string s(data.begin(), data.end());
            std::string response = std::string("Echo: ") + s;
            std::vector<uint8_t> resp(response.begin(), response.end());
            (void)conn.send(resp);
        });

        // Send a welcome message
        {
            std::string welcome = "WELCOME";
            std::vector<uint8_t> w(welcome.begin(), welcome.end());
            (void)conn.send(w);
        }

        // Wait for client to disconnect
        for (int i = 0; i < 500 && !serverStop.load(std::memory_order_acquire) && conn.isConnected(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        (void)conn.close();
        (void)server->close();
    });

    // Client
    ConnectionManager clientMgr(8);
    auto client = clientMgr.openLocalConnection(endpoint);
    ASSERT_TRUE(client.valid());

    std::atomic<bool> gotWelcome{false};
    std::atomic<bool> gotEcho{false};

    client.setMessageCallback([&](const std::vector<uint8_t>& data) {
        std::string msg(data.begin(), data.end());
        if (msg == "WELCOME") {
            gotWelcome = true;
        }
        if (msg == "Echo: ping") {
            gotEcho = true;
        }
    });

    auto r = client.connect();
    ASSERT_TRUE(r.success()) << r.errorMessage;

    // Wait for connected state (up to 3s)
    for (int i = 0; i < 300 && !client.isConnected(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(client.isConnected());

    // Ensure server accepted
    for (int i = 0; i < 50 && !serverAccepted.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(serverAccepted.load());

#if defined(_WIN32) || defined(__linux__)
    auto* connection = clientMgr.getConnectionPointer(client);
    EXPECT_NE(connection, nullptr);
    EXPECT_TRUE(serverBinding.has_value());

    if (connection && serverBinding) {
        const auto clientBinding = connection->contractChannelBinding(true);
        EXPECT_TRUE(clientBinding.success()) << clientBinding.errorMessage;
        EXPECT_TRUE(serverBinding->success()) << serverBinding->errorMessage;

        if (clientBinding.success() && serverBinding->success()) {
            EXPECT_EQ(clientBinding.value, serverBinding->value);
        }
    }
#endif

    // Send a ping and wait for echo
    {
        std::string ping = "ping";
        std::vector<uint8_t> data(ping.begin(), ping.end());
        auto sr = client.send(data);
        ASSERT_TRUE(sr.success()) << sr.errorMessage;
    }

    // Wait up to 1s for both messages
    for (int i = 0; i < 100 && !(gotWelcome.load() && gotEcho.load()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_TRUE(gotWelcome.load());
    EXPECT_TRUE(gotEcho.load());

    // Stats sanity
    auto stats = client.getStats();
    EXPECT_GT(stats.bytesSent, 0u);
    EXPECT_GT(stats.bytesReceived, 0u);
    EXPECT_GE(stats.messagesSent, 1u);
    EXPECT_GE(stats.messagesReceived, 1u);

    // Shutdown
    (void)client.disconnect();
    serverStop.store(true, std::memory_order_release);
    if (serverThread.joinable()) serverThread.join();
}

// Extended coverage: large payload transfer
TEST(LocalIpcTests, LargePayloadRoundTrip) {
    const std::string endpoint = "/tmp/entropy_test_local.sock";

    // Server
    ConnectionManager serverMgr(8);
    auto server = createLocalServer(&serverMgr, endpoint);
    ASSERT_TRUE(server->listen().success());

    std::atomic<bool> serverAccepted{false};
    std::atomic<bool> gotLarge{false};
    std::atomic<bool> stop{false};

    std::thread st([&] {
        auto conn = server->accept();
        if (!conn.valid()) return;
        serverAccepted = true;
        conn.setMessageCallback([&](const std::vector<uint8_t>& d) {
            if (d.size() >= (1u << 20)) {
                gotLarge = true;
                const char* ok = "OK";
                (void)conn.send(std::vector<uint8_t>(ok, ok + 2));
            }
        });
        for (int i = 0; i < 600 && !stop.load() && conn.isConnected(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        (void)conn.close();
        (void)server->close();
    });

    // Client
    ConnectionManager clientMgr(8);
    auto client = clientMgr.openLocalConnection(endpoint);
    ASSERT_TRUE(client.valid());

    std::atomic<bool> gotAck{false};
    client.setMessageCallback([&](const std::vector<uint8_t>& d) {
        std::string s(d.begin(), d.end());
        if (s == "OK") gotAck = true;
    });

    ASSERT_TRUE(client.connect().success());
    for (int i = 0; i < 300 && !client.isConnected(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_TRUE(client.isConnected());
    for (int i = 0; i < 100 && !serverAccepted.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_TRUE(serverAccepted.load());

    // Prepare 2 MiB payload
    const size_t size = 2u * 1024u * 1024u;
    std::vector<uint8_t> payload(size);
    for (size_t i = 0; i < size; ++i) payload[i] = static_cast<uint8_t>(i & 0xFF);

    auto sr = client.send(payload);
    ASSERT_TRUE(sr.success()) << sr.errorMessage;

    for (int i = 0; i < 400 && !gotAck.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_TRUE(gotAck.load());
    EXPECT_TRUE(gotLarge.load());

    auto stats = client.getStats();
    EXPECT_GE(stats.bytesSent, size + 4u);
    EXPECT_GE(stats.messagesSent, 1u);

    (void)client.disconnect();
    stop.store(true);
    if (st.joinable()) st.join();
}

// Extended coverage: multiple back-to-back frames
TEST(LocalIpcTests, MultipleBackToBackFrames) {
    const std::string endpoint = "/tmp/entropy_test_local.sock";

    ConnectionManager serverMgr(8);
    auto server = createLocalServer(&serverMgr, endpoint);
    ASSERT_TRUE(server->listen().success());

    std::atomic<int> receivedCount{0};
    std::atomic<bool> accepted{false};
    std::atomic<bool> stop{false};

    std::thread st([&] {
        auto conn = server->accept();
        if (!conn.valid()) return;
        accepted = true;
        conn.setMessageCallback([&](const std::vector<uint8_t>& d) {
            (void)d;
            receivedCount.fetch_add(1);
        });
        for (int i = 0; i < 400 && !stop.load() && conn.isConnected(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        (void)conn.close();
        (void)server->close();
    });

    ConnectionManager clientMgr(8);
    auto client = clientMgr.openLocalConnection(endpoint);
    ASSERT_TRUE(client.valid());
    ASSERT_TRUE(client.connect().success());
    for (int i = 0; i < 300 && !client.isConnected(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_TRUE(client.isConnected());
    for (int i = 0; i < 100 && !accepted.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_TRUE(accepted.load());

    // Send 5 small messages rapidly
    for (int i = 0; i < 5; ++i) {
        std::string msg = "m" + std::to_string(i);
        std::vector<uint8_t> v(msg.begin(), msg.end());
        auto r = client.send(v);
        ASSERT_TRUE(r.success()) << r.errorMessage;
    }

    for (int i = 0; i < 200 && receivedCount.load() < 5; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_EQ(receivedCount.load(), 5);

    (void)client.disconnect();
    stop.store(true);
    if (st.joinable()) st.join();
}

// Extended coverage: shutdown during accept should not deadlock
TEST(LocalIpcTests, ShutdownDuringAccept) {
    const std::string endpoint = "/tmp/entropy_test_local.sock";

    ConnectionManager serverMgr(8);
    auto server = createLocalServer(&serverMgr, endpoint);
    ASSERT_TRUE(server->listen().success());

    std::atomic<bool> acceptReturned{false};
    std::atomic<bool> accepted{false};

    std::thread st([&] {
        auto conn = server->accept();
        accepted = conn.valid();
        acceptReturned = true;
    });

    // Give accept a moment to start
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Close server while accept is pending
    auto cr = server->close();
    ASSERT_TRUE(cr.success()) << cr.errorMessage;

    // Wait up to ~2s for accept to unwind
    for (int i = 0; i < 200 && !acceptReturned.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_TRUE(acceptReturned.load());
    EXPECT_FALSE(accepted.load());

    if (st.joinable()) st.join();
}

// Extended coverage: peer disconnect immediately after connect
TEST(LocalIpcTests, PeerDisconnectEarly) {
    const std::string endpoint = "/tmp/entropy_test_local.sock";

    ConnectionManager serverMgr(8);
    auto server = createLocalServer(&serverMgr, endpoint);
    ASSERT_TRUE(server->listen().success());

    std::atomic<bool> serverAccepted{false};
    std::atomic<bool> serverObservedClose{false};

    std::thread st([&] {
        auto conn = server->accept();
        if (!conn.valid()) return;
        serverAccepted = true;
        conn.setMessageCallback([&](const std::vector<uint8_t>&) { /* no-op */ });
        // Poll until the connection reports disconnected
        for (int i = 0; i < 300 && conn.isConnected(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        serverObservedClose = !conn.isConnected();
        (void)conn.close();
        (void)server->close();
    });

    // Client connects and immediately disconnects
    ConnectionManager clientMgr(8);
    auto client = clientMgr.openLocalConnection(endpoint);
    ASSERT_TRUE(client.valid());
    ASSERT_TRUE(client.connect().success());
    for (int i = 0; i < 200 && !client.isConnected(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_TRUE(client.isConnected());
    (void)client.disconnect();

    for (int i = 0; i < 300 && !serverAccepted.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_TRUE(serverAccepted.load());

    for (int i = 0; i < 300 && !serverObservedClose.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_TRUE(serverObservedClose.load());

    if (st.joinable()) st.join();
}

// Client-side connections never report a peer process
TEST(LocalIpcTests, ClientSideReportsNoPeer) {
    std::optional<PeerProcess> clientPeer;
    std::optional<PeerProcess> acceptedPeer;

    ASSERT_TRUE(connectAndReadPeers("/tmp/entropy_test_local.sock", clientPeer, acceptedPeer));
    EXPECT_FALSE(clientPeer.has_value());
}

#if defined(_WIN32)

TEST(LocalIpcTests, NamedPipeConcurrentClientsWaitForAvailableInstances) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    constexpr size_t CLIENT_COUNT = 4;
    constexpr size_t ROUND_COUNT = 8;

    for (size_t round = 0; round < ROUND_COUNT; ++round) {
        SCOPED_TRACE(round);
        const auto endpoint = std::format("/tmp/entropy_pipe_contention_{}_{}.sock", GetCurrentProcessId(), round);
        ConnectionConfig config;
        config.type = ConnectionType::Local;
        config.endpoint = endpoint;
        config.connectTimeoutMs = 1500;

        std::atomic<size_t> starting{0};
        std::atomic<size_t> connected{0};
        std::atomic<size_t> finished{0};
        std::atomic<bool> reportedFailure{false};
        std::array<Result<void>, CLIENT_COUNT> results{};
        ConnectionManager serverManager(8);
        ConnectionManager clientManager(8);
        auto server = createLocalServer(&serverManager, endpoint);
        ASSERT_TRUE(server->listen().success());

        auto holder = clientManager.openConnection(config);
        ASSERT_TRUE(holder.valid());
        ASSERT_TRUE(holder.connect().success());

        std::array<ConnectionHandle, CLIENT_COUNT> clients;
        for (auto& client : clients) {
            client = clientManager.openConnection(config);
            ASSERT_TRUE(client.valid());
            client.setStateCallback([&](ConnectionState state) {
                if (state == ConnectionState::Connecting) {
                    ++starting;
                } else if (state == ConnectionState::Failed) {
                    reportedFailure = true;
                }
            });
        }

        std::latch releaseClients(1);
        std::array<std::jthread, CLIENT_COUNT> workers;
        for (size_t index = 0; index < CLIENT_COUNT; ++index) {
            workers[index] = std::jthread([&, index] {
                releaseClients.wait();
                results[index] = clients[index].connect();
                if (results[index].success()) {
                    ++connected;
                }

                ++finished;
            });
        }

        const auto deadline = Clock::now() + 2s;
        releaseClients.count_down();
        while (starting < CLIENT_COUNT && Clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }

        // Give the started clients a chance to wait on the same occupied instance.
        std::this_thread::sleep_for(25ms);
        const bool holderAccepted = server->accept().valid();
        size_t accepted = 0;
        while (holderAccepted && Clock::now() < deadline) {
            if (accepted < connected) {
                if (!server->accept().valid()) {
                    break;
                }

                ++accepted;
            } else if (finished == CLIENT_COUNT) {
                if (accepted == connected) {
                    break;
                }
            } else {
                std::this_thread::sleep_for(1ms);
            }
        }

        for (auto& worker : workers) {
            worker.join();
        }

        ASSERT_TRUE(holderAccepted);
        EXPECT_EQ(starting.load(), CLIENT_COUNT);
        for (size_t index = 0; index < CLIENT_COUNT; ++index) {
            EXPECT_TRUE(results[index].success()) << "client " << index << ": " << results[index].errorMessage;
        }

        ASSERT_EQ(accepted, CLIENT_COUNT);
        EXPECT_FALSE(reportedFailure.load());
    }
}

TEST(LocalIpcTests, NamedPipeOccupiedConnectionTimesOut) {
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto endpoint = std::format("/tmp/entropy_pipe_timeout_{}.sock", GetCurrentProcessId());
    ConnectionManager serverManager(8);
    ConnectionManager clientManager(8);
    auto server = createLocalServer(&serverManager, endpoint);
    ASSERT_TRUE(server->listen().success());

    auto holder = clientManager.openLocalConnection(endpoint);
    ASSERT_TRUE(holder.valid());
    ASSERT_TRUE(holder.connect().success());

    ConnectionConfig config;
    config.type = ConnectionType::Local;
    config.endpoint = endpoint;
    config.connectTimeoutMs = 100;
    auto waiting = clientManager.openConnection(config);
    ASSERT_TRUE(waiting.valid());

    const auto start = Clock::now();
    const auto result = waiting.connect();
    const auto elapsed = Clock::now() - start;
    EXPECT_EQ(result.error, NetworkError::ConnectionClosed);
    EXPECT_EQ(result.errorMessage, std::format("WaitNamedPipe failed: {}", ERROR_SEM_TIMEOUT));
    EXPECT_GE(elapsed, 80ms);
    EXPECT_LT(elapsed, 1s);
}

// This process connected to itself, so the accepted pipe reports this process
TEST(LocalIpcTests, AcceptedPipeReportsPeerProcess) {
    std::optional<PeerProcess> clientPeer;
    std::optional<PeerProcess> acceptedPeer;

    ASSERT_TRUE(connectAndReadPeers("/tmp/entropy_test_local.sock", clientPeer, acceptedPeer));
    ASSERT_TRUE(acceptedPeer.has_value());
    EXPECT_EQ(acceptedPeer->processId, static_cast<uint32_t>(GetCurrentProcessId()));

    std::string path = acceptedPeer->executablePath;
    std::transform(path.begin(), path.end(), path.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });

    const std::string expectedSuffix = "entropynetworkingtests.exe";
    ASSERT_GE(path.size(), expectedSuffix.size());
    EXPECT_EQ(path.compare(path.size() - expectedSuffix.size(), expectedSuffix.size(), expectedSuffix), 0) << path;
}

#elif defined(__linux__)

// This process connected to itself, so the accepted socket reports this process
TEST(LocalIpcTests, AcceptedUnixSocketReportsPeerProcess) {
    std::optional<PeerProcess> clientPeer;
    std::optional<PeerProcess> acceptedPeer;
    bool fileIsSelf = false;

    ASSERT_TRUE(connectAndReadPeers("/tmp/entropy_test_local.sock", clientPeer, acceptedPeer, &fileIsSelf));
    ASSERT_TRUE(acceptedPeer.has_value());
    EXPECT_EQ(acceptedPeer->processId, static_cast<uint32_t>(getpid()));
    EXPECT_EQ(acceptedPeer->executablePath, std::filesystem::read_symlink("/proc/self/exe").string());
    EXPECT_EQ(acceptedPeer->verificationPath.rfind("/proc/self/fd/", 0), 0u) << acceptedPeer->verificationPath;
    EXPECT_TRUE(fileIsSelf);
}

// A copy of the peer process outlives its connection; its verification path must still name the peer's executable
TEST(LocalIpcTests, PeerVerificationPathSurvivesConnectionClose) {
    std::optional<PeerProcess> clientPeer;
    std::optional<PeerProcess> acceptedPeer;

    ASSERT_TRUE(connectAndReadPeers("/tmp/entropy_test_local.sock", clientPeer, acceptedPeer));
    ASSERT_TRUE(acceptedPeer.has_value());
    ASSERT_FALSE(acceptedPeer->verificationPath.empty());

    std::vector<int> reusedDescriptors;

    for (int attempt = 0; attempt < 16; ++attempt) {
        int descriptor = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);

        if (descriptor >= 0) {
            reusedDescriptors.push_back(descriptor);
        }
    }

    std::error_code selfError;
    bool namesSelf = std::filesystem::equivalent(acceptedPeer->verificationPath, "/proc/self/exe", selfError);

    if (selfError) {
        namesSelf = false;
    }

    std::error_code rootError;
    bool namesReusedFile = std::filesystem::equivalent(acceptedPeer->verificationPath, "/", rootError);

    if (rootError) {
        namesReusedFile = false;
    }

    for (int descriptor : reusedDescriptors) {
        close(descriptor);
    }

    EXPECT_FALSE(namesReusedFile) << acceptedPeer->verificationPath << " now names a file opened after the close";
    EXPECT_TRUE(namesSelf) << acceptedPeer->verificationPath << " no longer names the peer's executable";
}

#elif defined(__APPLE__)

// macOS peer lookup is not implemented yet, so the accepted socket reports nothing
TEST(LocalIpcTests, AcceptedUnixSocketFailsClosedOnMacOS) {
    std::optional<PeerProcess> clientPeer;
    std::optional<PeerProcess> acceptedPeer;

    ASSERT_TRUE(connectAndReadPeers("/tmp/entropy_test_local.sock", clientPeer, acceptedPeer));
    EXPECT_FALSE(acceptedPeer.has_value());
}

#endif
