// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryScene
 *
 * 场景层：把「这一帧要画什么」和「怎么调 RHI」分开。
 *
 * 模型（三段式）：
 *
 * ```
 * SceneFrame    一帧的容器，按顺序持有若干 RenderPass
 * RenderPass    一个渲染目标 + 一组已排序的 RenderPacket
 * RenderPacket  一次 draw 所需的全部东西，纯值类型
 * ```
 *
 * 约定：
 *
 * - 收集阶段（业务层）只往 RenderPass 里 append，不做任何图形 API 调用；
 * - 排序在 record() 之前一次性完成：不透明按管线求稳定序，透明按距离倒序；
 * - RenderPacket 帧内有效、帧外不保留，不持有资源所有权；
 * - 本层不加载资源、不建管线、不做材质变体，也不做 RenderGraph 式的依赖分析。
 *
 * ## 线程安全
 *
 * 不是线程安全的。收集（append）与下发（record）必须在同一个线程里完成，且
 * SceneFrame 不能被两个线程同时碰。
 *
 * 将来要并行收集，正确做法是每个分片各持一个 SceneFrame、各自 append，最后在
 * 主线程上按顺序合并 pass——packet 是纯值类型，这个演进不需要改结构。
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "MyCraft/rhi.hpp"

namespace mc {

/** 一个 packet 最多绑几张贴图。超出就该拆成多个 packet 或改成 UBO 间接索引。 */
inline constexpr std::uint32_t kMaxPacketTextures = 4;

/**
 * push constant 的字节上限。
 *
 * Vulkan 规范只保证 128 字节，但桌面平台（NVIDIA/AMD/Intel）实际都 ≥256：
 * 模型管线需要 view_projection + model + tint 共 144 字节，这里放宽到 160。
 * 低于该上限的设备会在建管线时失败，属于可接受的桌面限定。
 */
inline constexpr std::uint32_t kMaxPushConstantBytes = 160;

/**
 * 一次 draw 的全部输入。
 *
 * 刻意保持平坦：没有虚函数、没有指针、没有堆分配。这样整帧的 packet 可以放在
 * 一个 vector 里连续存放，排序时移动成本低。
 */
struct RenderPacket {
    PipelineHandle pipeline{};      /**< 使用的管线。 */
    BufferHandle vertex_buffer{};   /**< 顶点流。 */
    BufferHandle index_buffer{};    /**< 索引流。 */
    BufferHandle instance_buffer{}; /**< 实例流；空句柄表示不读实例数据。 */

    std::uint64_t vertex_offset = 0;   /**< 顶点流的字节偏移。 */
    std::uint64_t index_offset = 0;    /**< 索引流的字节偏移。 */
    std::uint64_t instance_offset = 0; /**< 实例流的字节偏移。 */

    std::uint32_t index_count = 0;    /**< 索引数。 */
    std::uint32_t first_index = 0;    /**< 起始索引（索引单位，不是字节）。 */
    std::int32_t base_vertex = 0;     /**< 顶点基址。 */
    std::uint32_t instance_count = 1; /**< 实例数。 */
    std::uint32_t first_instance = 0; /**< 起始实例。 */

    /**
     * 索引是 32 位还是 16 位。
     *
     * 写进 packet 而不是让引擎猜：索引缓冲的来源可能是地形（32 位），也可能是
     * 小网格（16 位），猜错就是全黑。
     */
    bool wide_indices = false;

    std::uint32_t texture_count = 0;                          /**< 绑定的贴图数。 */
    TextureHandle textures[kMaxPacketTextures]{};             /**< 贴图，下标即 binding。 */

    std::uint32_t push_size = 0;                              /**< push constant 字节数。 */
    std::byte push_constants[kMaxPushConstantBytes]{};        /**< push constant 内容。 */

