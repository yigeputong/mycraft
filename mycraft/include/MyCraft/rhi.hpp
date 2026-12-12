// MyCraft Engine
// Copyright (c) 2026 yigeputong <https://github.com/yigeputong/mycraft>
// SPDX-License-Identifier: MIT

/**
 * # CategoryRHI
 *
 * RHI 微内核：只有四样东西——设备能力、资源、管线、命令。
 *
 * ```
 * auto device = mc::createDevice(mc::Backend::Vulkan, {.window = &window});
 * if (!device) { ... }
 * auto& dev = **device;
 *
 * auto shader   = dev.createShader({...});   // 只描述着色器
 * auto pipeline = dev.createPipeline({...}); // 再组合成管线
 *
 * while (running) {
 *     mc::pollEvents();
 *     if (!dev.beginFrame()) continue;
 *     auto& cmd = dev.frameCommandBuffer();
 *     cmd.begin();
 *     cmd.bindPipeline(pipeline.handle());
 *     cmd.drawIndexed(36, 1, 0, 0, 0);
 *     cmd.end();
 *     dev.endFrame();                        // 提交 + present
 * }
 * ```
 *
 * ## 引擎对作者的承诺
 *
 * 下面七条是跨后端一致的约定，业务层按这一套写，不需要知道跑的是哪个后端。
 *
 * - **A. 裁剪空间按 D3D/Vulkan 约定**：X 向右、**Y 向下**、深度 `[0, 1]`（近平面 0、
 *   远平面 1）。投影矩阵只有一份，三个后端都用它；GL 后端用
 *   `glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE)` 把自己摆成同样的形态。
 * - **B. 视口与裁剪框的 (x, y) 都是矩形左上角**，y 向下，和窗口像素坐标一致。
 * - **C. 贴图一律是 2D 数组**：层数 1 也是数组，着色器统一用 `sampler2DArray`。
 * - **D. 贴图坐标 (0,0) 对应数据第一行第一列**，两个后端相同，不做额外翻转。
 * - **E. 渲染图像时"贴图第 0 行"永远是画面上边**（与 A 的 Y 向下配套），两个后端
 *   相同。所以离屏贴图做中间结果时，采样端不需要翻转 v。
 * - **F. 正面绕序按裁剪空间（Y 向下）里的顶点顺序判定**：`FrontFace::CounterClockwise`
 *   指顶点在 NDC 里逆时针，等同于 Vulkan / D3D12 的原生语义，两个后端都直接下发。
 *   注意这套坐标系里"NDC 逆时针"在屏幕上看是顺时针——别按屏幕观感去调这个字段。
 * - **G. 裁剪框是命令流状态**：不继承、不自动复原，每帧或每个 pass 收尾时要显式恢复。
 *
 * ## 业务层看不见但确实会发生的隐式行为
 *
 * 1. `createDevice(OpenGL)` 会创建 GL 上下文并 MakeCurrent；该设备的生产/销毁调用
 *    必须在同一线程，且必须晚于窗口存在、早于窗口销毁（上下文挂在窗口上）。
 * 2. `Ref` 析构会立刻调用 `destroy*`，也就是立刻 `glDelete*`；不要在别的线程丢 Ref。
 * 3. `beginFrame()` 会绑定默认 framebuffer、把视口重置为窗口物理尺寸、关闭 scissor，
 *    并清空帧命令缓冲里缓存的管线绑定。
 * 4. `bindPipeline()` 会完整应用管线状态（深度/混合/剔除/多边形偏移/颜色掩码），
 *    不继承上一次管线的任何状态。
 * 5. `destroy*` 之后句柄池的 generation 自增：旧句柄立即失效，不会误删别人的资源。
 * 6. push constant 在 GL 后端落成 UBO（`globalBinding(0, 2)`），在 Vulkan 后端是真正的
 *    push constant；着色器侧两套写法由构建期决定，业务层只负责给出字节。
 *
 * ## 线程安全
 *
 * IDevice 与 ICommandBuffer **都不是线程安全的**，而且不只是"偶尔不安全"：命令缓冲
 * 内部有绑定缓存与状态机，两个线程同时 bind 会立刻产生不一致的命令流。
 *
 * 现行规则（后端已按此实现，别越过它）：
 *
 * - 录制线程只有一个：`beginFrame` / 录制 / `endFrame` / `submit` 全在同一线程；
 * - 资源创建与销毁（`create*` / `destroy*`）也只能在录制线程上进行，因为 GL 的
 *   上下文是线程绑定的，`Ref` 析构会立刻 `glDelete*`；
 * - `readBuffer()` 是同步阻塞：它等 GPU 干完再拷回，**禁止每帧调用**；
 * - `waitIdle()` 同理，只用于关帧、截屏、自检这类边缘路径。
 *
 * 将来要支持异步资源流送，正确做法是加一个带队列的"资源线程"并把创建请求编组，
 * 而不是放开这层接口让调用方自己加锁。
 *
 * `MC_ENABLE_RHI` 未定义时本头会 `#error`——RHI 是可选模块，没开就别 include。
 */

#pragma once

#include <MyCraft/config.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

static_assert(mc::kEnableRhi, "MyCraft: RHI 未启用。请在 add_subdirectory(mycraft) 之前设置 set(MC_ENABLE_RHI_GL ON) 和/或 set(MC_ENABLE_RHI_VK ON)，并链接 mc。");

