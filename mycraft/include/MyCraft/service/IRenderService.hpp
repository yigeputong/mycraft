/**
 * @file IRenderService.h
 * @brief 渲染硬件抽象层（RHI）：把 Vulkan / OpenGL / 未来的 D3D12、Metal 抹平成同一套调用。
 *
 * @details
 * 本文件只描述"后端之间确有差异、且上层必须知道"的东西：资源怎么建、状态怎么设、
 * 一次绘制怎么发、着色器用什么语言喂进来。它 **不知道任何一游戏概念**：
 *
 * - 不知道"方块"、"区块"、"地形"；
 * - 不知道顶点里除了 float 之外还有没有别的语义；
 * - 不知道什么物体该透明、什么该双面。
 *
 * 顶点输入由业务层用 @ref rhi::VertexLayoutDesc 描述，RHI 只按图施工。所以引擎里
 * 不应该出现 `offsetof(SomeVertex, ...)`，也不应该出现任何具体顶点类型的字段名。
 *
 * 着色器语言是这一层的一等概念：同一份 Slang 源可以产出 SPIR-V、GLSL、HLSL、MSL，
 * 后端通过 @ref IRenderService::PreferredShaderLanguage 声明自己要哪一种，资源层据此
 * 挑变体文件。以后加 D3D12 或 Metal，不需要动上层任何一行。
 *
 * @warning 所有 Create* 与 Bind* 都必须在渲染线程（拥有后端上下文的那个线程）调用。
 *          资源对象（Texture / Shader / Buffer / Framebuffer）本身是引用计数的，
 *          但**它们的销毁**会解引用后端句柄，所以最后一个 shared_ptr 也必须在渲染线程释放。
 *
 * @see IRenderService
 * @see rhi::VertexLayoutDesc
 * @see rhi::ShaderModule
 */

#pragma once

#include <SDL3/SDL.h>
#include <cstdint>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "MyCraft/tool/Configs.hpp"

namespace Eng::tool {
class Window;
}

namespace Eng::service {

// ############################################################################
// ############################################################################
// ##                                                                        ##
// ##                         R H I   通 用 类 型                             ##
// ##                                                                        ##
// ############################################################################
// ############################################################################

/**
 * @defgroup rhi_types RHI 通用类型
 * @brief 与具体后端无关的枚举、描述结构与纯函数。
 *
 * 这一组的唯一标准是：**Vulkan 与 OpenGL 都能一对一映射**。任何只能在一个后端上
 * 表达的概念（比如 GL 的 VAO、Vulkan 的 descriptor set layout）都不属于这里。
 * @{
 */
namespace rhi {

/**
 * @brief 纹理像素格式。
 *
 * 目前只暴露引擎实际用到的四种。新增格式时，两个后端都必须给出映射，
 * 否则会在运行期走到 `default:` 分支并回退到 RGBA8。
 */
enum class TextureFormat : uint8_t {
    RGBA8_UNORM,   /**< 8 位四通道，最常用；UI、方块图集、颜色附件。 */
    RGBA16_SFLOAT, /**< 半精度浮点四通道；HDR 与后续 RT 管线的中间缓冲。 */
    R8_UNORM,      /**< 单通道 8 位；阴影/遮罩类附件。 */
    D32_SFLOAT     /**< 32 位深度；深度附件专用，不可同时作颜色附件。 */
};

/**
 * @brief 帧缓冲清屏位掩码。
 *
 * 可以与运算符合并，见 @ref operator| 。
 */
enum class ClearFlag : std::uint8_t {
    None = 0,                     /**< 不清任何附件。 */
    Color = 1 << 0,               /**< 清颜色附件。 */
    Depth = 1 << 1,               /**< 清深度附件。 */
    Stencil = 1 << 2,             /**< 清模板附件。 */
    All = Color | Depth | Stencil /**< 三者全清（开发期默认值）。 */
};

/**
 * @brief 合并两个清屏位。
 * @param a 左操作数。
 * @param b 右操作数。
 * @return 位或结果。
 */
inline ClearFlag operator|(ClearFlag a, ClearFlag b) {
    return static_cast<ClearFlag>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

// ---------------------------------------------------------------------------
// 顶点输入格式
// ---------------------------------------------------------------------------

/**
 * @brief 单个顶点属性的数据格式。
 *
 * 这是 RHI 与业务层之间的"契约字母表"：业务层用这些字母拼出"我的顶点长什么样"，
 * RHI 用它们算出 location 数量、字节大小、以及后端 API 需要的枚举值。
 *
 * 标量类型只有 `float`。需要整型属性时再扩，不要提前加。
 *
 * @note 矩阵类型占用**连续的多个 location**（与 GLSL / SPIR-V 的矩阵布局一致）：
 *       `Mat4x4` 占 4 个 location，每个 location 是一个 `vec4`（一行）。
 * @note 矩阵在顶点缓冲里是**紧密排布**的：行与行之间没有 16 字节填充。
 *       这与 std140 不同，业务层用 `offsetof` 算偏移时必须按 `row * components * 4` 累加。
 *
 * @see ComponentCount
 * @see LocationCount
 * @see FormatSizeBytes
 */
enum class VertexFormat : std::uint8_t {
    Float, /**< 1 × float，占 1 个 location。 */
    Vec2,  /**< 2 × float，占 1 个 location。 */
    Vec3,  /**< 3 × float，占 1 个 location。 */
    Vec4,  /**< 4 × float，占 1 个 location。 */

    Mat1x1, /**< 1 × float，占 1 个 location（单元素矩阵，给"未来可能变成矩阵"的参数留位）。 */
    Mat2x2, /**< 2 × vec2，占 2 个连续 location。 */
    Mat3x3, /**< 3 × vec3，占 3 个连续 location。 */
    Mat4x4, /**< 4 × vec4，占 4 个连续 location。 */
};

/**
 * @brief 该格式的"一行"有多少个 float。
 * @param format 顶点格式。
 * @return 分量数；未知格式返回 0。
 */
[[nodiscard]] constexpr uint32_t ComponentCount(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Float:
            return 1;
        case VertexFormat::Vec2:
            return 2;
        case VertexFormat::Vec3:
            return 3;
        case VertexFormat::Vec4:
            return 4;
        case VertexFormat::Mat1x1:
            return 1;
        case VertexFormat::Mat2x2:
            return 2;
        case VertexFormat::Mat3x3:
            return 3;
        case VertexFormat::Mat4x4:
            return 4;
    }
    return 0;
}

/**
 * @brief 该格式占用多少个连续的 attribute location。
 * @param format 顶点格式。
 * @return location 数量；标量/向量为 1，`MatNxN` 为 N。
 */
[[nodiscard]] constexpr uint32_t LocationCount(VertexFormat format) noexcept {
    switch (format) {
        case VertexFormat::Mat2x2:
            return 2;
        case VertexFormat::Mat3x3:
            return 3;
        case VertexFormat::Mat4x4:
            return 4;
        default:
            return 1;
    }
}

/**
 * @brief 该格式在顶点缓冲里占多少字节（按紧密排布计算，不含任何对齐填充）。
 * @param format 顶点格式。
 * @return 字节数。
 */
[[nodiscard]] constexpr uint32_t FormatSizeBytes(VertexFormat format) noexcept {
    return ComponentCount(format) * LocationCount(format) * static_cast<uint32_t>(sizeof(float));
}

/**
 * @brief 一个顶点属性在缓冲里的位置。
 *
 * 业务层的典型写法：
 * @code
 * constexpr std::array<rhi::VertexAttribute, 3> kAttrs{{
 *     { 0, rhi::VertexFormat::Vec3, static_cast<uint32_t>(offsetof(TerrainVertex, position)) },
 *     { 1, rhi::VertexFormat::Vec3, static_cast<uint32_t>(offsetof(TerrainVertex, normal)) },
 *     { 2, rhi::VertexFormat::Vec2, static_cast<uint32_t>(offsetof(TerrainVertex, uv)) },
 * }};
 * @endcode
 */
struct VertexAttribute {
    uint32_t location = 0;                    /**< 起始 location；矩阵会向后占用 N 个。 */
    VertexFormat format = VertexFormat::Vec3; /**< 属性格式。 */
    uint32_t offset = 0;                      /**< 相对顶点起始的字节偏移，业务用 offsetof 得到。 */
};

/**
 * @brief 一份"顶点长什么样"的完整描述。
 *
 * 这是 RHI 与业务层之间唯一的顶点契约。同一份描述同时喂给两个后端：
 * OpenGL 用它配置 VAO，Vulkan 用它生成 `VkVertexInputAttributeDescription`。
 *
 * @note `attributes` 为空且 `stride == 0` 是合法状态，表示"这条管线不读顶点输入"
 *       （全屏三角形、纯计算类绘制）。其余情况下 `stride` 必须非 0。
 * @note 描述对象在 @ref IRenderService::CreateShader 返回后即可销毁——后端会拷贝所需信息。
 *
 * @see VertexAttribute
 * @see IRenderService::CreateShader
 */
struct VertexLayoutDesc {
    std::vector<VertexAttribute> attributes; /**< 属性列表，顺序无关，按 location 匹配。 */
    uint32_t stride = 0;                     /**< 一个顶点多少字节（通常 `sizeof(BusinessVertex)`）。 */