    /**
     * 间接绘制。
     *
     * 非空时「画多少条、每条多少实例」从缓冲里读，上面的 count 只作声明用途。
     * 这是把「计数来源」写清楚——引擎不去猜这一包该用 draw 还是 drawIndexedIndirect。
     */
    BufferHandle indirect_buffer{};
    std::uint32_t indirect_count = 0; /**< 命令条数。 */
    std::uint32_t indirect_stride = sizeof(DrawIndirectCommand); /**< 每条命令的步长。 */

    float depth = 0.0f; /**< 透明排序用：越大越远（先画远的）。 */

    /**
     * 可选的世界空间包围盒。
     *
     * 填了才会参与剔除——引擎不猜，也绝不替作者算。用 6 个 float 而不是
     * glm::vec3：公开头不泄露数学库是一条纪律。
     */
    bool has_bounds = false;
    float bounds_min[3] = {0.0f, 0.0f, 0.0f};
    float bounds_max[3] = {0.0f, 0.0f, 0.0f};

    /**
     * 裁剪框（物理像素，左上角锚点 + y 向下，与 setScissor 同一坐标系）。
     *
     * scissor_width == 0 表示不裁剪。UI 每一段文字与面板都带自己的裁剪框，所以这
     * 一项必须是 packet 的一部分，而不是 pass 的状态——否则同一 pass 里不同裁剪
     * 框的绘制无法排序。
     */
    std::int32_t scissor_x = 0;
    std::int32_t scissor_y = 0;
    std::uint32_t scissor_width = 0;
    std::uint32_t scissor_height = 0;
};

/**
 * 不透明物体的排序：同管线的相邻，其余保持提交顺序。
 *
 * \param left 左操作数。
 * \param right 右操作数。
 * \returns left 是否应排在 right 前面。
 */
inline bool opaqueLess(const RenderPacket& left, const RenderPacket& right) noexcept {
    if (left.pipeline.index != right.pipeline.index) {
        return left.pipeline.index < right.pipeline.index;
    }
    return left.pipeline.generation < right.pipeline.generation;
}

/**
 * 透明物体的排序：远的先画；同距离再按管线分组，减少状态切换。
 *
 * \param left 左操作数。
 * \param right 右操作数。
 * \returns left 是否应排在 right 前面。
 */
inline bool transparentLess(const RenderPacket& left, const RenderPacket& right) noexcept {
    if (left.depth != right.depth) {
        return left.depth > right.depth;
    }
    return opaqueLess(left, right);
}

/**
 * 视锥体：6 个平面，每个平面是 (a,b,c,d)，内部满足 a*x+b*y+c*z+d >= 0。
 *
 * 这是「相机看到什么」的最小表达，不依赖任何数学库。
 */
struct Frustum {
    float planes[6][4]{}; /**< 六个平面。 */

    /**
     * 从 view-projection 矩阵抽出 6 个平面。
     *
     * \param m 16 个 float，列主序，与 RHI 的约定一致。
     * \returns 构造好的视锥。
     */
    static Frustum fromViewProjection(const float* m) noexcept {
        // 行访问：m[col * 4 + row]
        const auto at = [m](int row, int col) noexcept { return m[col * 4 + row]; };

        Frustum frustum{};
        const float rows[4][4] = {
            {at(0, 0), at(0, 1), at(0, 2), at(0, 3)},
            {at(1, 0), at(1, 1), at(1, 2), at(1, 3)},
            {at(2, 0), at(2, 1), at(2, 2), at(2, 3)},
            {at(3, 0), at(3, 1), at(3, 2), at(3, 3)},
        };
        for (int axis = 0; axis < 3; ++axis) {
            for (int side = 0; side < 2; ++side) {
                const float sign = (side == 0) ? 1.0f : -1.0f;
                float* plane = frustum.planes[axis * 2 + side];
                for (int column = 0; column < 4; ++column) {
                    plane[column] = rows[3][column] + sign * rows[axis][column];
                }
            }
        }
        return frustum;
    }