// glm 的深度范围必须是 [0,1]；这个宏由 mc-core 作为 PUBLIC 定义下发。
// 在 include glm 之前检查，否则查的是"已经被影响过一遍"的宏状态。
#if !defined(GLM_FORCE_DEPTH_ZERO_TO_ONE)
#error "MyCraft: 需要 GLM_FORCE_DEPTH_ZERO_TO_ONE。链 mc 会自动带上；自己找 glm 的话请同样定义它。"
#endif

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/glm.hpp>

#include "MyCraft/core.hpp"

namespace mc {

class Window;
class IDevice;
class ICommandBuffer;

/**
 * 图形后端。
 */
enum class Backend : std::uint8_t {
    Vulkan, /**< Vulkan 1.1+，SPIR-V。 */
    OpenGL, /**< OpenGL 4.5+，GLSL 文本。 */
};

/**
 * 资源句柄。
 *
 * `index` 为 0 表示空；`generation` 由设备自增，用来发现句柄过期——旧句柄不会
 * 命中新资源。
 */
/** 句柄的标签类型必须是空类型：它只用来在类型系统里区分资源种类。 */
template <typename Tag>
concept HandleTag = std::is_empty_v<Tag>;

/** 允许进 Ref 的句柄：有 valid()，且句柄字段是 32 位。 */
template <typename T>
concept ResourceHandle = requires(const T& handle) {
    { handle.valid() } -> std::convertible_to<bool>;
    { handle.index } -> std::convertible_to<std::uint32_t>;
};

template <HandleTag Tag>
struct Handle {
    std::uint32_t index = 0;      /**< 槽位号，0 为空。 */
    std::uint32_t generation = 0; /**< 该槽位的代数。 */

    /**
     * \returns 句柄是否非空。
     */
    [[nodiscard]] bool valid() const noexcept { return index != 0; }

    friend bool operator==(const Handle&, const Handle&) = default;
};

struct BufferTag {};
struct TextureTag {};
struct ShaderTag {};
struct PipelineTag {};
struct ComputePipelineTag {};
struct CommandBufferTag {};

using BufferHandle = Handle<BufferTag>;
using TextureHandle = Handle<TextureTag>;
using ShaderHandle = Handle<ShaderTag>;
using PipelineHandle = Handle<PipelineTag>;
using ComputePipelineHandle = Handle<ComputePipelineTag>;
using CommandBufferHandle = Handle<CommandBufferTag>;

/**
 * 资源的所有权包装（RAII，只能移动）。
 *
 * 析构会立刻销毁对应资源；它持设备的 `weak_ptr`，设备先销毁时什么也不做（资源已
 * 被整体回收）。要共享资源就自己包一层 `shared_ptr`，不要拷贝 Ref。
 */
template <ResourceHandle HandleT>
class Ref {
public:
    using DestroyFn = void (*)(IDevice&, HandleT);

    Ref() noexcept = default;

    /**
     * \param device 拥有该设备的弱引用。
     * \param handle 资源句柄。
     * \param destroy 销毁函数。
     */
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

    /** 立刻销毁资源并清空句柄。可以重复调用。 */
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

    /**
     * \returns 裸句柄，用来传给命令缓冲。
     */
    [[nodiscard]] HandleT handle() const noexcept { return m_handle; }

    /**
     * \returns 句柄是否非空。
     */
    [[nodiscard]] bool valid() const noexcept { return m_handle.valid(); }

    /**
     * \returns 句柄是否非空。
     */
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
using ComputePipelineRef = Ref<ComputePipelineHandle>;
using CommandBufferRef = Ref<CommandBufferHandle>;

/**
 * 顶点属性格式。
 *
 * 引擎只认识"第 n 个属性在偏移 o 处是 Vec3"，不认识 position/normal——字段含义
 * 完全由业务层决定。
 */
enum class VertexFormat : std::uint8_t {
    Float,  /**< 1 个 float。 */
    Vec2,   /**< 2 个 float。 */
    Vec3,   /**< 3 个 float。 */
    Vec4,   /**< 4 个 float。 */
    Mat1x1, /**< 1x1 矩阵。 */
    Mat2x2, /**< 2x2 矩阵。 */
    Mat3x3, /**< 3x3 矩阵。 */
    Mat4x4, /**< 4x4 矩阵，占 4 个 location。 */
};

/**
 * \param format 顶点格式。
 * \returns 单行的分量数。
 */
[[nodiscard]] constexpr std::uint32_t componentCount(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float:
        case VertexFormat::Mat1x1: return 1;
        case VertexFormat::Vec2:
        case VertexFormat::Mat2x2: return 2;
        case VertexFormat::Vec3:
        case VertexFormat::Mat3x3: return 3;
        case VertexFormat::Vec4:
        case VertexFormat::Mat4x4: return 4;
    }
    return 0;
}

/**
 * \param format 顶点格式。
 * \returns 占用几个 location。矩阵占连续 N 个 location（每行一个），行间紧密排布。
 */
[[nodiscard]] constexpr std::uint32_t locationCount(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float:
        case VertexFormat::Vec2:
        case VertexFormat::Vec3:
        case VertexFormat::Vec4:
        case VertexFormat::Mat1x1: return 1;
        case VertexFormat::Mat2x2: return 2;
        case VertexFormat::Mat3x3: return 3;
        case VertexFormat::Mat4x4: return 4;
    }
    return 0;
}

/**
 * \param format 顶点格式。
 * \returns 该格式占用的字节数。
 */
[[nodiscard]] constexpr std::uint32_t formatSizeBytes(VertexFormat format) noexcept {
    return componentCount(format) * locationCount(format) * sizeof(float);
}

