#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <MyCraft/scene.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace {

class MockCommandBuffer final : public mc::ICommandBuffer {
public:
    struct DrawCall {
        std::uint32_t index_count = 0;
        std::uint32_t instance_count = 1;
        std::uint32_t first_index = 0;
        std::int32_t base_vertex = 0;
        std::uint32_t first_instance = 0;
    };

    std::vector<DrawCall> draws;
    std::vector<std::array<std::int32_t, 4>> scissors;
    std::vector<float> viewports;
    std::array<float, 4> clear_color{};
    std::uint32_t begin_passes = 0;
    std::uint32_t end_passes = 0;
    std::uint32_t indirect_draws = 0;
    std::uint32_t pipeline_binds = 0;

    void begin() override {}
    void end() override {}

    void bindPipeline(mc::PipelineHandle) override { ++pipeline_binds; }
    void bindVertexBuffer(mc::BufferHandle, std::uint64_t) override {}
    void bindInstanceBuffer(mc::BufferHandle, std::uint64_t) override {}
    void bindIndexBuffer(mc::BufferHandle, bool, std::uint64_t) override {}
    void bindUniformBuffer(mc::BufferHandle, std::uint32_t) override {}
    void bindTexture(mc::TextureHandle, std::uint32_t) override {}
    void bindStorageBuffer(mc::BufferHandle, std::uint32_t, std::uint64_t) override {}
    void bindComputePipeline(mc::ComputePipelineHandle) override {}
    void dispatch(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    void memoryBarrier(mc::MemoryBarrierKind) override {}
    void pushConstants(std::span<const std::byte>) override {}

    void clearColorAndDepth(const float color[4], float) override {
        std::copy_n(color, 4, clear_color.begin());
    }

    void beginRenderPass(mc::TextureHandle, mc::TextureHandle) override { ++begin_passes; }
    void endRenderPass() override { ++end_passes; }

    void setViewport(float x, float y, float width, float height, float, float) override {
        viewports.insert(viewports.end(), {x, y, width, height});
    }

    void setScissor(std::int32_t x, std::int32_t y, std::uint32_t width,
                    std::uint32_t height) override {
        scissors.push_back({x, y, static_cast<std::int32_t>(width),
                            static_cast<std::int32_t>(height)});
    }

    void draw(std::uint32_t vertex_count, std::uint32_t instance_count,
              std::uint32_t first_vertex, std::uint32_t first_instance) override {
        draws.push_back({vertex_count, instance_count, first_vertex, 0, first_instance});
    }

    void drawIndexed(std::uint32_t index_count, std::uint32_t instance_count,
                     std::uint32_t first_index, std::int32_t base_vertex,
                     std::uint32_t first_instance) override {
        draws.push_back({index_count, instance_count, first_index, base_vertex, first_instance});
    }

    void drawIndexedIndirect(mc::BufferHandle, std::uint64_t, std::uint32_t,
                             std::uint32_t) override {
        ++indirect_draws;
    }
};

template <typename Tag>
mc::Handle<Tag> makeHandle(std::uint32_t index, std::uint32_t generation = 1) {
    mc::Handle<Tag> handle;
    handle.index = index;
    handle.generation = generation;
    return handle;
}

struct State {
    mc::PipelineHandle pipeline = makeHandle<mc::PipelineTag>(1);
    mc::BufferHandle vertex_buffer = makeHandle<mc::BufferTag>(1);
    mc::BufferHandle index_buffer = makeHandle<mc::BufferTag>(2);
};

mc::RenderPacket& appendPacket(mc::RenderPass& pass, const State& state,
                               std::uint32_t first_index, std::uint32_t index_count) {
    mc::RenderPacket& packet = pass.append();
    packet.pipeline = state.pipeline;
    packet.vertex_buffer = state.vertex_buffer;
    packet.index_buffer = state.index_buffer;
    packet.first_index = first_index;
    packet.index_count = index_count;
    return packet;
}

mc::Frustum identityFrustum() {
    constexpr float identity[16] = {
        1.0F, 0.0F, 0.0F, 0.0F,
        0.0F, 1.0F, 0.0F, 0.0F,
        0.0F, 0.0F, 1.0F, 0.0F,
        0.0F, 0.0F, 0.0F, 1.0F,
    };
    return mc::Frustum::fromViewProjection(identity);
}

}  // namespace

TEST_CASE("SceneFrame：相邻同状态包合并成一次 drawIndexed") {
    mc::SceneFrame frame;
    frame.setTargetExtent(100, 50);
    frame.begin();
    mc::RenderPass& pass = frame.addPass("opaque");
    const State state;
    appendPacket(pass, state, 0, 3);
    appendPacket(pass, state, 3, 2);

    MockCommandBuffer commands;
    frame.record(commands);

    CHECK(commands.begin_passes == 1);
    CHECK(commands.end_passes == 1);
    REQUIRE(commands.draws.size() == 1);
    CHECK(commands.draws[0].index_count == 5);
    CHECK(commands.draws[0].first_index == 0);
    CHECK(frame.lastDrawCount() == 1);
}

TEST_CASE("SceneFrame：管线性状不同或索引不连续就不合并") {
    mc::SceneFrame frame;
    frame.setTargetExtent(100, 50);
    frame.begin();
    mc::RenderPass& pass = frame.addPass("opaque");
    State first;
    State second = first;
    second.pipeline = makeHandle<mc::PipelineTag>(7);
    appendPacket(pass, first, 0, 3);
    appendPacket(pass, second, 3, 2);

    MockCommandBuffer commands;
    frame.record(commands);

    REQUIRE(commands.draws.size() == 2);
    CHECK(commands.draws[0].index_count == 3);
    CHECK(commands.draws[1].index_count == 2);
    CHECK(commands.pipeline_binds == 2);
    CHECK(frame.lastDrawCount() == 2);

    // 索引段不连续：first_index != head.first_index + merged。
    frame.begin();
    mc::RenderPass& gap = frame.addPass("opaque");
    appendPacket(gap, first, 0, 3);
    appendPacket(gap, first, 10, 2);
    MockCommandBuffer gap_commands;
    frame.record(gap_commands);
    CHECK(gap_commands.draws.size() == 2);
}

