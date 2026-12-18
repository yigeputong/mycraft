/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

// =============================================================================
//  RHI 冒烟测试（独立可执行文件，不参与游戏构建）
//
//  它同时是"新引擎长什么样"的活样本：init → 窗口 → 设备 → 资源 → 帧循环 → 清理。
//
//  用例（RHI 的验收标准是"同一段业务代码在两个后端跑通"）：
//    1. 清屏
//    2. 带纹理四边形（贴图数组 + sampler2DArray）
//    3. 实例化绘制（独立的每实例数据通道，binding 1）
//    4. 间接绘制（drawIndexedIndirect）
//    5. 离屏渲染再采样（颜色 + 深度）
//    6. 3D 立方体（透视投影 + 深度测试）
//    7. 真实 PNG → 图集数组贴图
//    8. 动画条 → 帧数组（每帧推进 push constant）
//    9. 计算着色器写 SSBO，读回校验
//
//  运行：
//    .\mc-smoke.exe                        跑 120 帧后自动退出（不再需要手动关窗）
//    .\mc-smoke.exe --vulkan               Vulkan
//    .\mc-smoke.exe --headless             跑 6 帧后自动退出（窗口隐藏，CI 用）
//    .\mc-smoke.exe --screenshot shot.png  抓一帧写 PNG 后自动退出（窗口隐藏）
//    .\mc-smoke.exe --screenshot shot.png --screenshot-frame 7
//    .\mc-smoke.exe --frames 0             一直跑，Esc/关窗退出（手动看画面用）
//
//  这段代码刻意把"顺序约束"写在注释里，因为它们是业务层看不见的隐式行为。
// =============================================================================

#include <MyCraft/asset.hpp>
#include <MyCraft/core.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/main.hpp>
#ifdef MC_ENABLE_NET
#include <MyCraft/net.hpp>
#endif
#include <MyCraft/platform.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <imgui.h>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <stb_image_write.h>
#include <string>
#include <utility>
#include <vector>