/**
 * 一个顶点属性。
 */
struct VertexAttribute {
    std::uint32_t location = 0;                  /**< 着色器里的 location 号。 */
    VertexFormat format = VertexFormat::Vec3;    /**< 格式。 */
    std::uint32_t offset = 0;                    /**< 在步长内的字节偏移。 */
};

/**
 * 一条顶点流（顶点流或实例流）的布局。
 */
struct VertexLayout {
    std::vector<VertexAttribute> attributes; /**< 属性列表。 */
    std::uint32_t stride = 0;                /**< 一个元素占多少字节。 */

    friend bool operator==(const VertexLayout&, const VertexLayout&) = default;

    /**
     * 空 attributes + stride == 0 表示"不读顶点输入"（全屏三角形那种）。
     *
     * \returns 布局是否可用。
     */
    [[nodiscard]] bool valid() const noexcept;
};

/**
 * 检查顶点流与实例流的 location 是否重叠。
 *
 * 两条流共用同一套 location 编号，重叠意味着同一个 location 被声明了两次。各驱动
 * 对此行为不一致，所以 createPipeline 必须在建管线时拒绝，而不是画出奇怪的东西。
 *
 * \param vertex 顶点流布局。
 * \param instance 实例流布局。
 * \returns true 表示有冲突。
 */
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

/** 图元拓扑。 */
enum class PrimitiveTopology : std::uint8_t { TriangleList, TriangleStrip, LineList, PointList };

/** 背面剔除。 */
enum class CullMode : std::uint8_t { None, Front, Back };

/** 正面绕序。 */
enum class FrontFace : std::uint8_t { CounterClockwise, Clockwise };

/** 深度比较函数。 */
enum class CompareOp : std::uint8_t {
    Never,
    Less,
    Equal,
    LessOrEqual,
    Greater,
    NotEqual,
    GreaterOrEqual,
    Always,
};

/** 混合因子。 */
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

/** 混合运算。 */
enum class BlendOp : std::uint8_t { Add, Subtract, ReverseSubtract, Min, Max };

/**
 * 光栅化状态。
 */
struct RasterizerState {
    PrimitiveTopology topology = PrimitiveTopology::TriangleList; /**< 图元拓扑。 */
    CullMode cull_mode = CullMode::Back;                          /**< 剔除哪一面。 */
    FrontFace front_face = FrontFace::CounterClockwise;           /**< 哪一面算正面。 */
    bool wireframe = false;                                       /**< 线框模式，仅调试用。 */
    float depth_bias_constant = 0.0f;                             /**< 深度偏移常量。 */
    float depth_bias_slope = 0.0f;                                /**< 深度偏移斜率。 */
    float line_width = 1.0f;                                      /**< 线宽。 */
};

/**
 * 深度/模板状态。
 */
struct DepthStencilState {
    bool depth_test = true;                     /**< 是否做深度测试。 */
    bool depth_write = true;                    /**< 是否写深度。 */
    CompareOp depth_compare = CompareOp::LessOrEqual; /**< 深度比较函数。 */
    bool stencil_test = false;                  /**< 模板测试；目前后端未实现。 */
};

/**
 * 混合状态。
 */
struct BlendState {
    bool enabled = false;                                /**< 是否开启混合。 */
    BlendFactor src_color = BlendFactor::SrcAlpha;       /**< 颜色源因子。 */
    BlendFactor dst_color = BlendFactor::OneMinusSrcAlpha; /**< 颜色目标因子。 */
    BlendOp color_op = BlendOp::Add;                     /**< 颜色运算。 */
    BlendFactor src_alpha = BlendFactor::One;            /**< alpha 源因子。 */
    BlendFactor dst_alpha = BlendFactor::Zero;           /**< alpha 目标因子。 */
    BlendOp alpha_op = BlendOp::Add;                     /**< alpha 运算。 */
    std::uint8_t write_mask = 0x0F;                      /**< 颜色写掩码，RGBA 位。 */
};

/**
 * 固定管线状态全集。
 */
struct GraphicsPipelineState {
    RasterizerState rasterizer{};       /**< 光栅化。 */
    DepthStencilState depth_stencil{};  /**< 深度/模板。 */
    BlendState blend{};                 /**< 混合。 */
};

/**
 * 缓冲用途，可以按位或。
 */
enum class BufferUsage : std::uint8_t {
    None = 0,        /**< 未声明。 */
    Vertex = 1u << 0,   /**< 顶点流。 */
    Index = 1u << 1,    /**< 索引流。 */
    Uniform = 1u << 2,  /**< uniform 缓冲。 */
    Indirect = 1u << 3, /**< 间接绘制命令。 */
    Readback = 1u << 4, /**< CPU 要读回。 */
    /**
     * 着色器可读写的大缓冲（SSBO）。
     *
     * 和 Uniform 的区别是：可写、大小按设备上限（不是 64 KB）、可以装结构化数组。
     * GPU 生成网格、粒子模拟都走这条。
     */
    Storage = 1u << 5,
};

/**
 * \param a 左操作数。
 * \param b 右操作数。
 * \returns 两个用途的并集。
 */