    /**
     * AABB 与视锥的保守相交测试。
     *
     * \param minimum 盒子的最小角点，3 个 float。
     * \param maximum 盒子的最大角点，3 个 float。
     * \returns false 表示盒子完全在某个平面背面，可以整块跳过。
     */
    [[nodiscard]] bool testAabb(const float* minimum, const float* maximum) const noexcept {
        for (const auto& plane : planes) {
            // 找最靠正方向的角点，若它仍在平面背面，整个盒子都在背面
            const float x = (plane[0] >= 0.0f) ? maximum[0] : minimum[0];
            const float y = (plane[1] >= 0.0f) ? maximum[1] : minimum[1];
            const float z = (plane[2] >= 0.0f) ? maximum[2] : minimum[2];
            if (plane[0] * x + plane[1] * y + plane[2] * z + plane[3] < 0.0f) {
                return false;
            }
        }
        return true;
    }
};

/**
 * 两个相邻 packet 能不能并成一次 draw。
 *
 * 条件很窄，这是刻意的：只有「状态完全相同、索引段首尾相接、且都不读实例数据」
 * 才能把 index_count 相加。任何一项不同就分开画——合并错了会画出别人的几何，
 * 而多一次 draw 只是慢一点。
 *
 * \param head 前一个 packet。
 * \param next 后一个 packet。
 * \param merged_index_count 已经合并的索引数。
 * \returns true 表示可以合并。
 */
inline bool canMergePackets(const RenderPacket& head, const RenderPacket& next,
                            std::uint32_t merged_index_count) noexcept {
    if (head.instance_buffer.valid() || next.instance_buffer.valid()) {
        return false;
    }
    if (head.indirect_buffer.valid() || next.indirect_buffer.valid()) {
        return false;
    }
    if (!(head.pipeline == next.pipeline) || !(head.vertex_buffer == next.vertex_buffer) ||
        !(head.index_buffer == next.index_buffer)) {
        return false;
    }
    if (head.vertex_offset != next.vertex_offset || head.index_offset != next.index_offset ||
        head.wide_indices != next.wide_indices) {
        return false;
    }
    if (head.base_vertex != next.base_vertex || head.first_instance != next.first_instance ||
        head.instance_count != next.instance_count) {
        return false;
    }
    if (head.scissor_x != next.scissor_x || head.scissor_y != next.scissor_y ||
        head.scissor_width != next.scissor_width || head.scissor_height != next.scissor_height) {
        return false;
    }
    if (head.texture_count != next.texture_count || head.push_size != next.push_size) {
        return false;
    }
    for (std::uint32_t i = 0; i < head.texture_count; ++i) {
        if (!(head.textures[i] == next.textures[i])) {
            return false;
        }
    }
    if (head.push_size != 0 &&
        std::memcmp(head.push_constants, next.push_constants, head.push_size) != 0) {
        return false;
    }
    // 索引段必须首尾相接，否则相减出来的区间会覆盖中间的别人的索引
    return next.first_index == head.first_index + merged_index_count;
}

/**
 * 一帧里的一个渲染阶段。
 *
 * 顺序就是语义：谁先 addPass 谁先画。Pass 自己决定目标、清除策略与排序规则，
 * 引擎不内置固定顺序（不同的游戏会有不同的 pass 组合）。
 */
class RenderPass {
public:
    RenderPass() = default;

    /**
     * \param name 名字，"world" / "ui" 这类，供按名查找。
     * \param color 颜色目标；空句柄表示画到后备缓冲。
     * \param depth 深度目标；空句柄表示不要深度。
     */
    RenderPass(std::string name, TextureHandle color, TextureHandle depth)
        : m_name(std::move(name)), m_color(color), m_depth(depth) {}

    /**
     * 重置成新的一帧，但保留 packet 的容量。
     *
     * 每帧重建不等于每帧分配。
     */
    void clear() noexcept {
        m_packets.clear();
        m_depth_distance_transparent = true;
    }

    /**
     * \param color 颜色目标；空句柄表示后备缓冲。
     * \param depth 深度目标。
     */
    void setTarget(TextureHandle color, TextureHandle depth = {}) noexcept {
        m_color = color;
        m_depth = depth;
    }

