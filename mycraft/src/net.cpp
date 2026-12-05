/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

#include <MyCraft/net.hpp>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3_net/SDL_net.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <string>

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

// ============================================================
// NetChannel
// ============================================================

NetChannel::~NetChannel() { close(); }

NetChannel::NetChannel(NetChannel&& other) noexcept
    : m_socket(other.m_socket),
      m_inbox(std::move(other.m_inbox)),
      m_read(other.m_read),
      m_closed(other.m_closed) {
    other.m_socket = nullptr;
    other.m_read = 0;
    other.m_closed = true;
}

NetChannel& NetChannel::operator=(NetChannel&& other) noexcept {
    if (this != &other) {
        close();
        m_socket = other.m_socket;
        m_inbox = std::move(other.m_inbox);
        m_read = other.m_read;
        m_closed = other.m_closed;

        other.m_socket = nullptr;
        other.m_read = 0;
        other.m_closed = true;
    }
    return *this;
}

bool NetChannel::valid() const noexcept { return m_socket != nullptr && !m_closed; }

void NetChannel::close() noexcept {
    if (m_socket != nullptr) {
        NET_DestroyStreamSocket(static_cast<NET_StreamSocket*>(m_socket));
        m_socket = nullptr;
        releaseNet();
    }
    m_closed = true;
    m_inbox.clear();
    m_read = 0;
}

std::size_t NetChannel::bufferedBytes() const noexcept {
    return m_inbox.size() - m_read;
}

Status NetChannel::send(std::span<const std::byte> payload) {
    if (!valid()) {
        return fail("channel is closed");
    }
    if (payload.size() > kNetMaxMessageBytes) {
        return fail(std::string("message too large: ") + std::to_string(payload.size()));
    }

    const auto length = static_cast<std::uint32_t>(payload.size());
    const std::uint32_t be_length = SDL_Swap32BE(length);

    auto* socket = static_cast<NET_StreamSocket*>(m_socket);
    if (!NET_WriteToStreamSocket(socket, &be_length, static_cast<int>(sizeof(be_length)))) {
        m_closed = true;
        return fail(std::string("write failed: ") + SDL_GetError());
    }
    if (!payload.empty() &&
        !NET_WriteToStreamSocket(socket, payload.data(), static_cast<int>(payload.size()))) {
        m_closed = true;
        return fail(std::string("write failed: ") + SDL_GetError());
    }
    return ok();
}

NetPoll NetChannel::pump(std::chrono::milliseconds timeout) {
    if (!valid()) {
        return NetPoll::Closed;
    }

    auto* socket = static_cast<NET_StreamSocket*>(m_socket);

    // 先把已经躺在内核缓冲里的字节全部搬进 m_inbox。
    // 只有"当前没有可读数据"时才去等 timeout，避免因为半帧而丢掉已读到的部分。
    std::array<char, 4096> chunk{};
    bool waited = false;
    for (;;) {
        if (NET_GetConnectionStatus(socket) == NET_FAILURE) {
            m_closed = true;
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

        const int read = NET_ReadFromStreamSocket(socket, chunk.data(), static_cast<int>(chunk.size()));
        if (read < 0) {
            m_closed = true;
            return NetPoll::Closed;
        }
        if (read == 0) {
            // 对端正常关闭
            m_closed = true;
            return NetPoll::Closed;
        }

        const auto* begin = reinterpret_cast<const std::byte*>(chunk.data());
        m_inbox.insert(m_inbox.end(), begin, begin + read);
    }

    // 解析完整帧：| len(4, BE) | payload |
    if (bufferedBytes() >= kNetFrameHeaderBytes) {
        std::uint32_t be_length = 0;
        std::memcpy(&be_length, m_inbox.data() + m_read, sizeof(be_length));
        const std::uint32_t length = SDL_Swap32BE(be_length);

        if (length > kNetMaxMessageBytes) {
            kLog.error("frame length {} exceeds limit {}, closing", length, kNetMaxMessageBytes);
            m_closed = true;
            return NetPoll::Closed;
        }
        if (bufferedBytes() >= kNetFrameHeaderBytes + length) {
            return NetPoll::Message;  // 由 receive() 取走
        }
    }

    return m_closed ? NetPoll::Closed : NetPoll::Empty;
}

NetPoll NetChannel::receive(std::vector<std::byte>& payload, std::chrono::milliseconds timeout) {
    const NetPoll polled = pump(timeout);
    if (polled != NetPoll::Message) {
        return polled;
    }

    std::uint32_t be_length = 0;
    std::memcpy(&be_length, m_inbox.data() + m_read, sizeof(be_length));
    const std::uint32_t length = SDL_Swap32BE(be_length);

    const std::size_t begin = m_read + kNetFrameHeaderBytes;
    payload.assign(m_inbox.begin() + static_cast<std::ptrdiff_t>(begin),
                   m_inbox.begin() + static_cast<std::ptrdiff_t>(begin + length));
    m_read = begin + length;

    // 消费掉前缀之后，缓冲区不复用就丢掉，避免无限增长。
    if (m_read == m_inbox.size()) {
        m_inbox.clear();
        m_read = 0;
    }
    return NetPoll::Message;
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

    return NetChannel{socket};
}

// ============================================================
// NetListener
// ============================================================

NetListener::~NetListener() { close(); }

NetListener::NetListener(NetListener&& other) noexcept
    : m_server(other.m_server), m_address(other.m_address) {
    other.m_server = nullptr;
    other.m_address = nullptr;
}

NetListener& NetListener::operator=(NetListener&& other) noexcept {
    if (this != &other) {
        close();
        m_server = other.m_server;
        m_address = other.m_address;
        other.m_server = nullptr;
        other.m_address = nullptr;
    }
    return *this;
}

bool NetListener::valid() const noexcept { return m_server != nullptr; }

void NetListener::close() noexcept {
    if (m_server != nullptr) {
        NET_DestroyServer(static_cast<NET_Server*>(m_server));
        m_server = nullptr;
        releaseNet();
    }
    if (m_address != nullptr) {
        NET_UnrefAddress(static_cast<NET_Address*>(m_address));
        m_address = nullptr;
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

    NetListener listener;
    listener.m_server = server;
    kLog.debug("listening on {}:{}", host_string, port);
    return listener;
}

NetPoll NetListener::accept(NetChannel& out, std::chrono::milliseconds timeout) {
    if (!valid()) {
        return NetPoll::Closed;
    }
    if (out.valid()) {
        out.close();
    }

    auto* server = static_cast<NET_Server*>(m_server);
    const auto deadline = std::chrono::steady_clock::now() + clampTimeout(timeout);

    for (;;) {
        NET_StreamSocket* client = nullptr;
        if (NET_AcceptClient(server, &client) && client != nullptr) {
            out = NetChannel{client};
            return NetPoll::Message;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return NetPoll::Empty;
        }
        SDL_Delay(5);
    }
}

}  // namespace mc