[[nodiscard]] constexpr BufferUsage operator|(BufferUsage a, BufferUsage b) noexcept {
    return static_cast<BufferUsage>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

/**
 * \param set 用途集合。
 * \param flag 要查的位。
 * \returns 是否包含该位。
 */
[[nodiscard]] constexpr bool hasFlag(BufferUsage set, BufferUsage flag) noexcept {
    return (static_cast<std::uint8_t>(set) & static_cast<std::uint8_t>(flag)) != 0;
}

/**
 * 缓冲描述。
 */
struct BufferDesc {
    std::uint64_t size = 0;              /**< 字节数。 */
    BufferUsage usage = BufferUsage::Vertex; /**< 用途。 */
    bool dynamic = false;                /**< CPU 每帧写（UBO / 实例数据）。 */
    std::string debug_name;              /**< 调试名，显示在后端日志里。 */
};

/** 贴图格式。 */
enum class TextureFormat : std::uint8_t {
    RGBA8_UNorm,  /**< 8 位颜色图集、UI。 */
    RGBA16_SFloat,/**< 半浮点，HDR 中间结果。 */
    R8_UNorm,     /**< 单通道，数据图。 */
    D32_SFloat,   /**< 深度。 */
};

/**
 * 贴图用途，可以按位或。
 */
enum class TextureUsage : std::uint8_t {
    Sampled = 1u << 0,      /**< 可采样。 */
    RenderTarget = 1u << 1, /**< 可作为颜色目标。 */
    DepthTarget = 1u << 2,  /**< 可作为深度目标。 */
    TransferDst = 1u << 3,  /**< 可作为拷贝目标（上传/生成 mip）。 */
};

/**
 * \param a 左操作数。
 * \param b 右操作数。
 * \returns 两个用途的并集。
 */
[[nodiscard]] constexpr TextureUsage operator|(TextureUsage a, TextureUsage b) noexcept {
    return static_cast<TextureUsage>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

/**
 * \param set 用途集合。
 * \param flag 要查的位。
 * \returns 是否包含该位。
 */
[[nodiscard]] constexpr bool hasFlag(TextureUsage set, TextureUsage flag) noexcept {
    return (static_cast<std::uint8_t>(set) & static_cast<std::uint8_t>(flag)) != 0;
}

/** 贴图过滤方式。 */
enum class Filter : std::uint8_t { Nearest, Linear };

/** 贴图环绕方式。 */
enum class WrapMode : std::uint8_t { Repeat, ClampToEdge, MirrorRepeat };

/**
 * 采样器描述。
 */
struct SamplerDesc {
    Filter min_filter = Filter::Linear;   /**< 缩小过滤。 */
    Filter mag_filter = Filter::Linear;   /**< 放大过滤。 */
    Filter mipmap_filter = Filter::Linear;/**< mip 间过滤。 */
    WrapMode wrap_u = WrapMode::Repeat;   /**< U 方向环绕。 */
    WrapMode wrap_v = WrapMode::Repeat;   /**< V 方向环绕。 */
    float anisotropy = 1.0f;              /**< 各向异性倍数，1 表示关闭。 */
};

/**
 * 贴图描述。贴图恒为 2D 数组。
 */
struct TextureDesc {
    std::uint32_t width = 1;                       /**< 宽（像素）。 */
    std::uint32_t height = 1;                      /**< 高（像素）。 */
    std::uint32_t array_layers = 1;                /**< 层数，1 也是数组。 */
    std::uint32_t mip_levels = 1;                  /**< mip 级数。 */
    TextureFormat format = TextureFormat::RGBA8_UNorm; /**< 格式。 */
    TextureUsage usage = TextureUsage::Sampled;    /**< 用途。 */
    SamplerDesc sampler{};                         /**< 采样器参数。 */
    std::string debug_name;                        /**< 调试名。 */
};

/** 着色器阶段。 */
enum class ShaderStage : std::uint8_t { Vertex, Fragment, Compute };

/** 着色器语言。 */
enum class ShaderLanguage : std::uint8_t {
    SpirV, /**< Vulkan 用的二进制。 */
    Glsl,  /**< OpenGL 用的文本。 */
    Hlsl,  /**< 预留。 */
    Msl,   /**< 预留。 */
};

/**
 * 着色器描述。
 */
struct ShaderDesc {
    ShaderStage stage = ShaderStage::Vertex;   /**< 阶段。 */
    ShaderLanguage language = ShaderLanguage::SpirV; /**< 语言。 */
    std::string entry_point = "main";          /**< 入口名。 */
    std::span<const std::byte> bytecode;       /**< 字节码或源码。 */
    std::string debug_name;                    /**< 调试名。 */
};

/**
 * 图形管线描述。
 */
struct PipelineDesc {
    ShaderHandle vertex_shader{};   /**< 顶点着色器。 */
    ShaderHandle fragment_shader{}; /**< 片元着色器。 */

    /**
     * 顶点流（binding 0）：每个顶点一份。
     */
    VertexLayout vertex_layout{};

    /**
     * 实例流（binding 1）：每个实例一份，由 bindInstanceBuffer 绑定。
     *
     * 空表示这条管线不读实例数据；两个流的 location 不许重叠（重叠会在 createPipeline
     * 时被拒绝）。
     */
    VertexLayout instance_layout{};

    GraphicsPipelineState state{};  /**< 固定状态。 */
    TextureFormat color_format = TextureFormat::RGBA8_UNorm; /**< 颜色目标格式。 */
    TextureFormat depth_format = TextureFormat::D32_SFloat;  /**< 深度目标格式。 */
    std::uint32_t push_constant_size = 0; /**< push constant 字节数。 */
    std::string debug_name;         /**< 调试名。 */
};

/**
 * 计算管线描述。
 *
 * 只有一段着色器，没有顶点/固定状态。它用独立的句柄类型，是为了让"把计算管线传给
 * bindPipeline"在编译期就失败——这种错误在 Vulkan 上会直接崩，不值得靠运行期检查。
 */
struct ComputePipelineDesc {
    ShaderHandle shader{};                /**< 计算着色器。 */
    std::uint32_t push_constant_size = 0; /**< push constant 字节数。 */
    std::string debug_name;               /**< 调试名。 */
};

/**
 * 一条间接绘制命令。
 *
 * 布局必须与 `glMultiDrawElementsIndirect` / `VkDrawIndexedIndirectCommand` 一致，
 * 否则后端会按错的字段读。
 */
struct DrawIndirectCommand {
    std::uint32_t index_count = 0;    /**< 索引数。 */
    std::uint32_t instance_count = 1; /**< 实例数。 */
    std::uint32_t first_index = 0;    /**< 起始索引。 */
    std::int32_t vertex_offset = 0;   /**< 顶点基址。 */
    std::uint32_t first_instance = 0; /**< 起始实例。 */
};

/**
 * 全局资源槽位编号：`set * 16 + binding`，两个后端共用同一套。
 *
 * 三个 set 的分工（着色器里写对应 qualifier 即可）：
 *
 * - set 0 = uniform 缓冲，binding 0..7 → `bindUniformBuffer(buffer, 0..7)`
 * - set 1 = 采样贴图，  binding 0..15 → `bindTexture(texture, 0..15)`
 * - set 2 = 存储缓冲，  binding 0..7 → `bindStorageBuffer(buffer, 0..7)`
 *
 * 着色器写法差异（构建期用 `USE_OPENGL` 切，和采样贴图是同一套做法）：
 *
 * ```
 * Vulkan : layout(std430, set = 2, binding = 0) buffer Data { uint values[]; };
 * OpenGL : layout(std430, binding = 32)        buffer Data { uint values[]; };
 * ```
 *
 * 也就是 GL 侧把 `set * 16 + binding` 直接当成 binding 号用。
 *
 * \param set set 编号，0..2。
 * \param binding set 内的绑定点编号。
 * \returns 两个后端共用的全局编号。
 */
[[nodiscard]] constexpr std::uint32_t globalBinding(std::uint32_t set,
                                                    std::uint32_t binding) noexcept {
    return set * 16 + binding;
}

/**
 * 存储缓冲/贴图在 compute 与图形阶段之间切换时的可见性屏障。
 *
 * 为什么必须有：写 SSBO 的 dispatch 与读它的 draw 之间没有任何隐含顺序，少了这道
 * 屏障，两个后端都会"有时候对、有时候是上一帧的旧数据"。
 */
enum class MemoryBarrierKind : std::uint8_t {
    ComputeToGraphics, /**< dispatch 写完 → 后续顶点读取/间接绘制/传输读取都可见。 */
    GraphicsToCompute, /**< 图形或传输写完 → 后续 dispatch 可见。 */
};

/**
 * 命令缓冲。
 */
class ICommandBuffer {
public:
    virtual ~ICommandBuffer() = default;

    /** 开始录制。 */
    virtual void begin() = 0;

    /** 结束录制。此后才能提交。 */
    virtual void end() = 0;

    /**
     * \param pipeline 图形管线；无效句柄忽略。
     */
    virtual void bindPipeline(PipelineHandle pipeline) = 0;

    /**
     * \param buffer 顶点流。
     * \param offset 起始字节偏移。
     */
    virtual void bindVertexBuffer(BufferHandle buffer, std::uint64_t offset = 0) = 0;

    /**
     * 绑定实例流（binding 1）：步进为"每实例一次"，布局由 `PipelineDesc::instance_layout`
     * 描述。
     *
     * 与顶点流是两条独立的流——不要在同一个 buffer 里混放，偏移也从 buffer 起点算。
     *
     * \param buffer 实例流。
     * \param offset 起始字节偏移。
     */
    virtual void bindInstanceBuffer(BufferHandle buffer, std::uint64_t offset = 0) = 0;

    /**
     * \param buffer 索引流。
     * \param wide_indices true = 32 位索引，false = 16 位。
     * \param offset 起始字节偏移。
     */
    virtual void bindIndexBuffer(BufferHandle buffer, bool wide_indices = false,
                                 std::uint64_t offset = 0) = 0;

    /**
     * \param buffer uniform 缓冲。
     * \param binding set 0 内的编号（0..7）。
     */
    virtual void bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) = 0;

    /**
     * \param texture 贴图。
     * \param binding set 1 内的编号（0..15）。
     */
    virtual void bindTexture(TextureHandle texture, std::uint32_t binding) = 0;

    /**
     * 绑定存储缓冲（SSBO）。
     *
     * buffer 必须以 `BufferUsage::Storage` 创建，否则报错并忽略。
     *
     * \param buffer 存储缓冲。
     * \param binding set 2 内的编号（0..7），后端内部换算成 `globalBinding(2, binding)`。
     * \param offset 起始字节偏移。
     */
    virtual void bindStorageBuffer(BufferHandle buffer, std::uint32_t binding,
                                   std::uint64_t offset = 0) = 0;

    /**
     * \param pipeline 计算管线；与图形管线的句柄类型不同，传错编译期失败。
     */
    virtual void bindComputePipeline(ComputePipelineHandle pipeline) = 0;

    /**
     * 派发计算。
     *
     * 参数是线程组数，不是调用数：实际调用 = x * y * z * 本地尺寸。
     *
     * \param group_count_x X 方向组数。
     * \param group_count_y Y 方向组数。
     * \param group_count_z Z 方向组数。
     */
    virtual void dispatch(std::uint32_t group_count_x, std::uint32_t group_count_y = 1,
                          std::uint32_t group_count_z = 1) = 0;

    /**
     * \param kind 屏障方向。
     */
    virtual void memoryBarrier(MemoryBarrierKind kind) = 0;

    /**
     * \param data 要推的字节；长度不得超过管线声明的 push_constant_size。
     */
    virtual void pushConstants(std::span<const std::byte> data) = 0;

    /**
     * \param color RGBA 清屏色。
     * \param depth 清屏深度。
     */
    virtual void clearColorAndDepth(const float color[4], float depth = 1.0f) = 0;

    /**
     * 开始离屏渲染。之后所有绘制写进 color（以及可选的 depth），`endRenderPass()`
     * 之后回到窗口后备缓冲。
     *
     * 约定（引擎不替作者猜）：
     *
     * - 贴图必须按 `TextureUsage::RenderTarget` / `DepthTarget` 创建，否则硬失败；
     * - color 与 depth 的尺寸必须一致，否则硬失败；
     * - color 的格式必须与管线里的 `color_format` 一致（各后端自行校验）；
     * - color 可以是数组贴图，此时只渲染 layer 0；
     * - 不做 MSAA、不做多颜色附件（真需要时再加，别提前抽象）。
     *
     * \param color 颜色目标。
     * \param depth 深度目标；空句柄表示不要深度。
     */
    virtual void beginRenderPass(TextureHandle color, TextureHandle depth = {}) = 0;

    /** 结束离屏渲染，回到窗口后备缓冲。 */
    virtual void endRenderPass() = 0;

    /**
     * \param x 左上角 X（物理像素）。
     * \param y 矩形左上角的 Y（物理像素，从顶边算，见承诺 B）。
     * \param width 宽。
     * \param height 高。
     * \param min_depth 最小深度。
     * \param max_depth 最大深度。
     */
    virtual void setViewport(float x, float y, float width, float height,
                             float min_depth = 0.0f, float max_depth = 1.0f) = 0;

    /**
     * 设置裁剪框。它是命令流状态：不继承、不自动复原（见承诺 G）。
     *
     * \param x 左上角 X。
     * \param y 矩形左上角的 Y（从顶边算）。
     * \param width 宽。
     * \param height 高。
     */
    virtual void setScissor(std::int32_t x, std::int32_t y, std::uint32_t width,
                            std::uint32_t height) = 0;

    /**
     * 不带索引的绘制。
     *
     * \param vertex_count 顶点数。
     * \param instance_count 实例数。
     * \param first_vertex 起始顶点。
     * \param first_instance 起始实例。
     */
    virtual void draw(std::uint32_t vertex_count, std::uint32_t instance_count = 1,
                      std::uint32_t first_vertex = 0,
                      std::uint32_t first_instance = 0) = 0;

    /**
     * 带索引的绘制。
     *
     * \param index_count 索引数。
     * \param instance_count 实例数。
     * \param first_index 起始索引（索引单位，不是字节）。
     * \param vertex_offset 顶点基址。
     * \param first_instance 起始实例。
     */
    virtual void drawIndexed(std::uint32_t index_count, std::uint32_t instance_count = 1,
                             std::uint32_t first_index = 0,
                             std::int32_t vertex_offset = 0,
                             std::uint32_t first_instance = 0) = 0;

    /**
     * 间接绘制：计数从缓冲里读。
     *
     * \param buffer 命令缓冲，按 `BufferUsage::Indirect` 创建。
     * \param offset 起始字节偏移。
     * \param draw_count 命令条数。
     * \param stride 相邻命令的步长。
     */
    virtual void drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset,
                                     std::uint32_t draw_count,
                                     std::uint32_t stride = sizeof(DrawIndirectCommand)) = 0;
};