namespace {

// 饱和度固定的彩虹色，只用来让画面动起来。
void hueToColor(float hue, float color[4]) {
    const float h = hue * 6.0F;
    const int sector = static_cast<int>(h) % 6;
    const float f = h - static_cast<float>(sector);
    constexpr float kLow = 0.25F;
    const float rise = kLow + ((1.0F - kLow) * f);
    const float fall = 1.0F - ((1.0F - kLow) * f);
    switch (sector) {
        case 0:
            color[0] = 1.0F;
            color[1] = rise;
            color[2] = kLow;
            break;
        case 1:
            color[0] = fall;
            color[1] = 1.0F;
            color[2] = kLow;
            break;
        case 2:
            color[0] = kLow;
            color[1] = 1.0F;
            color[2] = rise;
            break;
        case 3:
            color[0] = kLow;
            color[1] = fall;
            color[2] = 1.0F;
            break;
        case 4:
            color[0] = rise;
            color[1] = kLow;
            color[2] = 1.0F;
            break;
        default:
            color[0] = 1.0F;
            color[1] = kLow;
            color[2] = fall;
            break;
    }
    color[3] = 1.0F;
}

// -----------------------------------------------------------------------------
//  用例 2：带纹理四边形
//
//  顶点已经在裁剪空间，所以不需要 uniform——这一条只测 createBuffer /
//  updateBuffer / createTexture / createPipeline / drawIndexed。
// -----------------------------------------------------------------------------
struct QuadResources {
    mc::BufferRef vertices;
    mc::BufferRef indices;
    mc::TextureRef texture;
    mc::ShaderRef vertex_shader;
    mc::ShaderRef fragment_shader;
    mc::PipelineRef pipeline;
    mc::VertexLayout layout;
    bool ready = false;
};

bool buildQuad(mc::IDevice& device, mc::Backend backend, QuadResources& out) {
    struct Vertex {
        float x;
        float y;
        float u;
        float v;
    };

    constexpr Vertex kVertices[4] = {
        {.x = -0.75F, .y = -0.75F, .u = 0.0F, .v = 0.0F},
        {.x = 0.75F, .y = -0.75F, .u = 1.0F, .v = 0.0F},
        {.x = 0.75F, .y = 0.75F, .u = 1.0F, .v = 1.0F},
        {.x = -0.75F, .y = 0.75F, .u = 0.0F, .v = 1.0F},
    };
    constexpr std::uint16_t kIndices[6] = {0, 1, 2, 0, 2, 3};

    out.vertices = device.createBuffer(mc::BufferDesc{
        .size = sizeof(kVertices),
        .usage = mc::BufferUsage::Vertex,
        .debug_name = "quad-vertices",
    });
    out.indices = device.createBuffer(mc::BufferDesc{
        .size = sizeof(kIndices),
        .usage = mc::BufferUsage::Index,
        .debug_name = "quad-indices",
    });
    if (!out.vertices || !out.indices) {
        return false;
    }
    device.updateBuffer(out.vertices.handle(), 0, std::as_bytes(std::span<const Vertex>(kVertices)));
    device.updateBuffer(out.indices.handle(), 0, std::as_bytes(std::span<const std::uint16_t>(kIndices)));

    // 8x8 棋盘：程序生成，免得测试依赖磁盘上的某张图。
    constexpr std::uint32_t kTexSize = 8;
    std::vector<std::byte> texels(static_cast<std::size_t>(kTexSize) * kTexSize * 4);
    for (std::uint32_t y = 0; y < kTexSize; ++y) {
        for (std::uint32_t x = 0; x < kTexSize; ++x) {
            const bool light = ((x / 2) + (y / 2)) % 2 == 0;
            const std::byte value = light ? std::byte{0xF0} : std::byte{0x40};
            const std::size_t base = ((static_cast<std::size_t>(y) * kTexSize) + x) * 4;
            texels[base + 0] = value;
            texels[base + 1] = light ? std::byte{0xD0} : std::byte{0x20};
            texels[base + 2] = light ? std::byte{0x60} : std::byte{0x10};
            texels[base + 3] = std::byte{0xFF};
        }
    }

    mc::TextureDesc texture_desc{};
    texture_desc.width = kTexSize;
    texture_desc.height = kTexSize;
    texture_desc.format = mc::TextureFormat::RGBA8_UNorm;
    texture_desc.usage = mc::TextureUsage::Sampled;
    texture_desc.sampler.min_filter = mc::Filter::Nearest;
    texture_desc.sampler.mag_filter = mc::Filter::Nearest;
    texture_desc.sampler.mipmap_filter = mc::Filter::Nearest;
    texture_desc.debug_name = "quad-checker";
    out.texture = device.createTexture(texture_desc);
    if (!out.texture) {
        return false;
    }
    device.updateTexture(out.texture.handle(), 0, 0, std::span<const std::byte>(texels.data(), texels.size()));

    out.vertex_shader = mc::loadShader(device, backend, "quad", mc::ShaderStage::Vertex);
    out.fragment_shader = mc::loadShader(device, backend, "quad", mc::ShaderStage::Fragment);
    if (!out.vertex_shader || !out.fragment_shader) {
        return false;
    }

    mc::VertexLayout layout{};
    layout.attributes = {
        mc::VertexAttribute{.location = 0, .format = mc::VertexFormat::Vec2, .offset = 0},
        mc::VertexAttribute{.location = 1, .format = mc::VertexFormat::Vec2, .offset = 8},
    };
    layout.stride = sizeof(Vertex);
    out.layout = layout;

    mc::PipelineDesc pipeline_desc{};
    pipeline_desc.vertex_shader = out.vertex_shader.handle();
    pipeline_desc.fragment_shader = out.fragment_shader.handle();
    pipeline_desc.vertex_layout = std::move(layout);
    pipeline_desc.color_format = mc::TextureFormat::RGBA8_UNorm;
    // 着色器里有一个 { float uLayer; } 的 push constant 块：std140 把它补齐成 16 字节，
    // 而引擎的校验比较的是"驱动报告的块大小"，所以这里必须写 16，不是 4。
    pipeline_desc.push_constant_size = sizeof(float) * 4;
    pipeline_desc.debug_name = "quad-pipeline";
    out.pipeline = device.createPipeline(pipeline_desc);
    if (!out.pipeline) {
        return false;
    }

    out.ready = true;
    return true;
}

// -----------------------------------------------------------------------------
//  用例 10：视锥剔除
//
//  剔除是全引擎唯一"少画了也看不出来"的功能：画错会立刻暴露，少画不会。
//  所以这条用例不靠眼睛，直接对比 SceneFrame::lastDrawCount()：
//
//  - split：四个包 push constant 各不相同 → 状态不同，永不合并；不剔除 4 次、
//           剔除后 2 次（后两个的包围盒在视锥外）；
//  - merge：四个包状态完全相同、索引段首尾相接 → 不剔除时合成 1 次；把第 2 个
//           包判到视锥外之后，合并必须在那里断开 → 2 次（第 1 包单独一次、
//           第 3+4 包一次）。如果合并越过了被剔除的包，这里会看到 1。
// -----------------------------------------------------------------------------
struct CullResources {
    mc::BufferRef indices;
    // 剔除的产物不展示，画到一张离屏目标就够了（不声明 Sampled，免得被误用）。
    mc::TextureRef color;
    mc::TextureRef depth;
    bool ready = false;
};

bool buildCull(mc::IDevice& device, CullResources& out) {
    constexpr std::size_t kSegments = 4;
    constexpr std::uint16_t kQuadIndices[6] = {0, 1, 2, 0, 2, 3};

    std::array<std::uint16_t, kSegments * 6> indices{};
    for (std::size_t segment = 0; segment < kSegments; ++segment) {
        for (std::size_t i = 0; i < 6; ++i) {
            indices[(segment * 6) + i] = kQuadIndices[i];
        }
    }

    out.indices = device.createBuffer(mc::BufferDesc{
        .size = sizeof(indices),
        .usage = mc::BufferUsage::Index,
        .debug_name = "cull-indices",
    });
    if (!out.indices) {
        return false;
    }
    device.updateBuffer(out.indices.handle(), 0, std::as_bytes(std::span<const std::uint16_t>(indices)));

    out.color = device.createTexture(mc::TextureDesc{
        .width = 64,
        .height = 64,
        .array_layers = 1,
        .mip_levels = 1,
        .format = mc::TextureFormat::RGBA8_UNorm,
        .usage = mc::TextureUsage::RenderTarget,
        .sampler = mc::SamplerDesc{.min_filter = mc::Filter::Nearest, .mag_filter = mc::Filter::Nearest},
        .debug_name = "cull-color",
    });
    if (!out.color) {
        return false;
    }
    out.depth = device.createTexture(mc::TextureDesc{
        .width = 64,
        .height = 64,
        .array_layers = 1,
        .mip_levels = 1,
        .format = mc::TextureFormat::D32_SFloat,
        .usage = mc::TextureUsage::DepthTarget,
        .sampler = mc::SamplerDesc{.min_filter = mc::Filter::Nearest, .mag_filter = mc::Filter::Nearest},
        .debug_name = "cull-depth",
    });
    if (!out.depth) {
        return false;
    }

    out.ready = true;
    return true;
}

// -----------------------------------------------------------------------------
//  用例 3：实例化绘制
//
//  顶点流复用用例 2 的四边形；每个实例的位置与缩放来自实例流（binding 1），
//  整体颜色来自 push constant——这一条把两条通道一起走一遍。
// -----------------------------------------------------------------------------
struct InstanceResources {
    mc::BufferRef instances;
    mc::ShaderRef vertex_shader;
    mc::ShaderRef fragment_shader;
    mc::PipelineRef pipeline;
    bool ready = false;
};

struct InstanceData {
    float offset_x;
    float offset_y;
    float scale;
    float layer;  // 采样图集的哪一层（方块 id 落到 layer 就是这个形状）
};

bool buildInstances(mc::IDevice& device, mc::Backend backend, const QuadResources& quad, InstanceResources& out) {
    constexpr InstanceData kInstances[3] = {
        {.offset_x = -0.45F, .offset_y = 0.35F, .scale = 0.45F, .layer = 3.0F},
        {.offset_x = 0.45F, .offset_y = 0.35F, .scale = 0.32F, .layer = 7.0F},
        {.offset_x = 0.0F, .offset_y = -0.42F, .scale = 0.55F, .layer = 12.0F},
    };

    out.instances = device.createBuffer(mc::BufferDesc{
        .size = sizeof(kInstances),
        .usage = mc::BufferUsage::Vertex,
        .debug_name = "instances",
    });
    if (!out.instances) {
        return false;
    }
    device.updateBuffer(out.instances.handle(), 0, std::as_bytes(std::span(kInstances)));

    out.vertex_shader = mc::loadShader(device, backend, "inst", mc::ShaderStage::Vertex);
    out.fragment_shader = mc::loadShader(device, backend, "inst", mc::ShaderStage::Fragment);
    if (!out.vertex_shader || !out.fragment_shader) {
        return false;
    }

    mc::VertexLayout instance_layout{};
    instance_layout.attributes = {
        mc::VertexAttribute{.location = 2, .format = mc::VertexFormat::Vec2, .offset = 0},
        mc::VertexAttribute{.location = 3, .format = mc::VertexFormat::Float, .offset = 8},
        mc::VertexAttribute{.location = 4, .format = mc::VertexFormat::Float, .offset = 12},
    };
    instance_layout.stride = sizeof(InstanceData);

    mc::PipelineDesc pipeline_desc{};
    pipeline_desc.vertex_shader = out.vertex_shader.handle();
    pipeline_desc.fragment_shader = out.fragment_shader.handle();
    pipeline_desc.vertex_layout = quad.layout;
    pipeline_desc.instance_layout = std::move(instance_layout);
    pipeline_desc.color_format = mc::TextureFormat::RGBA8_UNorm;
    pipeline_desc.push_constant_size = sizeof(float) * 4;
    pipeline_desc.debug_name = "instanced-pipeline";
    out.pipeline = device.createPipeline(pipeline_desc);
    if (!out.pipeline) {
        return false;
    }

    out.ready = true;
    return true;
}

// -----------------------------------------------------------------------------
//  用例 4：间接绘制
//
//  参数放在 GPU 缓冲里，CPU 只告诉后端"读这个缓冲、几条命令"。
// -----------------------------------------------------------------------------
struct IndirectResources {
    mc::BufferRef commands;
    bool ready = false;
};

bool buildIndirect(mc::IDevice& device, IndirectResources& out) {
    // 每条命令画同一个四边形的一个实例：first_instance 直接选实例流里的下标。
    constexpr mc::DrawIndirectCommand kCommands[2] = {
        mc::DrawIndirectCommand{
            .index_count = 6,
            .instance_count = 1,
            .first_index = 0,
            .vertex_offset = 0,
            .first_instance = 0,
        },
        mc::DrawIndirectCommand{
            .index_count = 6,
            .instance_count = 1,
            .first_index = 0,
            .vertex_offset = 0,
            .first_instance = 2,
        },
    };

    out.commands = device.createBuffer(mc::BufferDesc{
        .size = sizeof(kCommands),
        .usage = mc::BufferUsage::Indirect,
        .debug_name = "indirect-commands",
    });
    if (!out.commands) {
        return false;
    }
    device.updateBuffer(out.commands.handle(), 0, std::as_bytes(std::span(kCommands)));

    out.ready = true;
    return true;
}

// -----------------------------------------------------------------------------
//  用例 5：离屏渲染
// -----------------------------------------------------------------------------
struct OffscreenResources {
    mc::TextureRef color;
    // 深度目标不是可选项：GL 的默认 framebuffer 没有深度附件，
    // 所以"往窗口直接画 3D"在 GL 上等于关掉遮挡关系。
    mc::TextureRef depth;
    bool ready = false;
};

bool buildOffscreen(mc::IDevice& device, OffscreenResources& out) {
    out.color = device.createTexture(mc::TextureDesc{
        .width = 256,
        .height = 256,
        .array_layers = 1,
        .mip_levels = 1,
        .format = mc::TextureFormat::RGBA8_UNorm,
        // 既要能当渲染目标写，又要能被采样读——两个用途必须同时声明。
        .usage = mc::TextureUsage::RenderTarget | mc::TextureUsage::Sampled,
        .sampler = mc::SamplerDesc{.min_filter = mc::Filter::Nearest, .mag_filter = mc::Filter::Nearest},
        .debug_name = "offscreen-color",
    });
    if (!out.color) {
        return false;
    }
    out.depth = device.createTexture(mc::TextureDesc{
        .width = 256,
        .height = 256,
        .array_layers = 1,
        .mip_levels = 1,
        .format = mc::TextureFormat::D32_SFloat,
        .usage = mc::TextureUsage::DepthTarget,
        .sampler = mc::SamplerDesc{.min_filter = mc::Filter::Nearest, .mag_filter = mc::Filter::Nearest},
        .debug_name = "offscreen-depth",
    });
    if (!out.depth) {
        return false;
    }

    out.ready = true;
    return true;
}

// -----------------------------------------------------------------------------
//  用例 6：3D 立方体
//
//  三个不同姿态，靠深度附件产生遮挡关系。
// -----------------------------------------------------------------------------
struct CubeResources {
    mc::BufferRef vertices;
    mc::BufferRef indices;
    mc::PipelineRef pipeline;
    std::array<glm::mat4, 3> mvp{};  // 每个实例一个 MVP，直接当 push constant
    bool ready = false;
};

bool buildCube(mc::IDevice& device, mc::Backend backend, const mc::VertexLayout& layout, CubeResources& out) {
    // 24 个顶点（每面 4 个），每个顶点 8 个 float：位置 3 + UV 2 + 法线 3。
    // 面与面之间不共享顶点，因为法线不同——共享会让光照糊成一片。
    struct Vertex {
        float position[3];
        float uv[2];
        float normal[3];
    };

    constexpr float kHalf = 0.6F;
    constexpr Vertex kVertices[24] = {
        // +Z
        {.position = {-kHalf, -kHalf, kHalf}, .uv = {0, 0}, .normal = {0, 0, 1}},
        {.position = {kHalf, -kHalf, kHalf}, .uv = {1, 0}, .normal = {0, 0, 1}},
        {.position = {kHalf, kHalf, kHalf}, .uv = {1, 1}, .normal = {0, 0, 1}},
        {.position = {-kHalf, kHalf, kHalf}, .uv = {0, 1}, .normal = {0, 0, 1}},
        // -Z
        {.position = {kHalf, -kHalf, -kHalf}, .uv = {0, 0}, .normal = {0, 0, -1}},
        {.position = {-kHalf, -kHalf, -kHalf}, .uv = {1, 0}, .normal = {0, 0, -1}},
        {.position = {-kHalf, kHalf, -kHalf}, .uv = {1, 1}, .normal = {0, 0, -1}},
        {.position = {kHalf, kHalf, -kHalf}, .uv = {0, 1}, .normal = {0, 0, -1}},
        // +X
        {.position = {kHalf, -kHalf, kHalf}, .uv = {0, 0}, .normal = {1, 0, 0}},
        {.position = {kHalf, -kHalf, -kHalf}, .uv = {1, 0}, .normal = {1, 0, 0}},
        {.position = {kHalf, kHalf, -kHalf}, .uv = {1, 1}, .normal = {1, 0, 0}},
        {.position = {kHalf, kHalf, kHalf}, .uv = {0, 1}, .normal = {1, 0, 0}},
        // -X
        {.position = {-kHalf, -kHalf, -kHalf}, .uv = {0, 0}, .normal = {-1, 0, 0}},
        {.position = {-kHalf, -kHalf, kHalf}, .uv = {1, 0}, .normal = {-1, 0, 0}},
        {.position = {-kHalf, kHalf, kHalf}, .uv = {1, 1}, .normal = {-1, 0, 0}},
        {.position = {-kHalf, kHalf, -kHalf}, .uv = {0, 1}, .normal = {-1, 0, 0}},
        // +Y
        {.position = {-kHalf, kHalf, kHalf}, .uv = {0, 0}, .normal = {0, 1, 0}},
        {.position = {kHalf, kHalf, kHalf}, .uv = {1, 0}, .normal = {0, 1, 0}},
        {.position = {kHalf, kHalf, -kHalf}, .uv = {1, 1}, .normal = {0, 1, 0}},
        {.position = {-kHalf, kHalf, -kHalf}, .uv = {0, 1}, .normal = {0, 1, 0}},
        // -Y
        {.position = {-kHalf, -kHalf, -kHalf}, .uv = {0, 0}, .normal = {0, -1, 0}},
        {.position = {kHalf, -kHalf, -kHalf}, .uv = {1, 0}, .normal = {0, -1, 0}},
        {.position = {kHalf, -kHalf, kHalf}, .uv = {1, 1}, .normal = {0, -1, 0}},
        {.position = {-kHalf, -kHalf, kHalf}, .uv = {0, 1}, .normal = {0, -1, 0}},
    };
    constexpr std::uint16_t kIndices[36] = {
        0,  1,  2,  0,  2,  3,  4,  5,  6,  4,  6,  7,  8,  9,  10, 8,  10, 11,
        12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23,
    };

    out.vertices = device.createBuffer(
        mc::BufferDesc{.size = sizeof(kVertices), .usage = mc::BufferUsage::Vertex, .debug_name = "cube-vertices"});
    out.indices = device.createBuffer(
        mc::BufferDesc{.size = sizeof(kIndices), .usage = mc::BufferUsage::Index, .debug_name = "cube-indices"});
    if (!out.vertices || !out.indices) {
        return false;
    }
    device.updateBuffer(out.vertices.handle(), 0, std::as_bytes(std::span(kVertices)));
    device.updateBuffer(out.indices.handle(), 0, std::as_bytes(std::span(kIndices)));

    const mc::ShaderRef vertex_shader = mc::loadShader(device, backend, "cube", mc::ShaderStage::Vertex);
    const mc::ShaderRef fragment_shader = mc::loadShader(device, backend, "cube", mc::ShaderStage::Fragment);
    if (!vertex_shader || !fragment_shader) {
        return false;
    }

    out.pipeline = device.createPipeline(mc::PipelineDesc{
        .vertex_shader = vertex_shader.handle(),
        .fragment_shader = fragment_shader.handle(),
        .vertex_layout = layout,
        .state = mc::GraphicsPipelineState{},
        .color_format = mc::TextureFormat::RGBA8_UNorm,
        // 深度格式必须和离屏深度贴图一致，否则管线会被拒绝。
        .depth_format = mc::TextureFormat::D32_SFloat,
        .push_constant_size = sizeof(out.mvp[0]),
        .debug_name = "cube",
    });
    if (!out.pipeline) {
        return false;
    }

    // 相机站在 +Z 看向原点；等价于把世界往 -Z 平移 6。用 lookAt 而不是手写平移：
    // 视线方向一改，平移量就得跟着算，这里不用。
    const glm::mat4 view =
        glm::lookAt(glm::vec3{0.0F, 0.0F, 6.0F}, glm::vec3{0.0F, 0.0F, 0.0F}, glm::vec3{0.0F, 1.0F, 0.0F});
    // 投影矩阵三个后端共用一份：深度 [0,1]、裁剪空间 Y 向下，不再需要传后端。
    const glm::mat4 projection = mc::makePerspective(0.9F, 1.0F, 0.1F, 50.0F);
    for (std::size_t i = 0; i < out.mvp.size(); ++i) {
        const float offset = (static_cast<float>(i) - 1.0F) * 0.75F;
        const auto angle = static_cast<float>(i);
        const glm::mat4 model = glm::translate(glm::mat4{1.0F}, glm::vec3{offset, offset * 0.4F, 0.0F}) *
                                glm::rotate(glm::mat4{1.0F}, 0.6F * angle, glm::vec3{0.0F, 1.0F, 0.0F}) *
                                glm::rotate(glm::mat4{1.0F}, (0.4F * angle) + 0.3F, glm::vec3{1.0F, 0.0F, 0.0F});
        out.mvp[i] = projection * view * model;
    }

    out.ready = true;
    return true;
}

// -----------------------------------------------------------------------------
//  用例 9：计算着色器写 SSBO，再同步读回校验
//
//  这是唯一一个"不用眼睛看"的用例：结果靠 CPU 比对数值，两个后端必须都得到
//  expected[i] == i * 2 + 7。它同时验证三件事：
//    1. ShaderStage::Compute 的着色器能创建、能连成计算管线；
//    2. bindStorageBuffer 的 set/binding 编号在两个后端映射到同一处；
//    3. 写完之后不靠"碰巧"也能读到——中间那道 memoryBarrier 是必须的。
// -----------------------------------------------------------------------------
constexpr std::uint32_t kComputeCount = 256;     // 元素个数
constexpr std::uint32_t kComputeLocalSize = 64;  // 与 fill.comp 的 local_size_x 一致

struct ComputeResources {
    mc::BufferRef data;
    mc::ShaderRef shader;
    mc::ComputePipelineRef pipeline;
    bool ready = false;
};

bool buildCompute(mc::IDevice& device, mc::Backend backend, ComputeResources& out) {
    // 输入就是下标本身：values[i] = i，着色器会把它变成 i * 2 + 7。
    std::vector<std::uint32_t> initial(kComputeCount);
    for (std::uint32_t i = 0; i < kComputeCount; ++i) {
        initial[i] = i;
    }

    out.data = device.createBuffer(mc::BufferDesc{
        .size = static_cast<std::uint64_t>(kComputeCount) * sizeof(std::uint32_t),
        // Storage：着色器可读写；Readback 是给 readBuffer 用的语义标记。
        .usage = mc::BufferUsage::Storage | mc::BufferUsage::Readback,
        .dynamic = false,
        .debug_name = "compute-data",
    });
    if (!out.data) {
        std::println(stderr, "createBuffer(storage) failed");
        return false;
    }
    device.updateBuffer(out.data.handle(), 0, std::as_bytes(std::span<const std::uint32_t>(initial)));

    out.shader = mc::loadShader(device, backend, "fill", mc::ShaderStage::Compute);
    if (!out.shader) {
        return false;
    }

    out.pipeline = device.createComputePipeline(mc::ComputePipelineDesc{
        .shader = out.shader.handle(),
        .push_constant_size = 0,
        .debug_name = "fill",
    });
    if (!out.pipeline) {
        std::println(stderr, "createComputePipeline failed");
        return false;
    }

    out.ready = true;
    return true;
}

// -----------------------------------------------------------------------------
//  用例 0：数学（不需要设备）
//
//  这一条存在的理由很实际：矩阵约定（列主序、手性、深度映射）错了，画面不会崩，
//  只会"看起来怪怪的"——立方体跑出屏幕、远近裁剪面反了。用几个能一眼算出来的
//  恒等式把它钉住，比对着截图猜快得多。
//
//  数学本身来自 glm，这条用例守的不是"glm 对不对"，而是**我们的配置对不对**：
//  深度范围靠 GLM_FORCE_DEPTH_ZERO_TO_ONE 这个宏，宏没传到位就和着色器对不上；
//  列主序靠 glm 的内存布局，布局变了 push constant 就得转置。
// -----------------------------------------------------------------------------
bool checkMath() {
    const auto near_eq = [](float a, float b, float eps = 1e-4F) { return std::fabs(a - b) <= eps; };

    // 平移：作用在点上要变，作用在方向上不变（w=0）
    const glm::mat4 translate = glm::translate(glm::mat4{1.0F}, glm::vec3{1.0F, 2.0F, 3.0F});
    const glm::vec4 moved = translate * glm::vec4{0.5F, 0.5F, 0.5F, 1.0F};
    const glm::vec4 direction = translate * glm::vec4{0.0F, 0.0F, 1.0F, 0.0F};
    if (!near_eq(moved.x, 1.5F) || !near_eq(moved.y, 2.5F) || !near_eq(moved.z, 3.5F)) {
        return false;
    }
    if (!near_eq(direction.x, 0.0F) || !near_eq(direction.z, 1.0F)) {
        return false;
    }

    // 列主序：平移量落在第 4 列，即 m[3][0..2]；如果哪天变成行主序，这里是第一个报警点
    if (!near_eq(translate[3][0], 1.0F) || !near_eq(translate[3][1], 2.0F) || !near_eq(translate[3][2], 3.0F)) {
        return false;
    }

    // 右手系绕 Y 轴 90°：(1,0,0) → (0,0,-1)
    const glm::mat4 rotate_y = glm::rotate(glm::mat4{1.0F}, glm::radians(90.0F), glm::vec3{0.0F, 1.0F, 0.0F});
    const glm::vec4 rotated = rotate_y * glm::vec4{1.0F, 0.0F, 0.0F, 0.0F};
    if (!near_eq(rotated.x, 0.0F) || !near_eq(rotated.z, -1.0F)) {
        return false;
    }

    // 逆矩阵：M * M⁻¹ 必须是单位矩阵
    const glm::mat4 composed = glm::translate(glm::mat4{1.0F}, glm::vec3{3.0F, -2.0F, 5.0F}) *
                               glm::rotate(glm::mat4{1.0F}, 0.7F, glm::vec3{0.0F, 1.0F, 0.0F}) *
                               glm::rotate(glm::mat4{1.0F}, -0.3F, glm::vec3{1.0F, 0.0F, 0.0F}) *
                               glm::scale(glm::mat4{1.0F}, glm::vec3{2.0F, 0.5F, 1.5F});
    const glm::mat4 identity = composed * glm::inverse(composed);
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            const float expect = (column == row) ? 1.0F : 0.0F;
            if (!near_eq(identity[column][row], expect, 1e-3F)) {
                return false;
            }
        }
    }

    // 投影：深度范围必须是 [0,1]（GLM_FORCE_DEPTH_ZERO_TO_ONE 生效的证据）。
    // 近平面映到 0、远平面映到 1；要是拿到 -1，说明宏没传到位，远平面会被裁剪掉。
    constexpr float kNear = 0.1F;
    constexpr float kFar = 100.0F;
    const glm::mat4 projection = mc::makePerspective(0.9F, 1.0F, kNear, kFar);
    const auto clip_z = [&projection](float z) {
        const glm::vec4 clip = projection * glm::vec4{0.0F, 0.0F, z, 1.0F};
        return clip.z / clip.w;
    };
    if (!near_eq(clip_z(-kNear), 0.0F, 1e-3F) || !near_eq(clip_z(-kFar), 1.0F, 1e-3F)) {
        return false;
    }

    // 观察矩阵：相机在 +Z 看原点，等价于把世界往 -Z 平移 6
    const glm::mat4 view =
        glm::lookAt(glm::vec3{0.0F, 0.0F, 6.0F}, glm::vec3{0.0F, 0.0F, 0.0F}, glm::vec3{0.0F, 1.0F, 0.0F});
    return near_eq(view[3][2], -6.0F, 1e-5F) && near_eq(view[0][0], 1.0F, 1e-5F);
}

