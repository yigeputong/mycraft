/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include <MyCraft/core.hpp>
#include <MyCraft/net.hpp>

#include <SDL3/SDL_endian.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3_net/SDL_net.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace mc {
namespace {

constexpr Logger kLog{"net"};

// SDL3_net 要在任何 NET_* 之前初始化，而且它自己是引用计数的。
// 这里再套一层计数，是为了让"引擎里没有任何全局初始化步骤"这件事成立：
// 第一个连接/监听器创建时初始化，最后一个销毁时收尾。
std::atomic<int> g_net_refs{0};

[[nodiscard]] Status acquireNet() {
    if (g_net_refs.fetch_add(1) == 0) {
        if (!NET_Init()) {
            g_net_refs.fetch_sub(1);
            return fail(std::string("NET_Init failed: ") + SDL_GetError());
        }
    }
    return ok();
}

void releaseNet() noexcept {
    if (g_net_refs.fetch_sub(1) == 1) {
        NET_Quit();
    }
}

[[nodiscard]] std::chrono::milliseconds clampTimeout(std::chrono::milliseconds value) noexcept {
    // SDL 的 timeout 是 Sint32 毫秒
    constexpr std::int64_t kMaxMs = 2'000'000;
    const std::int64_t ms = std::clamp<std::int64_t>(value.count(), 0, kMaxMs);
    return std::chrono::milliseconds{ms};
}

}  // namespace

namespace detail {

// ============================================================
// NetChannelState
// ============================================================

struct NetChannelState {
    explicit NetChannelState(NET_StreamSocket* socket) noexcept : socket(socket) {}
    ~NetChannelState() { close(); }

    NetChannelState(const NetChannelState&) = delete;
    NetChannelState& operator=(const NetChannelState&) = delete;

    [[nodiscard]] bool valid() const noexcept { return socket != nullptr && !closed; }

    void close() noexcept {
        if (socket != nullptr) {
            NET_DestroyStreamSocket(socket);
            socket = nullptr;
            releaseNet();
        }
        closed = true;
        inbox.clear();
        read = 0;
    }

    [[nodiscard]] std::size_t bufferedBytes() const noexcept { return inbox.size() - read; }

    Status send(std::span<const std::byte> payload) {
        if (!valid()) {
            return fail("channel is closed");
        }
        if (payload.size() > kNetMaxMessageBytes) {
            return fail(std::string("message too large: ") + std::to_string(payload.size()));
        }

        const auto length = static_cast<std::uint32_t>(payload.size());
        const std::uint32_t be_length = SDL_Swap32BE(length);

        if (!NET_WriteToStreamSocket(socket, &be_length, static_cast<int>(sizeof(be_length)))) {
            closed = true;
            return fail(std::string("write failed: ") + SDL_GetError());
        }
        if (!payload.empty() &&
            !NET_WriteToStreamSocket(socket, payload.data(), static_cast<int>(payload.size()))) {
            closed = true;
            return fail(std::string("write failed: ") + SDL_GetError());
        }
        return ok();
    }