TEST_CASE("SceneFrame：视锥剔除与包围盒缺省") {
    mc::SceneFrame frame;
    frame.setTargetExtent(100, 50);
    const mc::Frustum frustum = identityFrustum();

    frame.begin();
    mc::RenderPass& pass = frame.addPass("opaque");
    const State state;
    mc::RenderPacket& outside = appendPacket(pass, state, 0, 3);
    outside.has_bounds = true;
    outside.bounds_min[0] = 2.0F;
    outside.bounds_min[1] = 2.0F;
    outside.bounds_min[2] = 2.0F;
    outside.bounds_max[0] = 3.0F;
    outside.bounds_max[1] = 3.0F;
    outside.bounds_max[2] = 3.0F;

    MockCommandBuffer commands;
    frame.record(commands, &frustum);
    CHECK(commands.draws.empty());
    CHECK(frame.lastDrawCount() == 0);

    // 没有包围盒的包一律画：宁可多画，不可错剔。
    frame.begin();
    mc::RenderPass& loose = frame.addPass("opaque");
    appendPacket(loose, state, 0, 3);
    MockCommandBuffer loose_commands;
    frame.record(loose_commands, &frustum);
    CHECK(loose_commands.draws.size() == 1);

    // 包围盒在视锥内照常画。
    frame.begin();
    mc::RenderPass& inside_pass = frame.addPass("opaque");
    mc::RenderPacket& inside = appendPacket(inside_pass, state, 0, 3);
    inside.has_bounds = true;
    inside.bounds_min[0] = 0.2F;
    inside.bounds_min[1] = 0.2F;
    inside.bounds_min[2] = 0.2F;
    inside.bounds_max[0] = 0.4F;
    inside.bounds_max[1] = 0.4F;
    inside.bounds_max[2] = 0.4F;
    MockCommandBuffer inside_commands;
    frame.record(inside_commands, &frustum);
    CHECK(inside_commands.draws.size() == 1);
}

TEST_CASE("SceneFrame：scissor 在 pass 内设置并在结束时恢复满目标") {
    mc::SceneFrame frame;
    frame.setTargetExtent(100, 50);
    frame.begin();
    mc::RenderPass& pass = frame.addPass("ui");
    const State state;
    mc::RenderPacket& packet = appendPacket(pass, state, 0, 3);
    packet.scissor_x = 5;
    packet.scissor_y = 6;
    packet.scissor_width = 10;
    packet.scissor_height = 10;

    MockCommandBuffer commands;
    frame.record(commands);

    REQUIRE(commands.scissors.size() == 2);
    CHECK(commands.scissors[0][0] == 5);
    CHECK(commands.scissors[0][1] == 6);
    CHECK(commands.scissors[0][2] == 10);
    CHECK(commands.scissors[0][3] == 10);
    CHECK(commands.scissors[1][0] == 0);
    CHECK(commands.scissors[1][1] == 0);
    CHECK(commands.scissors[1][2] == 100);
    CHECK(commands.scissors[1][3] == 50);
}

TEST_CASE("SceneFrame：空 pass 跳过，只清屏的 pass 保留") {
    mc::SceneFrame frame;
    frame.setTargetExtent(100, 50);
    frame.begin();
    frame.addPass("empty");

    MockCommandBuffer commands;
    frame.record(commands);
    CHECK(commands.begin_passes == 0);

    frame.begin();
    mc::RenderPass& clear_only = frame.addPass("clear");
    clear_only.setClearColor(0.1F, 0.2F, 0.3F, 1.0F);
    MockCommandBuffer clear_commands;
    frame.record(clear_commands);
    CHECK(clear_commands.begin_passes == 1);
    CHECK(clear_commands.clear_color[0] == doctest::Approx(0.1F));
    CHECK(clear_commands.clear_color[1] == doctest::Approx(0.2F));
    CHECK(clear_commands.clear_color[2] == doctest::Approx(0.3F));
}

TEST_CASE("SceneFrame：间接绘制走 drawIndexedIndirect") {
    mc::SceneFrame frame;
    frame.setTargetExtent(100, 50);
    frame.begin();
    mc::RenderPass& pass = frame.addPass("indirect");
    const State state;
    mc::RenderPacket& packet = appendPacket(pass, state, 0, 3);
    packet.indirect_buffer = makeHandle<mc::BufferTag>(9);
    packet.indirect_count = 4;

    MockCommandBuffer commands;
    frame.record(commands);

    CHECK(commands.indirect_draws == 1);
    CHECK(commands.draws.empty());
    CHECK(frame.lastDrawCount() == 1);
}

TEST_CASE("SceneFrame：透明 pass 按深度倒序绘制") {
    mc::SceneFrame frame;
    frame.setTargetExtent(100, 50);
    frame.begin();
    mc::RenderPass& pass = frame.addPass("transparent");
    pass.setDepthDistanceSort(true);
    const State state;
    appendPacket(pass, state, 0, 3).depth = 1.0F;
    appendPacket(pass, state, 10, 3).depth = 5.0F;

    MockCommandBuffer commands;
    frame.record(commands);

    // 远的先画：depth=5 的包（first_index=10）在前。
    REQUIRE(commands.draws.size() == 2);
    CHECK(commands.draws[0].first_index == 10);
    CHECK(commands.draws[1].first_index == 0);
}
