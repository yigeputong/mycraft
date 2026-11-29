// =============================================================================
// MyCraft — 场景层：把"这一帧要画什么"和"怎么调 RHI"分开
//
// 模型（三段式）：
//     SceneFrame  一帧的容器，按顺序持有若干 RenderPass
//     RenderPass  一个渲染目标 + 一组已排序的 RenderPacket
//     RenderPacket  一次 draw 所需的全部东西，纯值类型
//
// 约定：
//   * 收集阶段（业务层）只往 RenderPass 里 append，不做任何图形 API 调用。
//   * 排序在 submit() 之前一次性完成：不透明按管线求稳定序，透明按距离倒序。
//   * RenderPacket 是值类型，帧内有效、帧外不保留；它是"每帧重建"的一次性描述，
//     不持有资源所有权（句柄失效由 RHI 的 Ref 负责）。
//   * 本层不加载资源、不建管线、不做材质变体，也不做 RenderGraph 式的依赖分析。
// =============================================================================

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "MyCraft/rhi.hpp"

namespace mc {

// 一个 packet 最多绑几张贴图。超出就该拆成多个 packet 或改成 UBO 里的间接索引。
inline constexpr std::uint32_t kMaxPacketTextures = 4;

// push constant 的上限（Vulkan 保证最少 128 字节）。
inline constexpr std::uint32_t kMaxPushConstantBytes = 128;

// 一次 draw 的全部输入。
//
// 刻意保持"平坦"：没有虚函数、没有指针、没有堆分配。
// 这样整帧的 packet 可以放在一个 vector 里连续存放，排序时移动成本低。
struct RenderPacket {
    PipelineHandle pipeline{};
    BufferHandle vertex_buffer{};
    BufferHandle index_buffer{};
    BufferHandle instance_buffer{};  // 空句柄表示不读实例数据

    std::uint64_t vertex_offset = 0;
    std::uint64_t index_offset = 0;
    std::uint64_t instance_offset = 0;

    std::uint32_t index_count = 0;
    std::uint32_t first_index = 0;
    std::int32_t base_vertex = 0;
    std::uint32_t instance_count = 1;
    std::uint32_t first_instance = 0;

    // 索引是 32 位还是 16 位。写进 packet 而不是让引擎猜：索引缓冲的来源
    // 可能是地形（32 位）也可能是小网格（16 位），猜错就是全黑。
    bool wide_indices = false;

    std::uint32_t texture_count = 0;
    TextureHandle textures[kMaxPacketTextures]{};

    std::uint32_t push_size = 0;
    std::byte push_constants[kMaxPushConstantBytes]{};

    // 间接绘制：非空时"画多少条、每条多少实例"从缓冲里读，上面那些 count 只作声明用途。
    // 这是在 packet 层就把"计数来源"写清楚——引擎不去猜这一包该用 draw 还是 drawIndirect。
    BufferHandle indirect_buffer{};
    std::uint32_t indirect_count = 0;
    std::uint32_t indirect_stride = sizeof(DrawIndirectCommand);

    // 透明排序用：越大越远（先画远的）。
    float depth = 0.0f;

    // 裁剪框（物理像素，y 从底边算，与 RHI 的 setScissor 同一坐标系）。
    // width == 0 表示"不裁剪"。UI 每一段文字/面板都带自己的裁剪框，
    // 所以这一项必须是 packet 的一部分，而不是 pass 的状态——
    // 否则同一 pass 里不同裁剪框的绘制无法排序。
    std::int32_t scissor_x = 0;
    std::int32_t scissor_y = 0;
    std::uint32_t scissor_width = 0;
    std::uint32_t scissor_height = 0;
};

// 不透明物体的排序：同管线的相邻，其余保持提交顺序（稳定排序）。
inline bool opaqueLess(const RenderPacket& left, const RenderPacket& right) noexcept {
    if (left.pipeline.index != right.pipeline.index) {
        return left.pipeline.index < right.pipeline.index;
    }
    return left.pipeline.generation < right.pipeline.generation;
}

// 透明物体的排序：远的先画；同距离再按管线分组，减少状态切换。
inline bool transparentLess(const RenderPacket& left, const RenderPacket& right) noexcept {
    if (left.depth != right.depth) {
        return left.depth > right.depth;
    }
    return opaqueLess(left, right);
}

// 一帧里的一个渲染阶段。
//
// 顺序就是语义：谁先 addPass 谁先画。Pass 自己决定目标、清除策略与排序规则，
// 引擎不内置固定顺序（不同的游戏会有不同的 pass 组合）。
class RenderPass {
public:
    RenderPass() = default;
    RenderPass(std::string name, TextureHandle color, TextureHandle depth)
        : m_name(std::move(name)), m_color(color), m_depth(depth) {}

    // 重置成"新的一帧"，但保留 vector 容量——每帧重建不等于每帧分配。
    void clear() noexcept {
        m_packets.clear();
        m_depth_distance_transparent = true;
    }

    void setTarget(TextureHandle color, TextureHandle depth = {}) noexcept {
        m_color = color;
        m_depth = depth;
    }

    void setClearColor(float red, float green, float blue, float alpha) noexcept {
        m_clear_color[0] = red;
        m_clear_color[1] = green;
        m_clear_color[2] = blue;
        m_clear_color[3] = alpha;
        m_clear_color_enabled = true;
    }

    void setClearDepth(float depth) noexcept {
        m_clear_depth = depth;
        m_clear_depth_enabled = true;
    }

    // 透明阶段用：先按距离倒序，再按管线分组。
    void setDepthDistanceSort(bool enabled) noexcept { m_depth_distance_transparent = enabled; }