    NetPoll pump(std::chrono::milliseconds timeout) {
        if (!valid()) {
            return NetPoll::Closed;
        }

        // 先把已经躺在内核缓冲里的字节全部搬进 inbox。
        // 只有"当前没有可读数据"时才去等 timeout，避免因为半帧而丢掉已读到的部分。
        std::array<char, 4096> chunk{};
        bool waited = false;
        for (;;) {
            if (NET_GetConnectionStatus(socket) == NET_FAILURE) {
                closed = true;
                return NetPoll::Closed;
            }

            void* sockets[1] = {socket};
            const bool available = NET_WaitUntilInputAvailable(sockets, 1, 0) > 0;
            if (!available) {
                if (!waited && timeout.count() > 0 && bufferedBytes() < kNetFrameHeaderBytes) {
                    waited = true;
                    if (NET_WaitUntilInputAvailable(sockets, 1,
                                                    static_cast<Sint32>(clampTimeout(timeout).count())) > 0) {
                        continue;
                    }
                }
                break;
            }

            const int got = NET_ReadFromStreamSocket(socket, chunk.data(), static_cast<int>(chunk.size()));
            if (got < 0) {
                closed = true;
                return NetPoll::Closed;
            }
            if (got == 0) {
                // 对端正常关闭
                closed = true;
                return NetPoll::Closed;
            }

            const auto* begin = reinterpret_cast<const std::byte*>(chunk.data());
            inbox.insert(inbox.end(), begin, begin + got);
        }

        // 解析完整帧：| len(4, BE) | payload |
        if (bufferedBytes() >= kNetFrameHeaderBytes) {
            std::uint32_t be_length = 0;
            std::memcpy(&be_length, inbox.data() + read, sizeof(be_length));
            const std::uint32_t length = SDL_Swap32BE(be_length);

            if (length > kNetMaxMessageBytes) {
                kLog.error("frame length {} exceeds limit {}, closing", length, kNetMaxMessageBytes);
                closed = true;
                return NetPoll::Closed;
            }
            if (bufferedBytes() >= kNetFrameHeaderBytes + length) {
                return NetPoll::Message;  // 由 receive() 取走
            }
        }

        return closed ? NetPoll::Closed : NetPoll::Empty;
    }

    NetPoll receive(std::vector<std::byte>& payload, std::chrono::milliseconds timeout) {
        const NetPoll polled = pump(timeout);
        if (polled != NetPoll::Message) {
            return polled;
        }

        std::uint32_t be_length = 0;
        std::memcpy(&be_length, inbox.data() + read, sizeof(be_length));
        const std::uint32_t length = SDL_Swap32BE(be_length);

        const std::size_t begin = read + kNetFrameHeaderBytes;
        payload.assign(inbox.begin() + static_cast<std::ptrdiff_t>(begin),
                       inbox.begin() + static_cast<std::ptrdiff_t>(begin + length));
        read = begin + length;

        // 消费掉前缀之后，缓冲区不复用就丢掉，避免无限增长。
        if (read == inbox.size()) {
            inbox.clear();
            read = 0;
        }
        return NetPoll::Message;
    }

    NET_StreamSocket* socket = nullptr;
    std::vector<std::byte> inbox;  // 半帧缓冲
    std::size_t read = 0;          // inbox 里已消费到的位置
    bool closed = false;
};

// ============================================================
// NetListenerState
// ============================================================

struct NetListenerState {
    explicit NetListenerState(NET_Server* server) noexcept : server(server) {}
    ~NetListenerState() { close(); }

    NetListenerState(const NetListenerState&) = delete;
    NetListenerState& operator=(const NetListenerState&) = delete;

    [[nodiscard]] bool valid() const noexcept { return server != nullptr; }

    void close() noexcept {
        if (server != nullptr) {
            NET_DestroyServer(server);
            server = nullptr;
            releaseNet();
        }
    }

    NET_Server* server = nullptr;
};

}  // namespace detail

// ============================================================
// NetChannel
// ============================================================

NetChannel::NetChannel() noexcept = default;

NetChannel::~NetChannel() { close(); }

NetChannel::NetChannel(std::unique_ptr<detail::NetChannelState> state) noexcept : m_state(std::move(state)) {}

NetChannel::NetChannel(NetChannel&& other) noexcept : m_state(std::move(other.m_state)) {}

NetChannel& NetChannel::operator=(NetChannel&& other) noexcept {
    if (this != &other) {
        close();
        m_state = std::move(other.m_state);
    }
    return *this;
}

bool NetChannel::valid() const noexcept { return m_state != nullptr && m_state->valid(); }

void NetChannel::close() noexcept {
    if (m_state != nullptr) {
        m_state->close();
    }
}

Status NetChannel::send(std::span<const std::byte> payload) {
    if (m_state == nullptr) {
        return fail("channel is closed");
    }
    return m_state->send(payload);
}

NetPoll NetChannel::receive(std::vector<std::byte>& payload, std::chrono::milliseconds timeout) {
    if (m_state == nullptr) {
        return NetPoll::Closed;
    }
    return m_state->receive(payload, timeout);
}