    /** @brief 逐字段相等比较（用于缓存键与断言）。 */
    bool operator==(const VertexLayoutDesc&) const = default;

    /**
     * @brief 检查这份描述能否安全地交给后端。
     *
     * 检查项：stride 上限（1 MiB，用来挡住写错的 `offsetof`）、location 不越界、
     * location 不重叠、`offset + 格式大小` 不越过 stride。矩阵占用的连续 location
     * 会逐个参与重叠检查。
     *
     * @return true 表示描述自洽；false 表示后端不应接受它。
     * @note 这是纯函数，不访问任何设备，可以在工具里提前跑。
     */
    [[nodiscard]] bool IsValid() const noexcept {
        if (attributes.empty())
            return stride == 0;
        if (stride == 0)
            return false;
        if (stride > (1u << 20))
            return false;  // 1 MiB 上限，挡住写错的 offsetof

        uint64_t occupied = 0;
        for (const auto& attr : attributes) {
            const uint32_t locations = LocationCount(attr.format);
            if (locations == 0)
                return false;
            if (attr.location + locations > 64)
                return false;
            if (attr.offset + FormatSizeBytes(attr.format) > stride)
                return false;

            for (uint32_t i = 0; i < locations; ++i) {
                const uint64_t bit = uint64_t{1} << (attr.location + i);
                if (occupied & bit)
                    return false;  // location 重叠
                occupied |= bit;
            }
        }
        return true;
    }
};

/**
 * @brief 把布局描述压成一个 64 位哈希（FNV-1a）。
 *
 * 着色器缓存键必须包含它：同一个 shader 文件搭配两种顶点布局是两条不同的管线，
 * 只按名字缓存会把它们混成一个。
 *
 * @param layout 布局描述。
 * @return 稳定哈希值；同一份描述在任何平台上结果一致。
 */
[[nodiscard]] inline uint64_t HashVertexLayout(const VertexLayoutDesc& layout) noexcept {
    uint64_t hash = 1469598103934665603ull;  // FNV-1a offset basis
    auto mix = [&hash](uint32_t value) {
        hash ^= value;
        hash *= 1099511628211ull;  // FNV-1a prime
    };

    mix(layout.stride);
    for (const auto& attr : layout.attributes) {
        mix(attr.location);
        mix(static_cast<uint32_t>(attr.format));
        mix(attr.offset);
    }
    return hash;
}

/**
 * @brief 把 `(set, binding)` 映射成 OpenGL 的 binding index。
 *
 * 这是 **C++ 侧与 Slang 构建脚本共用的唯一规则**，两边必须逐字一致：
 * @code
 * [[vk::binding(b, s)]] uniform ...   // Slang 源码
 * layout(binding = s * 16 + b) ...    // 由脚本注入到生成的 GLSL
 * @endcode
 *
 * 这个编号方式让 Vulkan 的 descriptor set/binding 与 GL 的 binding index 一一对应，
 * 不需要维护一张翻译表。注意 `set 0, binding 2` 落在 GL 的 2 号 UBO 上，
 * 正好是"push constant 模拟槽"的位置。
 *
 * @param set     descriptor set 编号（Vulkan 概念）。
 * @param binding set 内的 binding 编号。
 * @return GL binding index。
 * @pre `binding < 16`，否则会与下一个 set 冲突。
 */
[[nodiscard]] constexpr uint32_t GlBindingIndex(uint32_t set, uint32_t binding) noexcept {
    return set * 16 + binding;
}

/**
 * @brief 缓冲区用途位掩码。
 *
 * 后端据此选择内存类型与绑定目标（Vulkan 里决定 `VK_BUFFER_USAGE_*`，
 * GL 里决定 `glBufferData` 的 target 与是否用持久映射）。
 */
enum class BufferUsage : uint8_t {
    Vertex = 1 << 0,   /**< 顶点缓冲。 */
    Index = 1 << 1,    /**< 索引缓冲。 */
    Indirect = 1 << 2, /**< 间接绘制参数缓冲。 */
    Uniform = 1 << 3,  /**< 常量缓冲。 */
};

/**
 * @brief 一条间接绘制命令，字段顺序必须与后端结构逐字节一致。
 *
 * @note 这个布局与 `VkDrawIndexedIndirectCommand` 完全相同；GL 侧走
 *       `glDrawElementsIndirect` 时也是同一份内存，所以不能加字段、不能改顺序。
 */
struct DrawIndexedIndirectCommand {
    uint32_t indexCount;    /**< 本次绘制的索引数。 */
    uint32_t instanceCount; /**< 实例数；非实例化绘制填 1。 */
    uint32_t firstIndex;    /**< 索引起始偏移（单位：索引，不是字节）。 */
    int32_t vertexOffset;   /**< 加到每个索引上的基准顶点偏移。 */
    uint32_t firstInstance; /**< 第一个实例的编号。 */
};

// ---------------------------------------------------------------------------
// 管线状态
// ---------------------------------------------------------------------------

/** @brief 深度/模板比较函数。 */
enum class CompareOp : uint8_t {
    Never,          /**< 永不通过。 */
    Less,           /**< 新值 < 旧值。 */
    Equal,          /**< 相等。 */
    LessOrEqual,    /**< 新值 ≤ 旧值（深度测试默认）。 */
    Greater,        /**< 新值 > 旧值。 */
    NotEqual,       /**< 不等。 */
    GreaterOrEqual, /**< 新值 ≥ 旧值。 */
    Always          /**< 总是通过。 */
};

/** @brief 面剔除模式。 */
enum class CullMode : uint8_t {
    None,        /**< 不剔除（叶片、草、粒子）。 */
    Front,       /**< 剔除正面（看内部用）。 */
    Back,        /**< 剔除背面（常规不透明几何体）。 */
    FrontAndBack /**< 全剔（调试用）。 */
};

/** @brief 三角形的正面判定方向。 */
enum class FrontFace : uint8_t {
    CounterClockwise, /**< 逆时针为正面（Vulkan 默认、GL 默认）。 */
    Clockwise         /**< 顺时针为正面（镜像坐标系的模型）。 */
};

/** @brief 混合因子。 */
enum class BlendFactor : uint8_t {
    Zero,             /**< 0。 */
    One,              /**< 1。 */
    SrcAlpha,         /**< 源 alpha。 */
    OneMinusSrcAlpha, /**< 1 - 源 alpha。 */
    DstAlpha,         /**< 目标 alpha。 */
    OneMinusDstAlpha, /**< 1 - 目标 alpha。 */
    SrcColor,         /**< 源颜色。 */
    OneMinusSrcColor, /**< 1 - 源颜色。 */
    DstColor,         /**< 目标颜色。 */
    OneMinusDstColor, /**< 1 - 目标颜色。 */
};

/** @brief 混合运算。 */
enum class BlendOp : uint8_t {
    Add,             /**< 相加。 */
    Subtract,        /**< 相减。 */
    ReverseSubtract, /**< 反相减。 */
    Min,             /**< 取最小。 */
    Max              /**< 取最大。 */
};

/**
 * @brief 光栅化状态。
 * @note 默认值就是"常规不透明几何体"的一整套。
 */
struct RasterizerState {
    CullMode cullMode = CullMode::Back;                /**< 面剔除模式。 */
    FrontFace frontFace = FrontFace::CounterClockwise; /**< 正面判定。 */
    bool depthBiasEnable = false;                      /**< 是否启用深度偏移（阴影贴图）。 */
    float depthBiasConstant = 0.0f;                    /**< 常量深度偏移。 */
    float depthBiasSlope = 0.0f;                       /**< 斜率相关深度偏移。 */
    float lineWidth = 1.0f;                            /**< 线宽（仅线框绘制有意义）。 */
};

/**
 * @brief 深度/模板状态。
 * @note 默认开启深度测试与写入，比较函数为 `LessOrEqual`。
 */
struct DepthStencilState {
    bool depthTestEnable = true;                       /**< 是否做深度测试。 */
    bool depthWriteEnable = true;                      /**< 是否写深度（透明物体通常关掉）。 */
    CompareOp depthCompareOp = CompareOp::LessOrEqual; /**< 深度比较函数。 */
    bool stencilTestEnable = false;                    /**< 是否启用模板测试。 */
};

/**
 * @brief 颜色混合状态。
 * @note 默认关闭混合（不透明）。透明几何体把 `blendEnable` 打开即可，
 *       其余因子默认就是标准的 alpha 混合。
 */
struct BlendState {
    bool blendEnable = false;                                        /**< 是否启用混合。 */
    BlendFactor srcColorBlendFactor = BlendFactor::SrcAlpha;         /**< 颜色源因子。 */
    BlendFactor dstColorBlendFactor = BlendFactor::OneMinusSrcAlpha; /**< 颜色目标因子。 */
    BlendOp colorBlendOp = BlendOp::Add;                             /**< 颜色混合运算。 */
    BlendFactor srcAlphaBlendFactor = BlendFactor::One;              /**< alpha 源因子。 */
    BlendFactor dstAlphaBlendFactor = BlendFactor::Zero;             /**< alpha 目标因子。 */
    BlendOp alphaBlendOp = BlendOp::Add;                             /**< alpha 混合运算。 */
    uint8_t colorWriteMask = 0x0F;                                   /**< 写入掩码：R|G|B|A。 */
};

/**
 * @brief 一套完整的固定管线状态。
 *
 * 业务层构造好之后塞进 @ref ShaderCreateInfo::pipelineState；后端在创建管线时一次性
 * 固化（Vulkan 必须固化，GL 在每次绑定时应用）。
 *
 * @see ShaderCreateInfo
 */
struct GraphicsPipelineState {
    RasterizerState rasterizer;     /**< 光栅化状态。 */
    DepthStencilState depthStencil; /**< 深度/模板状态。 */
    BlendState blend;               /**< 颜色混合状态。 */
};

// ---------------------------------------------------------------------------
// 着色器字节码与语言
// ---------------------------------------------------------------------------

/**
 * @brief 一段着色器字节码的所有权包装。
 *
 * 用 `shared_ptr` 共享底层数据，拷贝代价是引用计数递增。SPIR-V 二进制与
 * GLSL/HLSL/MSL 文本共用这个容器，由 @ref ShaderModule::language 决定怎么解释。
 *
 * @note 设计目的是让 `ShaderCreateInfo` 可以被自由拷贝：两个管线共享同一份
 *       SPIR-V 时不会复制几十 KB。
 */
class ShaderBytecode {
public:
    /** @brief 构造空字节码（`Empty()` 为 true）。 */
    ShaderBytecode() = default;

