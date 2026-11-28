#pragma once

// =============================================================================
// RHI 微内核
//
// 只有四样东西：设备能力、资源、管线、命令。
//
//     auto device = mc::createDevice(mc::Backend::Vulkan, {.window = &window});
//     if (!device) { ... }
//     auto& dev = **device;
//
//     auto shader = dev.createShader({...});          // 只描述着色器
//     auto pipeline = dev.createPipeline({             // 再组合成管线
//         .vertex = shader.buffer()->handle(), ... });
//
//     while (running) {
//         mc::pollEvents();
//         if (!dev.beginFrame()) continue;
//         auto& cmd = dev.frameCommandBuffer();
//         cmd.begin();
//         cmd.bindPipeline(pipeline.handle());
//         cmd.drawIndexed(36, 1, 0, 0, 0);
//         cmd.end();
//         dev.endFrame();                              // 提交 + present
//     }
//
// 约定：
//   - 资源句柄是"独占的所有权"，Ref 只能移动；要共享就 shared_ptr<你的Mesh>。
//   - Ref 持有设备的 weak_ptr：设备先销毁时 Ref 什么也不做（资源已被整体回收）。
//   - 引擎不知道任何顶点字段的含义，只认识 VertexLayout 里的 offset/format。
//
// 实现层面的隐式行为（业务层看不见，但确实会发生）：
//   1. createDevice(OpenGL) 会创建 GL 上下文并 MakeCurrent；该设备的生产/销毁调用
//      必须在同一线程，且必须晚于窗口存在、早于窗口销毁（上下文挂在窗口上）。
//   2. Ref 析构会立刻调用 destroy*，也就是立刻 glDelete*；不要在别的线程丢 Ref。
//   3. beginFrame() 会绑定默认 framebuffer、把视口重置为窗口物理尺寸、关闭 scissor、
//      并清空帧命令缓冲里缓存的管线绑定。
//   4. bindPipeline() 会完整应用管线状态（深度/混合/剔除/多边形偏移/颜色掩码），
//      不继承上一次管线的任何状态。
//   5. destroy* 之后句柄池的 generation 自增：旧句柄立即失效，用它不会误删别人的资源。
//   6. push constant 在 GL 后端落成 UBO（globalBinding(0,2)），在 Vulkan 后端是真正的
//      push constant；着色器侧两套写法由构建期决定，业务层只负责给出字节。
// =============================================================================

#include <cstddef>

#if !defined(MC_ENABLE_RHI)
#error "MyCraft: RHI 未启用。请在 add_subdirectory(mycraft) 之前设置 set(MC_ENABLE_RHI_GL ON) 和/或 set(MC_ENABLE_RHI_VK ON)，并链接 mc。"
#endif
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "MyCraft/error.hpp"

namespace mc {

class Window;
class IDevice;
class ICommandBuffer;

enum class Backend : std::uint8_t {
    Vulkan,
    OpenGL,
};

// =============================================================================
// 句柄：index 为 0 表示空。generation 由设备自增，用来发现"句柄过期"。
// =============================================================================

template <typename Tag>
struct Handle {
    std::uint32_t index = 0;
    std::uint32_t generation = 0;

    [[nodiscard]] bool valid() const noexcept { return index != 0; }
    friend bool operator==(const Handle&, const Handle&) = default;
};

struct BufferTag {};
struct TextureTag {};
struct ShaderTag {};
struct PipelineTag {};
struct CommandBufferTag {};

using BufferHandle = Handle<BufferTag>;
using TextureHandle = Handle<TextureTag>;
using ShaderHandle = Handle<ShaderTag>;
using PipelineHandle = Handle<PipelineTag>;
using CommandBufferHandle = Handle<CommandBufferTag>;

// =============================================================================
// Ref：独占所有权的 RAII 包装，只能移动
// =============================================================================

template <typename HandleT>
class Ref {
public:
    using DestroyFn = void (*)(IDevice&, HandleT);

    Ref() noexcept = default;

    Ref(std::weak_ptr<IDevice> device, HandleT handle, DestroyFn destroy) noexcept
        : m_device(std::move(device)), m_handle(handle), m_destroy(destroy) {}

    ~Ref() { reset(); }

    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;

    Ref(Ref&& other) noexcept { take(other); }

    Ref& operator=(Ref&& other) noexcept {
        if (this != &other) {
            reset();
            take(other);
        }
        return *this;
    }

    void reset() noexcept {
        if (m_handle.valid() && m_destroy != nullptr) {
            if (const std::shared_ptr<IDevice> device = m_device.lock()) {
                m_destroy(*device, m_handle);
            }
        }
        m_device.reset();
        m_handle = HandleT{};
        m_destroy = nullptr;
    }