    /**
     * 设置清屏色并打开清屏。
     *
     * \param red 红。
     * \param green 绿。
     * \param blue 蓝。
     * \param alpha 透明度。
     */
    void setClearColor(float red, float green, float blue, float alpha) noexcept {
        m_clear_color[0] = red;
        m_clear_color[1] = green;
        m_clear_color[2] = blue;
        m_clear_color[3] = alpha;
        m_clear_color_enabled = true;
    }

    /**
     * 设置清屏深度。
     *
     * \param depth 深度值。
     */
    void setClearDepth(float depth) noexcept {
        m_clear_depth = depth;
        m_clear_depth_enabled = true;
    }

    /**
     * 切换排序规则。
     *
     * \param enabled true = 透明阶段（按距离倒序再按管线分组）。
     */
    void setDepthDistanceSort(bool enabled) noexcept { m_depth_distance_transparent = enabled; }

    /**
     * 给这一 pass 指定视口（物理像素，左上角锚点 + y 向下，与 setViewport 同一坐标系）。
     *
     * 不调用时视口是满目标，这是绝大多数 pass 的情况。需要把画面画到一个角落
     * （小地图、预览窗、分屏）时才用：视口是**命令流状态**，pass 结束会自动恢复满目标，
     * 所以不用自己在外面补一次。
     *
     * \param x 左边缘。
     * \param y 上边缘。
     * \param width 宽。
     * \param height 高。
     */
    void setViewport(float x, float y, float width, float height) noexcept {
        m_viewport[0] = x;
        m_viewport[1] = y;
        m_viewport[2] = width;
        m_viewport[3] = height;
        m_viewport_enabled = true;
    }

    /** \returns 是否指定了视口。 */
    bool hasViewport() const noexcept { return m_viewport_enabled; }

    /** \returns 视口，4 个 float（x, y, width, height）。 */
    const float* viewport() const noexcept { return m_viewport; }

    /**
     * 追加一个 packet。
     *
     * \returns 可写的 packet 引用；下一次 append 或 sortPackets 会让它失效。
     */
    RenderPacket& append() {
        m_packets.emplace_back();
        return m_packets.back();
    }

    /** 按当前排序规则整理 packet。 */
    void sortPackets() {
        if (m_depth_distance_transparent) {
            std::stable_sort(m_packets.begin(), m_packets.end(), transparentLess);
        } else {
            std::stable_sort(m_packets.begin(), m_packets.end(), opaqueLess);
        }
    }

    /** \returns pass 名字。 */
    const std::string& name() const noexcept { return m_name; }

    /** \returns 颜色目标句柄。 */
    TextureHandle color() const noexcept { return m_color; }

    /** \returns 深度目标句柄。 */
    TextureHandle depth() const noexcept { return m_depth; }

    /** \returns 是否要清屏色。 */
    bool clearsColor() const noexcept { return m_clear_color_enabled; }

    /** \returns 是否要清屏深度。 */
    bool clearsDepth() const noexcept { return m_clear_depth_enabled; }

    /** \returns 清屏色，4 个 float。 */
    const float* clearColor() const noexcept { return m_clear_color; }

    /** \returns 清屏深度。 */
    float clearDepth() const noexcept { return m_clear_depth; }

    /** \returns packet 列表。 */
    const std::vector<RenderPacket>& packets() const noexcept { return m_packets; }

private:
    std::string m_name;
    TextureHandle m_color{};
    TextureHandle m_depth{};
    std::vector<RenderPacket> m_packets;

    bool m_clear_color_enabled = false;
    float m_clear_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};

    bool m_clear_depth_enabled = false;
    float m_clear_depth = 1.0f;

    // 默认按不透明处理；透明阶段显式打开
    bool m_depth_distance_transparent = false;