    /**
     * @brief 接管一个字节数组。
     * @param bytes 字节数组，按值移动进来；调用后源对象内容未定义。
     */
    explicit ShaderBytecode(std::vector<std::byte> bytes)
        : m_storage(std::make_shared<const std::vector<std::byte>>(std::move(bytes))) {}

    /**
     * @brief 与另一个持有者共享同一份字节。
     * @param storage 已有的共享存储，可为空。
     */
    explicit ShaderBytecode(std::shared_ptr<const std::vector<std::byte>> storage) : m_storage(std::move(storage)) {}

    /**
     * @brief 取只读字节视图。
     * @return 字节视图；为空时返回空 span（不是 nullptr 陷阱，size 为 0）。
     * @warning 返回的视图指向共享存储，在最后一个副本析构前一直有效。
     */
    std::span<const std::byte> Bytes() const noexcept {
        return m_storage ? std::span<const std::byte>(*m_storage) : std::span<const std::byte>{};
    }

    /** @brief 是否没有数据。 */
    bool Empty() const noexcept { return !m_storage || m_storage->empty(); }

    /** @brief 字节数。 */
    size_t SizeBytes() const noexcept { return m_storage ? m_storage->size() : 0; }

    /** @brief 取底层共享存储（给需要转交所有权的场景用）。 */
    const std::shared_ptr<const std::vector<std::byte>>& Storage() const noexcept { return m_storage; }

private:
    std::shared_ptr<const std::vector<std::byte>> m_storage;
};

/**
 * @brief 后端能吃的着色器语言。
 *
 * 一份 Slang 源在构建期被编译成多个目标；运行期后端说"我要哪一种"，
 * 资源层据此挑变体文件。新增后端（D3D12 / Metal）只需在这里加一项。
 *
 * @see IRenderService::PreferredShaderLanguage
 * @see IRenderService::SupportsShaderLanguage
 */
enum class ShaderLanguage : std::uint8_t {
    SpirV, /**< SPIR-V 二进制，Vulkan 专用。 */
    Glsl,  /**< GLSL 文本，OpenGL 4.6 与 GLES 3.x 使用。 */
    Hlsl,  /**< 预留：HLSL / DXIL，D3D12 后端。 */
    Msl,   /**< 预留：Metal Shading Language。 */
};

/**
 * @brief 一个着色器阶段模块：语言 + 入口 + 字节。
 *
 * @note `entryPoint` 对 SPIR-V 同样有意义——一个 .spv 里可以打包多个入口，
 *       后端要用它选出正确的那个。
 */
struct ShaderModule {
    ShaderLanguage language = ShaderLanguage::SpirV; /**< 字节码的语言。 */
    std::string entryPoint = "main";                 /**< 入口函数名。 */
    ShaderBytecode bytes;                            /**< 字节（二进制或 UTF-8 文本）。 */

