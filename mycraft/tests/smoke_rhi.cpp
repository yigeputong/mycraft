// =============================================================================
// RHI 冒烟测试（独立可执行文件，不参与游戏构建）
//
// 它同时是"新引擎长什么样"的活样本：init → 窗口 → 设备 → 资源 → 帧循环 → 清理。
//
// 用例进度（RHI 的验收标准是"同一段业务代码在两个后端跑通"）：
//   1. 清屏                     ✅
//   2. 带纹理四边形             ← 本文件
//   3. instanced draw
//   4. drawIndexedIndirect
//   5. render-to-texture 再采样
//
// 运行：
//   .\mc-smoke.exe            OpenGL
//   .\mc-smoke.exe --vulkan   Vulkan
// 窗口内按 Esc 或点关闭按钮退出；控制台打印一次 DeviceInfo。
//
// 这段代码刻意把"顺序约束"写在注释里，因为它们是业务层看不见的隐式行为。
// =============================================================================

#include <MyCraft/asset.hpp>
#include <MyCraft/clock.hpp>
#include <MyCraft/file.hpp>
#include <MyCraft/imgui.hpp>
#include <MyCraft/imgui_renderer.hpp>
#include <MyCraft/init.hpp>
#include <MyCraft/input.hpp>
#include <MyCraft/log.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>
#include <MyCraft/window.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <imgui.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

// 饱和度固定的彩虹色，只用来让画面动起来。
void hueToColor(float hue, float color[4]) {
    const float h = hue * 6.0f;
    const int sector = static_cast<int>(h) % 6;
    const float f = h - static_cast<float>(sector);
    constexpr float kLow = 0.25f;
    const float rise = kLow + (1.0f - kLow) * f;
    const float fall = 1.0f - (1.0f - kLow) * f;

    switch (sector) {
        case 0:
            color[0] = 1.0f;
            color[1] = rise;
            color[2] = kLow;
            break;
        case 1:
            color[0] = fall;
            color[1] = 1.0f;
            color[2] = kLow;
            break;
        case 2:
            color[0] = kLow;
            color[1] = 1.0f;
            color[2] = rise;
            break;
        case 3:
            color[0] = kLow;
            color[1] = fall;
            color[2] = 1.0f;
            break;
        case 4:
            color[0] = rise;
            color[1] = kLow;
            color[2] = 1.0f;
            break;
        default:
            color[0] = 1.0f;
            color[1] = kLow;
            color[2] = fall;
            break;
    }
    color[3] = 1.0f;
}

// 用例 2 需要的全部资源。成员声明顺序即析构顺序的逆序，
// 而且它们都声明在 device 之后——所以会先于 device 销毁。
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

std::optional<mc::ShaderRef> loadShader(mc::IDevice& device, mc::ShaderStage stage, const std::string& path) {
    const mc::Expected<std::vector<std::byte>> bytes = mc::readFileBytes(mc::assetPath(path));
    if (!bytes) {
        std::fprintf(stderr, "shader %s: %s\n", path.c_str(), bytes.error().message.c_str());
        return std::nullopt;
    }

    mc::ShaderDesc desc{};
    desc.stage = stage;
    desc.language = mc::ShaderLanguage::SpirV;
    desc.entry_point = "main";
    desc.bytecode = std::span<const std::byte>(bytes->data(), bytes->size());
    desc.debug_name = path;

    mc::ShaderRef shader = device.createShader(desc);
    if (!shader) {
        std::fprintf(stderr, "createShader failed: %s\n", path.c_str());
        return std::nullopt;
    }
    return std::make_optional(std::move(shader));
}

