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

#include <MyCraft/clock.hpp>
#include <MyCraft/file.hpp>
#include <MyCraft/init.hpp>
#include <MyCraft/log.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/window.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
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
        case 0: color[0] = 1.0f; color[1] = rise; color[2] = kLow; break;
        case 1: color[0] = fall; color[1] = 1.0f; color[2] = kLow; break;
        case 2: color[0] = kLow; color[1] = 1.0f; color[2] = rise; break;
        case 3: color[0] = kLow; color[1] = fall; color[2] = 1.0f; break;
        case 4: color[0] = rise; color[1] = kLow; color[2] = 1.0f; break;
        default: color[0] = 1.0f; color[1] = kLow; color[2] = fall; break;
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

std::optional<mc::ShaderRef> loadShader(mc::IDevice& device, mc::ShaderStage stage,
                                        const std::string& path) {
    const mc::Expected<std::vector<std::byte>> bytes = mc::readFileBytes(path);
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
    device.updateBuffer(out.vertices.handle(), 0,
                        std::as_bytes(std::span<const Vertex>(kVertices)));
    device.updateBuffer(out.indices.handle(), 0,
                        std::as_bytes(std::span<const std::uint16_t>(kIndices)));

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
    device.updateTexture(out.texture.handle(), 0, 0,
                         std::span<const std::byte>(texels.data(), texels.size()));

    const std::string prefix = "shaders/quad";
    const std::string suffix = std::string(".") + variant + ".spv";
    std::optional<mc::ShaderRef> vertex_shader =
        loadShader(device, mc::ShaderStage::Vertex, prefix + ".vert" + suffix);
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
    float pad;
};

bool buildInstances(mc::IDevice& device, const char* variant, const QuadResources& quad,
                    InstanceResources& out) {
    constexpr InstanceData kInstances[3] = {
        {-0.45f, 0.35f, 0.45f, 0.0f},
        {0.45f, 0.35f, 0.32f, 0.0f},
        {0.0f, -0.42f, 0.55f, 0.0f},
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
    std::optional<mc::ShaderRef> vertex_shader =
        loadShader(device, mc::ShaderStage::Vertex, prefix + ".vert" + suffix);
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
        mc::DrawIndirectCommand{.index_count = 6, .instance_count = 1, .first_index = 0,
                                .vertex_offset = 0, .first_instance = 0},
        mc::DrawIndirectCommand{.index_count = 6, .instance_count = 1, .first_index = 0,
                                .vertex_offset = 0, .first_instance = 2},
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

// 用例 5：离屏渲染。先把三个实例画进一张贴图，再把这张贴图贴到窗口左下角。
struct OffscreenResources {
    mc::TextureRef color;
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
        .sampler = mc::SamplerDesc{.min_filter = mc::Filter::Nearest,
                                   .mag_filter = mc::Filter::Nearest},
        .debug_name = "offscreen-color",
    });
    if (!out.color) {
        return false;
    }
    out.ready = true;
    return true;
}