    /**
     * @brief 是否可用于创建管线。
     * @return 入口名非空且字节非空时为 true。
     */
    [[nodiscard]] bool IsValid() const noexcept { return !entryPoint.empty() && !bytes.Empty(); }
};

// ---------------------------------------------------------------------------
// 能力查询
// ---------------------------------------------------------------------------

/**
 * @brief 后端能力快照。
 *
 * 这是**运行期**的能力，不是编译期宏。业务层要判断"这个后端能不能做某件事"
 * 时问它，不要问 `#ifdef VULKAN`。
 */
struct RenderCapabilities {
    std::string apiName = "Unknown"; /**< 后端名，如 `"Vulkan"` / `"OpenGL"`。 */
    uint32_t apiMajor = 0;           /**< 主版本号。 */
    uint32_t apiMinor = 0;           /**< 次版本号。 */

    uint32_t maxTextureSize = 0;                 /**< 单边最大纹理尺寸。 */
    uint32_t maxComputeWorkGroupInvocations = 0; /**< 计算着色器 workgroup 上限。 */
    uint32_t maxVertexAttributes = 0;            /**< 顶点属性上限。 */
    uint32_t maxVertexBufferBindings = 0;        /**< 顶点缓冲绑定槽上限。 */

    bool supportsGeometryShader = false;    /**< 是否支持几何着色器。 */
    bool supportsTessellation = false;      /**< 是否支持细分。 */
    bool supportsDynamicRendering = false;  /**< 是否支持动态渲染（无需预建 RenderPass）。 */
    bool supportsMeshShaders = false;       /**< 是否支持 mesh shader。 */
    bool supportsRayTracing = false;        /**< 是否支持硬件光追。 */
    bool supportsCompute = false;           /**< 是否支持计算着色器。 */
    bool supportsMultiDrawIndirect = false; /**< 是否支持一次提交多条间接绘制。 */

