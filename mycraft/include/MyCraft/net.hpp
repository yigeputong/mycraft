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
 * 传输层：一条 TCP 流，加上 4 字节大端长度前缀分帧。
 *
 * 这一层只负责"把一段字节可靠地送到对端"，它不认识协议、不做序列化、不关心
 * 握手与版本号——那些是游戏的语义。所以引擎里没有任何 `ClientHello` 之类的东西。
 *
 * ## 分帧
 *
 * 线上格式固定为：
 *
 * \code
 * | length (4 字节, 大端) | payload (length 字节) |
 * \endcode
 *
 * 单条消息上限是 kNetMaxMessageBytes。发送时超限直接失败；接收时读到超限的长度会
 * 立刻断开连接，而不是去分配那么大的缓冲——否则对端发一个 0xFFFFFFFF 就能让你
 * 申请 4GB。
 *
 * ## 半帧
 *
 * 收到一半的消息是常态（TCP 是字节流，没有边界）。接收侧内部有缓冲区，只把完整的
 * 帧交出去；不完整的半帧留在缓冲里等下一次。所以调用方永远拿到整条消息，不需要自己
 * 拼接。
 *
 * ## 线程安全
 *
 * 全部类型都不是线程安全的。一个 NetChannel 归一个线程；服务端要处理多个连接时，
 * 每个连接一个 NetChannel，分别在各自线程里轮询（或者在一个线程里轮流轮询多个）。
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
#include <span>
#include <string_view>
#include <vector>

namespace mc {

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
    NetChannel() noexcept = default;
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
    explicit NetChannel(void* socket) noexcept : m_socket(socket) {}

    /** 把套接字上现有的字节搬进内部缓冲，并解析出完整帧。 */
    NetPoll pump(std::chrono::milliseconds timeout);
    [[nodiscard]] std::size_t bufferedBytes() const noexcept;

    void* m_socket = nullptr;                  // NET_StreamSocket*
    std::vector<std::byte> m_inbox;            // 半帧缓冲
    std::size_t m_read = 0;                    // m_inbox 里已消费到的位置
    bool m_closed = false;
};

/**
 * 监听器：接受进来的连接。
 *
 * 只做"监听 + 接受"，不接受之后自己就只负责产生 NetChannel。
 */
class NetListener {
public:
    NetListener() noexcept = default;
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
    void* m_server = nullptr;  // NET_Server*
    void* m_address = nullptr; // NET_Address*
};

}  // namespace mc