/**
 * 设备信息，用于启动日志与问题排查。
 */
struct DeviceInfo {
    Backend backend = Backend::Vulkan; /**< 实际使用的后端。 */
    std::string name;                  /**< 例如 "NVIDIA GeForce RTX 5060 Laptop GPU"。 */
    std::string driver;                /**< 驱动版本。 */
    std::uint32_t api_major = 0;       /**< API 主版本。 */
    std::uint32_t api_minor = 0;       /**< API 次版本。 */
    std::string shading_language;      /**< 例如 "SPIR-V" / "GLSL 4.60"。 */
};

/**
 * 创建设备的参数。
 */
struct DeviceDesc {
    Window* window = nullptr;             /**< 窗口；Vulkan 需要它建 surface。 */
    bool validation = false;              /**< 是否开 Vulkan 校验层。 */
    bool vsync = true;                    /**< 是否垂直同步。 */
    std::uint32_t frames_in_flight = 2;   /**< 同时在飞的帧数。 */
};

/**
 * 渲染设备。
 */
class IDevice {
public:
    virtual ~IDevice() = default;

    /**
     * \returns 实际后端。
     */
    [[nodiscard]] virtual Backend backend() const noexcept = 0;

    /**
     * \returns 设备信息。
     */
    [[nodiscard]] virtual const DeviceInfo& info() const noexcept = 0;