// -----------------------------------------------------------------------------
//  命令行参数
// -----------------------------------------------------------------------------
struct SmokeOptions {
    bool use_vulkan = false;
    bool net_test = false;
    bool headless = false;   // 跑 6 帧自动退出
    bool rhi_debug = false;  // --rhi-debug：Vulkan 校验层+debug messenger / OpenGL glCheckErr
    std::string screenshot;  // 非空 = 抓一帧写 PNG
    std::uint32_t screenshot_frame = 5;
    std::uint32_t frames = 0;      // 0 = 不限；其余 = 跑够这么多帧自动退出
    bool frames_explicit = false;  // 命令行是否显式给了 --frames
};

bool parseOptions(int argc, char* argv[], SmokeOptions& out) {
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "--vulkan") == 0) {
            out.use_vulkan = true;
        } else if (std::strcmp(arg, "--net") == 0) {
            out.net_test = true;
        } else if (std::strcmp(arg, "--headless") == 0) {
            out.headless = true;
        } else if (std::strcmp(arg, "--rhi-debug") == 0) {
            out.rhi_debug = true;
        } else if (std::strcmp(arg, "--screenshot") == 0) {
            if (i + 1 >= argc) {
                std::println(stderr, "--screenshot 需要文件路径");
                return false;
            }
            out.screenshot = argv[++i];
        } else if (std::strcmp(arg, "--screenshot-frame") == 0) {
            if (i + 1 >= argc) {
                std::println(stderr, "--screenshot-frame 需要帧号");
                return false;
            }
            out.screenshot_frame = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        } else if (std::strcmp(arg, "--frames") == 0) {
            if (i + 1 >= argc) {
                std::println(stderr, "--frames 需要帧数");
                return false;
            }
            out.frames = static_cast<std::uint32_t>(std::stoul(argv[++i]));
            out.frames_explicit = true;
        } else {
            std::println(stderr,
                         "未知参数：{}（支持 --vulkan --net --headless --rhi-debug --screenshot <path> "
                         "--screenshot-frame <n> --frames <n>）",
                         arg);
            return false;
        }
    }

    // 没显式给帧数时按模式补默认值，保证任何一次运行都会自己结束：
    //   --headless / 截图模式本来就带帧数上限，这里只补"裸跑"的默认值。
    if (!out.frames_explicit) {
        if (out.headless) {
            out.frames = 6;
        } else if (!out.screenshot.empty()) {
            out.frames = out.screenshot_frame + 2;
        } else {
            out.frames = 120;
        }
    }
    return true;
}