// 用例 2：一个带棋盘贴图的四边形。
// 顶点已经在裁剪空间，所以不需要 uniform——这一条只测
// createBuffer / updateBuffer / createTexture / createPipeline / drawIndexed。
bool buildQuad(mc::IDevice& device, const char* variant, QuadResources& out) {
    struct Vertex {
        float x;
        float y;
        float u;
        float v;
    };
    constexpr Vertex kVertices[4] = {
        {-0.75f, -0.75f, 0.0f, 0.0f},
        {0.75f, -0.75f, 1.0f, 0.0f},
        {0.75f, 0.75f, 1.0f, 1.0f},
        {-0.75f, 0.75f, 0.0f, 1.0f},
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

    // 8x8 棋盘：程序生成，免得测试依赖磁盘上的 png。
    constexpr std::uint32_t kTexSize = 8;
    std::vector<std::byte> texels(kTexSize * kTexSize * 4);
    for (std::uint32_t y = 0; y < kTexSize; ++y) {
        for (std::uint32_t x = 0; x < kTexSize; ++x) {
            const bool light = ((x / 2) + (y / 2)) % 2 == 0;
            const std::byte value = light ? std::byte{0xF0} : std::byte{0x40};
            const std::size_t base = (static_cast<std::size_t>(y) * kTexSize + x) * 4;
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

    const std::string prefix = "shaders/quad";
    const std::string suffix = std::string(".") + variant + ".spv";
    std::optional<mc::ShaderRef> vertex_shader = loadShader(device, mc::ShaderStage::Vertex, prefix + ".vert" + suffix);
    if (!vertex_shader) {
        return false;
    }
    std::optional<mc::ShaderRef> fragment_shader =
        loadShader(device, mc::ShaderStage::Fragment, prefix + ".frag" + suffix);
    if (!fragment_shader) {
        return false;
    }
    out.vertex_shader = std::move(*vertex_shader);
    out.fragment_shader = std::move(*fragment_shader);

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
    pipeline_desc.vertex_layout = layout;
    pipeline_desc.color_format = mc::TextureFormat::RGBA8_UNorm;
    pipeline_desc.debug_name = "quad-pipeline";
    // 着色器里有一个 { float uLayer; } 的 push constant 块：std140 把它补齐成 16 字节，
    // 而引擎的校验比较的是"驱动报告的块大小"，所以这里必须写 16，不是 4。
    pipeline_desc.push_constant_size = sizeof(float) * 4;
    // 顶点直接写在裁剪空间里，没有投影矩阵参与。
    // 引擎的 Vulkan 后端用负高度视口把 "NDC 里 Y 向下" 翻成了 GL 的 "Y 向上"，
    // 所以两个后端的绕序一致，正面/背面可以照默认值走——
    // 这里刻意保留默认的背面剔除，正好把这条约定也测掉。
    pipeline_desc.state.rasterizer.cull_mode = mc::CullMode::Back;

    out.pipeline = device.createPipeline(pipeline_desc);
    if (!out.pipeline) {
        return false;
    }

    out.ready = true;
    return true;
}

}  // namespace

// 用例 3：实例化绘制。
// 顶点流复用用例 2 的四边形；每个实例的位置与缩放来自实例流（binding 1），
// 整体颜色来自 push constant——这一条把两条通道一起走一遍。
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

bool buildInstances(mc::IDevice& device, const char* variant, const QuadResources& quad, InstanceResources& out) {
    constexpr InstanceData kInstances[3] = {
        { -0.45f, 0.35f, 0.45f, 3.0f },
        { 0.45f, 0.35f, 0.32f, 7.0f },
        { 0.0f, -0.42f, 0.55f, 12.0f },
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

    const std::string prefix = "shaders/inst";
    const std::string suffix = std::string(".") + variant + ".spv";
    std::optional<mc::ShaderRef> vertex_shader = loadShader(device, mc::ShaderStage::Vertex, prefix + ".vert" + suffix);
    if (!vertex_shader) {
        return false;
    }
    std::optional<mc::ShaderRef> fragment_shader =
        loadShader(device, mc::ShaderStage::Fragment, prefix + ".frag" + suffix);
    if (!fragment_shader) {
        return false;
    }
    out.vertex_shader = std::move(*vertex_shader);
    out.fragment_shader = std::move(*fragment_shader);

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
    pipeline_desc.instance_layout = instance_layout;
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

// 用例 4：间接绘制。参数放在 GPU 缓冲里，CPU 只告诉后端"读这个缓冲、几条命令"。
struct IndirectResources {
    mc::BufferRef commands;
    bool ready = false;
};

bool buildIndirect(mc::IDevice& device, IndirectResources& out) {
    // 每条命令画同一个四边形的一个实例：first_instance 直接选实例流里的下标。
    constexpr mc::DrawIndirectCommand kCommands[2] = {
        mc::DrawIndirectCommand{
            .index_count = 6, .instance_count = 1, .first_index = 0, .vertex_offset = 0, .first_instance = 0},
        mc::DrawIndirectCommand{
            .index_count = 6, .instance_count = 1, .first_index = 0, .vertex_offset = 0, .first_instance = 2},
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

// 用例 6：3D。一个立方体，三个不同姿态，靠深度附件产生遮挡关系。
struct CubeResources {
    mc::BufferRef vertices;
    mc::BufferRef indices;
    mc::PipelineRef pipeline;
    std::array<std::array<float, 16>, 3> mvp{};  // 每个实例一个 MVP，直接当 push constant
    bool ready = false;
};

namespace {

// 列主序 4x4 相乘：result = a * b（与 GLSL 的 mat4 乘法同序）。
std::array<float, 16> multiply(const std::array<float, 16>& a, const std::array<float, 16>& b) {
    std::array<float, 16> out{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[k * 4 + row] * b[column * 4 + k];
            }
            out[column * 4 + row] = sum;
        }
    }
    return out;
}

std::array<float, 16> makeTranslate(float x, float y, float z) {
    std::array<float, 16> m{};
    m[0] = m[5] = m[10] = m[15] = 1.0f;
    m[12] = x;
    m[13] = y;
    m[14] = z;
    return m;
}

std::array<float, 16> makeRotateY(float radians) {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    std::array<float, 16> m{};
    m[5] = m[15] = 1.0f;
    m[0] = c;
    m[2] = -s;
    m[8] = s;
    m[10] = c;
    return m;
}

std::array<float, 16> makeRotateX(float radians) {
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    std::array<float, 16> m{};
    m[0] = m[15] = 1.0f;
    m[5] = c;
    m[6] = s;
    m[9] = -s;
    m[10] = c;
    return m;
}

}  // namespace

bool buildCube(mc::IDevice& device, const char* variant, const mc::TextureRef& atlas, const mc::VertexLayout& layout,
               CubeResources& out) {
    // 24 个顶点（每面 4 个），每个顶点 8 个 float：位置 3 + UV 2 + 法线 3。
    // 面与面之间不共享顶点，因为法线不同——共享会让光照糊成一片。
    struct Vertex {
        float position[3];
        float uv[2];
        float normal[3];
    };
    constexpr float kHalf = 0.6f;
    constexpr Vertex kVertices[24] = {
        // +Z
        {{-kHalf, -kHalf, kHalf}, {0, 0}, {0, 0, 1}},
        {{kHalf, -kHalf, kHalf}, {1, 0}, {0, 0, 1}},
        {{kHalf, kHalf, kHalf}, {1, 1}, {0, 0, 1}},
        {{-kHalf, kHalf, kHalf}, {0, 1}, {0, 0, 1}},
        // -Z
        {{kHalf, -kHalf, -kHalf}, {0, 0}, {0, 0, -1}},
        {{-kHalf, -kHalf, -kHalf}, {1, 0}, {0, 0, -1}},
        {{-kHalf, kHalf, -kHalf}, {1, 1}, {0, 0, -1}},
        {{kHalf, kHalf, -kHalf}, {0, 1}, {0, 0, -1}},
        // +X
        {{kHalf, -kHalf, kHalf}, {0, 0}, {1, 0, 0}},
        {{kHalf, -kHalf, -kHalf}, {1, 0}, {1, 0, 0}},
        {{kHalf, kHalf, -kHalf}, {1, 1}, {1, 0, 0}},
        {{kHalf, kHalf, kHalf}, {0, 1}, {1, 0, 0}},
        // -X
        {{-kHalf, -kHalf, -kHalf}, {0, 0}, {-1, 0, 0}},
        {{-kHalf, -kHalf, kHalf}, {1, 0}, {-1, 0, 0}},
        {{-kHalf, kHalf, kHalf}, {1, 1}, {-1, 0, 0}},
        {{-kHalf, kHalf, -kHalf}, {0, 1}, {-1, 0, 0}},
        // +Y
        {{-kHalf, kHalf, kHalf}, {0, 0}, {0, 1, 0}},
        {{kHalf, kHalf, kHalf}, {1, 0}, {0, 1, 0}},
        {{kHalf, kHalf, -kHalf}, {1, 1}, {0, 1, 0}},
        {{-kHalf, kHalf, -kHalf}, {0, 1}, {0, 1, 0}},
        // -Y
        {{-kHalf, -kHalf, -kHalf}, {0, 0}, {0, -1, 0}},
        {{kHalf, -kHalf, -kHalf}, {1, 0}, {0, -1, 0}},
        {{kHalf, -kHalf, kHalf}, {1, 1}, {0, -1, 0}},
        {{-kHalf, -kHalf, kHalf}, {0, 1}, {0, -1, 0}},
    };
    constexpr std::uint16_t kIndices[36] = {0,  1,  2,  0,  2,  3,  4,  5,  6,  4,  6,  7,  8,  9,  10, 8,  10, 11,
                                            12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23};

    out.vertices = device.createBuffer(
        mc::BufferDesc{.size = sizeof(kVertices), .usage = mc::BufferUsage::Vertex, .debug_name = "cube-vertices"});
    out.indices = device.createBuffer(
        mc::BufferDesc{.size = sizeof(kIndices), .usage = mc::BufferUsage::Index, .debug_name = "cube-indices"});
    if (!out.vertices || !out.indices) {
        return false;
    }
    device.updateBuffer(out.vertices.handle(), 0, std::as_bytes(std::span(kVertices)));
    device.updateBuffer(out.indices.handle(), 0, std::as_bytes(std::span(kIndices)));

    const std::string vert_path = std::string("shaders/cube.vert.") + variant + ".spv";
    const std::string frag_path = std::string("shaders/cube.frag.") + variant + ".spv";
    const auto vert_code = mc::readFileBytes(mc::assetPath(vert_path));
    const auto frag_code = mc::readFileBytes(mc::assetPath(frag_path));
    if (!vert_code || !frag_code) {
        return false;
    }
    const mc::ShaderRef vert_shader = device.createShader(mc::ShaderDesc{
        .stage = mc::ShaderStage::Vertex,
        .language = mc::ShaderLanguage::SpirV,
        .entry_point = "main",
        .bytecode = *vert_code,
        .debug_name = "cube.vert",
    });
    const mc::ShaderRef frag_shader = device.createShader(mc::ShaderDesc{
        .stage = mc::ShaderStage::Fragment,
        .language = mc::ShaderLanguage::SpirV,
        .entry_point = "main",
        .bytecode = *frag_code,
        .debug_name = "cube.frag",
    });
    if (!vert_shader || !frag_shader) {
        return false;
    }
    out.pipeline = device.createPipeline(mc::PipelineDesc{
        .vertex_shader = vert_shader.handle(),
        .fragment_shader = frag_shader.handle(),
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

    // 相机朝向是 -Z（GL 约定），所以要把立方体推到 -Z 方向，
    // 写成 +Z 等于把它放到相机背后——画得再对也看不见。
    const std::array<float, 16> view = makeTranslate(0.0f, 0.0f, -6.0f);
    const std::array<float, 16> projection = mc::makePerspective(0.9f, 1.0f, 0.1f, 50.0f, device.backend());
    for (int i = 0; i < 3; ++i) {
        const float offset = (static_cast<float>(i) - 1.0f) * 0.75f;
        const std::array<float, 16> model = multiply(
            makeTranslate(offset, offset * 0.4f, 0.0f),
            multiply(makeRotateY(0.6f * static_cast<float>(i)), makeRotateX(0.4f * static_cast<float>(i) + 0.3f)));
        out.mvp[static_cast<std::size_t>(i)] = multiply(projection, multiply(view, model));
    }

    (void)atlas;
    out.ready = true;
    return true;
}

struct OffscreenResources {
    mc::TextureRef color;
    // 深度目标不是可选项：GL 的默认 framebuffer 没有深度附件，
    // 所以"往窗口直接画 3D"在 GL 上等于关掉遮挡关系。
    // 走离屏就有了一块自己的深度，两个后端的行为才一致。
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
        // 只当深度目标用：不采样、不当颜色附件，用途写清楚才能让后端挑对内部格式。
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

int main(int argc, char** argv) {  // --vulkan 用 Vulkan 后端跑同一段业务代码；不带则用 OpenGL。
    const bool use_vulkan = (argc > 1 && std::strcmp(argv[1], "--vulkan") == 0);
    const mc::Backend backend = use_vulkan ? mc::Backend::Vulkan : mc::Backend::OpenGL;

    // ---- 1. 日志 → 引擎初始化 ------------------------------------------------
    // init 不会替你挂 sink（隐式行为一律不做），所以先挂一个控制台 sink。
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));

    mc::Config config;
    config.app_name = "mc-smoke";
    config.features = mc::Feature::Video;  // 这一版只用窗口，不要音频/网络

    if (mc::Status status = mc::init(config); !status) {
        std::fprintf(stderr, "mc::init failed: %s\n", status.error().message.c_str());
        return 1;
    }

    // ---- 2. 窗口 + 设备 ------------------------------------------------------
    // 作用域包住 window 与 device：析构顺序必须是
    //   资源先销毁（它们要在设备还活着的时候还句柄）
    //   设备再销毁（它持有 GL 上下文，上下文挂在窗口上）
    //   窗口最后销毁
    //   mc::shutdown() 更后（它要 SDL_Quit，而 SDL_Quit 之后不能再碰窗口）
    {
        mc::Window window{mc::WindowDesc{
            .title = use_vulkan ? "mc rhi smoke (vulkan)" : "mc rhi smoke (opengl)",
            .width = 960,
            .height = 540,
            .graphics_api = use_vulkan ? mc::WindowDesc::GraphicsApi::Auto : mc::WindowDesc::GraphicsApi::OpenGL,
        }};
        if (!window.valid()) {
            std::fprintf(stderr, "window creation failed\n");
            mc::shutdown();
            return 1;
        }

        // 隐式行为：createDevice(OpenGL) 会在 window 上创建 GL 上下文并 MakeCurrent。
        // 之后所有设备调用、以及所有 Ref 的析构，都必须在这个线程里发生。
        // 前提是窗口用 GraphicsApi::OpenGL 创建——否则这里拿不到上下文。
        auto device_result = mc::createDevice(backend, mc::DeviceDesc{.window = &window});
        if (!device_result) {
            std::fprintf(stderr, "createDevice failed: %s\n", device_result.error().message.c_str());
            mc::shutdown();
            return 1;
        }
        std::shared_ptr<mc::IDevice> device = std::move(*device_result);

        // ImGui：平台层（事件 + NewFrame）与渲染后端（draw data -> packet）是两层，
        // 这里先起平台层，再让渲染后端接管它的输出。
        (void)mc::imgui::init(window, mc::imgui::Config{.font_size = 15.0f});
        mc::ImGuiRenderer ui_renderer;
        const bool ui_ready = ui_renderer.initialize(*device, backend);
        std::printf("ui    : %s\n", ui_ready ? "ok" : "SKIPPED (see errors above)");

        // ---- 用例 ⑦：真实 PNG -> 数组贴图 ----
        // 这一步验证的是"资产管线"本身：解码、尺寸一致性检查、逐层上传、mip 链生成。
        // 任何一张图坏掉都不会让程序崩，只会让这个用例显示 SKIPPED 并在日志里点名。
        mc::TextureRef atlas{};
        std::size_t atlas_layers = 0;
        {
            const auto files = mc::listFiles(mc::assetPath("textures/block"), ".png");
            if (!files.has_value()) {
                std::printf("atlas : SKIPPED (textures/block: %s)\n", mc::errorText(files.error()));
            } else {
                std::vector<mc::Image> images;
                std::size_t skipped = 0;
                images.reserve(files->size());
                for (const std::string& file : *files) {
                    auto image = mc::loadImage(file);
                    if (!image.has_value()) {
                        std::printf("atlas : SKIPPED (%s)\n", mc::errorText(image.error()));
                        images.clear();
                        break;
                    }
                    // 数组贴图要求所有层尺寸一致。方块目录里有 16x512 的动画条
                    // （water_still.png），它不是"尺寸不一致的坏资产"，而是另一种东西：
                    // 动画帧序列。跳过并计数，等真正需要动画时再单独处理。
                    if (!images.empty() && (image->width != images.front().width ||
                                            image->height != images.front().height)) {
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
                        std::printf("atlas : SKIPPED (%s)\n", mc::errorText(created.error()));
                    } else {
                        atlas = std::move(*created);
                        atlas_layers = images.size();
                        std::printf("atlas : ok (%zu layers, %ux%u, 4 mips, %zu skipped)\n",
                                    atlas_layers, images.front().width, images.front().height,
                                    skipped);
                    }
                }
            }
        }

        // ---- 用例 ⑧：动画贴图条 -> 帧数组 ----
        // 动画贴图和静态图集是两张不同的数组贴图（约定 A）：
        // 静态按"方块种类"分层，动画按"帧"分层。`water_still.png` 是 16x512 的竖条，
        // 32 帧首尾相接；切片放在调用方做，引擎只提供 createTextureArray。
        mc::TextureRef water_frames{};
        std::size_t water_frame_count = 0;
        // 指向"每帧要改 push constant"的那个 packet，建帧时赋值。
        mc::RenderPacket* animated_packets[2] = { nullptr, nullptr };
        {
            auto strip = mc::loadImage(mc::assetPath("textures/block/water_still.png"));
            if (!strip.has_value()) {
                std::printf("water : SKIPPED (%s)\n", mc::errorText(strip.error()));
            } else if (strip->width == 0 || strip->height % strip->width != 0) {
                std::printf("water : SKIPPED (strip %ux%u is not a stack of squares)\n",
                            strip->width, strip->height);
            } else {
                const std::uint32_t frame_size = strip->width;
                const std::size_t frames = strip->height / frame_size;
                const std::size_t frame_bytes =
                    static_cast<std::size_t>(frame_size) * frame_size * 4;

                std::vector<mc::Image> sliced;
                sliced.reserve(frames);
                for (std::size_t i = 0; i < frames; ++i) {
                    mc::Image frame{};
                    frame.width = frame_size;
                    frame.height = frame_size;
                    const auto begin = strip->rgba.begin() +
                                       static_cast<std::ptrdiff_t>(i * frame_bytes);
                    frame.rgba.assign(begin, begin + static_cast<std::ptrdiff_t>(frame_bytes));
                    sliced.push_back(std::move(frame));
                }

                mc::SamplerDesc sampler{};
                sampler.mag_filter = mc::Filter::Nearest;
                sampler.min_filter = mc::Filter::Nearest;
                auto created = mc::createTextureArray(*device, sliced, 1, sampler);
                if (!created.has_value()) {
                    std::printf("water : SKIPPED (%s)\n", mc::errorText(created.error()));
                } else {
                    water_frames = std::move(*created);
                    water_frame_count = frames;
                    std::printf("water : ok (%zu frames, %ux%u)\n", water_frame_count,
                                frame_size, frame_size);
                }
            }
        }

        const mc::DeviceInfo& info = device->info();
        std::printf("device : %s\n", info.name.c_str());
        std::printf("driver : %s\n", info.driver.c_str());
        std::printf("api    : %u.%u (%s)\n", info.api_major, info.api_minor, info.shading_language.c_str());

        QuadResources quad;
        const char* variant = use_vulkan ? "vk" : "gl";
        const bool quad_ready = buildQuad(*device, variant, quad);
        std::printf("quad   : %s\n", quad_ready ? "ok" : "SKIPPED (see errors above)");

        InstanceResources inst;
        const bool inst_ready = quad_ready && buildInstances(*device, variant, quad, inst);
        std::printf("inst   : %s\n", inst_ready ? "ok" : "SKIPPED (see errors above)");

        IndirectResources indirect;
        const bool indirect_ready = inst_ready && buildIndirect(*device, indirect);
        std::printf("indirect: %s\n", indirect_ready ? "ok" : "SKIPPED (see errors above)");

        OffscreenResources offscreen;
        const bool rtt_ready = inst_ready && buildOffscreen(*device, offscreen);
        std::printf("rtt    : %s\n", rtt_ready ? "ok" : "SKIPPED (see errors above)");

        CubeResources cube;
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
        const bool cube_ready = rtt_ready && buildCube(*device, variant, quad.texture, cube_layout, cube);
        std::printf("cube   : %s\n", cube_ready ? "ok" : "SKIPPED (see errors above)");

        // 场景层的真实用法：一帧两个 pass —— 先离屏画一遍，再回窗口画三趟。
        // packet 是值类型，资源建好后填一次，循环里每帧复用同一个 frame。
        // 实例化与间接绘制共用的整体色调；间接绘制另用冷色调，好区分它重画过哪两个实例。
        constexpr float kTint[4] = {1.0f, 0.85f, 0.70f, 1.0f};
        constexpr float kTintIndirect[4] = {0.45f, 0.75f, 1.0f, 1.0f};

        mc::SceneFrame scene_frame;
        if (inst_ready) {
            scene_frame.begin();

            // pass 1：离屏。目标贴图与深度都显式给出，clear 也只发生在这个目标上。
            // 深度附件是 3D 的前提：没有它，后画的三角形永远盖住先画的。
            if (rtt_ready && cube_ready) {
                mc::RenderPass& rtt_pass =
                    scene_frame.addPass("rtt", offscreen.color.handle(), offscreen.depth.handle());
                rtt_pass.setClearColor(0.05f, 0.05f, 0.08f, 1.0f);

                // 三个不同姿态的立方体：每个 packet 自带一份 MVP，互不共享。
                for (std::size_t i = 0; i < cube.mvp.size(); ++i) {
                    mc::RenderPacket& packet = rtt_pass.append();
                    packet.pipeline = cube.pipeline.handle();
                    packet.vertex_buffer = cube.vertices.handle();
                    packet.index_buffer = cube.indices.handle();
                    packet.index_count = 36;
                    packet.wide_indices = false;  // 小网格用 16 位索引，不让引擎猜
                    packet.texture_count = 1;
                    packet.textures[0] = atlas.valid() ? atlas.handle() : quad.texture.handle();
                    packet.push_size = sizeof(cube.mvp[i]);
                    std::memcpy(packet.push_constants, cube.mvp[i].data(), sizeof(cube.mvp[i]));
                    packet.depth = 1.0f - static_cast<float>(i) * 0.1f;  // 透明排序用的键，此 pass 无影响
                }
            }

            // pass 2：窗口。不传目标 = 画到后备缓冲。
            // 注意：这里之后不能再持有 rtt_pass 的引用——addPass 可能让容器的存储搬家。
            mc::RenderPass& world = scene_frame.addPass("world");
            world.setClearColor(0.10f, 0.34f, 0.36f, 1.0f);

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
            animated_packets[0] = &quad_packet;

            // 紧跟着的第二个包：状态完全相同、索引段正好接在上一段后面。
            // 场景层会把它们合成一次 draw（索引 0..2 与 3..5 -> 一次 6 个索引）。
            mc::RenderPacket& quad_tail = world.append();
            quad_tail.pipeline = quad.pipeline.handle();
            quad_tail.vertex_buffer = quad.vertices.handle();
            quad_tail.index_buffer = quad.indices.handle();
            quad_tail.index_count = 3;
            quad_tail.first_index = 3;
            quad_tail.wide_indices = false;
            quad_tail.texture_count = 1;
            quad_tail.textures[0] = quad_packet.textures[0];
            quad_tail.push_size = sizeof(float);
            animated_packets[1] = &quad_tail;

            // 与上一包同管线，排序后应当紧邻（这就是"合批"的最小证据）。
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
                mc::RenderPacket& indirect_packet = scene_frame.passAt(scene_frame.passCount() - 1).append();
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
        }

        bool running = true;
        window.setEventHandler([&running](const mc::Event& event) {
            if (event.type == mc::Event::Type::Quit || event.type == mc::Event::Type::WindowClosed) {
                running = false;
            } else if (event.type == mc::Event::Type::KeyPressed && event.key == mc::Key::Escape) {
                running = false;
            }
            return true;  // 消费掉：这个程序没有别的事件消费者
        });

        mc::Clock clock;
        float hue = 0.0f;
        std::size_t water_clock = 0;

        while (running) {
            mc::pollEvents();  // 事件在回调里处理，这里不需要返回值

            // beginFrame 可能因为窗口最小化/交换链重建而返回 false，跳过这一帧即可。
            if (!device->beginFrame()) {
                continue;
            }

            // 隐式行为：beginFrame() 已经调过 frameCommandBuffer().begin()，            // 并绑好默认 framebuffer、设好视口、关掉了 scissor。
            mc::ICommandBuffer& commands = device->frameCommandBuffer();

            // 整帧交给场景层：排序 → 逐 pass 设目标 → 清屏 → 绑管线/流/索引/贴图 → 下发。
            // 上面三个 pass 的 packet 已经排好序，这里不再出现任何手写绑定。
            // ---- UI：ImGui 的 draw data 变成场景层的 "ui" pass ----
            // 注意顺序：UI 必须在 record() 之前追加，它是"最后叠加"的那一层。
            if (ui_ready) {
                mc::imgui::newFrame();
                ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_Once);
                ImGui::Begin("mc engine ui");
                ImGui::Text("backend : %s", backend == mc::Backend::Vulkan ? "Vulkan" : "OpenGL");
                ImGui::Text("frame   : %u", ImGui::GetFrameCount());
                ImGui::Button("a button");
                ImGui::End();
                ui_renderer.addPass(scene_frame, static_cast<std::uint32_t>(window.width()),
                                    static_cast<std::uint32_t>(window.height()));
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
                if (water_frames.valid()) {
                    const float water_layer =
                        static_cast<float>((water_clock / 4) % water_frame_count);
                    for (mc::RenderPacket* animated : animated_packets) {
                        if (animated != nullptr) {
                            std::memcpy(animated->push_constants, &water_layer, sizeof(water_layer));
                        }
                    }
                }
                ++water_clock;

                scene_frame.record(commands);

            // 合成与剔除之后的真实 draw 数。相邻的 quad_packet / quad_tail 应该被合成一次，
            // 所以这个数字比 packets 的总数小。
            {
                static std::size_t frame_index = 0;
                if (frame_index % 60 == 0) {
                    std::printf("draws  : %zu\n", scene_frame.lastDrawCount());
                }
                ++frame_index;
            }
            }

            if (rtt_ready) {
                // 预览故意留在场景层之外：它要画在屏幕左下 1/4 的**视口**里，
                // 而 RenderPass 不设视口（既定边界，等分屏/画中画真出现再加 setViewport）。
                // 视口取正方形：离屏贴图是 256×256，若用 16:9 的矩形区域采样，
                // 画面会被横向拉伸——比例必须由视口保持一致，而不是由贴图迁就窗口。
                const float preview = static_cast<float>(device->frameHeight()) * 0.5f;
                commands.setViewport(0.0f, 0.0f, preview, preview);
                commands.bindPipeline(quad.pipeline.handle());
                commands.bindVertexBuffer(quad.vertices.handle());
                commands.bindIndexBuffer(quad.indices.handle(), /*wide_indices=*/false);
                commands.bindTexture(offscreen.color.handle(), 0);
                commands.drawIndexed(6);
                commands.setViewport(0.0f, 0.0f, static_cast<float>(device->frameWidth()),
                                     static_cast<float>(device->frameHeight()));
            }

            commands.end();
            device->endFrame();

            hue = std::fmod(hue + static_cast<float>(clock.tick()) * 0.15f, 1.0f);
        }

        // 显式等 GPU 收尾，避免设备析构时还有在飞的绘制。
        device->waitIdle();
        // quad 与 device 都在这个作用域结束时按声明逆序销毁：资源 → 设备 → 窗口。
    }

    mc::shutdown();
    return 0;
}