    /**
     * \returns 该后端优先的着色器语言（Vulkan → SpirV，OpenGL → Glsl）。
     */
    [[nodiscard]] virtual ShaderLanguage preferredShaderLanguage() const noexcept = 0;

    /**
     * \param language 着色器语言。
     * \returns 该后端是否支持这种语言。
     */
    [[nodiscard]] virtual bool supports(ShaderLanguage language) const noexcept = 0;

    /**
     * \param desc 缓冲描述。
     * \returns 缓冲所有权；失败时返回无效 Ref 并报错。
     */
    [[nodiscard]] virtual BufferRef createBuffer(const BufferDesc& desc) = 0;

    /**
     * \param desc 贴图描述。
     * \returns 贴图所有权；失败时返回无效 Ref 并报错。
     */
    [[nodiscard]] virtual TextureRef createTexture(const TextureDesc& desc) = 0;

    /**
     * \param desc 着色器描述。
     * \returns 着色器所有权；编译失败时返回无效 Ref 并报错。
     */
    [[nodiscard]] virtual ShaderRef createShader(const ShaderDesc& desc) = 0;

    /**
     * \param desc 管线描述。
     * \returns 管线所有权；状态非法时返回无效 Ref 并报错。
     */
    [[nodiscard]] virtual PipelineRef createPipeline(const PipelineDesc& desc) = 0;