    [[nodiscard]] HandleT handle() const noexcept { return m_handle; }
    [[nodiscard]] bool valid() const noexcept { return m_handle.valid(); }
    explicit operator bool() const noexcept { return valid(); }

private:
    void take(Ref& other) noexcept {
        m_device = std::move(other.m_device);
        m_handle = other.m_handle;
        m_destroy = other.m_destroy;
        other.m_handle = HandleT{};
        other.m_destroy = nullptr;
    }

    std::weak_ptr<IDevice> m_device;
    HandleT m_handle{};
    DestroyFn m_destroy = nullptr;
};

using BufferRef = Ref<BufferHandle>;
using TextureRef = Ref<TextureHandle>;
using ShaderRef = Ref<ShaderHandle>;
using PipelineRef = Ref<PipelineHandle>;
using CommandBufferRef = Ref<CommandBufferHandle>;

// =============================================================================
// 顶点布局：引擎只认识"第 n 个属性在偏移 o 处是 Vec3"，不认识 position/normal
// =============================================================================

enum class VertexFormat : std::uint8_t {
    Float,
    Vec2,
    Vec3,
    Vec4,
    Mat1x1,
    Mat2x2,
    Mat3x3,
    Mat4x4,
};

[[nodiscard]] constexpr std::uint32_t componentCount(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float: return 1;
        case VertexFormat::Vec2: return 2;
        case VertexFormat::Vec3: return 3;
        case VertexFormat::Vec4: return 4;
        case VertexFormat::Mat1x1: return 1;
        case VertexFormat::Mat2x2: return 2;
        case VertexFormat::Mat3x3: return 3;
        case VertexFormat::Mat4x4: return 4;
    }
    return 0;
}

// 矩阵占连续 N 个 location（每行一个），行间紧密排布。
[[nodiscard]] constexpr std::uint32_t locationCount(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float:
        case VertexFormat::Vec2:
        case VertexFormat::Vec3:
        case VertexFormat::Vec4: return 1;
        case VertexFormat::Mat1x1: return 1;
        case VertexFormat::Mat2x2: return 2;
        case VertexFormat::Mat3x3: return 3;
        case VertexFormat::Mat4x4: return 4;
    }
    return 0;
}

[[nodiscard]] constexpr std::uint32_t formatSizeBytes(VertexFormat format) noexcept {
    return componentCount(format) * locationCount(format) * sizeof(float);
}

struct VertexAttribute {
    std::uint32_t location = 0;
    VertexFormat format = VertexFormat::Vec3;
    std::uint32_t offset = 0;
};

struct VertexLayout {
    std::vector<VertexAttribute> attributes;
    std::uint32_t stride = 0;

    friend bool operator==(const VertexLayout&, const VertexLayout&) = default;

    // 空 attributes + stride == 0 表示"不读顶点输入"（全屏三角形那种）。
    [[nodiscard]] bool valid() const noexcept;
};

// =============================================================================
// 固定管线状态
// =============================================================================

enum class PrimitiveTopology : std::uint8_t { TriangleList, TriangleStrip, LineList, PointList };
enum class CullMode : std::uint8_t { None, Front, Back };
enum class FrontFace : std::uint8_t { CounterClockwise, Clockwise };
enum class CompareOp : std::uint8_t { Never, Less, Equal, LessOrEqual, Greater, NotEqual, GreaterOrEqual, Always };

enum class BlendFactor : std::uint8_t {
    Zero,
    One,
    SrcColor,
    OneMinusSrcColor,
    SrcAlpha,
    OneMinusSrcAlpha,
    DstColor,
    OneMinusDstColor,
    DstAlpha,
    OneMinusDstAlpha,
};

enum class BlendOp : std::uint8_t { Add, Subtract, ReverseSubtract, Min, Max };

struct RasterizerState {
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;
    CullMode cull_mode = CullMode::Back;
    FrontFace front_face = FrontFace::CounterClockwise;
    bool wireframe = false;
    float depth_bias_constant = 0.0f;
    float depth_bias_slope = 0.0f;
    float line_width = 1.0f;
};

struct DepthStencilState {
    bool depth_test = true;
    bool depth_write = true;
    CompareOp depth_compare = CompareOp::LessOrEqual;
    bool stencil_test = false;
};