    bool supportsBindless = false;            /**< 是否支持 bindless 资源。 */
    bool supportsBufferDeviceAddress = false; /**< 是否支持 buffer device address。 */
    bool supportsTimelineSemaphore = false;   /**< 是否支持时间线信号量。 */
    bool supportsSparseBinding = false;       /**< 是否支持稀疏绑定。 */

    std::vector<std::string> availableExtensions; /**< 可用的扩展名列表（调试面板用）。 */
};

// ---------------------------------------------------------------------------
// 创建描述
// ---------------------------------------------------------------------------

/**
 * @brief 缓冲区创建参数。
 * @see IRenderService::CreateBuffer
 */
struct BufferCreateInfo {
    size_t size = 0;                         /**< 字节数。 */
    BufferUsage usage = BufferUsage::Vertex; /**< 用途，决定内存类型与绑定目标。 */
};

/** @brief 纹理坐标包裹模式。 */
enum class WrapMode : std::uint8_t {
    Repeat,        /**< 重复（方块贴图默认）。 */
    ClampToEdge,   /**< 钳到边缘。 */
    MirroredRepeat /**< 镜像重复。 */
};

/** @brief 放大过滤模式。 */
enum class FilterMode : std::uint8_t {
    Nearest, /**< 最近邻，像素风首选。 */
    Linear   /**< 线性插值。 */
};

/** @brief 缩小过滤模式（含 mipmap 策略）。 */
enum class MinFilterMode : std::uint8_t {
    Nearest,                /**< 最近邻，不采样 mip。 */
    Linear,                 /**< 线性，不采样 mip。 */
    Nearest_Mipmap_Nearest, /**< 最近邻 + 最近 mip。 */
    Linear_Mipmap_Nearest,  /**< 线性 + 最近 mip。 */
    Nearest_Mipmap_Linear,  /**< 最近邻 + 线性 mip 过渡；像素风远景神器。 */
    Linear_Mipmap_Linear    /**< 三线性过滤。 */
};

/**
 * @brief 纹创建参数。
 * @see IRenderService::CreateTexture
 */
struct TextureCreateInfo {
    std::span<const std::byte> pixels;                 /**< 像素数据；为空表示只分配不初始化。 */
    int width = 0;                                     /**< 宽度（像素）。 */
    int height = 0;                                    /**< 高度（像素）。 */
    int arrayLayers = 1;                               /**< 数组层数；方块图集为 1。 */
    int requestedMips = 0;                             /**< 期望的 mip 层数；0 表示按尺寸自动算。 */
    TextureFormat format = TextureFormat::RGBA8_UNORM; /**< 像素格式。 */

    FilterMode magFilter = FilterMode::Nearest;                     /**< 放大过滤。 */
    MinFilterMode minFilter = MinFilterMode::Nearest_Mipmap_Linear; /**< 缩小过滤。 */
    WrapMode wrapU = WrapMode::ClampToEdge;                         /**< U 方向包裹。 */
    WrapMode wrapV = WrapMode::ClampToEdge;                         /**< V 方向包裹。 */
    bool enableAnisotropy = true;                                   /**< 是否启用各向异性过滤。 */
};

/**
 * @brief 着色器创建参数。
 *
 * 这是 RHI 里信息量最大的结构：两个阶段模块 + 顶点布局 + 固定管线状态 + push constant 大小。
 * 后端拿到它就能一次性建出完整管线（Vulkan）或建出 program 并记住状态（GL）。
 *
 * @see IRenderService::CreateShader
 */
struct ShaderCreateInfo {
    ShaderModule vert; /**< 顶点阶段模块。 */
    ShaderModule frag; /**< 片元阶段模块。 */

    std::string debugName; /**< 调试名，进缓存键与日志。 */

    TextureFormat colorFormat = TextureFormat::RGBA8_UNORM;            /**< 颜色附件格式。 */
    VertexLayoutDesc vertexLayout;                                     /**< 顶点布局；空表示该管线不读顶点输入。 */
    std::optional<GraphicsPipelineState> pipelineState = std::nullopt; /**< 固定管线状态；空表示用后端默认值。 */
    uint32_t pushConstantSize = 0; /**< push constant 字节数；GL 后端用它分配模拟 UBO。 */