    /**
     * \param desc 计算管线描述。
     * \returns 计算管线所有权。
     */
    [[nodiscard]] virtual ComputePipelineRef createComputePipeline(
        const ComputePipelineDesc& desc) = 0;

    /**
     * \returns 一条可录制的命令缓冲。
     */
    [[nodiscard]] virtual CommandBufferRef createCommandBuffer() = 0;

    /**
     * 取得句柄对应的录制对象。句柄本身只是所有权凭据，所有 begin/draw 都要通过它来做。
     *
     * 语义约定：句柄无效时返回本帧主缓冲（误用退化为往主缓冲里录，而不是空指针）。
     *
     * \param handle 命令缓冲句柄。
     * \returns 命令缓冲引用。
     */
    [[nodiscard]] virtual ICommandBuffer& commandBuffer(CommandBufferHandle handle) = 0;

    /**
     * \param handle 要销毁的缓冲。
     */
    virtual void destroyBuffer(BufferHandle handle) = 0;

    /**
     * \param handle 要销毁的贴图。
     */
    virtual void destroyTexture(TextureHandle handle) = 0;

    /**
     * \param handle 要销毁的着色器。
     */
    virtual void destroyShader(ShaderHandle handle) = 0;

    /**
     * \param handle 要销毁的管线。
     */
    virtual void destroyPipeline(PipelineHandle handle) = 0;

    /**
     * \param handle 要销毁的计算管线。
     */
    virtual void destroyComputePipeline(ComputePipelineHandle handle) = 0;

    /**
     * \param handle 要销毁的命令缓冲。
     */
    virtual void destroyCommandBuffer(CommandBufferHandle handle) = 0;

    /**
     * \param handle 目标缓冲。
     * \param offset 起始字节偏移。
     * \param data 要写的字节。
     */
    virtual void updateBuffer(BufferHandle handle, std::uint64_t offset,
                              std::span<const std::byte> data) = 0;

    /**
     * \param handle 目标贴图。
     * \param layer 数组层。
     * \param mip_level mip 级。
     * \param data 要写的字节。
     */
    virtual void updateTexture(TextureHandle handle, std::uint32_t layer,
                               std::uint32_t mip_level,
                               std::span<const std::byte> data) = 0;

    /**
     * 只更新一张贴图的某个矩形区域（mip 0）。
     *
     * 为什么需要它：ImGui 的动态字体图集只往"从未用过的区域"写新字形，
     * 每帧整张重传的话，1024×1024 的图集就是每帧 4 MB 的巴士搬运。
     * 官方后端（imgui_impl_opengl3 / imgui_impl_vulkan）都走子矩形上传。
     *
     * \param handle 目标贴图（必须是已创建的句柄）。
     * \param layer 数组层。
     * \param x 区域左上角 x，像素单位。
     * \param y 区域左上角 y，像素单位；与贴图数据一样从**上边**算起。
     * \param width 区域宽。
     * \param height 区域高。
     * \param pixels 区域第一行起始处的像素数据，长度至少 height * row_pitch。
     * \param row_pitch 源数据每行字节数（可以大于 width * 每像素字节数）。
     *
     * \threadsafety 只能在一个录制线程上调用。
     */
    virtual void updateTextureRegion(TextureHandle handle, std::uint32_t layer,
                                     std::uint32_t x, std::uint32_t y,
                                     std::uint32_t width, std::uint32_t height,
                                     std::span<const std::byte> pixels,
                                     std::uint32_t row_pitch) = 0;

    /**
     * 同步读回：先等 GPU 干完手头的活，再把缓冲内容拷到 out。
     *
     * 这是一次会阻塞的操作（Vulkan 侧要建 staging 并等待栅栏），只给调试、自检、
     * GPU 生成结果的抽样验证用——不要每帧调。buffer 需要以 `BufferUsage::Readback`
     * 或 `Storage` 创建；out.size() 不能超过 buffer 剩余长度。
     *
     * \param handle 源缓冲。
     * \param offset 起始字节偏移。
     * \param out 写入目标。
     */
    virtual void readBuffer(BufferHandle handle, std::uint64_t offset,
                            std::span<std::byte> out) = 0;

    /**
     * 生成完整 mip 链：从 level 0 逐级降采样到最末级。
     *
     * 约定：贴图必须以 `mip_levels > 1` 创建；调用后所有层级都处于可采样状态。这是
     * 资产加载期的一次性工具，不是每帧操作。
     *
     * \param handle 目标贴图。
     */
    virtual void generateMipmaps(TextureHandle handle) = 0;

    /**
     * \returns false 表示这一帧跳过（例如窗口最小化、交换链重建）。
     */
    virtual bool beginFrame() = 0;

