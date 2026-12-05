#include "MyCraft/imgui_renderer.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <imgui.h>
#include <span>
#include <string>
#include <utility>

#include "MyCraft/core.hpp"
#include "MyCraft/platform.hpp"
#include "MyCraft/rhi.hpp"
#include "MyCraft/scene.hpp"

namespace mc {
namespace {

// ImGui 的顶点是 20 字节（pos2 / uv2 / RGBA8）。这个 RHI 的顶点格式里没有
// "归一化 ubyte4"，所以这里在 CPU 侧展开成 float4 —— 宽 32 字节。
// UI 的顶点量很小，多出来的带宽可以忽略，换来的是两边后端完全一致的输入格式。
constexpr std::uint32_t kUiVertexStride = 32;

struct UiVertex {
    float x;
    float y;
    float u;
    float v;
    float r;
    float g;
    float b;
    float a;
};
static_assert(sizeof(UiVertex) == kUiVertexStride, "UiVertex 的布局必须与 kUiVertexStride 一致");

const VertexLayout& uiVertexLayout() {
    static const VertexLayout layout = [] {
        VertexLayout result{};
        result.stride = kUiVertexStride;
        result.attributes.push_back({.location = 0, .format = VertexFormat::Vec2, .offset = 0});
        result.attributes.push_back({.location = 1, .format = VertexFormat::Vec2, .offset = 8});
        result.attributes.push_back({.location = 2, .format = VertexFormat::Vec4, .offset = 16});
        return result;
    }();
    return layout;
}

const Logger& uiLog() {
    constexpr Logger logger{"imgui-render"};
    return logger;
}

PipelineDesc makeUiPipeline(ShaderHandle vertex, ShaderHandle fragment) {
    PipelineDesc desc{};
    desc.vertex_shader = vertex;
    desc.fragment_shader = fragment;
    desc.vertex_layout = uiVertexLayout();
    // UI 没有背面可言，也没有深度：它永远叠加在最后一层。
    desc.state.rasterizer.cull_mode = CullMode::None;
    desc.state.depth_stencil.depth_test = false;
    desc.state.depth_stencil.depth_write = false;
    // 预乘之外的普通 alpha 混合：ImGui 输出的是直通 alpha。
    desc.state.blend.enabled = true;
    desc.state.blend.src_color = BlendFactor::SrcAlpha;
    desc.state.blend.dst_color = BlendFactor::OneMinusSrcAlpha;
    desc.state.blend.src_alpha = BlendFactor::One;
    desc.state.blend.dst_alpha = BlendFactor::OneMinusSrcAlpha;
    desc.debug_name = "imgui";
    return desc;
}

}  // namespace

ImGuiRenderer::~ImGuiRenderer() { shutdown(); }

bool ImGuiRenderer::initialize(IDevice& device, Backend backend) {
    m_device = &device;
    m_backend = backend;

    // Vulkan 吃 SPIR-V；OpenGL 吃 SPIRV-Cross 转出来的 GLSL 文本（GL 的 SPIR-V 路径对
    // 独立纹理/采样器支持不好）。这里不依赖 asset 模块，所以自己拼两条路径。
    const auto createShaderFrom = [this](const std::string& stem, ShaderStage stage) {
        if (m_backend == Backend::OpenGL) {
            const std::string text_file = "shaders/" + stem + ".gl.glsl";
            const auto text = readFileBytes(assetPath(text_file));
            if (text.has_value()) {
                ShaderDesc desc{};
                desc.stage = stage;
                desc.language = ShaderLanguage::Glsl;
                desc.bytecode = std::span<const std::byte>(text->data(), text->size());
                desc.debug_name = stem;
                return m_device->createShader(desc);
            }
        }
        const std::string suffix = (m_backend == Backend::OpenGL) ? ".gl.spv" : ".vk.spv";
        const std::string file = "shaders/" + stem + suffix;
        const auto bytes = readFileBytes(assetPath(file));
        if (!bytes.has_value()) {
            uiLog().error("缺少 {}：{}", file, errorText(bytes.error()));
            return ShaderRef{};
        }
        ShaderDesc desc{};
        desc.stage = stage;
        desc.language = ShaderLanguage::SpirV;
        desc.bytecode = std::span<const std::byte>(bytes->data(), bytes->size());
        desc.debug_name = stem;
        return m_device->createShader(desc);
    };

    const ShaderRef vertex_shader = createShaderFrom("ui.vert", ShaderStage::Vertex);
    if (!vertex_shader.valid()) {
        return false;
    }

    const ShaderRef fragment_shader = createShaderFrom("ui.frag", ShaderStage::Fragment);
    if (!fragment_shader.valid()) {
        return false;
    }

    m_pipeline = m_device->createPipeline(
        makeUiPipeline(vertex_shader.handle(), fragment_shader.handle()));
    if (!m_pipeline.valid()) {
        uiLog().error("UI 管线创建失败（多半是顶点布局或着色器接口对不上）");
        return false;
    }
    return true;
}

bool ImGuiRenderer::ensureFontTexture() {
    if (m_device == nullptr) {
        return false;
    }
    if (m_font_texture.valid()) {
        return true;
    }

    ImGuiIO const& io = ImGui::GetIO();
    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    if (pixels == nullptr || width <= 0 || height <= 0) {
        return false;
    }

    TextureDesc desc{};
    desc.width = static_cast<std::uint32_t>(width);
    desc.height = static_cast<std::uint32_t>(height);
    desc.array_layers = 1;
    desc.format = TextureFormat::RGBA8_UNorm;
    desc.usage = TextureUsage::Sampled;
    desc.sampler.mag_filter = Filter::Linear;
    desc.sampler.min_filter = Filter::Linear;
    desc.sampler.wrap_u = WrapMode::ClampToEdge;
    desc.sampler.wrap_v = WrapMode::ClampToEdge;
    desc.debug_name = "imgui-font";
    m_font_texture = m_device->createTexture(desc);
    if (!m_font_texture.valid()) {
        return false;
    }

    const auto* bytes = reinterpret_cast<const std::byte*>(pixels);
    const std::size_t size = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
    m_device->updateTexture(m_font_texture.handle(), 0, 0, std::span<const std::byte>(bytes, size));

    // 纹理句柄交给 ImGui 只是为了让它知道"图集已就绪"；真正的采样由我们固定绑定。
    io.Fonts->SetTexID(reinterpret_cast<ImTextureID>(static_cast<std::uintptr_t>(m_font_texture.handle().index)));
    return true;
}

bool ImGuiRenderer::ensureVertexCapacity(std::size_t bytes, bool index_buffer) {
    const bool need_vertex = !index_buffer;
    BufferRef& buffer = need_vertex ? m_vertex_buffer : m_index_buffer;
    std::uint64_t& capacity = need_vertex ? m_vertex_capacity : m_index_capacity;
    if (buffer.valid() && capacity >= bytes) {
        return true;
    }

    BufferDesc desc{};
    // 扩容时留一倍余量，避免 UI 元素数量小幅波动就重建缓冲。
    desc.size = bytes * 2;
    desc.usage = need_vertex ? BufferUsage::Vertex : BufferUsage::Index;
    desc.dynamic = true;
    desc.debug_name = need_vertex ? "imgui-vertices" : "imgui-indices";

    BufferRef created = m_device->createBuffer(desc);
    if (!created.valid()) {
        uiLog().error("UI 顶点/索引缓冲创建失败（{} 字节）", desc.size);
        return false;
    }
    buffer = std::move(created);
    capacity = desc.size;
    return true;
}

bool ImGuiRenderer::addPass(SceneFrame& frame, std::uint32_t width, std::uint32_t height) {
    if (m_device == nullptr || !m_pipeline.valid() || width == 0 || height == 0) {
        return false;
    }
    // 必须由"消费方"结束 ImGui 的帧：GetDrawData() 只有在 ImGui::Render() 之后才有效。
    // 放在这里而不是调用方，是因为这个类的存在本身就意味着"渲染归我管"。
    ImGui::Render();
    ImDrawData* draw_data = ImGui::GetDrawData();
    if (draw_data == nullptr || draw_data->TotalVtxCount == 0 || draw_data->TotalIdxCount == 0) {
        return false;
    }
    if (!ensureFontTexture()) {
        return false;
    }

    const std::size_t vertex_bytes = static_cast<std::size_t>(draw_data->TotalVtxCount) * kUiVertexStride;
    const std::size_t index_bytes = static_cast<std::size_t>(draw_data->TotalIdxCount) * sizeof(std::uint16_t);
    m_vertex_bytes.resize(vertex_bytes);
    m_index_bytes.resize(index_bytes);

    auto* vertices = reinterpret_cast<UiVertex*>(m_vertex_bytes.data());
    auto* indices = reinterpret_cast<std::uint16_t*>(m_index_bytes.data());
    const float inv_width = 2.0F / static_cast<float>(width);
    const float inv_height = 2.0F / static_cast<float>(height);

    for (int list_index = 0; list_index < draw_data->CmdListsCount; ++list_index) {
        const ImDrawList* list = draw_data->CmdLists[list_index];
        for (int i = 0; i < list->VtxBuffer.Size; ++i) {
            const ImDrawVert& source = list->VtxBuffer[i];
            UiVertex& target = vertices[i];
            // ImGui 的坐标原点在左上、y 向下，与引擎的裁剪空间约定一致，直接线性映射。
            target.x = (source.pos.x * inv_width) - 1.0F;
            target.y = (source.pos.y * inv_height) - 1.0F;
            target.u = source.uv.x;
            target.v = source.uv.y;
            const ImU32 color = source.col;
            target.r = static_cast<float>(color & 0xFFU) / 255.0F;
            target.g = static_cast<float>((color >> 8) & 0xFFU) / 255.0F;
            target.b = static_cast<float>((color >> 16) & 0xFFU) / 255.0F;
            target.a = static_cast<float>((color >> 24) & 0xFFU) / 255.0F;
        }
        vertices += list->VtxBuffer.Size;
        std::memcpy(indices, list->IdxBuffer.Data, sizeof(ImDrawIdx) * static_cast<std::size_t>(list->IdxBuffer.Size));
        indices += list->IdxBuffer.Size;
    }

    if (!ensureVertexCapacity(vertex_bytes, false) || !ensureVertexCapacity(index_bytes, true)) {
        return false;
    }
    m_device->updateBuffer(m_vertex_buffer.handle(), 0, std::span<const std::byte>(m_vertex_bytes));
    m_device->updateBuffer(m_index_buffer.handle(), 0, std::span<const std::byte>(m_index_bytes));

    // UI pass 复用：整个程序里只应该有一个 "ui" pass。每帧清空重填，
    // 而不是每帧 addPass —— 否则 pass 列表会无上限增长。
    RenderPass* pass = nullptr;
    for (std::size_t i = 0; i < frame.passCount(); ++i) {
        if (frame.passAt(i).name() == "ui") {
            pass = &frame.passAt(i);
            break;
        }
    }
    if (pass == nullptr) {
        pass = &frame.addPass("ui");
    }
    pass->clear();

    std::uint32_t vertex_cursor = 0;
    std::uint32_t index_cursor = 0;

    for (int list_index = 0; list_index < draw_data->CmdListsCount; ++list_index) {
        const ImDrawList* list = draw_data->CmdLists[list_index];
        for (const ImDrawCmd& command : list->CmdBuffer) {
            if (command.UserCallback != nullptr) {
                // 回调类命令（ImGui 的内部用法，比如换渲染目标）超出这一层的能力，
                // 静默跳过会画出残缺的界面，所以明确报错让作者知道。
                uiLog().warn("UI 绘制回调（UserCallback）暂不支持，已跳过该指令");
                continue;
            }

            // 裁剪框：ImGui 给的是左上/右下，与引擎的 scissor 约定（左上角 + y 向下）一致。
            const float clip_left = command.ClipRect.x;
            const float clip_top = command.ClipRect.y;
            const float clip_right = command.ClipRect.z;
            const float clip_bottom = command.ClipRect.w;
            const float clip_width = clip_right - clip_left;
            const float clip_height = clip_bottom - clip_top;
            if (clip_width <= 0.0F || clip_height <= 0.0F) {
                continue;
            }

            RenderPacket& packet = pass->append();
            packet.pipeline = m_pipeline.handle();
            packet.vertex_buffer = m_vertex_buffer.handle();
            packet.index_buffer = m_index_buffer.handle();
            packet.vertex_offset = 0;
            packet.index_offset = 0;
            packet.wide_indices = false;
            packet.index_count = command.ElemCount;
            // IdxOffset 是相对当前 list 的，而我们的索引缓冲是"所有 list 首尾相接"，
            // 所以要加上这条 list 之前的索引总数。
            packet.first_index = index_cursor + command.IdxOffset;
            packet.base_vertex = static_cast<std::int32_t>(vertex_cursor);
            packet.instance_count = 1;
            packet.texture_count = 1;
            packet.textures[0] = m_font_texture.handle();
            packet.scissor_x = static_cast<std::int32_t>(clip_left);
            packet.scissor_y = static_cast<std::int32_t>(clip_top);
            packet.scissor_width = static_cast<std::uint32_t>(clip_width);
            packet.scissor_height = static_cast<std::uint32_t>(clip_height);
        }
        vertex_cursor += static_cast<std::uint32_t>(list->VtxBuffer.Size);
        index_cursor += static_cast<std::uint32_t>(list->IdxBuffer.Size);
    }

    // 让场景层知道"满目标"有多大，否则声明过裁剪框之后再出现不裁剪的包无法恢复。
    frame.setTargetExtent(width, height);
    return true;
}

void ImGuiRenderer::shutdown() {
    m_pipeline.reset();
    m_font_texture.reset();
    m_vertex_buffer.reset();
    m_index_buffer.reset();
    m_vertex_capacity = 0;
    m_index_capacity = 0;
    m_device = nullptr;
}

}  // namespace mc