    /**
     * @brief 必填字段是否齐全。
     * @return 两个阶段模块都有效时为 true。不检查顶点布局，见 @ref VertexLayoutDesc::IsValid 。
     */
    bool IsValid() const { return vert.IsValid() && frag.IsValid(); }
};

/**
 * @brief 帧缓冲创建参数。
 * @see IRenderService::CreateFramebuffer
 */
struct FramebufferCreateInfo {
    int width = 0;                                          /**< 宽度（像素）。 */
    int height = 0;                                         /**< 高度（像素）。 */
    bool hasDepth = true;                                   /**< 是否附带深度附件。 */
    TextureFormat colorFormat = TextureFormat::RGBA8_UNORM; /**< 颜色附件格式。 */
};

}  // namespace rhi

/** @} */  // rhi_types

// ############################################################################
// ############################################################################
// ##                                                                        ##
// ##                      R H I   资 源 对 象                              ##
// ##                                                                        ##
// ############################################################################
// ############################################################################

/**
 * @defgroup rhi_resources RHI 资源对象
 * @brief 后端句柄的 RAII 包装，拷贝即无效、引用计数由 shared_ptr 承担。
 * @{
 */

/** @brief 纹理句柄（后端私有索引）。 */
using TextureHandle = uint32_t;
/** @brief 着色器/管线句柄。 */
using ShaderHandle = uint32_t;
/** @brief 帧缓冲句柄。 */
using FramebufferHandle = uint32_t;
/** @brief 缓冲区句柄。 */
using BufferHandle = uint32_t;

class Texture;
class Shader;
class Framebuffer;
class Buffer;

/** @brief 纹理的共享所有权指针。 */
using TexturePtr = std::shared_ptr<Texture>;
/** @brief 着色器的共享所有权指针。 */
using ShaderPtr = std::shared_ptr<Shader>;
/** @brief 帧缓冲的共享所有权指针。 */
using FramebufferPtr = std::shared_ptr<Framebuffer>;
/** @brief 缓冲区的共享所有权指针。 */
using BufferPtr = std::shared_ptr<Buffer>;

/**
 * @brief 纹理对象的轻量包装。
 * @warning 不可拷贝：一个后端句柄只能有一个所有者（由 `TexturePtr` 的引用计数表达）。
 *          最后一个 `TexturePtr` 析构时，后端资源随之销毁。
 */
class Texture {
public:
    /**
     * @brief 包装一个后端句柄。
     * @param h 后端返回的句柄。
     */
    explicit Texture(TextureHandle h) : m_handle(h) {}
    ~Texture() = default;
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;

    /** @brief 取后端句柄。 */
    TextureHandle GetHandle() const { return m_handle; }

private:
    TextureHandle m_handle;
};

/**
 * @brief 着色器/管线对象的轻量包装。
 * @warning 不可拷贝；生命周期同 @ref Texture 。
 */
class Shader {
public:
    /**
     * @brief 包装一个后端句柄。
     * @param h 后端返回的句柄。
     */
    explicit Shader(ShaderHandle h) : m_handle(h) {}
    ~Shader() = default;
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;

    /** @brief 取后端句柄。 */
    ShaderHandle GetHandle() const { return m_handle; }

private:
    ShaderHandle m_handle;
};

/**
 * @brief 离屏渲染目标。
 *
 * 持有颜色纹理的共享指针，调用方通过 @ref GetColorTexture 取回采样用的纹理。
 */
class Framebuffer {
public:
    /**
     * @brief 包装一个帧缓冲。
     * @param h        后端句柄。
     * @param colorTex 颜色附件纹理，可为空（纯深度 pass）。
     * @param width    像素宽度。
     * @param height   像素高度。
     */
    explicit Framebuffer(FramebufferHandle h, TexturePtr colorTex, int width, int height)
        : m_handle(h), m_colorTexture(std::move(colorTex)), m_width(width), m_height(height) {}
    ~Framebuffer() = default;
    Framebuffer(const Framebuffer&) = delete;
    Framebuffer& operator=(const Framebuffer&) = delete;

    /** @brief 取颜色附件纹理（可用于后续采样）。 */
    TexturePtr GetColorTexture() const { return m_colorTexture; }
    /** @brief 像素宽度。 */
    int GetWidth() const { return m_width; }
    /** @brief 像素高度。 */
    int GetHeight() const { return m_height; }
    /** @brief 取后端句柄。 */
    FramebufferHandle GetHandle() const { return m_handle; }

private:
    FramebufferHandle m_handle;
    TexturePtr m_colorTexture;
    int m_width;
    int m_height;
};

/**
 * @brief 缓冲区对象的轻量包装。
 * @warning 不可拷贝；生命周期同 @ref Texture 。
 */
class Buffer {
public:
    /**
     * @brief 包装一个后端句柄。
     * @param h 后端返回的句柄。
     */
    explicit Buffer(BufferHandle h) : m_handle(h) {}
    ~Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    /** @brief 取后端句柄。 */
    BufferHandle GetHandle() const { return m_handle; }

private:
    BufferHandle m_handle;
};

/** @} */  // rhi_resources

// ############################################################################
// ############################################################################
// ##                                                                        ##
// ##                         R H I   主 接 口                               ##
// ##                                                                        ##
// ############################################################################
// ############################################################################

/**
 * @brief 当前后端与设备的自述信息。
 *
 * 只用于展示与排查：标题栏、调试面板、崩溃日志。**业务逻辑不应该依赖它做分支判断**，
 * 需要能力判断请用 @ref rhi::RenderCapabilities 。
 */
struct DeviceInfo {
    std::string backend = "Unknown";         /**< 后端名，如 `"Vulkan"`。 */
    std::string deviceName = "Unknown";      /**< 物理设备名。 */
    std::string vendor = "Unknown";          /**< 厂商。 */
    std::string apiVersion = "Unknown";      /**< API 版本字符串。 */
    std::string driverVersion = "Unknown";   /**< 驱动版本字符串。 */
    std::string shadingLanguage = "Unknown"; /**< 当前着色器语言（展示用）。 */
    std::string extra = "Unknown";           /**< 其它一行摘要。 */
};

/**
 * @brief 某个后端的可用性探测结果。
 *
 * 启动期按优先级逐个探测（先 Vulkan、再 OpenGL），第一个 `available == true`
 * 的就作为当前后端；都不可用则把各自的 `reason` 拼进错误信息。
 */
struct BackendAvailability {
    bool available = false;       /**< 是否可用。 */
    rhi::RenderCapabilities caps; /**< 可用时的能力快照；不可用时字段无意义。 */
    std::string reason;           /**< 不可用的原因，直接展示给用户。 */
};

/**
 * @brief 渲染硬件抽象层的主接口。
 *
 * 一个进程只持有一个实现（Vulkan 或 OpenGL），所有渲染调用都经它转发。
 *
 * @section lifecycle 生命周期
 * 典型顺序：
 * @code
 * rhi->Initialize(width, height, window);
 * while (running) {
 *     rhi->BeginFrame();
 *     rhi->Clear(rhi::ClearFlag::All);
 *     // ... 绑定与绘制 ...
 *     rhi->EndFrame();
 * }
 * rhi->WaitIdle();
 * rhi->Shutdown();
 * @endcode
 *
 * @section stateless 无状态约定
 * 这一层**不替上层记住"上一次绑了什么"**。`BindShader`、`BindVertexBuffer` 之类的调用
 * 每次都转发给后端，后端自己可以短路重复绑定（GL 后端内部做了 `m_drawVAO`/`m_currentVBO`
 * 比较）。上层的"渲染大脑"（SceneRenderer）负责排序与合批。
 *
 * @section language 着色器语言
 * 构建期把一份 Slang 源编译成多个目标，放在 `build/<lang>/` 目录下。启动时资源层
 * 问一次 @ref PreferredShaderLanguage ，之后只加载那一种变体。
 *
 * @warning 除 `GetDeviceInfo`、`PreferredShaderLanguage`、`SupportsShaderLanguage`、
 *          `MakePerspectiveMatrix` 外，**其它方法都必须在渲染线程调用**。
 *
 * @see rhi::VertexLayoutDesc
 * @see rhi::ShaderCreateInfo
 */
class IRenderService {
public:
    virtual ~IRenderService() = default;