Expected<NetChannel> NetChannel::connect(std::string_view host, std::uint16_t port,
                                         std::chrono::milliseconds timeout) {
    if (Status net = acquireNet(); !net) {
        return failAs<NetChannel>(net.error().message);
    }

    const std::string host_string{host};
    NET_Address* address = NET_ResolveHostname(host_string.c_str());
    if (address == nullptr) {
        releaseNet();
        return failAs<NetChannel>(std::string("resolve failed: ") + SDL_GetError());
    }

    if (NET_WaitUntilResolved(address, static_cast<Sint32>(clampTimeout(timeout).count())) != NET_SUCCESS) {
        const std::string reason = SDL_GetError();
        NET_UnrefAddress(address);
        releaseNet();
        return failAs<NetChannel>(std::string("resolve failed: ") + reason);
    }

    NET_StreamSocket* socket = NET_CreateClient(address, port, 0);
    NET_UnrefAddress(address);
    if (socket == nullptr) {
        releaseNet();
        return failAs<NetChannel>(std::string("connect failed: ") + SDL_GetError());
    }

    if (NET_WaitUntilConnected(socket, static_cast<Sint32>(clampTimeout(timeout).count())) != NET_SUCCESS) {
        const std::string reason = SDL_GetError();
        NET_DestroyStreamSocket(socket);
        releaseNet();
        return failAs<NetChannel>(std::string("connect failed: ") + reason);
    }

    return NetChannel{std::unique_ptr<detail::NetChannelState>(new detail::NetChannelState(socket))};
}

// ============================================================
// NetListener
// ============================================================

NetListener::NetListener() noexcept = default;

NetListener::~NetListener() { close(); }

NetListener::NetListener(std::unique_ptr<detail::NetListenerState> state) noexcept : m_state(std::move(state)) {}

NetListener::NetListener(NetListener&& other) noexcept : m_state(std::move(other.m_state)) {}

NetListener& NetListener::operator=(NetListener&& other) noexcept {
    if (this != &other) {
        close();
        m_state = std::move(other.m_state);
    }
    return *this;
}

bool NetListener::valid() const noexcept { return m_state != nullptr && m_state->valid(); }

void NetListener::close() noexcept {
    if (m_state != nullptr) {
        m_state->close();
    }
}

Expected<NetListener> NetListener::open(std::string_view host, std::uint16_t port,
                                        std::chrono::milliseconds timeout) {
    if (Status net = acquireNet(); !net) {
        return failAs<NetListener>(net.error().message);
    }

    const std::string host_string{host};
    NET_Address* address = NET_ResolveHostname(host_string.c_str());
    if (address == nullptr) {
        releaseNet();
        return failAs<NetListener>(std::string("resolve failed: ") + SDL_GetError());
    }

    if (NET_WaitUntilResolved(address, static_cast<Sint32>(clampTimeout(timeout).count())) != NET_SUCCESS) {
        const std::string reason = SDL_GetError();
        NET_UnrefAddress(address);
        releaseNet();
        return failAs<NetListener>(std::string("resolve failed: ") + reason);
    }

    NET_Server* server = NET_CreateServer(address, port, 0);
    NET_UnrefAddress(address);
    if (server == nullptr) {
        releaseNet();
        return failAs<NetListener>(std::string("listen failed: ") + SDL_GetError());
    }

    kLog.debug("listening on {}:{}", host_string, port);
    return NetListener{std::unique_ptr<detail::NetListenerState>(new detail::NetListenerState(server))};
}

NetPoll NetListener::accept(NetChannel& out, std::chrono::milliseconds timeout) {
    if (m_state == nullptr || !m_state->valid()) {
        return NetPoll::Closed;
    }
    if (out.valid()) {
        out.close();
    }

    const auto deadline = std::chrono::steady_clock::now() + clampTimeout(timeout);

    for (;;) {
        NET_StreamSocket* client = nullptr;
        if (NET_AcceptClient(m_state->server, &client) && client != nullptr) {
            out = NetChannel{std::unique_ptr<detail::NetChannelState>(new detail::NetChannelState(client))};
            return NetPoll::Message;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return NetPoll::Empty;
        }
        SDL_Delay(5);
    }
}

}  // namespace mc