int main(int argc, char** argv) {    // --vulkan 用 Vulkan 后端跑同一段业务代码；不带则用 OpenGL。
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
            .graphics_api = use_vulkan ? mc::WindowDesc::GraphicsApi::Auto
                                       : mc::WindowDesc::GraphicsApi::OpenGL,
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

        const mc::DeviceInfo& info = device->info();
        std::printf("device : %s\n", info.name.c_str());
        std::printf("driver : %s\n", info.driver.c_str());
        std::printf("api    : %u.%u (%s)\n", info.api_major, info.api_minor,
                    info.shading_language.c_str());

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

        while (running) {
            mc::pollEvents();  // 事件在回调里处理，这里不需要返回值

            // beginFrame 可能因为窗口最小化/交换链重建而返回 false，跳过这一帧即可。
            if (!device->beginFrame()) {
                continue;
            }

            float color[4];
            hueToColor(hue, color);

            // 隐式行为：beginFrame() 已经调过 frameCommandBuffer().begin()，
            // 并绑好默认 framebuffer、设好视口、关掉了 scissor。
            mc::ICommandBuffer& commands = device->frameCommandBuffer();
            commands.clearColorAndDepth(color);

            // 实例化与间接绘制共用的整体色调。
            constexpr float kTint[4] = {1.0f, 0.85f, 0.70f, 1.0f};
            // 间接绘制用冷色调：它只重画实例 0 与 2，被重画的那两个会变成这个颜色。
            constexpr float kTintIndirect[4] = {0.45f, 0.75f, 1.0f, 1.0f};

            if (quad_ready) {
                commands.bindPipeline(quad.pipeline.handle());
                commands.bindVertexBuffer(quad.vertices.handle());
                commands.bindIndexBuffer(quad.indices.handle(), /*wide_indices=*/false);
                // 贴图绑定号 = 后端槽位：Vulkan 是 set1/binding0，GL 是纹理单元 0。
                commands.bindTexture(quad.texture.handle(), 0);
                commands.drawIndexed(6);
            }

            if (inst_ready) {
                commands.bindPipeline(inst.pipeline.handle());
                // 顶点流 + 实例流是两条独立的流，布局都在管线里描述过。
                commands.bindVertexBuffer(quad.vertices.handle());
                commands.bindInstanceBuffer(inst.instances.handle());
                commands.bindIndexBuffer(quad.indices.handle(), /*wide_indices=*/false);
                commands.bindTexture(quad.texture.handle(), 0);
                // push constant：16 字节颜色，GL 落成 UBO(2)、Vulkan 走真 push constant。
                commands.pushConstants(std::as_bytes(std::span<const float>(kTint, 4)));
                commands.drawIndexed(6, /*instance_count=*/3);
            }

            if (indirect_ready) {
                // 复用实例化的管线与两条流，只是"画几条、每条几个实例"从缓冲里读。
                commands.bindPipeline(inst.pipeline.handle());
                commands.bindVertexBuffer(quad.vertices.handle());
                commands.bindInstanceBuffer(inst.instances.handle());
                commands.bindIndexBuffer(quad.indices.handle(), /*wide_indices=*/false);
                commands.bindTexture(quad.texture.handle(), 0);
                // 两条命令，各画一个实例：first_instance 直接选出实例流里的不同实例。
                // 用另一种色调，这样"被间接绘制重画过的那两个"一眼可辨。
                commands.pushConstants(std::as_bytes(std::span<const float>(kTintIndirect, 4)));
                commands.drawIndexedIndirect(indirect.commands.handle(), 0, /*draw_count=*/2,
                                             sizeof(mc::DrawIndirectCommand));
            }

            if (rtt_ready) {
                // 第一趟：画进 256×256 的贴图。
                commands.beginRenderPass(offscreen.color.handle());
                constexpr float kOffscreenClear[4] = {0.05f, 0.05f, 0.08f, 1.0f};
                commands.clearColorAndDepth(kOffscreenClear);

                commands.bindPipeline(inst.pipeline.handle());
                commands.bindVertexBuffer(quad.vertices.handle());
                commands.bindInstanceBuffer(inst.instances.handle());
                commands.bindIndexBuffer(quad.indices.handle(), /*wide_indices=*/false);
                commands.bindTexture(quad.texture.handle(), 0);
                commands.pushConstants(std::as_bytes(std::span<const float>(kTint, 4)));
                commands.drawIndexed(6, /*instance_count=*/3);
                commands.endRenderPass();

                // 第二趟：回到窗口，把离屏结果画在左下角那一块视口里。
                // 视口是"屏幕上的哪块区域"，所以这一步就完成了"贴图预览"。
                commands.setViewport(0.0f, 0.0f, static_cast<float>(device->frameWidth()) * 0.5f,
                                     static_cast<float>(device->frameHeight()) * 0.5f);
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