struct BlendState {
    bool enabled = false;
    BlendFactor src_color = BlendFactor::SrcAlpha;
    BlendFactor dst_color = BlendFactor::OneMinusSrcAlpha;
    BlendOp color_op = BlendOp::Add;
    BlendFactor src_alpha = BlendFactor::One;
    BlendFactor dst_alpha = BlendFactor::Zero;
    BlendOp alpha_op = BlendOp::Add;
    std::uint8_t write_mask = 0x0F;  // RGBA 位
};

struct GraphicsPipelineState {
    RasterizerState rasterizer{};
    DepthStencilState depth_stencil{};
    BlendState blend{};
};

// =============================================================================
// 资源描述
// =============================================================================

enum class BufferUsage : std::uint8_t {
    None = 0,
    Vertex = 1u << 0,
    Index = 1u << 1,
    Uniform = 1u << 2,
    Indirect = 1u << 3,
    Readback = 1u << 4,
};

[[nodiscard]] constexpr BufferUsage operator|(BufferUsage a, BufferUsage b) noexcept {
    return static_cast<BufferUsage>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}
[[nodiscard]] constexpr bool hasFlag(BufferUsage set, BufferUsage flag) noexcept {
    return (static_cast<std::uint8_t>(set) & static_cast<std::uint8_t>(flag)) != 0;
}

struct BufferDesc {
    std::uint64_t size = 0;
    BufferUsage usage = BufferUsage::Vertex;
    bool dynamic = false;  // CPU 每帧写（UBO / 实例数据）
    std::string debug_name;
};

enum class TextureFormat : std::uint8_t {
    RGBA8_UNorm,
    RGBA16_SFloat,
    R8_UNorm,
    D32_SFloat,
};

enum class TextureUsage : std::uint8_t {
    Sampled = 1u << 0,
    RenderTarget = 1u << 1,
    DepthTarget = 1u << 2,
    TransferDst = 1u << 3,
};

[[nodiscard]] constexpr TextureUsage operator|(TextureUsage a, TextureUsage b) noexcept {
    return static_cast<TextureUsage>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}
[[nodiscard]] constexpr bool hasFlag(TextureUsage set, TextureUsage flag) noexcept {
    return (static_cast<std::uint8_t>(set) & static_cast<std::uint8_t>(flag)) != 0;
}

enum class Filter : std::uint8_t { Nearest, Linear };
enum class WrapMode : std::uint8_t { Repeat, ClampToEdge, MirrorRepeat };

struct SamplerDesc {
    Filter min_filter = Filter::Linear;
    Filter mag_filter = Filter::Linear;
    Filter mipmap_filter = Filter::Linear;
    WrapMode wrap_u = WrapMode::Repeat;
    WrapMode wrap_v = WrapMode::Repeat;
    float anisotropy = 1.0f;
};

struct TextureDesc {
    std::uint32_t width = 1;
    std::uint32_t height = 1;
    std::uint32_t array_layers = 1;
    std::uint32_t mip_levels = 1;
    TextureFormat format = TextureFormat::RGBA8_UNorm;
    TextureUsage usage = TextureUsage::Sampled;
    SamplerDesc sampler{};
    std::string debug_name;
};

enum class ShaderStage : std::uint8_t { Vertex, Fragment };

enum class ShaderLanguage : std::uint8_t { SpirV, Glsl, Hlsl, Msl };

struct ShaderDesc {
    ShaderStage stage = ShaderStage::Vertex;
    ShaderLanguage language = ShaderLanguage::SpirV;
    std::string entry_point = "main";
    std::span<const std::byte> bytecode;
    std::string debug_name;
};

struct PipelineDesc {
    ShaderHandle vertex_shader{};
    ShaderHandle fragment_shader{};
    VertexLayout vertex_layout{};
    GraphicsPipelineState state{};
    TextureFormat color_format = TextureFormat::RGBA8_UNorm;
    TextureFormat depth_format = TextureFormat::D32_SFloat;
    std::uint32_t push_constant_size = 0;
    std::string debug_name;
};

// =============================================================================
// 命令
// =============================================================================

struct DrawIndirectCommand {
    std::uint32_t index_count = 0;
    std::uint32_t instance_count = 1;
    std::uint32_t first_index = 0;
    std::int32_t vertex_offset = 0;
    std::uint32_t first_instance = 0;
};

// 全局资源槽位：set * 16 + binding，两个后端共用同一套编号。
[[nodiscard]] constexpr std::uint32_t globalBinding(std::uint32_t set,
                                                    std::uint32_t binding) noexcept {
    return set * 16 + binding;
}

class ICommandBuffer {
public:
    virtual ~ICommandBuffer() = default;