    bool m_viewport_enabled = false;
    float m_viewport[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

/**
 * 一帧的容器。
 *
 * ```
 * frame.begin();
 * RenderPass& opaque = frame.addPass("opaque", swapchain_color, swapchain_depth);
 * RenderPacket& packet = opaque.append();
 * frame.record(command_buffer);
 * ```
 */
class SceneFrame {
public:
    /** 开始新的一帧：清空 pass 列表与默认目标。 */
    void begin() noexcept {
        m_passes.clear();
        m_render_target = {};
    }

    /**
     * 设置默认渲染目标（addPass 不给目标时用）。
     *
     * \param color 颜色目标；空句柄表示后备缓冲。
     * \param depth 深度目标。
     */
    void setRenderTarget(TextureHandle color, TextureHandle depth = {}) noexcept {
        m_render_target = color;
        m_render_target_depth = depth;
    }

    /**
     * 追加一个 pass。
     *
     * \param name 名字，之后可按名查找。
     * \param color 颜色目标；空句柄表示用默认目标。
     * \param depth 深度目标；空句柄表示用默认目标。
     * \returns pass 引用。后续 addPass 会让它失效（容器扩容、元素搬家），要回头
     *          改某个 pass 请用 passAt()。
     */
    RenderPass& addPass(std::string name, TextureHandle color = {}, TextureHandle depth = {}) {
        if (!color.valid()) {
            color = m_render_target;
            depth = m_render_target_depth;
        }
        m_passes.emplace_back(std::move(name), color, depth);
        return m_passes.back();
    }

    /**
     * 设置目标尺寸（物理像素）。
     *
     * 只有一个用途：某些 packet 声明了裁剪框之后，后面不声明裁剪框的 packet 需要
     * 恢复成满目标，而引擎得知道满目标有多大。
     *
     * \param width 物理像素宽。
     * \param height 物理像素高。
     */
    void setTargetExtent(std::uint32_t width, std::uint32_t height) noexcept {
        m_extent_width = width;
        m_extent_height = height;
    }

    /**
     * 排序并下发整帧。
     *
     * 逐 pass：排序 → beginRenderPass → 可选清屏 → 逐 packet 绑状态并 draw →
     * 恢复满目标裁剪框 → endRenderPass。
     *
     * \param commands 命令缓冲。
     * \param frustum 视锥；传 nullptr 表示不剔除。只有填了 has_bounds 的 packet
     *                才参与剔除，没填的一律画——宁可多画，不可错剔。
     */
    void record(ICommandBuffer& commands, const Frustum* frustum = nullptr) {
        m_last_draw_count = 0;
        for (RenderPass& pass : m_passes) {
            // 没有 packet 但要求清屏的 pass 不能跳过：
            // "先清一块再画" 与 "这一帧只清屏" 都是合法需求，
            // 跳过的结果是目标保留上一帧内容（窗口上就是黑屏）。
            const bool clears_only = pass.clearsColor() || pass.clearsDepth();
            if (pass.packets().empty() && !clears_only) {
                continue;
            }
            pass.sortPackets();

            commands.beginRenderPass(pass.color(), pass.depth());
            if (pass.clearsColor()) {
                commands.clearColorAndDepth(pass.clearColor(), pass.clearDepth());
            }
            // 视口同理是命令流状态：这一 pass 指定了就设，结束时恢复满目标。
            if (pass.hasViewport()) {
                const float* viewport = pass.viewport();
                commands.setViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
            }

            PipelineHandle bound_pipeline{};
            bool scissor_active = false;
            const std::vector<RenderPacket>& packets = pass.packets();

            // 剔除判定：没填包围盒的一律算可见——剔除是"锦上添花"，错剔才是事故。
            const auto visible = [frustum](const RenderPacket& packet) {
                return frustum == nullptr || !packet.has_bounds ||
                       frustum->testAabb(packet.bounds_min, packet.bounds_max);
            };

            for (std::size_t i = 0; i < packets.size();) {
                const RenderPacket& head = packets[i];
                if (!visible(head)) {
                    ++i;
                    continue;
                }

                if (!(head.pipeline == bound_pipeline)) {
                    commands.bindPipeline(head.pipeline);
                    bound_pipeline = head.pipeline;
                }
                // 裁剪框：只有声明了才改；一旦改过，后面不裁剪的包要显式恢复满目标，
                // 否则会继承上一包的裁剪框
                if (head.scissor_width != 0) {
                    commands.setScissor(head.scissor_x, head.scissor_y, head.scissor_width,
                                        head.scissor_height);
                    scissor_active = true;
                } else if (scissor_active && m_extent_width != 0 && m_extent_height != 0) {
                    commands.setScissor(0, 0, m_extent_width, m_extent_height);
                    scissor_active = false;
                }
                commands.bindVertexBuffer(head.vertex_buffer, head.vertex_offset);
                if (head.instance_buffer.valid()) {
                    commands.bindInstanceBuffer(head.instance_buffer, head.instance_offset);
                }
                commands.bindIndexBuffer(head.index_buffer, head.wide_indices, head.index_offset);
                for (std::uint32_t t = 0; t < head.texture_count; ++t) {
                    commands.bindTexture(head.textures[t], t);
                }
                if (head.push_size != 0) {
                    commands.pushConstants(
                        std::span<const std::byte>(head.push_constants, head.push_size));
                }

                if (head.indirect_buffer.valid()) {
                    // 计数在 GPU 上：这里只说明从哪个缓冲、按什么步长读几条
                    commands.drawIndexedIndirect(head.indirect_buffer, 0, head.indirect_count,
                                                 head.indirect_stride);
                    ++m_last_draw_count;
                    ++i;
                    continue;
                }

                // 合并：只合相邻 + 状态完全相同 + 索引段首尾相接的包。
                // 不相邻的不合——排序会打乱顺序，合并就得重排索引缓冲，风险远大于收益。
                // 合并必须止步于被剔除的包：它的状态虽然和 head 一样，但它在视锥外，
                // 并进来的唯一后果就是把本该省掉的图元又画了一遍。
                std::uint32_t merged_index_count = head.index_count;
                std::size_t next = i + 1;
                while (next < packets.size() && visible(packets[next]) &&
                       canMergePackets(head, packets[next], merged_index_count)) {
                    merged_index_count += packets[next].index_count;
                    ++next;
                }

                ++m_last_draw_count;
                commands.drawIndexed(merged_index_count, head.instance_count, head.first_index,
                                     head.base_vertex, head.first_instance);
                i = next;
            }

            // 裁剪框是命令流状态，不会随 pass 结束自动复原。
            // 这一 pass 改过它，就必须在下一个 pass 之前恢复满目标，否则下一个 pass
            // 的绘制会被上一个 pass 的裁剪框静默裁掉
            if (scissor_active && m_extent_width != 0 && m_extent_height != 0) {
                commands.setScissor(0, 0, m_extent_width, m_extent_height);
            }
            // 视口一样：这一 pass 改过就恢复满目标，别让下一个 pass 继承小视口。
            if (pass.hasViewport() && m_extent_width != 0 && m_extent_height != 0) {
                commands.setViewport(0.0F, 0.0F, static_cast<float>(m_extent_width),
                                     static_cast<float>(m_extent_height));
            }

            commands.endRenderPass();
        }
    }

    /**
     * \returns 上一帧实际下发的 draw 次数（合并与剔除之后的真实数字）。
     */
    [[nodiscard]] std::size_t lastDrawCount() const noexcept { return m_last_draw_count; }

    /** \returns pass 数量。 */
    std::size_t passCount() const noexcept { return m_passes.size(); }

    /** \returns pass 列表。 */
    const std::vector<RenderPass>& passes() const noexcept { return m_passes; }

    /**
     * 按索引取 pass。
     *
     * \param index 下标，必须小于 passCount()。
     * \returns pass 引用。
     */
    RenderPass& passAt(std::size_t index) noexcept { return m_passes[index]; }

private:
    TextureHandle m_render_target{};
    TextureHandle m_render_target_depth{};
    std::vector<RenderPass> m_passes;
    std::uint32_t m_extent_width = 0;
    std::uint32_t m_extent_height = 0;
    std::size_t m_last_draw_count = 0;
};

}  // namespace mc
