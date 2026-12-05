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
    // static：Logger 是值对象，返回引用要求它活得比调用者久；少 static 即悬垂。
    static const Logger logger{"imgui-render"};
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

    // 声明支持动态纹理：字体按需光栅化（新字号出现时重新烘焙一小块图集）
    // 完全靠这条标志，不声明的话 ImGui 只能拉伸已烘焙的那一档位图。
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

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

bool ImGuiRenderer::syncTextures() {
    if (m_device == nullptr) {
        return false;
    }

    // ImGui 1.93 的动态纹理协议：后端每帧把 Textures[] 里的请求处理完，
    // 并把状态回报成 OK / Destroyed。字体按需光栅化就靠这条链路。
    //
    // 官方后端（imgui_impl_opengl3 / imgui_impl_vulkan 的 RenderDrawData）遍历的是
    // draw_data->Textures 而不是 platform_io.Textures：前者允许应用覆写或关闭更新。
    // 我们跟着官方走，拿不到 ImDrawData 时再退回 platform_io。
    const ImDrawData* draw_data = ImGui::GetDrawData();
    // draw_data->Textures 是**指针**（可被应用置空以自行管理纹理更新），
    // 所以两级判空：先取指针，再取它指向的列表。
    const ImVector<ImTextureData*>* textures =
        (draw_data != nullptr) ? draw_data->Textures : &ImGui::GetPlatformIO().Textures;
    if (textures == nullptr) {
        textures = &ImGui::GetPlatformIO().Textures;
    }

    for (ImTextureData* texture : *textures) {
        if (texture == nullptr) {
            continue;
        }

        AtlasSlot* slot = nullptr;
        AtlasSlot* spare = nullptr;
        for (AtlasSlot& candidate : m_atlases) {
            if (candidate.key == texture) {
                slot = &candidate;
                break;
            }
            if (candidate.key == nullptr && spare == nullptr) {
                spare = &candidate;
            }
        }

        if (texture->Status == ImTextureStatus_WantDestroy) {
            // 官方 GL 后端要等 `UnusedFrames > 0` 才真删：销毁请求发出时，
            // 上一帧命令可能还在飞，立刻删就是"用已释放的纹理"。
            // 我们两个后端共用一条路径，取 >= 2 覆盖 Vulkan 的双缓冲在飞帧。
            if (texture->UnusedFrames < kDestroyDelayFrames) {
                continue;
            }
            if (slot != nullptr) {
                slot->texture.reset();
                slot->key = nullptr;
                slot->width = 0;
                slot->height = 0;
            }
            texture->SetTexID(ImTextureID_Invalid);
            texture->SetStatus(ImTextureStatus_Destroyed);
            continue;
        }

        const bool wants_create = texture->Status == ImTextureStatus_WantCreate;
        const bool wants_update = texture->Status == ImTextureStatus_WantUpdates;
        if (!wants_create && !wants_update) {
            continue;
        }

        if (slot == nullptr) {
            slot = spare;
        }
        if (slot == nullptr) {
            uiLog().error("UI 纹理槽已满（{}），图集更新被丢弃", kMaxAtlasTextures);
            return false;
        }

        const auto width = static_cast<std::uint32_t>(texture->Width);
        const auto height = static_cast<std::uint32_t>(texture->Height);
        const auto pitch = static_cast<std::uint32_t>(texture->GetPitch());

        // 尺寸变了就重建纹理：整张上传时尺寸不符会越界。
        if (!slot->texture.valid() || slot->width != width || slot->height != height) {
            slot->texture.reset();

            TextureDesc desc{};
            desc.width = width;
            desc.height = height;
            desc.array_layers = 1;
            desc.format = TextureFormat::RGBA8_UNorm;
            desc.usage = TextureUsage::Sampled;
            desc.sampler.mag_filter = Filter::Linear;
            desc.sampler.min_filter = Filter::Linear;
            desc.sampler.wrap_u = WrapMode::ClampToEdge;
            desc.sampler.wrap_v = WrapMode::ClampToEdge;
            desc.debug_name = "imgui-font";
            slot->texture = m_device->createTexture(desc);
            slot->key = texture;
            slot->width = width;
            slot->height = height;
            if (!slot->texture.valid()) {
                uiLog().error("UI 图集纹理创建失败（{}x{}）", width, height);
                slot->key = nullptr;
                slot->width = 0;
                slot->height = 0;
                return false;
            }
            uiLog().debug("图集纹理重建：{}x{}", width, height);
            texture->SetTexID(static_cast<ImTextureID>(slot->texture.handle().index));
        }

        // 增量更新走子矩形：官方两个后端都是这个做法。ImGui 只会往
        // "从没用过的区域"写新字形，所以不存在读写同一区域的问题。
        if (wants_update && !texture->Updates.empty()) {
            for (const ImTextureRect& rect : texture->Updates) {
                if (rect.w <= 0 || rect.h <= 0) {
                    continue;
                }
                const auto* base = static_cast<const std::byte*>(texture->GetPixelsAt(rect.x, rect.y));
                const std::size_t bytes =
                    static_cast<std::size_t>(rect.w) * static_cast<std::size_t>(rect.h) * 4U;
                m_device->updateTextureRegion(slot->texture.handle(), 0,
                                              static_cast<std::uint32_t>(rect.x),
                                              static_cast<std::uint32_t>(rect.y),
                                              static_cast<std::uint32_t>(rect.w),
                                              static_cast<std::uint32_t>(rect.h),
                                              std::span<const std::byte>(base, bytes), pitch);
            }
            texture->SetStatus(ImTextureStatus_OK);
            continue;
        }

        // 新建（或重建）时必须整张上传：新图集的其余部分是未初始化的内存。
        const auto* pixels = static_cast<const std::byte*>(texture->GetPixels());
        const std::size_t size = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
        if (pixels != nullptr && size > 0) {
            m_device->updateTexture(slot->texture.handle(), 0, 0,
                                    std::span<const std::byte>(pixels, size));
        }
        texture->SetStatus(ImTextureStatus_OK);
    }

    for (const AtlasSlot& slot : m_atlases) {
        if (slot.texture.valid()) {
            return true;
        }
    }
    return false;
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
    const bool synced = syncTextures();
    if (!synced) {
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

    static bool logged = false;
    if (!logged) {
        logged = true;
        for (int k = 0; k < 4; ++k) {
            uiLog().info("vtx[{}] pos=({:.2f},{:.2f}) uv=({:.3f},{:.3f}) a={:.3f}", k,
                         static_cast<const UiVertex*>(static_cast<const void*>(m_vertex_bytes.data()))[k].x,
                         static_cast<const UiVertex*>(static_cast<const void*>(m_vertex_bytes.data()))[k].y,
                         static_cast<const UiVertex*>(static_cast<const void*>(m_vertex_bytes.data()))[k].u,
                         static_cast<const UiVertex*>(static_cast<const void*>(m_vertex_bytes.data()))[k].v,
                         static_cast<const UiVertex*>(static_cast<const void*>(m_vertex_bytes.data()))[k].a);
        }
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
            // 每条指令用它自己声明的纹理：图集会随字号扩容而换对象，
            // 指令里带的 TexID 就是我们登记纹理时写进去的句柄索引。
            TextureHandle command_texture{};
            const auto command_id = static_cast<std::uint32_t>(command.GetTexID());
            for (const AtlasSlot& slot : m_atlases) {
                if (slot.texture.valid() && slot.texture.handle().index == command_id) {
                    command_texture = slot.texture.handle();
                    break;
                }
            }
            if (!command_texture.valid()) {
                for (const AtlasSlot& slot : m_atlases) {
                    if (slot.texture.valid()) {
                        command_texture = slot.texture.handle();
                        break;
                    }
                }
            }
            packet.textures[0] = command_texture;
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
    for (AtlasSlot& slot : m_atlases) {
        slot.texture.reset();
        slot.key = nullptr;
        slot.width = 0;
        slot.height = 0;
    }
    m_vertex_buffer.reset();
    m_index_buffer.reset();
    m_vertex_capacity = 0;
    m_index_capacity = 0;
    m_device = nullptr;
}

}  // namespace mc