    RenderPacket& append() {
        m_packets.emplace_back();
        return m_packets.back();
    }

    void sortPackets() {
        if (m_depth_distance_transparent) {
            std::stable_sort(m_packets.begin(), m_packets.end(), transparentLess);
        } else {
            std::stable_sort(m_packets.begin(), m_packets.end(), opaqueLess);
        }
    }

    const std::string& name() const noexcept { return m_name; }
    TextureHandle color() const noexcept { return m_color; }
    TextureHandle depth() const noexcept { return m_depth; }
    bool clearsColor() const noexcept { return m_clear_color_enabled; }
    bool clearsDepth() const noexcept { return m_clear_depth_enabled; }
    const float* clearColor() const noexcept { return m_clear_color; }
    float clearDepth() const noexcept { return m_clear_depth; }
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

    // 默认按不透明处理；透明阶段显式打开。
    bool m_depth_distance_transparent = false;
};

// 一帧的容器。用法：
//
//     frame.begin();
//     RenderPass& opaque = frame.addPass("opaque", swapchain_color, swapchain_depth);
//     ...
//     RenderPacket& packet = opaque.append();
//     ...
//     frame.record(command_buffer);   // 排序 + 逐条下发
class SceneFrame {
public:
    void begin() noexcept {
        m_passes.clear();
        m_render_target = {};
    }

    // 目标为空表示"画到后备缓冲"（交换链）。
    void setRenderTarget(TextureHandle color, TextureHandle depth = {}) noexcept {
        m_render_target = color;
        m_render_target_depth = depth;
    }

    RenderPass& addPass(std::string name, TextureHandle color = {}, TextureHandle depth = {}) {
        if (!color.valid()) {
            color = m_render_target;
            depth = m_render_target_depth;
        }
        m_passes.emplace_back(std::move(name), color, depth);
        return m_passes.back();
    }

    // 目标尺寸（物理像素）。只有一个用途：某些 packet 声明了裁剪框之后，
    // 后面不声明的 packet 需要恢复成"满目标"，而引擎得知道满目标有多大。
    void setTargetExtent(std::uint32_t width, std::uint32_t height) noexcept {
        m_extent_width = width;
        m_extent_height = height;
    }

    void record(ICommandBuffer& commands) {
        for (RenderPass& pass : m_passes) {
            if (pass.packets().empty()) {
                continue;
            }
            pass.sortPackets();

            commands.beginRenderPass(pass.color(), pass.depth());
            if (pass.clearsColor()) {
                commands.clearColorAndDepth(pass.clearColor(), pass.clearDepth());
            }

            PipelineHandle bound_pipeline{};
            bool scissor_active = false;
            for (const RenderPacket& packet : pass.packets()) {
                if (!(packet.pipeline == bound_pipeline)) {
                    commands.bindPipeline(packet.pipeline);
                    bound_pipeline = packet.pipeline;
                }
                // 裁剪框：只有声明了才改；一旦改过，后面"不裁剪"的包要显式恢复满目标，
                // 否则会继承上一包的裁剪框（状态是漏的，这比多一次调用更糟）。
                if (packet.scissor_width != 0) {
                    commands.setScissor(packet.scissor_x, packet.scissor_y,
                                        packet.scissor_width, packet.scissor_height);
                    scissor_active = true;
                } else if (scissor_active && m_extent_width != 0 && m_extent_height != 0) {
                    commands.setScissor(0, 0, m_extent_width, m_extent_height);
                    scissor_active = false;
                }
                commands.bindVertexBuffer(packet.vertex_buffer, packet.vertex_offset);
                if (packet.instance_buffer.valid()) {
                    commands.bindInstanceBuffer(packet.instance_buffer, packet.instance_offset);
                }
                commands.bindIndexBuffer(packet.index_buffer, packet.index_offset, packet.wide_indices);
                for (std::uint32_t i = 0; i < packet.texture_count; ++i) {
                    commands.bindTexture(packet.textures[i], i);
                }
                if (packet.push_size != 0) {
                    commands.pushConstants(std::span<const std::byte>(packet.push_constants, packet.push_size));
                }
                if (packet.indirect_buffer.valid()) {
                    // 计数在 GPU 上：这里只说明"从哪个缓冲、按什么步长读几条"。
                    commands.drawIndexedIndirect(packet.indirect_buffer, 0, packet.indirect_count,
                                                 packet.indirect_stride);
                } else {
                    commands.drawIndexed(packet.index_count, packet.instance_count, packet.first_index,
                                         packet.base_vertex, packet.first_instance);
                }
            }

            // 裁剪框是"命令流状态"，不会随着 pass 结束自动复原。
            // 这一 pass 改过它，就必须在下发下一 pass 之前恢复满目标——
            // 否则下一个 pass 的绘制会被上一个 pass 的裁剪框静默裁掉（GL 尤其明显）。
            if (scissor_active && m_extent_width != 0 && m_extent_height != 0) {
                commands.setScissor(0, 0, m_extent_width, m_extent_height);
            }

            commands.endRenderPass();
        }
    }

    std::size_t passCount() const noexcept { return m_passes.size(); }
    const std::vector<RenderPass>& passes() const noexcept { return m_passes; }

    // 按索引取 pass。addPass 返回的引用会被后续 addPass 失效（容器扩容、元素搬家），
    // 所以"建完全部 pass 之后再回头改某个 pass"的用法必须走这里。
    RenderPass& passAt(std::size_t index) noexcept { return m_passes[index]; }

private:
    TextureHandle m_render_target{};
    TextureHandle m_render_target_depth{};
    std::vector<RenderPass> m_passes;
    std::uint32_t m_extent_width = 0;
    std::uint32_t m_extent_height = 0;
};

}  // namespace mc