// -----------------------------------------------------------------------------
//  截图落盘
// -----------------------------------------------------------------------------
//  captureFrame 返回的行序是 OpenGL 原生的"从下往上"（两个后端一致），这里翻成
//  PNG 需要的"从上往下"。如果哪天截图上下颠倒，第一个要查的就是这个循环。
// -----------------------------------------------------------------------------
bool savePng(const std::string& path, const std::vector<std::byte>& rgba, std::uint32_t width, std::uint32_t height) {
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4U;
    // 先翻成 PNG 需要的"从上往下"再编码；stb 不会替我们翻（颠倒时先查这里）。
    std::vector<std::byte> flipped(static_cast<std::size_t>(width) * height * 4U);
    for (std::uint32_t row = 0; row < height; ++row) {
        std::memcpy(flipped.data() + static_cast<std::size_t>(height - 1U - row) * row_bytes,
                    rgba.data() + static_cast<std::size_t>(row_bytes) * row, row_bytes);
    }
    const int written = stbi_write_png(path.c_str(), static_cast<int>(width), static_cast<int>(height), 4,
                                       flipped.data(), static_cast<int>(row_bytes));
    if (written == 0) {
        std::println(stderr, "stbi_write_png failed: {}", path);
        return false;
    }
    return true;
}

}  // namespace

