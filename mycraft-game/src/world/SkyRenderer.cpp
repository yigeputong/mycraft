#include "game/world/SkyRenderer.h"

#include <MyCraft/asset.hpp>
#include <cstdint>
#include <cstring>
#include <span>

namespace game::world {
namespace {

constexpr mc::Logger log{"sky"};

}  // namespace

SkyRenderer::~SkyRenderer() {
    shutdown();
}

bool SkyRenderer::initialize(mc::IDevice& device) {
    m_device = &device;
    const mc::Backend backend = device.backend();
    m_vertex_shader = mc::loadShader(device, backend, "sky", mc::ShaderStage::Vertex);
    m_fragment_shader = mc::loadShader(device, backend, "sky", mc::ShaderStage::Fragment);
    if (!m_vertex_shader.valid() || !m_fragment_shader.valid()) {
        log.error("天空着色器加载失败（shaders/sky.*）");
        return false;
    }

    // 全屏三角形：三个顶点覆盖整个 NDC，比两个三角形少一次顶点与一条对角线。
    const glm::vec2 vertices[3] = {
        glm::vec2(-1.0F, -1.0F),
        glm::vec2(3.0F, -1.0F),
        glm::vec2(-1.0F, 3.0F),
    };
    const std::uint16_t indices[3] = {0U, 1U, 2U};

    m_vertex_buffer = device.createBuffer(mc::BufferDesc{
        .size = sizeof(vertices),
        .usage = mc::BufferUsage::Vertex,
        .debug_name = "sky-vertices",
    });
    m_index_buffer = device.createBuffer(mc::BufferDesc{
        .size = sizeof(indices),
        .usage = mc::BufferUsage::Index,
        .debug_name = "sky-indices",
    });
    if (!m_vertex_buffer.valid() || !m_index_buffer.valid()) {
        log.error("天空缓冲创建失败");
        return false;
    }
    const std::span<const glm::vec2> vertex_span{vertices, 3};
    const std::span<const std::uint16_t> index_span{indices, 3};
    device.updateBuffer(m_vertex_buffer.handle(), 0,
                        std::as_bytes(std::span<const std::byte>{reinterpret_cast<const std::byte*>(vertex_span.data()),
                                                                 sizeof(vertices)}));
    device.updateBuffer(m_index_buffer.handle(), 0,
                        std::as_bytes(std::span<const std::byte>{reinterpret_cast<const std::byte*>(index_span.data()),
                                                                 sizeof(indices)}));

    mc::VertexLayout layout;
    layout.stride = static_cast<std::uint32_t>(sizeof(glm::vec2));
    layout.attributes = {
        mc::VertexAttribute{.location = 0, .format = mc::VertexFormat::Vec2, .offset = 0},
    };

    // 与 UI 管线同类：无深度、不剔除、不混合。天空永远是不透明背景，blend 开着
    // 反而会跟清屏色混一遍。
    mc::PipelineDesc pipeline_desc{};
    pipeline_desc.vertex_shader = m_vertex_shader.handle();
    pipeline_desc.fragment_shader = m_fragment_shader.handle();
    pipeline_desc.vertex_layout = std::move(layout);
    pipeline_desc.state.rasterizer.cull_mode = mc::CullMode::None;
    pipeline_desc.state.depth_stencil.depth_test = false;
    pipeline_desc.state.depth_stencil.depth_write = false;
    pipeline_desc.push_constant_size = static_cast<std::uint32_t>(sizeof(PushConstants));
    pipeline_desc.debug_name = "sky";
    m_pipeline = device.createPipeline(pipeline_desc);
    if (!m_pipeline.valid()) {
        log.error("天空管线创建失败");
        return false;
    }
    return true;
}

void SkyRenderer::addPass(mc::SceneFrame& frame, const glm::mat4& view, const glm::mat4& projection, float time_of_day,
                          const glm::vec3& camera, mc::TextureHandle depth_target) {
    if (!m_pipeline.valid()) {
        return;
    }

    PushConstants push;
    push.inv_view_projection = glm::inverse(projection * view);
    push.time_and_camera = glm::vec4(time_of_day, camera.x, camera.y, camera.z);

    // 天空 pass 与 world pass 共用颜色/深度目标，并由天空 pass 负责清屏：场景层只在
    // clearsColor() 时清深度（clearColorAndDepth 一次清两样），所以"只清深度"的 pass
    // 并不存在，与其让 world 清颜色把天空盖掉，不如让天空连深度一起清。
    mc::RenderPass& pass = frame.addPass("sky", {}, depth_target);
    pass.setClearColor(0.0F, 0.0F, 0.0F, 1.0F);
    mc::RenderPacket& packet = pass.append();
    packet.pipeline = m_pipeline.handle();
    packet.vertex_buffer = m_vertex_buffer.handle();
    packet.index_buffer = m_index_buffer.handle();
    packet.index_count = 3U;
    packet.wide_indices = false;
    packet.push_size = static_cast<std::uint32_t>(sizeof(PushConstants));
    std::memcpy(packet.push_constants, &push, sizeof(PushConstants));
    packet.has_bounds = false;
}

void SkyRenderer::shutdown() {
    m_pipeline.reset();
    m_vertex_shader.reset();
    m_fragment_shader.reset();
    m_vertex_buffer.reset();
    m_index_buffer.reset();
    m_device = nullptr;
}

}  // namespace game::world
