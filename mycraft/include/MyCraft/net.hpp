/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryNet
 *
 * 最小传输层：TCP 连接 + 长度分帧。
 *
 * 这一层只负责"把一条消息可靠地发过去、把对端发来的字节还原成消息"，
 * 不定义任何游戏协议（消息类型、握手、状态同步都在 game/net 里）。
 *
 * 分帧：`| 长度(4 字节大端) | 载荷 |`。载荷上限 kNetMaxMessageBytes。
 * 读取总是按帧返回整条消息，所以调用方不需要处理粘包/半包。
 *
 * 句柄全部藏在 pimpl 里：公开头不出现 `void*`、不出现 SDL3_net 的类型，
 * 也不把 SDL3_net 的头拖进业务翻译单元。
 *
 * 线程模型：所有类型都不是线程安全的。一个连接只应由一个线程轮询；
 * 多个连接可以在同一线程里轮流 receive()。
 *
 * \since This header is available since MyCraft 0.5.0.
 */

#pragma once

#include <MyCraft/config.hpp>

static_assert(mc::kEnableNet, "MyCraft: net 模块未启用（CMake 里打开 MC_ENABLE_NET）");

#include <MyCraft/core.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace mc {

namespace detail {
struct NetChannelState;
struct NetListenerState;
}  // namespace detail

/** 单条消息的载荷上限（8 MiB）。超限视为协议错误。 */
inline constexpr std::uint32_t kNetMaxMessageBytes = 8U * 1024U * 1024U;

/** 分帧头的字节数：4 字节大端长度。 */
inline constexpr std::uint32_t kNetFrameHeaderBytes = 4U;

/**
 * 一次轮询的结果。
 */
enum class NetPoll : std::uint8_t {
    /** 目前没有完整消息；连接仍然正常。 */
    Empty,
    /** 拿到一条完整消息（`accept()` 里表示"接到了一个客户端"）。 */
    Message,
    /** 连接已断开，或者监听器已失效。之后不应再调用。 */
    Closed,
};

/**
 * 一条已建立的连接。
 *
 * 移动独占：拷贝被删除，因为底层是一个套接字句柄。
 */
class NetChannel {
public:
    NetChannel() noexcept;
    ~NetChannel();

    NetChannel(const NetChannel&) = delete;
    NetChannel& operator=(const NetChannel&) = delete;
    NetChannel(NetChannel&& other) noexcept;
    NetChannel& operator=(NetChannel&& other) noexcept;

    /** \returns 这条连接是否仍然可用。 */
    [[nodiscard]] bool valid() const noexcept;

    /** 主动关闭。重复调用无副作用。 */
    void close() noexcept;

    /**
     * 发送一条消息（自动加长度前缀）。
     *
     * 阻塞直到整条消息写进内核缓冲。载荷超过 kNetMaxMessageBytes 时直接返回失败，
     * 不会截断发送。
     *
     * \param payload 载荷，不含长度前缀。
     * \returns 失败时带原因；失败后连接视为已断开。
     */
    Status send(std::span<const std::byte> payload);

    /**
     * 非阻塞（或限时）取一条完整消息。
     *
     * \param payload 出参：拿到消息时被整条覆盖。
     * \param timeout 等多久；`0` 表示只看当前缓冲区，不等待。
     * \returns 见 NetPoll。
     */
    NetPoll receive(std::vector<std::byte>& payload,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds{0});

    /**
     * 作为客户端连到对端。
     *
     * \param host 主机名或点分地址。
     * \param port 端口。
     * \param timeout 解析地址与建立连接的各自超时。
     * \returns 连接对象；失败时带原因。
     */
    static Expected<NetChannel> connect(std::string_view host, std::uint16_t port,
                                        std::chrono::milliseconds timeout = std::chrono::milliseconds{5000});

private:
    friend class NetListener;
    explicit NetChannel(std::unique_ptr<detail::NetChannelState> state) noexcept;

    std::unique_ptr<detail::NetChannelState> m_state;
};

/**
 * 监听器：接受进来的连接。
 *
 * 只做"监听 + 接受"，不接受之后自己就只负责产生 NetChannel。
 */
class NetListener {
public:
    NetListener() noexcept;
    ~NetListener();

    NetListener(const NetListener&) = delete;
    NetListener& operator=(const NetListener&) = delete;
    NetListener(NetListener&& other) noexcept;
    NetListener& operator=(NetListener&& other) noexcept;

    /** \returns 监听器是否可用。 */
    [[nodiscard]] bool valid() const noexcept;

    /** 停止监听。重复调用无副作用。 */
    void close() noexcept;

    /**
     * 开始监听。
     *
     * \param host 绑定地址；`"0.0.0.0"` 表示所有网卡，`"127.0.0.1"` 只本机。
     * \param port 端口。
     * \param timeout 地址解析超时。
     * \returns 监听器；失败时带原因。
     */
    static Expected<NetListener> open(std::string_view host, std::uint16_t port,
                                      std::chrono::milliseconds timeout = std::chrono::milliseconds{5000});

    /**
     * 接受一个客户端。
     *
     * \param out 出参：接到时填成新连接。
     * \param timeout 等多久；`0` 表示立刻返回。
     * \returns NetPoll::Message 表示接到了；Empty 表示还没有人连进来。
     */
    NetPoll accept(NetChannel& out,
                   std::chrono::milliseconds timeout = std::chrono::milliseconds{0});

private:
    explicit NetListener(std::unique_ptr<detail::NetListenerState> state) noexcept;

    std::unique_ptr<detail::NetListenerState> m_state;
};

}  // namespace mc