    virtual void begin() = 0;
    virtual void end() = 0;

    virtual void bindPipeline(PipelineHandle pipeline) = 0;
    virtual void bindVertexBuffer(BufferHandle buffer, std::uint64_t offset = 0) = 0;
    virtual void bindIndexBuffer(BufferHandle buffer, bool wide_indices = false,
                                 std::uint64_t offset = 0) = 0;
    virtual void bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) = 0;
    virtual void bindTexture(TextureHandle texture, std::uint32_t binding) = 0;

    virtual void pushConstants(std::span<const std::byte> data) = 0;

    virtual void clearColorAndDepth(const float color[4], float depth = 1.0f) = 0;

    virtual void setViewport(float x, float y, float width, float height,
                             float min_depth = 0.0f, float max_depth = 1.0f) = 0;
    virtual void setScissor(std::int32_t x, std::int32_t y, std::uint32_t width,
                            std::uint32_t height) = 0;

    virtual void draw(std::uint32_t vertex_count, std::uint32_t instance_count = 1,
                      std::uint32_t first_vertex = 0,
                      std::uint32_t first_instance = 0) = 0;
    virtual void drawIndexed(std::uint32_t index_count, std::uint32_t instance_count = 1,
                             std::uint32_t first_index = 0,
                             std::int32_t vertex_offset = 0,
                             std::uint32_t first_instance = 0) = 0;
    virtual void drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset,
                                     std::uint32_t draw_count,
                                     std::uint32_t stride = sizeof(DrawIndirectCommand)) = 0;
};

// =============================================================================
// 设备
// =============================================================================

struct DeviceInfo {
    Backend backend = Backend::Vulkan;
    std::string name;           // "NVIDIA GeForce RTX 5060 Laptop GPU"
    std::string driver;         // "260.50.56.0"
    std::uint32_t api_major = 0;
    std::uint32_t api_minor = 0;
    std::string shading_language;  // "SPIR-V" / "GLSL 4.60"
};

struct DeviceDesc {
    Window* window = nullptr;
    bool validation = false;       // Vulkan 校验层
    bool vsync = true;
    std::uint32_t frames_in_flight = 2;
};

class IDevice {
public:
    virtual ~IDevice() = default;

    [[nodiscard]] virtual Backend backend() const noexcept = 0;
    [[nodiscard]] virtual const DeviceInfo& info() const noexcept = 0;
    [[nodiscard]] virtual ShaderLanguage preferredShaderLanguage() const noexcept = 0;
    [[nodiscard]] virtual bool supports(ShaderLanguage language) const noexcept = 0;

    // ---- 资源 ----
    [[nodiscard]] virtual BufferRef createBuffer(const BufferDesc& desc) = 0;
    [[nodiscard]] virtual TextureRef createTexture(const TextureDesc& desc) = 0;
    [[nodiscard]] virtual ShaderRef createShader(const ShaderDesc& desc) = 0;
    [[nodiscard]] virtual PipelineRef createPipeline(const PipelineDesc& desc) = 0;

    [[nodiscard]] virtual CommandBufferRef createCommandBuffer() = 0;

    virtual void destroyBuffer(BufferHandle handle) = 0;
    virtual void destroyTexture(TextureHandle handle) = 0;
    virtual void destroyShader(ShaderHandle handle) = 0;
    virtual void destroyPipeline(PipelineHandle handle) = 0;
    virtual void destroyCommandBuffer(CommandBufferHandle handle) = 0;

    // ---- 数据上传 ----
    virtual void updateBuffer(BufferHandle handle, std::uint64_t offset,
                              std::span<const std::byte> data) = 0;
    virtual void updateTexture(TextureHandle handle, std::uint32_t layer,
                               std::uint32_t mip_level,
                               std::span<const std::byte> data) = 0;

    // ---- 帧 ----
    virtual bool beginFrame() = 0;
    virtual void endFrame() = 0;
    [[nodiscard]] virtual ICommandBuffer& frameCommandBuffer() = 0;
    virtual void submit(ICommandBuffer& commands) = 0;
    virtual void waitIdle() = 0;

    // ---- 视口尺寸（物理像素）----
    [[nodiscard]] virtual std::uint32_t frameWidth() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t frameHeight() const noexcept = 0;

    // ---- 就绪判断：不需要窗口也能探测（给启动时选后端用）----
    [[nodiscard]] static bool isAvailable(Backend backend) noexcept;
};

[[nodiscard]] Expected<std::shared_ptr<IDevice>> createDevice(Backend backend,
                                                             const DeviceDesc& desc);

}  // namespace mc