    /** 提交并 present。 */
    virtual void endFrame() = 0;

    /**
     * \returns 本帧主命令缓冲。
     */
    [[nodiscard]] virtual ICommandBuffer& frameCommandBuffer() = 0;

    /**
     * 把一条命令缓冲追加到本帧，与 `frameCommandBuffer()` 在 `endFrame()` 时一起提交。
     *
     * 语义约定：
     *
     * - 不保证立即执行，只保证"这一帧内、按调用顺序"执行；跨帧依赖不成立；
     * - 命令缓冲一帧内有效：下一帧 begin() 后要重新录制才能再提交；
     * - OpenGL 后端没有提交概念（命令即时执行），此调用为空操作。
     *
     * \param commands 命令缓冲。
     */
    virtual void submit(ICommandBuffer& commands) = 0;

    /** 等 GPU 空闲。只用于退出与读回，不要放帧循环里。 */
    virtual void waitIdle() = 0;

    /**
     * \returns 当前帧宽（物理像素）。
     */
    [[nodiscard]] virtual std::uint32_t frameWidth() const noexcept = 0;

    /**
     * \returns 当前帧高（物理像素）。
     */
    [[nodiscard]] virtual std::uint32_t frameHeight() const noexcept = 0;

    /**
     * 把当前后台缓冲拷回 CPU。用途只有一个：**调试**（截图、逐像素比对）。
     *
     * 必须在 endFrame() 之前调用。返回的行序是 OpenGL 的原生顺序（**从下往上**），
     * 写图片前通常要把行倒过来；两个后端都返回同一套行序，调用方不用分情况。
     *
     * Vulkan 后端为了同步读回，会在这里把本帧提前提交。调用之后不应再往本帧录制
     * 新命令——直接接着调 endFrame() 即可（它会只用这一帧的提交做 present）。
     *
     * \param out 输出缓冲，会被 resize 成 width * height * 4（RGBA8）。
     * \param width 输出宽度（物理像素）。
     * \param height 输出高度（物理像素）。
     * \returns 是否成功；失败时打 warn。
     *
     * \threadsafety 录制线程。
     * \since This function is available since MyCraft 0.5.0.
     */
    virtual bool captureFrame(std::vector<std::byte>& out, std::uint32_t& width,
                              std::uint32_t& height) = 0;

    /**
     * 运行时切换垂直同步。
     *
     * OpenGL 改交换间隔；Vulkan 需要重建交换链（present mode 在创建时定死），
     * 所以调用方要在两帧之间切、且接受一次 `vkDeviceWaitIdle` 级别的停顿。
     * 失败时设备保持原状态，调用方应把 UI 回滚到旧值。
     *
     * \param vsync 是否开启垂直同步。
     * \returns 是否成功；默认实现直接拒绝（后端不支持热切换）。
     *
     * \threadsafety 录制线程。
     * \since This function is available since MyCraft 0.5.0.
     */
    virtual bool setVsync(bool /*vsync*/) { return false; }
    /**
     * 就绪判断：不需要窗口也能探测，给启动时选后端用。
     *
     * \param backend 要探测的后端。
     * \returns 该后端在当前机器上是否可用（未编入的后端恒为 false）。
     */
    [[nodiscard]] static bool isAvailable(Backend backend) noexcept;
};

/**
 * 创建设备。
 *
 * \param backend 后端。
 * \param desc 参数。
 * \returns 设备所有权；失败时返回 `Error`（例如"该后端未编入""窗口不支持 Vulkan"）。
 */
[[nodiscard]] Expected<std::shared_ptr<IDevice>> createDevice(Backend backend,
                                                             const DeviceDesc& desc);

/**
 * 构造透视投影矩阵。
 *
 * 深度范围固定是 `[0, 1]`，裁剪空间 Y 固定向下——三个后端都按这个约定工作
 * （GL 侧用 `glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE)` 摆成同样的形态），
 * 所以投影矩阵只有一份，业务不需要知道跑在哪个后端上。
 *
 * 这个约定由 `GLM_FORCE_DEPTH_ZERO_TO_ONE` 落地：引擎对 glm 的这个宏是 PUBLIC
 * 定义，凡是链了 `mc` 的 TU 都一致。**不要**在别处重新定义它，也不要手写
 * `glm::perspective` 之外的投影——两种深度范围混用，表现是"远处的东西突然消失"。
 *
 * 矩阵数学本身用 glm（列主序，内存即上传格式），引擎不再自带一套实现。
 *
 * \param fov_y_radians 垂直视角（弧度）。
 * \param aspect 宽高比。
 * \param near_plane 近裁剪面，必须 > 0。
 * \param far_plane 远裁剪面，必须 > near_plane。
 * \returns 列主序的投影矩阵，可直接上传为 uniform / push constant。
 */
[[nodiscard]] inline glm::mat4 makePerspective(float fov_y_radians, float aspect, float near_plane,
                                               float far_plane) noexcept {
    glm::mat4 matrix = glm::perspective(fov_y_radians, aspect, near_plane, far_plane);
    // 引擎的裁剪空间约定是 **Y 向下**（与 D3D/Vulkan 的 framebuffer 空间一致），
    // 而 glm::perspective 按 GL 的惯例产出 Y 向上。这里翻第二行——否则整个世界
    // 在屏幕上上下颠倒，而且因为俯视/对称构图不容易一眼看出来。
    matrix[1][1] = -matrix[1][1];
    return matrix;
}

}  // namespace mc