#ifdef MC_ENABLE_NET
// ============================================================
// 用例 ⑪：传输层回环（默认不跑，`--net` 才跑）
// 绑 127.0.0.1，不碰外网；万一端口被占就打印 SKIPPED 而不是失败。
// ============================================================
namespace {
bool runNetLoopback() {
    constexpr std::uint16_t kPort = 47811;
    constexpr std::chrono::milliseconds kWait{2000};

    auto listener = mc::NetListener::open("127.0.0.1", kPort);
    if (!listener) {
        std::println("net    : SKIPPED (listen failed: {})", listener.error().message);
        return false;
    }

    auto client = mc::NetChannel::connect("127.0.0.1", kPort, kWait);
    if (!client) {
        std::println("net    : SKIPPED (connect failed: {})", client.error().message);
        return false;
    }

    mc::NetChannel server_side;
    if (listener->accept(server_side, kWait) != mc::NetPoll::Message) {
        std::println("net    : SKIPPED (accept timed out)");
        return false;
    }

    const std::string text = "hello, mycraft";
    std::vector<std::byte> payload(text.size());
    std::memcpy(payload.data(), text.data(), text.size());

    if (!client->send(payload)) {
        std::println("net    : FAILED (send: {})", "client");
        return false;
    }

    std::vector<std::byte> received;
    if (server_side.receive(received, kWait) != mc::NetPoll::Message) {
        std::println("net    : FAILED (server received nothing)");
        return false;
    }
    if (received != payload) {
        std::println("net    : FAILED (payload mismatch, {} bytes)", received.size());
        return false;
    }

    // 回程：服务端发、客户端收，顺便证明两个方向都能用。
    if (!server_side.send(received)) {
        std::println("net    : FAILED (send: {})", "server");
        return false;
    }
    std::vector<std::byte> echoed;
    if (client->receive(echoed, kWait) != mc::NetPoll::Message || echoed != payload) {
        std::println("net    : FAILED (echo mismatch)");
        return false;
    }

    // 超限的消息必须在本地就被拒绝，而不是写出去。
    std::vector<std::byte> oversized(mc::kNetMaxMessageBytes + 1);
    if (client->send(oversized)) {
        std::println("net    : FAILED (oversized message was accepted)");
        return false;
    }

    std::println("net    : ok ({} bytes echoed both ways)", payload.size());
    return true;
}
}  // namespace
#endif