    /** @name 生命周期 */
    ///@{

    /**
     * @brief 创建后端上下文并完成首帧准备。
     * @param width  初始颜色附件宽度。
     * @param height 初始颜色附件高度。
     * @param window 平台窗口；后端据此创建 surface / swapchain。
     * @note 调用后应立即查询 @ref GetDeviceInfo 与 @ref PreferredShaderLanguage 。
     * @warning 同一个实例重复调用是未定义行为。
     */
    virtual void Initialize(int width, int height, tool::Window* window) = 0;

    /**
     * @brief 销毁所有后端资源并关闭上下文。
     * @note 调用前应确保所有 `TexturePtr` / `ShaderPtr` 等已释放，否则会留下悬挂句柄。
     * @see WaitIdle
     */
    virtual void Shutdown() = 0;

    /**
     * @brief 阻塞到 GPU 完成所有已提交工作。
     * @note 用于销毁资源、切换窗口尺寸、退出前的收尾。不要放进每帧循环。
     */
    virtual void WaitIdle() = 0;

    /**
     * @brief 取当前设备自述信息。
     * @return 设备信息的副本。
     * @note 可从任意线程调用。
     */
    virtual DeviceInfo GetDeviceInfo() const = 0;

    /**
     * @brief 应用窗口/渲染配置（分辨率、vsync、MSAA 等）。
     * @param win    窗口配置。
     * @param render 渲染配置。
     * @note 内部可能触发 swapchain 重建，属于"慢操作"，只应在设置变更时调用。
     */
    virtual void ApplySettings(const tool::WindowConfig& win, const tool::RenderConfig& render) = 0;

    /**
     * @brief 生成适合本后端的透视投影矩阵。
     * @param fovYRadians 垂直视场角（弧度）。
     * @param aspect      宽高比。
     * @param nearZ       近裁面。
     * @param farZ        远裁面。
     * @return 投影矩阵。
     * @note 这是**唯一**允许做 Y 轴/深度范围翻转的地方：Vulkan 的 NDC 深度是 0..1 且
     *       Y 向下，OpenGL 是 -1..1 且 Y 向上。着色器里不要再翻一次。
     * @note 可从任意线程调用。
     */
    virtual glm::mat4 MakePerspectiveMatrix(float fovYRadians, float aspect, float nearZ, float farZ) const = 0;

    ///@}
    /** @name 着色器语言能力 */
    ///@{

    /**
     * @brief 本后端首选哪种着色器语言。
     * @return 语言枚举。
     * @note 资源层在启动时问一次，之后按它挑 `build/<lang>/` 下的变体文件。
     * @note 可从任意线程调用。
     */
    [[nodiscard]] virtual rhi::ShaderLanguage PreferredShaderLanguage() const = 0;

    /**
     * @brief 本后端能否消费某种语言。
     * @param language 待查询的语言。
     * @return 支持则返回 true。
     * @note 预留 D3D12/Metal 后，同一进程里可能同时支持多种语言（例如 SPIR-V + HLSL）。
     * @note 可从任意线程调用。
     */
    [[nodiscard]] virtual bool SupportsShaderLanguage(rhi::ShaderLanguage language) const = 0;

    ///@}
    /** @name 帧控制 */
    ///@{

    /**
     * @brief 开始一帧：获取下一张后备图像、重置内部帧状态。
     * @warning 与 @ref EndFrame 必须成对出现。
     */
    virtual void BeginFrame() = 0;

    /**
     * @brief 结束一帧：提交命令、呈现后备图像。
     * @warning 与 @ref BeginFrame 必须成对出现。
     */
    virtual void EndFrame() = 0;

    ///@}
    /** @name 视口与清屏 */
    ///@{

    /**
     * @brief 设置视口矩形（像素单位，原点左上）。
     * @param x 左上角 X。
     * @param y 左上角 Y。
     * @param w 宽度。
     * @param h 高度。
     */
    virtual void SetViewport(int x, int y, int w, int h) = 0;

    /**
     * @brief 清空当前绑定的渲染目标。
     * @param flag    要清的附件，见 @ref rhi::ClearFlag 。
     * @param color   清屏颜色（RGBA，0..1）。
     * @param depth   清屏深度（通常 1.0）。
     * @param stencil 清屏模板值。
     */
    virtual void Clear(rhi::ClearFlag flag = rhi::ClearFlag::All,
                       const glm::vec4& color = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), float depth = 1.0f,
                       uint8_t stencil = 0) = 0;

    ///@}
    /** @name 资源创建 */
    ///@{

    /**
     * @brief 创建缓冲区。
     * @param info 创建参数。
     * @return 缓冲区对象；失败时返回空指针。
     * @see rhi::BufferCreateInfo
     */
    virtual BufferPtr CreateBuffer(const rhi::BufferCreateInfo& info) = 0;

