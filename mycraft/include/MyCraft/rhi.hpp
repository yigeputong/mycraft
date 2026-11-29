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
//
// 引擎对作者的承诺（跨后端一致的约定，业务层按这一套写就够了）：
//   A. 裁剪空间按 OpenGL 约定：Y 向上、逆时针为正面。
//      Vulkan 后端用负高度视口在光栅化阶段翻过来，所以投影矩阵**不需要**为 Vulkan 翻 Y。
//   B. 视口与裁剪框的 y 都从**底边**算（同样按 OpenGL 习惯），Vulkan 后端负责换算。
//   C. 贴图一律是 2D 数组：层数 1 也是数组，着色器里统一用 sampler2DArray 采样。
//   D. 贴图坐标 (0,0) 对应数据的第一行第一列，两个后端相同，不做额外翻转。
//   E. 渲染图像时，"贴图第 0 行"永远是画面的**底边**，两个后端相同。
//      所以用离屏贴图做中间结果时，采样端不需要翻转 v。
//      实现上：Vulkan 只对**窗口**目标翻转视口，离屏目标不翻转——两者的行序约定因此一致。
//   F. 正面绕序与视口方向是一对：视口翻转时绕序跟着镜像，两者必须同时处理。
//      这是后端内部的责任（Vulkan 把 frontFace 当动态状态按目标方向下发），
//      业务层只要按 A 的约定写就好，不感知。
// =============================================================================

#include <array>
#include <cmath>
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

// 顶点流与实例流共用同一套 location 编号，重叠意味着同一个 location 被声明了两次。
// 各驱动对此的行为不一致，所以 createPipeline 必须在建管线时拒绝，而不是画出奇怪的东西。
[[nodiscard]] inline bool vertexStreamsConflict(const VertexLayout& vertex,
                                                const VertexLayout& instance) noexcept {
    for (const VertexAttribute& a : vertex.attributes) {
        for (const VertexAttribute& b : instance.attributes) {
            const std::uint32_t count_a = locationCount(a.format);
            const std::uint32_t count_b = locationCount(b.format);
            for (std::uint32_t i = 0; i < count_a; ++i) {
                for (std::uint32_t j = 0; j < count_b; ++j) {
                    if (a.location + i == b.location + j) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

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
    // 顶点流（binding 0）：每个顶点一份。
    VertexLayout vertex_layout{};
    // 实例流（binding 1）：每个实例一份，由 bindInstanceBuffer 绑定。
    // 空表示这条管线不读实例数据；两个流的 location 不许重叠（重叠会在 createPipeline 时被拒绝）。
    VertexLayout instance_layout{};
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
    // 实例流（binding 1）：步进为"每实例一次"，布局由 PipelineDesc::instance_layout 描述。
    // 与顶点流是两条独立的流——不要在同一个 buffer 里混放，偏移也从 buffer 起点算。
    virtual void bindInstanceBuffer(BufferHandle buffer, std::uint64_t offset = 0) = 0;
    virtual void bindIndexBuffer(BufferHandle buffer, bool wide_indices = false,
                                 std::uint64_t offset = 0) = 0;
    virtual void bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) = 0;
    virtual void bindTexture(TextureHandle texture, std::uint32_t binding) = 0;

    virtual void pushConstants(std::span<const std::byte> data) = 0;

    virtual void clearColorAndDepth(const float color[4], float depth = 1.0f) = 0;

    // ---- 离屏渲染 ----
    // 显式开关：beginRenderPass 之后所有绘制都写进 color（以及可选的 depth），
    // endRenderPass 之后回到窗口的后备缓冲。
    //
    // 约定（引擎不替作者猜）：
    //   * 贴图必须按 TextureUsage::RenderTarget / DepthTarget 创建，否则硬失败；
    //   * color 与 depth 的尺寸必须一致，否则硬失败；
    //   * color 的格式必须与管线里的 color_format 一致（各后端自行校验）；
    //   * color 可以是数组贴图，此时只渲染 layer 0；
    //   * 不做 MSAA、不做多颜色附件（真需要时再加，别提前抽象）。
    virtual void beginRenderPass(TextureHandle color, TextureHandle depth = {}) = 0;
    virtual void endRenderPass() = 0;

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
    // 取得句柄对应的录制对象。句柄本身只是所有权凭据，所有 begin/draw 都要通过它来做。
    // 语义约定：句柄无效时返回本帧主缓冲（误用退化为往主缓冲里录，而不是空指针）。
    [[nodiscard]] virtual ICommandBuffer& commandBuffer(CommandBufferHandle handle) = 0;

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

    // 生成完整 mip 链：从 level 0 逐级降采样到最末级。
    // 约定：贴图必须以 mip_levels > 1 创建；调用后所有层级都处于可采样状态。
    // 这是资产加载期的一次性工具，不是每帧操作。
    virtual void generateMipmaps(TextureHandle handle) = 0;

    // ---- 帧 ----
    virtual bool beginFrame() = 0;
    virtual void endFrame() = 0;
    [[nodiscard]] virtual ICommandBuffer& frameCommandBuffer() = 0;
    // 把一条命令缓冲**追加到本帧**，与 frameCommandBuffer() 在 endFrame() 时一起提交。
    // 语义约定：
    //   - 不保证立即执行，只保证"这一帧内、按调用顺序"执行；跨帧依赖不成立。
    //   - 命令缓冲一帧内有效：下一帧 begin() 后要重新录制才能再提交。
    //   - OpenGL 后端没有提交概念（命令即时执行），此调用为空操作。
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

// ---------------------------------------------------------------------------
// 投影矩阵：为什么它属于 RHI 而不是业务层
// ---------------------------------------------------------------------------
// OpenGL 的 NDC 深度是 [-1, 1]，Vulkan 是 [0, 1]。Y 轴我们已经在光栅化阶段
// （负高度视口）翻掉了，但深度这一条**没法在光栅化阶段修**——它直接参与裁剪，
// 超出 [0, 1] 的片元会被丢掉。
//
// 所以"业务只写一份投影矩阵"这件事必须有人代劳，而这个人只能知道后端的那个：
// 就是这里。它不依赖场景层、不依赖资源，只依赖裁剪约定，所以放在 rhi 里。
//
// 返回值是 **列主序**（column-major）的 16 个 float，可以直接当作 uniform 数据
// 上传，也可以直接喂给 glm（`glm::make_mat4(values.data())` 读到的就是同一份）。
inline std::array<float, 16> makePerspective(float fov_y_radians, float aspect, float near_plane,
                                             float far_plane, Backend backend) noexcept {
    std::array<float, 16> result{};
    const float focal = 1.0f / std::tan(fov_y_radians * 0.5f);

    result[0] = focal / aspect;
    result[5] = focal;
    result[11] = -1.0f;

    if (backend == Backend::Vulkan) {
        // z' = 0.5 * z + 0.5，等价于把 GL 的 [-1, 1] 压进 [0, 1]。
        result[10] = far_plane / (near_plane - far_plane);
        result[14] = far_plane * near_plane / (near_plane - far_plane);
    } else {
        result[10] = (far_plane + near_plane) / (near_plane - far_plane);
        result[14] = 2.0f * far_plane * near_plane / (near_plane - far_plane);
    }
    return result;
}

}  // namespace mc