int main(int argc, char* argv[]) {
    // 参数按"任意顺序、任意组合"解析：`--headless --vulkan` 与 `--vulkan --headless` 等价。
    SmokeOptions options;
    if (!parseOptions(argc, argv, options)) {
        return 2;
    }
    const bool captures = !options.screenshot.empty();
    const mc::Backend backend = options.use_vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL;

#ifdef MC_ENABLE_NET
    // 网络用例不需要窗口，所以放在 init 之前；只有显式 --net 才跑，避免开发时弹防火墙。
    if (options.net_test) {
        const bool net_ok = runNetLoopback();
        if (!net_ok) {
            return 1;
        }
    }
#endif

    // 数学用例不需要设备，放最前面：它挂了，后面所有坐标相关的结论都不可信。
    const bool math_ok = checkMath();
    std::println("math   : {}", math_ok ? "ok" : "FAILED");
    if (!math_ok) {
        return 1;
    }

    // ---- 1. 日志 → 引擎初始化 ------------------------------------------------
    // init 不会替你挂 sink（隐式行为一律不做），所以先挂一个控制台 sink。
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    mc::Config config;
    config.app_name = "mc-smoke";
    config.features = mc::Feature::Video;  // 这一版只用窗口，不要音频/网络
    if (mc::Status status = mc::init(config); !status) {
        std::println(stderr, "mc::init failed: {}", status.error().message);
        return 1;
    }

    // ---- 2. 窗口 + 设备 ------------------------------------------------------
    // 截图失败要反映到退出码，所以标志放在窗口作用域外面。
    bool screenshot_failed = false;

    // 作用域包住 window 与 device：析构顺序必须是
    //   资源先销毁（它们要在设备还活着的时候还句柄）
    //   设备再销毁（它持有 GL 上下文，上下文挂在窗口上）
    //   窗口最后销毁
    //   mc::shutdown() 更后（它要 SDL_Quit，而 SDL_Quit 之后不能再碰窗口）
    {
        mc::Window window{mc::WindowDesc{
            .title = options.use_vulkan ? "mc rhi smoke (vulkan)" : "mc rhi smoke (opengl)",
            .width = 960,
            .height = 540,
            // 截图/headless 都不需要人看窗口：藏起来既避免闪一下，也符合 CI 的无头语义。
            .hidden = options.headless || captures,
            .graphics_api =
                options.use_vulkan ? mc::WindowDesc::GraphicsApi::Auto : mc::WindowDesc::GraphicsApi::OpenGL,
        }};
        if (!window.valid()) {
            std::println(stderr, "window creation failed");
            mc::shutdown();
            return 1;
        }

        // 隐式行为：createDevice(OpenGL) 会在 window 上创建 GL 上下文并 MakeCurrent。
        // 之后所有设备调用、以及所有 Ref 的析构，都必须在这个线程里发生。
        auto device_result = mc::createDevice(backend, mc::DeviceDesc{.window = &window, .debug = options.rhi_debug});
        if (!device_result) {
            std::println(stderr, "createDevice failed: {}", device_result.error().message);
            mc::shutdown();
            return 1;
        }
        std::shared_ptr<mc::IDevice> const device = std::move(*device_result);

        // 垂直同步热切换：GL 改交换间隔、Vulkan 重建交换链。两个方向都要能回去。
        bool runtime_vsync = false;
        {
            const bool off = device->setVsync(false);
            runtime_vsync = off && device->setVsync(true);
            if (!runtime_vsync) {
                std::println("vsync   : skipped");
            }
        }

        // ImGui：平台层（事件 + NewFrame）与渲染后端（draw data -> packet）是两层。
        (void)mc::imgui::init(window, mc::imgui::Config{.font_size = 15.0F, .font_path = {}});
        mc::ImGuiRenderer ui_renderer;
        const bool ui_ready = ui_renderer.initialize(*device, backend);
        std::println("ui    : {}", ui_ready ? "ok" : "SKIPPED (see errors above)");

        // ---- 用例 ⑦：真实 PNG → 数组贴图 ------------------------------------
        // 这一步验证的是"资产管线"本身：解码、尺寸一致性检查、逐层上传、mip 链生成。
        // 任何一张图坏掉都不会让程序崩，只会让这个用例显示 SKIPPED 并在日志里点名。
        mc::TextureRef atlas{};
        std::size_t atlas_layers = 0;
        {
            const auto files = mc::listFiles(mc::assetPath("textures/block"), ".png");
            if (!files.has_value()) {
                std::println("atlas : SKIPPED ({})", mc::errorText(files.error()));
            } else {
                std::vector<mc::Image> images;
                std::size_t skipped = 0;
                images.reserve(files->size());
                for (const std::string& file : *files) {
                    auto image = mc::loadImage(file);
                    if (!image.has_value()) {
                        std::println("atlas : SKIPPED ({})", mc::errorText(image.error()));
                        images.clear();
                        break;
                    }
                    // 数组贴图要求所有层尺寸一致。方块目录里有 16x512 的动画条
                    // （water_still.png），它不是"尺寸不一致的坏资产"，而是另一种东西：
                    // 动画帧序列。跳过并计数，等真正需要动画时再单独处理。
                    if (!images.empty() &&
                        (image->width != images.front().width || image->height != images.front().height)) {
                        ++skipped;
                        continue;
                    }
                    images.push_back(std::move(*image));
                }

                if (!images.empty()) {
                    mc::SamplerDesc sampler{};
                    sampler.mag_filter = mc::Filter::Nearest;
                    sampler.min_filter = mc::Filter::Nearest;
                    sampler.mipmap_filter = mc::Filter::Nearest;
                    auto created = mc::createTextureArray(*device, images, 4, sampler);
                    if (!created.has_value()) {
                        std::println("atlas : SKIPPED ({})", mc::errorText(created.error()));
                    } else {
                        atlas = std::move(*created);
                        atlas_layers = images.size();
                        std::println("atlas : ok ({} layers, {}x{}, 4 mips, {} skipped)", atlas_layers,
                                     images.front().width, images.front().height, skipped);
                    }
                }
            }
        }

        // ---- 用例 ⑧：动画贴图条 → 帧数组 ------------------------------------
        // 动画贴图和静态图集是两张不同的数组贴图：
        // 静态按"方块种类"分层，动画按"帧"分层。water_still.png 是 16x512 的竖条，
        // 32 帧首尾相接；切片放在调用方做，引擎只提供 createTextureArray。
        mc::TextureRef water_frames{};
        std::size_t water_frame_count = 0;
        // 指向"每帧要改 push constant"的两个 packet，建帧时赋值。
        mc::RenderPacket* animated_packets[2] = {nullptr, nullptr};
        {
            auto strip = mc::loadImage(mc::assetPath("textures/block/water_still.png"));
            if (!strip.has_value()) {
                std::println("water : SKIPPED ({})", mc::errorText(strip.error()));
            } else if (strip->width == 0 || strip->height % strip->width != 0) {
                std::println("water : SKIPPED (strip {}x{} is not a stack of squares)", strip->width, strip->height);
            } else {
                const std::uint32_t frame_size = strip->width;
                const std::size_t frames = strip->height / frame_size;
                const std::size_t frame_bytes = static_cast<std::size_t>(frame_size) * frame_size * 4;
                std::vector<mc::Image> sliced;
                sliced.reserve(frames);
                for (std::size_t i = 0; i < frames; ++i) {
                    mc::Image frame{};
                    frame.width = frame_size;
                    frame.height = frame_size;
                    const auto begin = strip->rgba.begin() + static_cast<std::ptrdiff_t>(i * frame_bytes);
                    frame.rgba.assign(begin, begin + static_cast<std::ptrdiff_t>(frame_bytes));
                    sliced.push_back(std::move(frame));
                }

                mc::SamplerDesc sampler{};
                sampler.mag_filter = mc::Filter::Nearest;
                sampler.min_filter = mc::Filter::Nearest;
                auto created = mc::createTextureArray(*device, sliced, 1, sampler);
                if (!created.has_value()) {
                    std::println("water : SKIPPED ({})", mc::errorText(created.error()));
                } else {
                    water_frames = std::move(*created);
                    water_frame_count = frames;
                    std::println("water : ok ({} frames, {}x{})", water_frame_count, frame_size, frame_size);
                }
            }
        }

        const mc::DeviceInfo& info = device->info();
        std::println("device : {}", info.name);
        std::println("driver : {}", info.driver);
        std::println("api    : {}.{} ({})", info.api_major, info.api_minor, info.shading_language);

        // ---- 3. 资源 ---------------------------------------------------------
        QuadResources quad;
        const bool quad_ready = buildQuad(*device, backend, quad);
        std::println("quad   : {}", quad_ready ? "ok" : "SKIPPED (see errors above)");

        InstanceResources inst;
        const bool inst_ready = quad_ready && buildInstances(*device, backend, quad, inst);
        std::println("inst   : {}", inst_ready ? "ok" : "SKIPPED (see errors above)");

        IndirectResources indirect;
        const bool indirect_ready = inst_ready && buildIndirect(*device, indirect);
        std::println("indirect: {}", indirect_ready ? "ok" : "SKIPPED (see errors above)");

        OffscreenResources offscreen;
        const bool rtt_ready = inst_ready && buildOffscreen(*device, offscreen);
        std::println("rtt    : {}", rtt_ready ? "ok" : "SKIPPED (see errors above)");

        // 立方体自己的顶点布局：位置 3 + UV 2 + 法线 3 = 32 字节。
        // 不能复用 quad 的布局——GL 的反射校验会拒绝"着色器要用但布局里没有"的属性。
        const mc::VertexLayout cube_layout{
            .attributes =
                {
                    {.location = 0, .format = mc::VertexFormat::Vec3, .offset = 0},
                    {.location = 1, .format = mc::VertexFormat::Vec2, .offset = 12},
                    {.location = 2, .format = mc::VertexFormat::Vec3, .offset = 20},
                },
            .stride = 32,
        };
        CubeResources cube;
        const bool cube_ready = rtt_ready && buildCube(*device, backend, cube_layout, cube);
        std::println("cube   : {}", cube_ready ? "ok" : "SKIPPED (see errors above)");

        CullResources cull;
        const bool cull_ready = quad_ready && buildCull(*device, cull);
        if (!cull_ready) {
            std::println("cull   : SKIPPED (see errors above)");
        }

        ComputeResources compute;
        const bool compute_ready = buildCompute(*device, backend, compute);
        if (!compute_ready) {
            std::println("compute: SKIPPED (see errors above)");
        }

        // 0 = 还没派发，1 = 已派发待读回，2 = 已读回并校验
        std::uint32_t compute_stage = 0;

        // ---- 4. 场景：一帧三个 pass ------------------------------------------
        // 场景层的真实用法：先离屏画一遍，再回窗口画三趟，最后叠 UI。
        // packet 是值类型，资源建好后填一次，循环里每帧复用同一个 frame。
        constexpr float kTint[4] = {1.0F, 0.85F, 0.70F, 1.0F};
        constexpr float kTintIndirect[4] = {0.45F, 0.75F, 1.0F, 1.0F};

        mc::SceneFrame scene_frame;
        if (inst_ready) {
            scene_frame.begin();

            // pass 1：离屏。目标贴图与深度都显式给出，clear 也只发生在这个目标上。
            // 深度附件是 3D 的前提：没有它，后画的三角形永远盖住先画的。
            if (rtt_ready && cube_ready) {
                mc::RenderPass& rtt_pass =
                    scene_frame.addPass("rtt", offscreen.color.handle(), offscreen.depth.handle());
                rtt_pass.setClearColor(0.05F, 0.05F, 0.08F, 1.0F);
                for (std::size_t i = 0; i < cube.mvp.size(); ++i) {
                    mc::RenderPacket& packet = rtt_pass.append();
                    packet.pipeline = cube.pipeline.handle();
                    packet.vertex_buffer = cube.vertices.handle();
                    packet.index_buffer = cube.indices.handle();
                    packet.index_count = 36;
                    packet.wide_indices = false;  // 小网格用 16 位索引，不让引擎猜
                    packet.texture_count = 1;
                    packet.textures[0] = quad.texture.handle();
                    packet.push_size = sizeof(cube.mvp[i]);
                    std::memcpy(packet.push_constants, glm::value_ptr(cube.mvp[i]), sizeof(cube.mvp[i]));
                }
            }

            // pass 2：窗口。不传目标 = 画到后备缓冲。
            // 注意：这里之后不能再持有 rtt_pass 的引用——addPass 可能让容器的存储搬家。
            mc::RenderPass& world = scene_frame.addPass("world");
            world.setClearColor(0.10F, 0.34F, 0.36F, 1.0F);

            mc::RenderPacket& quad_packet = world.append();
            quad_packet.pipeline = quad.pipeline.handle();
            quad_packet.vertex_buffer = quad.vertices.handle();
            quad_packet.index_buffer = quad.indices.handle();
            quad_packet.index_count = 3;
            quad_packet.wide_indices = false;
            quad_packet.texture_count = 1;
            quad_packet.textures[0] = atlas.valid() ? atlas.handle() : quad.texture.handle();
            // 动画贴图接上之后，这张四边形改成采样"水帧数组"，层号每帧推进。
            if (water_frames.valid()) {
                quad_packet.textures[0] = water_frames.handle();
            }
            quad_packet.push_size = sizeof(float);
            // 后面还要 append，引用可能失效，先把贴图句柄留一份。
            const auto quad_texture = quad_packet.textures[0];

            // 紧跟着的第二个包：状态完全相同、索引段正好接在上一段后面。
            // 场景层会把它们合成一次 draw（索引 0..2 与 3..5 → 一次 6 个索引）。
            mc::RenderPacket& quad_tail = world.append();
            quad_tail.pipeline = quad.pipeline.handle();
            quad_tail.vertex_buffer = quad.vertices.handle();
            quad_tail.index_buffer = quad.indices.handle();
            quad_tail.index_count = 3;
            quad_tail.first_index = 3;
            quad_tail.wide_indices = false;
            quad_tail.texture_count = 1;
            quad_tail.textures[0] = quad_texture;
            quad_tail.push_size = sizeof(float);

            mc::RenderPacket& inst_packet = world.append();
            inst_packet.pipeline = inst.pipeline.handle();
            inst_packet.vertex_buffer = quad.vertices.handle();
            inst_packet.instance_buffer = inst.instances.handle();
            inst_packet.index_buffer = quad.indices.handle();
            inst_packet.index_count = 6;
            inst_packet.instance_count = 3;
            inst_packet.wide_indices = false;
            inst_packet.texture_count = 1;
            inst_packet.textures[0] = atlas.valid() ? atlas.handle() : quad.texture.handle();
            inst_packet.push_size = sizeof(kTint);
            std::memcpy(inst_packet.push_constants, kTint, sizeof(kTint));

            if (indirect_ready) {
                mc::RenderPacket& indirect_packet = world.append();
                indirect_packet.pipeline = inst.pipeline.handle();
                indirect_packet.vertex_buffer = quad.vertices.handle();
                indirect_packet.instance_buffer = inst.instances.handle();
                indirect_packet.index_buffer = quad.indices.handle();
                indirect_packet.index_count = 6;
                indirect_packet.wide_indices = false;
                indirect_packet.texture_count = 1;
                indirect_packet.textures[0] = atlas.valid() ? atlas.handle() : quad.texture.handle();
                indirect_packet.push_size = sizeof(kTintIndirect);
                std::memcpy(indirect_packet.push_constants, kTintIndirect, sizeof(kTintIndirect));
                // 间接绘制的"画几条"从缓冲里读，packet 里不带 instance_count。
                indirect_packet.indirect_buffer = indirect.commands.handle();
                indirect_packet.indirect_count = 2;
                indirect_packet.indirect_stride = sizeof(mc::DrawIndirectCommand);
            }
            // 所有 append 都做完之后再取地址：上面的 append 会让 packets 向量扩容，
            // 早先拿到的引用/指针全部失效（帧循环里每帧还要按这两个地址写 push constant）。
            animated_packets[0] = const_cast<mc::RenderPacket*>(&world.packets()[0]);
            animated_packets[1] = const_cast<mc::RenderPacket*>(&world.packets()[1]);
        }

        // ---- 用例 10 的两张场景帧：包完全相同，只差 push constant 是否彼此相同 ----
        mc::SceneFrame cull_split_frame;
        mc::SceneFrame cull_merge_frame;
        if (cull_ready) {
            constexpr float kInsideMin[3] = {-0.5F, -0.5F, -0.5F};
            constexpr float kInsideMax[3] = {0.5F, 0.5F, 0.5F};
            constexpr float kOutsideMin[3] = {3.0F, 3.0F, 3.0F};
            constexpr float kOutsideMax[3] = {4.0F, 4.0F, 4.0F};

            const auto addCullPackets = [&](mc::SceneFrame& frame, bool distinct_push) {
                frame.begin();
                mc::RenderPass& pass = frame.addPass("cull", cull.color.handle(), cull.depth.handle());
                pass.setClearColor(0.0F, 0.0F, 0.0F, 1.0F);
                for (std::size_t i = 0; i < 4; ++i) {
                    mc::RenderPacket& packet = pass.append();
                    packet.pipeline = quad.pipeline.handle();
                    packet.vertex_buffer = quad.vertices.handle();
                    packet.index_buffer = cull.indices.handle();
                    packet.index_count = 6;
                    packet.first_index = i * 6;
                    packet.wide_indices = false;
                    packet.texture_count = 1;
                    packet.textures[0] = quad.texture.handle();
                    packet.push_size = sizeof(float) * 4;
                    // split 帧靠 push 各不相同来阻止合并；merge 帧四个包完全相同。
                    const float layer = distinct_push ? static_cast<float>(i) : 0.0F;
                    std::memcpy(packet.push_constants, &layer, sizeof(layer));
                    packet.has_bounds = true;
                    // 包围盒按"里、外、里、外"交替：这样夹在两个可见包中间的那个
                    // 不可见包，正是检验"合并是否会越过被剔除的包"的探针。
                    const bool inside = (i % 2) == 0;
                    for (int axis = 0; axis < 3; ++axis) {
                        packet.bounds_min[axis] = inside ? kInsideMin[axis] : kOutsideMin[axis];
                        packet.bounds_max[axis] = inside ? kInsideMax[axis] : kOutsideMax[axis];
                    }
                }
            };
            addCullPackets(cull_split_frame, true);
            addCullPackets(cull_merge_frame, false);
        }

        // ---- 5. 帧循环 -------------------------------------------------------
        bool running = true;
        bool screenshot_taken = false;
        bool pixels_checked = false;
        window.setEventHandler([&running](const mc::Event& event) {
            if (event.type == mc::Event::Type::Quit || event.type == mc::Event::Type::WindowClosed) {
                running = false;
            } else if (event.type == mc::Event::Type::KeyPressed && event.key == mc::Key::Escape) {
                running = false;
            }
            return true;  // 消费掉：这个程序没有别的事件消费者
        });

        mc::Clock clock;
        float hue = 0.0F;
        std::size_t frame_index = 0;
        while (running) {
            // 帧数上限在 parseOptions 里统一决定：裸跑 120 帧、--headless 6 帧、
            // 截图模式抓到那一帧后再多跑两帧、--frames 0 表示不限。
            if (options.frames != 0 && frame_index >= options.frames) {
                running = false;
            }
            mc::pollEvents();  // 事件在回调里处理，这里不需要返回值

            // 运行时切换 VSync 的能力验证：第 2/4 帧各切一次（与设置页同一路径），
            // 若交换链重建把帧资源弄坏，后面的帧就会崩或像素校验失败。
            if (frame_index == 2) {
                runtime_vsync = device->setVsync(false);
            } else if (frame_index == 4) {
                runtime_vsync = device->setVsync(true) && runtime_vsync;
                std::println("vsync   : {}", runtime_vsync ? "ok (runtime)" : "failed (runtime)");
            }

            // beginFrame 可能因为窗口最小化/交换链重建而返回 false，跳过这一帧即可。
            if (!device->beginFrame()) {
                continue;
            }

            // 隐式行为：beginFrame() 已经调过 frameCommandBuffer().begin()，
            // 并绑好默认 framebuffer、设好视口、关掉了 scissor。
            mc::ICommandBuffer& commands = device->frameCommandBuffer();

            // ---- 用例 10：剔除只看计数，不看画面 --------------------------------
            if (cull_ready && frame_index == 0) {
                // 恒等矩阵当 view-projection：视锥就是 NDC 的 [-1,1]^3，
                // 这样"在视锥内"= 包围盒落在 [-0.5,0.5]，不必依赖相机。
                const glm::mat4 identity{1.0F};
                const mc::Frustum frustum = mc::Frustum::fromViewProjection(glm::value_ptr(identity));

                cull_split_frame.record(commands);
                const std::size_t split_all = cull_split_frame.lastDrawCount();
                cull_split_frame.record(commands, &frustum);
                const std::size_t split_visible = cull_split_frame.lastDrawCount();

                cull_merge_frame.record(commands);
                const std::size_t merge_all = cull_merge_frame.lastDrawCount();
                cull_merge_frame.record(commands, &frustum);
                const std::size_t merge_visible = cull_merge_frame.lastDrawCount();

                const bool cull_ok = split_all == 4 && split_visible == 2 && merge_all == 1 && merge_visible == 2;
                std::println("cull   : {} (split {} -> {}, merge {} -> {})", cull_ok ? "ok" : "FAILED", split_all,
                             split_visible, merge_all, merge_visible);
            }

            // ---- UI：ImGui 的 draw data 变成场景层的 "ui" pass ----
            // 注意顺序：UI 必须在 record() 之前追加，它是"最后叠加"的那一层。
            if (ui_ready) {
                mc::imgui::newFrame();
                ImGui::SetNextWindowPos(ImVec2(12.0F, 12.0F), ImGuiCond_Once);
                ImGui::Begin("mc engine ui");
                ImGui::TextUnformatted(backend == mc::Backend::Vulkan ? "backend : Vulkan" : "backend : OpenGL");
                ImGui::TextUnformatted((std::string("frame   : ") + std::to_string(ImGui::GetFrameCount())).c_str());
                ImGui::Button("a button");
                ImGui::End();
                ui_renderer.addPass(scene_frame, static_cast<std::uint32_t>(window.width()),
                                    static_cast<std::uint32_t>(window.height()));
            }

            // ---- 用例 5 的预览：把离屏贴图贴到屏幕左侧一半的方块里 ----
            // 这里走"带视口的 pass"而不是在 record() 之后手写命令：视口是命令流状态，
            // 在场景层之外改它等于偷偷改了下一帧的初始状态，而且 Vulkan 下在渲染通道
            // 之外发 draw 是非法操作。
            if (rtt_ready) {
                const float preview = static_cast<float>(device->frameHeight()) * 0.5F;
                const float preview_y = static_cast<float>(device->frameHeight()) - preview;
                mc::RenderPass& preview_pass = scene_frame.addPass("preview");
                preview_pass.setViewport(0.0F, preview_y, preview, preview);

                mc::RenderPacket& packet = preview_pass.append();
                packet.pipeline = quad.pipeline.handle();
                packet.vertex_buffer = quad.vertices.handle();
                packet.index_buffer = quad.indices.handle();
                packet.index_count = 6;
                packet.texture_count = 1;
                packet.textures[0] = offscreen.color.handle();
                // 离屏贴图只有一层，必须显式把层号压到 0：push constant 是命令流状态，
                // 不写就会沿用上一次（水面那 32 层的动画图集）留下的层号，采到黑。
                const float preview_layer = 0.0F;
                std::memcpy(packet.push_constants, &preview_layer, sizeof(preview_layer));
                packet.push_size = sizeof(preview_layer);
            }

            if (inst_ready) {
                // 每帧改一次窗口 pass 的清屏色：顺便验证"pass 参数是每帧可变的"。
                float color[4];
                hueToColor(hue, color);
                // 按名字找世界 pass：UI pass 是在循环里才追加的，
                // 用 passCount()-1 会指到 UI 上——那会把整屏清成底色、把世界擦掉。
                std::size_t world_pass_index = 0;
                for (std::size_t i = 0; i < scene_frame.passCount(); ++i) {
                    if (scene_frame.passAt(i).name() == "world") {
                        world_pass_index = i;
                        break;
                    }
                }
                scene_frame.passAt(world_pass_index).setClearColor(color[0], color[1], color[2], color[3]);

                // 动画层号：每 4 帧推进一格，循环 32 帧。push constant 只有 4 字节，
                // 但足以证明"每帧改参数"这条链路（GL 走 UBO、Vulkan 走真 push constant）。
                if (water_frames.valid() && water_frame_count > 0) {
                    const auto water_layer = static_cast<float>((frame_index / 4) % water_frame_count);
                    for (mc::RenderPacket* animated : animated_packets) {
                        if (animated != nullptr) {
                            std::memcpy(animated->push_constants, &water_layer, sizeof(water_layer));
                        }
                    }
                }

                scene_frame.record(commands);

                // 合成与剔除之后的真实 draw 数。相邻的 quad_packet / quad_tail 应该被合成一次。
                if (frame_index % 60 == 0) {
                    std::println("draws  : {}", scene_frame.lastDrawCount());
                }
            }

            // ---- 用例 9：派发必须录在 end() 之前，读回等 endFrame 之后 ----
            if (compute_ready && compute_stage == 0 && frame_index >= 2) {
                commands.bindComputePipeline(compute.pipeline.handle());
                commands.bindStorageBuffer(compute.data.handle(), 0);
                commands.dispatch(kComputeCount / kComputeLocalSize);
                commands.memoryBarrier(mc::MemoryBarrierKind::ComputeToGraphics);
                compute_stage = 1;
            }

            commands.end();

            // 像素回读：只证明"命令提交了"不算数，要证明清屏和间接绘制的几何真的落到了
            // 帧缓冲里。清屏色等于本帧的世界 pass 底色（hueToColor），世界几何盖住它的比例
            // 和留白比例都必须可观，否则说明某一侧根本没画上。
            if (!captures && !pixels_checked && frame_index == 2) {
                float expected_color[4];
                hueToColor(hue, expected_color);

                std::vector<std::byte> pixels;
                std::uint32_t shot_width = 0;
                std::uint32_t shot_height = 0;
                if (device->captureFrame(pixels, shot_width, shot_height) && shot_width > 0 && shot_height > 0) {
                    const auto* bytes = reinterpret_cast<const unsigned char*>(pixels.data());
                    std::size_t painted = 0;
                    std::size_t background = 0;
                    const std::size_t count = shot_width * shot_height;
                    for (std::size_t i = 0; i < count; ++i) {
                        const bool near_clear = std::abs(static_cast<int>(bytes[i * 4 + 0]) -
                                                         static_cast<int>(expected_color[0] * 255.0F + 0.5F)) <= 8 &&
                                                std::abs(static_cast<int>(bytes[i * 4 + 1]) -
                                                         static_cast<int>(expected_color[1] * 255.0F + 0.5F)) <= 8 &&
                                                std::abs(static_cast<int>(bytes[i * 4 + 2]) -
                                                         static_cast<int>(expected_color[2] * 255.0F + 0.5F)) <= 8;
                        if (near_clear) {
                            ++background;
                        } else {
                            ++painted;
                        }
                    }
                    const bool ok = painted * 100 > count * 5 && background * 100 > count * 5;
                    std::println("pixels : {} ({}x{}, 绘制 {} / 底色 {})", ok ? "ok" : "BLANK", shot_width, shot_height,
                                 painted, background);
                    if (!ok) {
                        screenshot_failed = true;
                    }
                } else {
                    std::println("pixels : BLANK (capture failed)");
                    screenshot_failed = true;
                }
                pixels_checked = true;
            }

            // 截图必须在 endFrame() 之前：交换缓冲之后后台缓冲的内容不再有定义。
            // 抓不到就把退出码标成失败，CI 能靠"有没有这张图"发现后端退化。
            if (captures && !screenshot_taken && frame_index >= options.screenshot_frame) {
                std::vector<std::byte> pixels;
                std::uint32_t shot_width = 0;
                std::uint32_t shot_height = 0;
                if (device->captureFrame(pixels, shot_width, shot_height) &&
                    savePng(options.screenshot, pixels, shot_width, shot_height)) {
                    std::println("shot   : ok ({}x{} -> {})", shot_width, shot_height, options.screenshot);
                } else {
                    std::println(stderr, "shot   : FAILED");
                    screenshot_failed = true;
                }
                screenshot_taken = true;
            }

            device->endFrame();

            // 显式 --frames 0（不限帧）时，截图抓完也收尾，免得开着的窗口没人关。
            if (screenshot_taken && options.frames == 0) {
                running = false;
            }

            if (compute_stage == 1) {
                std::vector<std::uint32_t> result(kComputeCount, 0);
                device->readBuffer(compute.data.handle(), 0, std::as_writable_bytes(std::span<std::uint32_t>(result)));
                std::size_t mismatched = 0;
                for (std::uint32_t i = 0; i < kComputeCount; ++i) {
                    if (result[i] != (i * 2U) + 7U) {
                        ++mismatched;
                    }
                }
                std::println("compute: {} ({} values, {} mismatched)", mismatched == 0 ? "ok" : "MISMATCH",
                             kComputeCount, mismatched);
                compute_stage = 2;
            }

            hue = std::fmod(hue + (static_cast<float>(clock.tick()) * 0.15F), 1.0F);
            ++frame_index;
        }

        // 显式等 GPU 收尾，避免设备析构时还有在飞的绘制。
        device->waitIdle();

        // quad 与 device 都在这个作用域结束时按声明逆序销毁：资源 → 设备 → 窗口。
    }

    mc::shutdown();
    return screenshot_failed ? 1 : 0;
}