    /**
     * @brief 创建纹理（可含 mip、数组层）。
     * @param info 创建参数。
     * @return 纹理对象；失败时返回空指针。
     * @see rhi::TextureCreateInfo
     */
    virtual TexturePtr CreateTexture(const rhi::TextureCreateInfo& info) = 0;

    /**
     * @brief 创建管线（Vulkan）或 program + 管线状态（GL）。
     *
     * 后端会从 `info.vertexLayout` 推导顶点输入，从 `info.pipelineState` 推导固定状态；
     * 两者都不参与上层逻辑。
     *
     * @param info 创建参数。
     * @return 着色器对象；参数无效时返回空指针（并记录日志）。
     * @see rhi::ShaderCreateInfo
     * @see rhi::VertexLayoutDesc::IsValid
     */
    virtual ShaderPtr CreateShader(const rhi::ShaderCreateInfo& info) = 0;

    /**
     * @brief 创建离屏帧缓冲。
     * @param info 创建参数。
     * @return 帧缓冲对象；失败时返回空指针。
     * @see rhi::FramebufferCreateInfo
     */
    virtual FramebufferPtr CreateFramebuffer(const rhi::FramebufferCreateInfo& info) = 0;

    ///@}
    /** @name 资源更新 */
    ///@{

    /**
     * @brief 把数据写进缓冲区。
     * @param buffer 目标缓冲区。
     * @param offset 字节偏移。
     * @param data   数据视图。
     * @pre `offset + data.size() <=` 缓冲区大小。
     * @warning 若目标正在被 GPU 读取，需先 @ref WaitIdle 或由后端做同步。
     */
    virtual void UpdateBuffer(const BufferPtr& buffer, size_t offset, std::span<const std::byte> data) = 0;

    ///@}
    /** @name 帧缓冲绑定 */
    ///@{

    /**
     * @brief 把后续绘制重定向到离屏帧缓冲。
     * @param fb 目标帧缓冲。
     */
    virtual void BindFramebuffer(const FramebufferPtr& fb) = 0;

    /**
     * @brief 恢复绘制到默认后备缓冲。
     */
    virtual void UnbindFramebuffer() = 0;

    ///@}
    /** @name 无状态绑定 */
    ///@{

    /**
     * @brief 绑定当前使用的管线。
     * @param shader 管线对象。
     */
    virtual void BindShader(const ShaderPtr& shader) = 0;

    /**
     * @brief 绑定顶点缓冲。
     * @param buffer  顶点缓冲。
     * @param binding 绑定槽（与 Vulkan 的 vertex binding index 对应）。
     */
    virtual void BindVertexBuffer(const BufferPtr& buffer, uint32_t binding = 0) = 0;

    /**
     * @brief 绑定索引缓冲。
     * @param buffer 索引缓冲。
     */
    virtual void BindIndexBuffer(const BufferPtr& buffer) = 0;

    /**
     * @brief 绑定纹理到指定槽位。
     * @param texture 纹理。
     * @param slot    着色器里对应的槽位编号（由构建脚本按 @ref rhi::GlBindingIndex 生成）。
     */
    virtual void BindTexture(const TexturePtr& texture, uint32_t slot) = 0;

    ///@}
    /** @name 常量缓冲 */
    ///@{

    /**
     * @brief 绑定常量缓冲到 `(set, binding)`。
     * @param buffer  常量缓冲。
     * @param set     descriptor set。
     * @param binding set 内 binding。
     * @note GL 后端会把 `(set, binding)` 按 @ref rhi::GlBindingIndex 换成 binding index。
     */
    virtual void BindUniformBuffer(const BufferPtr& buffer, uint32_t set, uint32_t binding) = 0;

    /**
     * @brief 向管线的 push constant 区写入数据。
     * @param shader 目标管线。
     * @param data   数据视图，长度不得超过创建时声明的 `pushConstantSize`。
     * @pre `data.size() <=` 创建时的 `pushConstantSize`。
     * @note GL 后端内部用 UBO 模拟，绑定槽固定为 `GlBindingIndex(0, 2)`。
     */
    virtual void PushConstants(const ShaderPtr& shader, std::span<const std::byte> data) = 0;

    ///@}
    /** @name 绘制 */
    ///@{

    /**
     * @brief 非索引绘制。
     * @param vertexCount   顶点数。
     * @param instanceCount 实例数。
     * @param firstVertex   起始顶点。
     */
    virtual void Draw(uint32_t vertexCount, uint32_t instanceCount = 1, uint32_t firstVertex = 0) = 0;

    /**
     * @brief 索引绘制。
     * @param indexCount    索引数。
     * @param instanceCount 实例数。
     * @param firstIndex    起始索引。
     * @param vertexOffset  加到每个索引上的基准顶点偏移。
     */
    virtual void DrawIndexed(uint32_t indexCount, uint32_t instanceCount = 1, uint32_t firstIndex = 0,
                             int32_t vertexOffset = 0) = 0;

    /**
     * @brief 间接索引绘制（参数在 GPU 侧缓冲区里）。
     * @param indirectBuffer 命令缓冲区，元素类型为 @ref rhi::DrawIndexedIndirectCommand 。
     * @param drawCount      命令条数。
     * @param stride         每条命令的字节跨度。
     */
    virtual void DrawIndexedIndirect(const BufferPtr& indirectBuffer, uint32_t drawCount, uint32_t stride) = 0;

    ///@}
    /** @name ImGui 后端 */
    ///@{

    /**
     * @brief 初始化 ImGui 的后端渲染资源。
     * @return 成功返回 true。
     */
    virtual bool InitImGuiBackend() = 0;

    /**
     * @brief 释放 ImGui 的后端渲染资源。
     */
    virtual void ShutdownImGuiBackend() = 0;

    /**
     * @brief 开始 ImGui 的新一帧后端准备。
     */
    virtual void ImGuiNewFrame() = 0;

    /**
     * @brief 提交 ImGui 的绘制数据。
     */
    virtual void ImGuiRenderDrawData() = 0;

    ///@}
};

}  // namespace Eng::service