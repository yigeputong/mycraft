#include <SDL3/SDL_error.h>
#include <SDL3/SDL_video.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <glad/glad.h>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "MyCraft/core.hpp"
#include "MyCraft/rhi.hpp"
#include "MyCraft/window.hpp"
#include "backend.hpp"

namespace mc {
namespace {

const Logger g_log{"rhi.gl"};

// glCheckErr 对同一个错误码最多逐条打印这么多次，之后只计数并在汇总行里给总数。
constexpr std::uint32_t kMaxGlErrorDetails = 3;

template <typename HandleT, typename Slot>
struct Pool {
    std::vector<Slot> slots;  // slots[0] 保留为空槽
    std::vector<std::uint32_t> freeList;

    Pool() { slots.emplace_back(); }

    // 按值收：槽位里可能有 unique_ptr（命令缓冲），拷贝构造是删除的，所以按值收之后
    // 内部一律 std::move 进 slots。参数写成 Slot&& 会强迫每个调用点都写 std::move，
    // 哪怕是 trivially-copyable 的槽位（那种 move 和 copy 没区别，tidy 会报没意义）。
    std::uint32_t alloc(Slot slot) {
        std::uint32_t index = 0;
        if (!freeList.empty()) {
            index = freeList.back();
            freeList.pop_back();
            slot.generation = slots[index].generation + 1;
            slots[index] = std::move(slot);
        } else {
            slot.generation = 1;
            index = static_cast<std::uint32_t>(slots.size());
            slots.push_back(std::move(slot));
        }
        return index;
    }

    Slot* get(HandleT handle) {
        if (handle.index == 0 || handle.index >= slots.size()) {
            return nullptr;
        }
        Slot& slot = slots[handle.index];
        return slot.generation == handle.generation ? &slot : nullptr;
    }

    void release(HandleT handle) {
        if (get(handle) == nullptr) {
            return;
        }
        slots[handle.index].generation += 1;  // 让旧句柄立即过期
        freeList.push_back(handle.index);
    }
};

struct BufferSlot {
    std::uint32_t generation = 0;
    GLuint id = 0;
    std::uint64_t size = 0;
    bool dynamic = false;
    // 记下创建时的用途：bindStorageBuffer 要据此拒绝"不是 SSBO"的缓冲。
    // 只看 GL target 分不出来——GL 的 buffer 目标只影响绑定习惯，不影响真实用途。
    BufferUsage usage = BufferUsage::None;
};

struct TextureSlot {
    std::uint32_t generation = 0;
    GLuint id = 0;
    // 采样器对象（GL_ARB_sampler_objects）。SPIR-V 里 Texture 和 Sampler 是两个资源，
    // 只绑纹理不绑采样器的话，驱动得靠"纹理自带参数"这条隐式规则兜底，实测在
    // 独立采样器下会采到黑。这里显式建一个、绑到同一个纹理单元上。
    GLuint sampler = 0;
    TextureFormat format = TextureFormat::RGBA8_UNorm;
    std::uint32_t layers = 1;
    std::uint32_t mip_levels = 1;
    std::uint32_t width = 1;
    std::uint32_t height = 1;
    TextureUsage usage = TextureUsage::Sampled;
};

struct ShaderSlot {
    std::uint32_t generation = 0;
    GLuint id = 0;
    ShaderStage stage = ShaderStage::Vertex;
};

struct PipelineSlot {
    std::uint32_t generation = 0;
    GLuint program = 0;
    GLuint vao = 0;
    GLuint push_ubo = 0;
    std::uint32_t push_size = 0;
    GraphicsPipelineState state{};
    VertexLayout layout{};
    // 实例流布局：换管线时要用它把实例 buffer 重新绑到新 VAO 的 binding 1 上。
    VertexLayout instance_layout{};
};

// 计算管线没有 VAO、没有固定状态，只有 program 和 push constant 的落点。
// 和图形 PipelineSlot 分开成两种池，是因为句柄类型本来就是两种——混在一起
// 会让"把计算管线传给 bindPipeline"这种错误重新变成运行期才能发现的问题。
struct ComputePipelineSlot {
    std::uint32_t generation = 0;
    GLuint program = 0;
    GLuint push_ubo = 0;
    std::uint32_t push_size = 0;
};

struct CommandBufferSlot {
    std::uint32_t generation = 0;
    // 用接口类型持有：GlCommandBuffer 在本文件后半段才定义，
    // 在匿名 namespace 里写 `class GlCommandBuffer` 会前向声明出一个不同的类型。
    std::unique_ptr<ICommandBuffer> object;
};

// 只有带索引绑定点的用途才能传给 glBindBufferBase；返回 0 表示创建时不预绑定。
// Vertex/Index 分别通过 VAO 的 glVertexArrayVertexBuffer / glVertexArrayElementBuffer
// 绑定，Readback 用 GL_COPY_READ_BUFFER，Indirect 用 GL_DRAW_INDIRECT_BUFFER，
// 它们都不是 glBindBufferBase 的合法目标。
[[nodiscard]] GLenum toGlIndexedBindTarget(BufferUsage usage) noexcept {
    if (hasFlag(usage, BufferUsage::Uniform)) {
        return GL_UNIFORM_BUFFER;
    }
    if (hasFlag(usage, BufferUsage::Storage)) {
        return GL_SHADER_STORAGE_BUFFER;
    }
    return 0;
}

[[nodiscard]] GLenum toGlInternalFormat(TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::RGBA8_UNorm:
            return GL_RGBA8;
        case TextureFormat::RGBA16_SFloat:
            return GL_RGBA16F;
        case TextureFormat::R8_UNorm:
            return GL_R8;
        case TextureFormat::D32_SFloat:
            return GL_DEPTH_COMPONENT32F;
    }
    return GL_RGBA8;
}

[[nodiscard]] GLenum toGlFormat(TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::RGBA8_UNorm:
        case TextureFormat::RGBA16_SFloat:
            return GL_RGBA;
        case TextureFormat::R8_UNorm:
            return GL_RED;
        case TextureFormat::D32_SFloat:
            return GL_DEPTH_COMPONENT;
    }
    return GL_RGBA;
}

[[nodiscard]] GLenum toGlType(TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::RGBA8_UNorm:
            return GL_UNSIGNED_BYTE;
        case TextureFormat::RGBA16_SFloat:
            return GL_FLOAT;
        case TextureFormat::R8_UNorm:
            return GL_UNSIGNED_BYTE;
        case TextureFormat::D32_SFloat:
            return GL_FLOAT;
    }
    return GL_UNSIGNED_BYTE;
}

[[nodiscard]] GLenum toGlCompare(CompareOp op) noexcept {
    switch (op) {
        case CompareOp::Never:
            return GL_NEVER;
        case CompareOp::Less:
            return GL_LESS;
        case CompareOp::Equal:
            return GL_EQUAL;
        case CompareOp::LessOrEqual:
            return GL_LEQUAL;
        case CompareOp::Greater:
            return GL_GREATER;
        case CompareOp::NotEqual:
            return GL_NOTEQUAL;
        case CompareOp::GreaterOrEqual:
            return GL_GEQUAL;
        case CompareOp::Always:
            return GL_ALWAYS;
    }
    return GL_LEQUAL;
}

[[nodiscard]] GLenum toGlBlendFactor(BlendFactor factor) noexcept {
    switch (factor) {
        case BlendFactor::Zero:
            return GL_ZERO;
        case BlendFactor::One:
            return GL_ONE;
        case BlendFactor::SrcColor:
            return GL_SRC_COLOR;
        case BlendFactor::OneMinusSrcColor:
            return GL_ONE_MINUS_SRC_COLOR;
        case BlendFactor::SrcAlpha:
            return GL_SRC_ALPHA;
        case BlendFactor::OneMinusSrcAlpha:
            return GL_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::DstColor:
            return GL_DST_COLOR;
        case BlendFactor::OneMinusDstColor:
            return GL_ONE_MINUS_DST_COLOR;
        case BlendFactor::DstAlpha:
            return GL_DST_ALPHA;
        case BlendFactor::OneMinusDstAlpha:
            return GL_ONE_MINUS_DST_ALPHA;
    }
    return GL_ONE;
}

[[nodiscard]] GLenum toGlBlendOp(BlendOp op) noexcept {
    switch (op) {
        case BlendOp::Add:
            return GL_FUNC_ADD;
        case BlendOp::Subtract:
            return GL_FUNC_SUBTRACT;
        case BlendOp::ReverseSubtract:
            return GL_FUNC_REVERSE_SUBTRACT;
        case BlendOp::Min:
            return GL_MIN;
        case BlendOp::Max:
            return GL_MAX;
    }
    return GL_FUNC_ADD;
}

[[nodiscard]] GLenum toGlStage(ShaderStage stage) noexcept {
    switch (stage) {
        case ShaderStage::Vertex:
            return GL_VERTEX_SHADER;
        case ShaderStage::Fragment:
            return GL_FRAGMENT_SHADER;
        case ShaderStage::Compute:
            return GL_COMPUTE_SHADER;
    }
    return GL_FRAGMENT_SHADER;
}

// Ref 的销毁函数是普通函数指针，成员函数要过一层 thunk。
void destroyBufferThunk(IDevice& device, BufferHandle handle) {
    device.destroyBuffer(handle);
}
void destroyTextureThunk(IDevice& device, TextureHandle handle) {
    device.destroyTexture(handle);
}
void destroyShaderThunk(IDevice& device, ShaderHandle handle) {
    device.destroyShader(handle);
}
void destroyPipelineThunk(IDevice& device, PipelineHandle handle) {
    device.destroyPipeline(handle);
}
void destroyComputePipelineThunk(IDevice& device, ComputePipelineHandle handle) {
    device.destroyComputePipeline(handle);
}
void destroyCommandBufferThunk(IDevice& device, CommandBufferHandle handle) {
    device.destroyCommandBuffer(handle);
}

// 环绕模式的枚举 -> GL 常量。写成函数是因为 S/T 两处一模一样，
// 而嵌套三元在评审时最容易被读反。
GLint glWrapMode(mc::WrapMode mode) noexcept {
    switch (mode) {
        case mc::WrapMode::Repeat:
            return GL_REPEAT;
        case mc::WrapMode::MirrorRepeat:
            return GL_MIRRORED_REPEAT;
        case mc::WrapMode::ClampToEdge:
            break;
    }
    return GL_CLAMP_TO_EDGE;
}

}  // namespace

// GlCommandBuffer 不能进匿名 namespace：它被 GlDevice 以引用接收，而 GlDevice
// 在本文件后半段才定义——把类放进匿名 namespace 会让这里的 class GlDevice&
// 变成另一个新类型的声明。外部链接无害（外部只通过 ICommandBuffer& 看到它）。
// NOLINTNEXTLINE(misc-use-internal-linkage)
class GlCommandBuffer final : public ICommandBuffer {
public:
    explicit GlCommandBuffer(class GlDevice& device) : m_device(device) {}

    void begin() override;
    void end() override {}

    void bindPipeline(PipelineHandle pipeline) override;
    void bindVertexBuffer(BufferHandle buffer, std::uint64_t offset) override;
    void bindInstanceBuffer(BufferHandle buffer, std::uint64_t offset) override;
    void bindIndexBuffer(BufferHandle buffer, bool wide_indices, std::uint64_t offset) override;
    void bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) override;
    void bindTexture(TextureHandle texture, std::uint32_t binding) override;

    void bindStorageBuffer(BufferHandle buffer, std::uint32_t binding, std::uint64_t offset) override;
    void bindComputePipeline(ComputePipelineHandle pipeline) override;
    void dispatch(std::uint32_t group_count_x, std::uint32_t group_count_y, std::uint32_t group_count_z) override;
    void memoryBarrier(MemoryBarrierKind kind) override;

    void pushConstants(std::span<const std::byte> data) override;
    void clearColorAndDepth(const float color[4], float depth) override;

    void setViewport(float x, float y, float width, float height, float min_depth, float max_depth) override;
    void setScissor(std::int32_t x, std::int32_t y, std::uint32_t width, std::uint32_t height) override;

    void draw(std::uint32_t vertex_count, std::uint32_t instance_count, std::uint32_t first_vertex,
              std::uint32_t first_instance) override;
    void drawIndexed(std::uint32_t index_count, std::uint32_t instance_count, std::uint32_t first_index,
                     std::int32_t vertex_offset, std::uint32_t first_instance) override;
    void drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset, std::uint32_t draw_count,
                             std::uint32_t stride) override;

    void beginRenderPass(TextureHandle color, TextureHandle depth) override;
    void endRenderPass() override;

private:
    // 引用而不是指针：命令缓冲由设备创建、不能活得比设备久，引用把"绝不空"
    // 写进类型里。代价是这个类不可赋值——命令缓冲本来也不需要。
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    class GlDevice& m_device;
    PipelineHandle m_pipeline{};
    // 当前计算管线：dispatch 时用它取 program。与 m_pipeline 分开记，
    // 因为图形/计算可以在同一帧里交替绑定，互相不能覆盖对方的句柄。
    ComputePipelineHandle m_compute_pipeline{};
    // 最近一次 bind 的是不是计算管线。pushConstants 靠它决定写哪一块 UBO：
    // 图形与计算的 push constant 在 GL 侧是两个不同的 UBO，写错那块不会报错，
    // 只会在 draw/dispatch 时静默读到旧数据。
    bool m_compute_pipeline_bound = false;
    // 索引格式随 bindIndexBuffer 记录：GL 的 draw 调用自己带类型，
    // 所以这里必须记住上一次绑定的是 16 位还是 32 位索引，
    // 否则 drawIndexed 只能猜——猜错就是整段索引读成乱码，屏幕上什么都没有。
    GLenum m_index_type = GL_UNSIGNED_INT;
    std::uint64_t m_index_offset = 0;
    // 实例流：VAO 里 binding 1 的 buffer 与步进。
    // 记录它是因为 bindPipeline 会切 VAO——切完之后上一条管线绑的实例 buffer 就没了，
    // 所以换管线时要把它重新绑到新 VAO 上。
    BufferHandle m_instance_buffer{};
    std::uint64_t m_instance_offset = 0;
    // 是否处于离屏渲染里：endRenderPass 要据此把 FBO 与视口还原。
    bool m_in_render_pass = false;
    // 当前渲染目标的高度。glScissor 的 y 原点**不随** glClipControl 变成左上角，
    // 而引擎对外的约定是左上角，所以这里要记下目标高度，下发前换成左下角。
    std::uint32_t m_target_height = 0;
};

class GlDevice final : public IDevice {
public:
    explicit GlDevice(const DeviceDesc& desc);
    ~GlDevice() override;

    // 调试用 GL 错误检查（--rhi-debug）：读走 glGetError 并把错误码名/数值 + 调用位置打出来。
    // debug 关闭时第一行就返回——不调 glGetError、不输出。GlCommandBuffer 也经这里检查。
    void glCheckErr(const char* where);
    [[nodiscard]] bool debugEnabled() const noexcept { return m_debug; }

    // 设备独占一份 GL 上下文与全部 GL 对象池，复制或移动都只会得到两份指向
    // 同一批对象的句柄表。它已经由 shared_ptr 管理，这里显式关闭。
    GlDevice(const GlDevice&) = delete;
    GlDevice& operator=(const GlDevice&) = delete;
    GlDevice(GlDevice&&) = delete;
    GlDevice& operator=(GlDevice&&) = delete;

    // 命令缓冲要应用管线状态、绑布局；这两件事只有设备知道怎么做，
    // 所以开给 GlCommandBuffer，而不是把实现细节暴露到公开接口。
    friend class GlCommandBuffer;

    [[nodiscard]] Backend backend() const noexcept override { return Backend::OpenGL; }
    [[nodiscard]] const DeviceInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] ShaderLanguage preferredShaderLanguage() const noexcept override { return ShaderLanguage::SpirV; }
    [[nodiscard]] bool supports(ShaderLanguage language) const noexcept override {
        return language == ShaderLanguage::SpirV || language == ShaderLanguage::Glsl;
    }

    BufferRef createBuffer(const BufferDesc& desc) override;
    TextureRef createTexture(const TextureDesc& desc) override;
    ShaderRef createShader(const ShaderDesc& desc) override;
    PipelineRef createPipeline(const PipelineDesc& desc) override;
    ComputePipelineRef createComputePipeline(const ComputePipelineDesc& desc) override;
    CommandBufferRef createCommandBuffer() override;
    ICommandBuffer& commandBuffer(CommandBufferHandle handle) override;

    void destroyBuffer(BufferHandle handle) override;
    void destroyTexture(TextureHandle handle) override;
    void destroyShader(ShaderHandle handle) override;
    void destroyPipeline(PipelineHandle handle) override;
    void destroyComputePipeline(ComputePipelineHandle handle) override;
    void destroyCommandBuffer(CommandBufferHandle handle) override;

    void updateBuffer(BufferHandle handle, std::uint64_t offset, std::span<const std::byte> data) override;
    void updateTexture(TextureHandle handle, std::uint32_t layer, std::uint32_t mip_level,
                       std::span<const std::byte> data) override;
    void updateTextureRegion(TextureHandle handle, std::uint32_t layer, std::uint32_t x, std::uint32_t y,
                             std::uint32_t width, std::uint32_t height, std::span<const std::byte> pixels,
                             std::uint32_t row_pitch) override;
    void readBuffer(BufferHandle handle, std::uint64_t offset, std::span<std::byte> out) override;
    void generateMipmaps(TextureHandle handle) override;

    bool beginFrame() override;
    void endFrame() override;
    [[nodiscard]] ICommandBuffer& frameCommandBuffer() override;
    void submit(ICommandBuffer& commands) override;
    bool captureFrame(std::vector<std::byte>& out, std::uint32_t& width, std::uint32_t& height) override;

    void waitIdle() override;

    bool setVsync(bool vsync) override;

    [[nodiscard]] std::uint32_t frameWidth() const noexcept override;
    [[nodiscard]] std::uint32_t frameHeight() const noexcept override;

    BufferSlot* bufferSlot(BufferHandle handle) { return m_buffers.get(handle); }
    TextureSlot* textureSlot(TextureHandle handle) { return m_textures.get(handle); }
    // 离屏渲染的 FBO 缓存：句柄回收时整表作废（比追踪依赖便宜得多）。
    GLuint framebufferFor(TextureHandle color, TextureHandle depth);
    void releaseFramebuffers();
    PipelineSlot* pipelineSlot(PipelineHandle handle) { return m_pipelines.get(handle); }
    ComputePipelineSlot* computePipelineSlot(ComputePipelineHandle handle) { return m_compute_pipelines.get(handle); }

    // 由工厂在构造之后调用：Ref 需要 weak_ptr 回查设备。
    void setSelf(std::weak_ptr<IDevice> self) { m_self = std::move(self); }

private:
    // 用"驱动编译出来的事实"对账顶点布局与 push constant。
    // 布局与着色器是两次独立编写的，漂移不会在创建时报错，只会画出错误的东西：
    // 属性恒 0、读到相邻属性的字节、矩阵错位。返回 false 表示存在会让着色器
    // 读到越界数据的偏差，调用方必须丢弃这条管线。
    static bool validatePipelineProgram(std::uint32_t program, const PipelineDesc& desc);

    static void applyPipelineState(const PipelineSlot& pipeline);
    static void bindPipelineLayout(const PipelineSlot& pipeline);

    Window* m_window = nullptr;
    SDL_GLContext m_context = nullptr;
    DeviceInfo m_info{};
    SDL_Window* m_sdl_window = nullptr;

    std::weak_ptr<IDevice> m_self;
    Pool<BufferHandle, BufferSlot> m_buffers;
    Pool<TextureHandle, TextureSlot> m_textures;
    std::unordered_map<std::uint64_t, GLuint> m_framebuffers;
    Pool<ShaderHandle, ShaderSlot> m_shaders;
    Pool<PipelineHandle, PipelineSlot> m_pipelines;
    Pool<ComputePipelineHandle, ComputePipelineSlot> m_compute_pipelines;
    Pool<CommandBufferHandle, CommandBufferSlot> m_command_buffers;

    std::unique_ptr<GlCommandBuffer> m_frame_commands;
    bool m_debug = false;
    // glCheckErr 的累计计数：按错误码分桶，用于限流与汇总。
    std::uint32_t m_gl_error_total = 0;
    std::uint32_t m_gl_error_suppressed = 0;
    std::unordered_map<GLenum, std::uint32_t> m_gl_error_counts;
};

// =============================================================================
// GlDevice
// =============================================================================

GlDevice::GlDevice(const DeviceDesc& desc)
    : m_window(desc.window),
      m_sdl_window((desc.window != nullptr) ? desc.window->nativeHandle() : nullptr),
      m_debug(desc.debug) {
    if (m_sdl_window == nullptr) {
        return;
    }

    m_context = SDL_GL_CreateContext(m_sdl_window);
    if (m_context == nullptr) {
        g_log.debug("SDL_GL_CreateContext failed: {}", SDL_GetError());
        return;
    }
    SDL_GL_MakeCurrent(m_sdl_window, m_context);
    SDL_GL_SetSwapInterval(desc.vsync ? 1 : 0);

    if (gladLoadGLLoader(reinterpret_cast<GLADloadproc>(SDL_GL_GetProcAddress)) == 0) {
        g_log.debug("gladLoadGLLoader failed");
        SDL_GL_DestroyContext(m_context);
        m_context = nullptr;
        return;
    }

    m_info.backend = Backend::OpenGL;
    m_info.name = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    m_info.driver = reinterpret_cast<const char*>(glGetString(GL_VENDOR));

    GLint major = 0;
    GLint minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    m_info.api_major = static_cast<std::uint32_t>(major);
    m_info.api_minor = static_cast<std::uint32_t>(minor);

    const auto* glsl_version = reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION));
    m_info.shading_language = glsl_version != nullptr ? std::string("GLSL ") + glsl_version : std::string("GLSL");

    // 把 GL 的坐标系掰成和 Vulkan/D3D12 一致的形态：原点在左上、深度 [0,1]。
    // 这样 NDC 里 Y 向下、视口/裁剪框的 y 从顶边算、深度不用为 GL 单独映射，
    // 三个后端共用同一套投影矩阵与同一套矩形坐标。GL 4.5+ 才有这个入口。
    glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE);

    m_frame_commands = std::make_unique<GlCommandBuffer>(*this);

    g_log.debug("OpenGL device ready: {} ({}), GL {}.{}", m_info.name, m_info.driver, m_info.api_major,
                m_info.api_minor);
}

GlDevice::~GlDevice() {
    m_frame_commands.reset();
    for (auto const& slot : m_pipelines.slots) {
        if (slot.generation != 0 && slot.program != 0) {
            glDeleteProgram(slot.program);
        }
    }
    // 计算管线的 program 与 push UBO 也要在上下文销毁前释放；
    // 这里不走 Ref 的析构，因为设备析构时句柄可能还活着。
    for (auto const& slot : m_compute_pipelines.slots) {
        if (slot.generation != 0 && slot.program != 0) {
            glDeleteProgram(slot.program);
        }
        if (slot.generation != 0 && slot.push_ubo != 0) {
            glDeleteBuffers(1, &slot.push_ubo);
        }
    }
    for (auto const& slot : m_textures.slots) {
        if (slot.generation != 0 && slot.id != 0) {
            glDeleteTextures(1, &slot.id);
        }
    }
    for (auto const& slot : m_buffers.slots) {
        if (slot.generation != 0 && slot.id != 0) {
            glDeleteBuffers(1, &slot.id);
        }
    }
    for (auto const& slot : m_shaders.slots) {
        if (slot.generation != 0 && slot.id != 0) {
            glDeleteShader(slot.id);
        }
    }
    if (m_debug && m_gl_error_total > 0) {
        g_log.info("glCheckErr 汇总: 累计 {} 次（{} 种错误码），已抑制 {} 条明细", m_gl_error_total,
                   m_gl_error_counts.size(), m_gl_error_suppressed);
    }
    if (m_context != nullptr) {
        SDL_GL_DestroyContext(m_context);
    }
}

namespace {

const char* glErrorName(GLenum code) {
    switch (code) {
        case GL_INVALID_ENUM:
            return "GL_INVALID_ENUM";
        case GL_INVALID_VALUE:
            return "GL_INVALID_VALUE";
        case GL_INVALID_OPERATION:
            return "GL_INVALID_OPERATION";
        case GL_STACK_OVERFLOW:
            return "GL_STACK_OVERFLOW";
        case GL_STACK_UNDERFLOW:
            return "GL_STACK_UNDERFLOW";
        case GL_OUT_OF_MEMORY:
            return "GL_OUT_OF_MEMORY";
        case GL_INVALID_FRAMEBUFFER_OPERATION:
            return "GL_INVALID_FRAMEBUFFER_OPERATION";
        case GL_CONTEXT_LOST:
            return "GL_CONTEXT_LOST";
        default:
            return "GL_UNKNOWN_ERROR";
    }
}

}  // namespace

// glCheckErr 的调用点放在 RHI 入口/出口：帧边界（beginFrame/endFrame/captureFrame/waitIdle）兜住
// 整帧命令流里积累的错误，资源创建/上传/回读各自再查一次，位置能落到具体函数。
void GlDevice::glCheckErr(const char* where) {
    if (!m_debug) {
        // 默认关：不调 glGetError（不扰动驱动错误队列），也不输出任何东西。
        return;
    }
    for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError()) {
        ++m_gl_error_total;
        const std::uint32_t seen = ++m_gl_error_counts[error];
        if (seen <= kMaxGlErrorDetails) {
            g_log.error("glCheckErr: {} (0x{:04x}) at {}", glErrorName(error), static_cast<std::uint32_t>(error),
                        where);
        } else {
            ++m_gl_error_suppressed;
            // 进入限流只在第一次越过上限时说明；之后每次检查都打 INFO 会把日志重新刷屏。
            if (seen == kMaxGlErrorDetails + 1) {
                g_log.error("glCheckErr: {} 已连发超过 {} 次，后续同类只计数不再逐条打印", glErrorName(error),
                            kMaxGlErrorDetails);
                g_log.info("glCheckErr 已达明细上限：后续同类只计数，设备销毁时打印汇总");
            }
        }
    }
}

BufferRef GlDevice::createBuffer(const BufferDesc& desc) {
    BufferSlot slot;
    slot.size = desc.size;
    slot.dynamic = desc.dynamic;
    slot.usage = desc.usage;

    glCreateBuffers(1, &slot.id);
    glNamedBufferData(slot.id, static_cast<GLsizeiptr>(desc.size), nullptr,
                      desc.dynamic ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
    // glBindBufferBase 只接受索引绑定的目标。Vertex/Index 靠 VAO 的 DSA 入口绑定，
    // Readback 走 glBindBuffer(GL_COPY_READ_BUFFER)，Indirect 走
    // glBindBuffer(GL_DRAW_INDIRECT_BUFFER)（见 drawIndexedIndirect）；实测 NVIDIA
    // 驱动对 GL_ARRAY_BUFFER、GL_ELEMENT_ARRAY_BUFFER、GL_DRAW_INDIRECT_BUFFER
    // 都会在这里报 GL_INVALID_ENUM。
    const GLenum indexed_target = toGlIndexedBindTarget(desc.usage);
    if (indexed_target != 0) {
        glBindBufferBase(indexed_target, 0, slot.id);
    }

    const std::uint32_t index = m_buffers.alloc(slot);
    const BufferHandle handle{.index = index, .generation = m_buffers.slots[index].generation};
    glCheckErr("GlDevice::createBuffer");
    return BufferRef{m_self, handle, destroyBufferThunk};
}

TextureRef GlDevice::createTexture(const TextureDesc& desc) {
    TextureSlot slot;
    slot.format = desc.format;
    slot.layers = std::max(1U, desc.array_layers);
    slot.mip_levels = std::max(1U, desc.mip_levels);
    slot.width = std::max(1U, desc.width);
    slot.height = std::max(1U, desc.height);
    slot.usage = desc.usage;

    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &slot.id);
    glTextureStorage3D(slot.id, static_cast<GLsizei>(slot.mip_levels), toGlInternalFormat(desc.format),
                       static_cast<GLsizei>(desc.width), static_cast<GLsizei>(desc.height),
                       static_cast<GLsizei>(slot.layers));

    // 两级选择分开写：先定"线性还是最近"，再决定"要不要 mip 版本"。
    // 合在一个三元表达式里读起来要先展开括号，容易看反。
    const bool has_mips = slot.mip_levels > 1;
    GLint min_filter = GL_NEAREST;
    if (desc.sampler.min_filter == Filter::Linear) {
        min_filter = has_mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR;
    } else {
        min_filter = has_mips ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST;
    }
    glTextureParameteri(slot.id, GL_TEXTURE_MIN_FILTER, min_filter);
    glTextureParameteri(slot.id, GL_TEXTURE_MAG_FILTER,
                        desc.sampler.mag_filter == Filter::Linear ? GL_LINEAR : GL_NEAREST);
    glTextureParameteri(slot.id, GL_TEXTURE_WRAP_S, glWrapMode(desc.sampler.wrap_u));
    glTextureParameteri(slot.id, GL_TEXTURE_WRAP_T, glWrapMode(desc.sampler.wrap_v));
    if (desc.sampler.anisotropy > 1.0F) {
        GLfloat maxAniso = 1.0F;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
        glTextureParameterf(slot.id, GL_TEXTURE_MAX_ANISOTROPY, std::min(desc.sampler.anisotropy, maxAniso));
    }

    // 同一套参数再建一个采样器对象：SPIR-V 的采样器是独立资源，GL 侧必须真的绑一个
    // 采样器对象到那个纹理单元，否则"独立采样器"这条路径没有确定的采样状态。
    glCreateSamplers(1, &slot.sampler);
    glSamplerParameteri(slot.sampler, GL_TEXTURE_MIN_FILTER, min_filter);
    glSamplerParameteri(slot.sampler, GL_TEXTURE_MAG_FILTER,
                        desc.sampler.mag_filter == Filter::Linear ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(slot.sampler, GL_TEXTURE_WRAP_S, glWrapMode(desc.sampler.wrap_u));
    glSamplerParameteri(slot.sampler, GL_TEXTURE_WRAP_T, glWrapMode(desc.sampler.wrap_v));
    if (desc.sampler.anisotropy > 1.0F) {
        GLfloat maxAniso = 1.0F;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
        glSamplerParameterf(slot.sampler, GL_TEXTURE_MAX_ANISOTROPY, std::min(desc.sampler.anisotropy, maxAniso));
    }

    const std::uint32_t index = m_textures.alloc(slot);
    const TextureHandle handle{.index = index, .generation = m_textures.slots[index].generation};
    glCheckErr("GlDevice::createTexture");
    return TextureRef{m_self, handle, destroyTextureThunk};
}

ShaderRef GlDevice::createShader(const ShaderDesc& desc) {
    ShaderSlot slot;
    slot.stage = desc.stage;
    slot.id = glCreateShader(toGlStage(desc.stage));

    if (desc.language == ShaderLanguage::SpirV) {
        glShaderBinary(1, &slot.id, GL_SHADER_BINARY_FORMAT_SPIR_V, desc.bytecode.data(),
                       static_cast<GLsizei>(desc.bytecode.size()));
        glSpecializeShader(slot.id, desc.entry_point.c_str(), 0, nullptr, nullptr);
    } else {
        const char* source = reinterpret_cast<const char*>(desc.bytecode.data());
        const auto length = static_cast<GLint>(desc.bytecode.size());
        glShaderSource(slot.id, 1, &source, &length);
        glCompileShader(slot.id);
    }

    GLint compiled = GL_FALSE;
    glGetShaderiv(slot.id, GL_COMPILE_STATUS, &compiled);
    if (compiled == GL_FALSE) {
        GLint log_length = 0;
        glGetShaderiv(slot.id, GL_INFO_LOG_LENGTH, &log_length);
        std::string info(static_cast<std::size_t>(std::max(log_length, 1)), '\0');
        glGetShaderInfoLog(slot.id, log_length, nullptr, info.data());
        g_log.debug("shader '{}' compile failed: {}", desc.debug_name, info);
        glDeleteShader(slot.id);
        return {};
    }

    const std::uint32_t index = m_shaders.alloc(slot);
    const ShaderHandle handle{.index = index, .generation = m_shaders.slots[index].generation};
    glCheckErr("GlDevice::createShader");
    return ShaderRef{m_self, handle, destroyShaderThunk};
}

PipelineRef GlDevice::createPipeline(const PipelineDesc& desc) {
    ShaderSlot const* vs = m_shaders.get(desc.vertex_shader);
    ShaderSlot const* fs = m_shaders.get(desc.fragment_shader);
    if (vs == nullptr || fs == nullptr) {
        g_log.debug("pipeline '{}' references an invalid shader", desc.debug_name);
        return {};
    }

    PipelineSlot slot;
    slot.state = desc.state;
    slot.layout = desc.vertex_layout;
    slot.instance_layout = desc.instance_layout;

    slot.program = glCreateProgram();
    glAttachShader(slot.program, vs->id);
    glAttachShader(slot.program, fs->id);
    glLinkProgram(slot.program);

    GLint linked = GL_FALSE;
    glGetProgramiv(slot.program, GL_LINK_STATUS, &linked);
    if (linked == GL_FALSE) {
        GLint log_length = 0;
        glGetProgramiv(slot.program, GL_INFO_LOG_LENGTH, &log_length);
        std::string info(static_cast<std::size_t>(std::max(log_length, 1)), '\0');
        glGetProgramInfoLog(slot.program, log_length, nullptr, info.data());
        g_log.debug("pipeline '{}' link failed: {}", desc.debug_name, info);
        glDeleteProgram(slot.program);
        return {};
    }

    if (!validatePipelineProgram(slot.program, desc)) {
        glDeleteProgram(slot.program);
        return {};
    }

    if (vertexStreamsConflict(desc.vertex_layout, desc.instance_layout)) {
        g_log.debug("pipeline '{}' rejected: vertex layout and instance layout share a location", desc.debug_name);
        glDeleteProgram(slot.program);
        return {};
    }

    glCreateVertexArrays(1, &slot.vao);
    for (const VertexAttribute& attribute : desc.vertex_layout.attributes) {
        const std::uint32_t locations = locationCount(attribute.format);
        for (std::uint32_t row = 0; row < locations; ++row) {
            const std::uint32_t location = attribute.location + row;
            const std::uint32_t offset =
                attribute.offset + (row * componentCount(attribute.format) * static_cast<std::uint32_t>(sizeof(float)));
            glEnableVertexArrayAttrib(slot.vao, location);
            glVertexArrayAttribFormat(slot.vao, location, static_cast<GLint>(componentCount(attribute.format)),
                                      GL_FLOAT, GL_FALSE, offset);
            glVertexArrayAttribBinding(slot.vao, location, 0);
        }
    }

    // 实例流：同样的 location/format，但绑到 binding 1，步进改成"每实例一次"。
    for (const VertexAttribute& attribute : desc.instance_layout.attributes) {
        const std::uint32_t locations = locationCount(attribute.format);
        for (std::uint32_t row = 0; row < locations; ++row) {
            const std::uint32_t location = attribute.location + row;
            const std::uint32_t offset =
                attribute.offset + (row * componentCount(attribute.format) * static_cast<std::uint32_t>(sizeof(float)));
            glEnableVertexArrayAttrib(slot.vao, location);
            glVertexArrayAttribFormat(slot.vao, location, static_cast<GLint>(componentCount(attribute.format)),
                                      GL_FLOAT, GL_FALSE, offset);
            glVertexArrayAttribBinding(slot.vao, location, 1);
        }
    }
    if (!desc.instance_layout.attributes.empty()) {
        glVertexArrayBindingDivisor(slot.vao, 1, 1);
    }

    slot.push_size = desc.push_constant_size;
    if (slot.push_size > 0) {
        glCreateBuffers(1, &slot.push_ubo);
        glNamedBufferData(slot.push_ubo, static_cast<GLsizeiptr>(slot.push_size), nullptr, GL_DYNAMIC_DRAW);
    }

    const std::uint32_t index = m_pipelines.alloc(std::move(slot));
    const PipelineHandle handle{.index = index, .generation = m_pipelines.slots[index].generation};
    glCheckErr("GlDevice::createPipeline");
    return PipelineRef{m_self, handle, destroyPipelineThunk};
}

ComputePipelineRef GlDevice::createComputePipeline(const ComputePipelineDesc& desc) {
    ShaderSlot const* shader = m_shaders.get(desc.shader);
    if (shader == nullptr) {
        g_log.error("compute pipeline '{}' references an invalid shader", desc.debug_name);
        return {};
    }
    // 阶段不匹配时 glLinkProgram 只会给一句含糊的错误；先按阶段拒绝，
    // 作者能直接看出是 createShader 传错了 stage，而不是去猜链接日志。
    if (shader->stage != ShaderStage::Compute) {
        g_log.error("compute pipeline '{}' requires a Compute shader", desc.debug_name);
        return {};
    }

    ComputePipelineSlot slot;
    slot.push_size = desc.push_constant_size;
    slot.program = glCreateProgram();
    if (slot.program == 0) {
        g_log.error("compute pipeline '{}': glCreateProgram failed", desc.debug_name);
        return {};
    }

    glAttachShader(slot.program, shader->id);
    glLinkProgram(slot.program);

    GLint linked = GL_FALSE;
    glGetProgramiv(slot.program, GL_LINK_STATUS, &linked);
    if (linked == GL_FALSE) {
        GLint log_length = 0;
        glGetProgramiv(slot.program, GL_INFO_LOG_LENGTH, &log_length);
        std::string info(static_cast<std::size_t>(std::max(log_length, 1)), '\0');
        glGetProgramInfoLog(slot.program, log_length, nullptr, info.data());
        g_log.error("compute pipeline '{}' link failed: {}", desc.debug_name, info);
        glDeleteProgram(slot.program);
        return {};
    }

    // push constant 与图形管线是同一套落法：一块 GL_DYNAMIC_DRAW 的 UBO，
    // 绑定点是 uniform block 的 globalBinding(0, 2)。
    // 放在管线里而不是设备里，是因为每个 program 的块大小可以不同。
    if (slot.push_size > 0) {
        glCreateBuffers(1, &slot.push_ubo);
        glNamedBufferData(slot.push_ubo, static_cast<GLsizeiptr>(slot.push_size), nullptr, GL_DYNAMIC_DRAW);
    }

    const std::uint32_t index = m_compute_pipelines.alloc(slot);
    const ComputePipelineHandle handle{.index = index, .generation = m_compute_pipelines.slots[index].generation};
    glCheckErr("GlDevice::createComputePipeline");
    return ComputePipelineRef{m_self, handle, destroyComputePipelineThunk};
}

namespace {

// 已链接程序里一个"活跃顶点输入"的形状。
// components 是每个 location 的分量数；locations 是它占几个 location
// （矩阵占 n 个，每个 location 一行）。
struct ActiveInput {
    int components = 0;
    int locations = 0;
};

ActiveInput inputShape(GLenum type) {
    switch (type) {
        case GL_FLOAT:
            return {.components = 1, .locations = 1};
        case GL_FLOAT_VEC2:
            return {.components = 2, .locations = 1};
        case GL_FLOAT_VEC3:
            return {.components = 3, .locations = 1};
        case GL_FLOAT_VEC4:
            return {.components = 4, .locations = 1};
        case GL_FLOAT_MAT2:
            return {.components = 2, .locations = 2};
        case GL_FLOAT_MAT3:
            return {.components = 3, .locations = 3};
        case GL_FLOAT_MAT4:
            return {.components = 4, .locations = 4};
        default:
            return {};
    }
}

const char* inputTypeName(int components) {
    switch (components) {
        case 1:
            return "float";
        case 2:
            return "vec2";
        case 3:
            return "vec3";
        case 4:
            return "vec4";
        default:
            return "?";
    }
}

}  // namespace

bool GlDevice::validatePipelineProgram(std::uint32_t program, const PipelineDesc& desc) {
    bool ok = true;

    // ---- 1) 顶点输入 ----
    // 两边的形状都收集出来再比：布局声明了什么、着色器实际用了什么。
    std::unordered_map<int, ActiveInput> used;
    GLint attribute_count = 0;
    glGetProgramiv(program, GL_ACTIVE_ATTRIBUTES, &attribute_count);
    for (GLint i = 0; i < attribute_count; ++i) {
        char name[128] = {};
        GLsizei length = 0;
        GLint array_size = 0;
        GLenum type = 0;
        glGetActiveAttrib(program, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name)), &length, &array_size,
                          &type, name);
        const GLint location = glGetAttribLocation(program, name);
        if (location < 0) {
            continue;
        }
        const ActiveInput shape = inputShape(type);
        if (shape.components == 0) {
            // 非浮点输入（整数属性等）不在引擎约定范围内，跳过而不是误判。
            continue;
        }
        used.emplace(static_cast<int>(location), shape);
    }

    std::unordered_map<int, int> declared;  // location -> 每个 location 的分量数
    // 顶点流与实例流共用同一套 location 编号，所以两边都要算进来，
    // 否则实例属性会被当成"布局里没有"而误拒。
    for (const VertexLayout* layout : {&desc.vertex_layout, &desc.instance_layout}) {
        for (const VertexAttribute& attribute : layout->attributes) {
            const int components = static_cast<int>(componentCount(attribute.format));
            const int locations = static_cast<int>(locationCount(attribute.format));
            for (int row = 0; row < locations; ++row) {
                declared[static_cast<int>(attribute.location) + row] = components;
            }
        }
    }

    for (const auto& [location, components] : declared) {
        const auto it = used.find(location);
        if (it == used.end()) {
            // 着色器把这个输入优化掉了：无害，只是多传了一点数据。
            continue;
        }
        if (it->second.components != components) {
            g_log.debug("pipeline '{}' rejected: vertex attribute {} is {} in the layout but {} in the shader",
                        desc.debug_name, location, inputTypeName(components), inputTypeName(it->second.components));
            ok = false;
        }
    }

    int unused = 0;
    for (const auto& [location, shape] : used) {
        if (!declared.contains(location)) {
            // 着色器要读一个布局里没有的输入：读到的是上一次绘制的残留，必须拒绝。
            g_log.debug(
                "pipeline '{}' rejected: shader reads vertex attribute {} ({}) but the layout "
                "does not provide it",
                desc.debug_name, location, inputTypeName(shape.components));
            ok = false;
        }
    }
    for (const auto& [location, components] : declared) {
        if (!used.contains(location)) {
            ++unused;
        }
    }
    if (unused > 0) {
        g_log.debug("pipeline '{}' warning: layout declares {} vertex attribute(s) the shader does not use",
                    desc.debug_name, unused);
    }

    // ---- 2) push constant ----
    // Vulkan 侧它是 push constant；GL 侧由引擎落成一个 UBO，绑在 uniform block 索引 2
    // （这是引擎的约定，所以 GL 分支的着色器要把这个块声明成 binding = 2）。
    // 这里只做对账，不改写着色器声明的东西——绑定号写错属于作者的错误，不替它修。
    const auto push_index = static_cast<GLuint>(globalBinding(0, 2));
    GLint push_block_size = -1;
    GLint block_count = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &block_count);
    for (GLint i = 0; i < block_count; ++i) {
        GLint binding = 0;
        GLint size = 0;
        glGetActiveUniformBlockiv(program, static_cast<GLuint>(i), GL_UNIFORM_BLOCK_BINDING, &binding);
        glGetActiveUniformBlockiv(program, static_cast<GLuint>(i), GL_UNIFORM_BLOCK_DATA_SIZE, &size);
        if (std::cmp_equal(binding, push_index)) {
            push_block_size = size;
        }
    }

    if (push_block_size >= 0) {
        if (desc.push_constant_size == 0) {
            // 着色器要读 push constant，但引擎没给这块数据留位置。
            g_log.debug(
                "pipeline '{}' rejected: shader reads a push constant block of {} byte(s) but "
                "push_constant_size is 0",
                desc.debug_name, push_block_size);
            ok = false;
        } else if (std::cmp_greater(push_block_size, desc.push_constant_size)) {
            // 块比声明的范围大：多出来的部分读到的是 UBO 之外的内存。
            g_log.debug(
                "pipeline '{}' rejected: push constant size mismatch (declared {}, shader block "
                "is {})",
                desc.debug_name, desc.push_constant_size, push_block_size);
            ok = false;
        } else if (std::cmp_less(push_block_size, desc.push_constant_size)) {
            g_log.debug(
                "pipeline '{}' warning: push constant size {} exceeds the shader block {}; the "
                "extra bytes are unused",
                desc.debug_name, desc.push_constant_size, push_block_size);
        }
    } else if (desc.push_constant_size > 0) {
        g_log.debug(
            "pipeline '{}' warning: push_constant_size is {} but the shader declares no uniform "
            "block for it",
            desc.debug_name, desc.push_constant_size);
    }

    return ok;
}

CommandBufferRef GlDevice::createCommandBuffer() {
    CommandBufferSlot slot;
    slot.object = std::make_unique<GlCommandBuffer>(*this);
    const std::uint32_t index = m_command_buffers.alloc(std::move(slot));
    const CommandBufferHandle handle{.index = index, .generation = m_command_buffers.slots[index].generation};
    return CommandBufferRef{m_self, handle, destroyCommandBufferThunk};
}

ICommandBuffer& GlDevice::commandBuffer(CommandBufferHandle handle) {
    if (CommandBufferSlot const* slot = m_command_buffers.get(handle); (slot != nullptr) && (slot->object != nullptr)) {
        return *slot->object;
    }

    // 无效句柄：退回本帧主缓冲（与 Vulkan 后端语义一致）。
    g_log.error("commandBuffer(): 无效的命令缓冲句柄，已退回本帧主缓冲");
    return frameCommandBuffer();
}

void GlDevice::destroyBuffer(BufferHandle handle) {
    if (BufferSlot* slot = m_buffers.get(handle); slot != nullptr) {
        glDeleteBuffers(1, &slot->id);
        slot->id = 0;
        m_buffers.release(handle);
    }
}

void GlDevice::destroyTexture(TextureHandle handle) {
    if (TextureSlot* slot = m_textures.get(handle); slot != nullptr) {
        // 引用这张贴图的 FBO 现在都悬空了：整表作废重建，
        // 比维护"每个 FBO 依赖谁"便宜，而且离屏渲染的 FBO 数量本来就很少。
        releaseFramebuffers();
        glDeleteTextures(1, &slot->id);
        slot->id = 0;
        glDeleteSamplers(1, &slot->sampler);
        slot->sampler = 0;
        m_textures.release(handle);
    }
}

void GlDevice::destroyShader(ShaderHandle handle) {
    if (ShaderSlot* slot = m_shaders.get(handle); slot != nullptr) {
        glDeleteShader(slot->id);
        slot->id = 0;
        m_shaders.release(handle);
    }
}

void GlDevice::destroyPipeline(PipelineHandle handle) {
    if (PipelineSlot* slot = m_pipelines.get(handle); slot != nullptr) {
        glDeleteProgram(slot->program);
        glDeleteVertexArrays(1, &slot->vao);
        if (slot->push_ubo != 0) {
            glDeleteBuffers(1, &slot->push_ubo);
        }
        slot->program = 0;
        slot->vao = 0;
        slot->push_ubo = 0;
        m_pipelines.release(handle);
    }
}

void GlDevice::destroyComputePipeline(ComputePipelineHandle handle) {
    if (ComputePipelineSlot* slot = m_compute_pipelines.get(handle); slot != nullptr) {
        // 立即删除 program：Ref 析构与显式 destroy 都走这里，不延迟到帧末。
        glDeleteProgram(slot->program);
        if (slot->push_ubo != 0) {
            glDeleteBuffers(1, &slot->push_ubo);
        }
        slot->program = 0;
        slot->push_ubo = 0;
        m_compute_pipelines.release(handle);
    }
}

void GlDevice::destroyCommandBuffer(CommandBufferHandle handle) {
    if (CommandBufferSlot* slot = m_command_buffers.get(handle); slot != nullptr) {
        slot->object.reset();
        m_command_buffers.release(handle);
    }
}

void GlDevice::updateBuffer(BufferHandle handle, std::uint64_t offset, std::span<const std::byte> data) {
    BufferSlot const* slot = m_buffers.get(handle);
    if (slot == nullptr) {
        return;
    }
    glNamedBufferSubData(slot->id, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.size()), data.data());
    glCheckErr("GlDevice::updateBuffer");
}

void GlDevice::updateTexture(TextureHandle handle, std::uint32_t layer, std::uint32_t mip_level,
                             std::span<const std::byte> data) {
    TextureSlot const* slot = m_textures.get(handle);
    if (slot == nullptr) {
        return;
    }
    // 上传时按 1 层一块调用，尺寸由 mip 层级反推。
    GLint width = 0;
    GLint height = 0;
    glGetTextureLevelParameteriv(slot->id, static_cast<GLint>(mip_level), GL_TEXTURE_WIDTH, &width);
    glGetTextureLevelParameteriv(slot->id, static_cast<GLint>(mip_level), GL_TEXTURE_HEIGHT, &height);
    glTextureSubImage3D(slot->id, static_cast<GLint>(mip_level), 0, 0, static_cast<GLint>(layer), width, height, 1,
                        toGlFormat(slot->format), toGlType(slot->format), data.data());
    glCheckErr("GlDevice::updateTexture");
}

void GlDevice::updateTextureRegion(TextureHandle handle, std::uint32_t layer, std::uint32_t x, std::uint32_t y,
                                   std::uint32_t width, std::uint32_t height, std::span<const std::byte> pixels,
                                   std::uint32_t row_pitch) {
    TextureSlot const* slot = m_textures.get(handle);
    if (slot == nullptr || width == 0 || height == 0) {
        return;
    }
    if (pixels.empty()) {
        g_log.error("updateTextureRegion(): 像素数据为空，已忽略");
        return;
    }

    // 官方 imgui_impl_opengl3 在 UpdateTexture() 里做的就是这件事：临时改两个
    // GL_UNPACK 状态、传完恢复。不恢复的话，后面任何 glTexImage* 都会沿用这里的
    // 行宽假设，症状是"某张贴图突然斜了"——很难联想到是 UI 留下的状态。
    GLint last_row_length = 0;
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &last_row_length);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    // GL_UNPACK_ROW_LENGTH 的单位是像素，不是字节。
    glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(row_pitch / 4U));

    glTextureSubImage3D(slot->id, 0, static_cast<GLint>(x), static_cast<GLint>(y), static_cast<GLint>(layer),
                        static_cast<GLsizei>(width), static_cast<GLsizei>(height), 1, toGlFormat(slot->format),
                        toGlType(slot->format), pixels.data());

    glPixelStorei(GL_UNPACK_ROW_LENGTH, last_row_length);
    glCheckErr("GlDevice::updateTextureRegion");
}

void GlDevice::readBuffer(BufferHandle handle, std::uint64_t offset, std::span<std::byte> out) {
    BufferSlot* slot = m_buffers.get(handle);
    if (slot == nullptr) {
        g_log.error("readBuffer(): 无效的缓冲句柄，已忽略");
        return;
    }
    if (out.empty()) {
        g_log.error("readBuffer(): 输出 span 为空，已忽略");
        return;
    }
    // 先比 offset 再比剩余长度：写成 offset + out.size() 既有溢出风险，
    // 也会把越界读误判成"刚好装得下"。
    if (offset > slot->size || out.size() > slot->size - offset) {
        g_log.error("readBuffer(): offset {} 加上 {} 字节超出缓冲大小 {}，已忽略", offset, out.size(), slot->size);
        return;
    }

    // glGetBufferSubData 只接受少数几个 target，而元素缓冲的绑定又属于当前 VAO 的状态；
    // 借道 GL_COPY_READ_BUFFER 来读：任何用途的 buffer 都能读，也不会顺走正在用的绑定。
    glBindBuffer(GL_COPY_READ_BUFFER, slot->id);
    // 这个调用本身会等 GPU 把之前的写入完成，GL 侧没有单独的"等待"接口。
    glGetBufferSubData(GL_COPY_READ_BUFFER, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(out.size()),
                       out.data());
    glCheckErr("GlDevice::readBuffer");
}

void GlDevice::generateMipmaps(TextureHandle handle) {
    TextureSlot const* slot = m_textures.get(handle);
    if (slot == nullptr || slot->mip_levels <= 1) {
        return;
    }
    // GL 4.6 的 DSA 版本：整条 mip 链由驱动一次性生成。
    glGenerateTextureMipmap(slot->id);
    glCheckErr("GlDevice::generateMipmaps");
}

bool GlDevice::beginFrame() {
    if (m_context == nullptr) {
        return false;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, static_cast<GLsizei>(frameWidth()), static_cast<GLsizei>(frameHeight()));
    glDisable(GL_SCISSOR_TEST);
    m_frame_commands->begin();
    glCheckErr("GlDevice::beginFrame");
    return true;
}

GLuint GlDevice::framebufferFor(TextureHandle color, TextureHandle depth) {
    TextureSlot const* color_slot = textureSlot(color);
    if (color_slot == nullptr) {
        return 0;
    }
    TextureSlot const* depth_slot = depth.valid() ? textureSlot(depth) : nullptr;

    // 句柄的下标与代号一起进 key：句柄会被回收，只用下标会串到别的贴图上。
    std::uint64_t key = color.index;
    key = (key << 16U) ^ color.generation;
    if (depth_slot != nullptr) {
        key = (key << 32U) ^ (static_cast<std::uint64_t>(depth.index) << 16U) ^ depth.generation;
    }

    if (auto const it = m_framebuffers.find(key); it != m_framebuffers.end()) {
        return it->second;
    }

    GLuint fbo = 0;
    glCreateFramebuffers(1, &fbo);
    // 数组贴图当作图层 0 的 2D 附件（约定见 rhi.hpp 的 beginRenderPass 注释）。
    glNamedFramebufferTexture(fbo, GL_COLOR_ATTACHMENT0, color_slot->id, 0);
    if (depth_slot != nullptr) {
        glNamedFramebufferTexture(fbo, GL_DEPTH_ATTACHMENT, depth_slot->id, 0);
    }
    const GLenum status = glCheckNamedFramebufferStatus(fbo, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        g_log.debug("render target incomplete (0x{:x}): {}x{}", status, color_slot->width, color_slot->height);
        glDeleteFramebuffers(1, &fbo);
        return 0;
    }

    m_framebuffers.emplace(key, fbo);
    return fbo;
}

void GlDevice::releaseFramebuffers() {
    for (const auto& [key, fbo] : m_framebuffers) {
        (void)key;
        glDeleteFramebuffers(1, &fbo);
    }
    m_framebuffers.clear();
}

bool GlDevice::captureFrame(std::vector<std::byte>& out, std::uint32_t& width, std::uint32_t& height) {
    const std::uint32_t frame_width = frameWidth();
    const std::uint32_t frame_height = frameHeight();
    if (frame_width == 0 || frame_height == 0) {
        return false;
    }
    width = frame_width;
    height = frame_height;
    const auto gl_width = static_cast<GLsizei>(frame_width);
    const auto gl_height = static_cast<GLsizei>(frame_height);
    out.resize(static_cast<std::size_t>(frame_width) * static_cast<std::size_t>(frame_height) * 4U);
    // 从默认帧缓冲读：此时还停在 endFrame() 之前，内容就是这一帧画完的结果。
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    // 行序是"从下往上"，由调用方决定要不要翻转（PNG 存的是从上往下）。
    glReadPixels(0, 0, gl_width, gl_height, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    glCheckErr("GlDevice::captureFrame");
    return true;
}
void GlDevice::endFrame() {
    glCheckErr("GlDevice::endFrame");
    if (m_sdl_window != nullptr) {
        SDL_GL_SwapWindow(m_sdl_window);
    }
}

ICommandBuffer& GlDevice::frameCommandBuffer() {
    return *m_frame_commands;
}

void GlDevice::submit(ICommandBuffer& commands) {
    // GL 没有"提交"这个动作：命令在录制时就执行完了，所以这里只保证缓冲被正确结束。
    // 这条调用在 GL 后端不提供任何顺序或可见性保证——跨后端代码不要依赖它做同步。
    commands.end();
}

void GlDevice::waitIdle() {
    glFinish();
    glCheckErr("GlDevice::waitIdle");
}

bool GlDevice::setVsync(bool vsync) {
    if (m_sdl_window == nullptr || m_context == nullptr) {
        return false;
    }
    // 交换间隔属于上下文状态，可以在任意时刻改；驱动没有 WGL_EXT_swap_control 时会失败。
    return SDL_GL_SetSwapInterval(vsync ? 1 : 0);
}

std::uint32_t GlDevice::frameWidth() const noexcept {
    return m_window != nullptr ? static_cast<std::uint32_t>(m_window->width()) : 0;
}

std::uint32_t GlDevice::frameHeight() const noexcept {
    return m_window != nullptr ? static_cast<std::uint32_t>(m_window->height()) : 0;
}

void GlDevice::applyPipelineState(const PipelineSlot& pipeline) {
    const GraphicsPipelineState& state = pipeline.state;

    if (state.depth_stencil.depth_test) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(toGlCompare(state.depth_stencil.depth_compare));
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDepthMask(state.depth_stencil.depth_write ? GL_TRUE : GL_FALSE);

    if (state.blend.enabled) {
        glEnable(GL_BLEND);
        glBlendFuncSeparate(toGlBlendFactor(state.blend.src_color), toGlBlendFactor(state.blend.dst_color),
                            toGlBlendFactor(state.blend.src_alpha), toGlBlendFactor(state.blend.dst_alpha));
        glBlendEquationSeparate(toGlBlendOp(state.blend.color_op), toGlBlendOp(state.blend.alpha_op));
    } else {
        glDisable(GL_BLEND);
    }
    const std::uint32_t write_mask = state.blend.write_mask;
    glColorMask(static_cast<GLboolean>((write_mask & 0x1U) != 0), static_cast<GLboolean>((write_mask & 0x2U) != 0),
                static_cast<GLboolean>((write_mask & 0x4U) != 0), static_cast<GLboolean>((write_mask & 0x8U) != 0));

    if (state.rasterizer.cull_mode == CullMode::None) {
        glDisable(GL_CULL_FACE);
    } else {
        glEnable(GL_CULL_FACE);
        glCullFace(state.rasterizer.cull_mode == CullMode::Back ? GL_BACK : GL_FRONT);
        glFrontFace(state.rasterizer.front_face == FrontFace::Clockwise ? GL_CW : GL_CCW);
    }

    glPolygonMode(GL_FRONT_AND_BACK, state.rasterizer.wireframe ? GL_LINE : GL_FILL);

    if (state.rasterizer.depth_bias_constant != 0.0F || state.rasterizer.depth_bias_slope != 0.0F) {
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(state.rasterizer.depth_bias_slope, state.rasterizer.depth_bias_constant);
    } else {
        glDisable(GL_POLYGON_OFFSET_FILL);
    }
}

void GlDevice::bindPipelineLayout(const PipelineSlot& pipeline) {
    glUseProgram(pipeline.program);
    glBindVertexArray(pipeline.vao);
    if (pipeline.push_ubo != 0) {
        glBindBufferBase(GL_UNIFORM_BUFFER, globalBinding(0, 2), pipeline.push_ubo);
    }
}

// =============================================================================
// GlCommandBuffer
// =============================================================================

void GlCommandBuffer::begin() {
    m_pipeline = PipelineHandle{};
    m_compute_pipeline = ComputePipelineHandle{};
    m_compute_pipeline_bound = false;
}

void GlCommandBuffer::bindPipeline(PipelineHandle pipeline) {
    PipelineSlot const* slot = m_device.pipelineSlot(pipeline);
    if (slot == nullptr) {
        return;
    }
    m_pipeline = pipeline;
    // 图形管线接管当前 program 后，push constant 也要回到图形管线那块 UBO。
    m_compute_pipeline_bound = false;
    mc::GlDevice::applyPipelineState(*slot);
    mc::GlDevice::bindPipelineLayout(*slot);
    // 换管线会切 VAO，之前绑在旧 VAO 上的实例 buffer 需要重新绑到新 VAO。
    if (m_instance_buffer.index != 0) {
        bindInstanceBuffer(m_instance_buffer, m_instance_offset);
    }
}

void GlCommandBuffer::bindVertexBuffer(BufferHandle buffer, std::uint64_t offset) {
    BufferSlot const* slot = m_device.bufferSlot(buffer);
    PipelineSlot const* pipeline = m_device.pipelineSlot(m_pipeline);
    if (slot == nullptr || pipeline == nullptr) {
        return;
    }
    glVertexArrayVertexBuffer(pipeline->vao, 0, slot->id, static_cast<GLintptr>(offset),
                              static_cast<GLsizei>(pipeline->layout.stride));
}

void GlCommandBuffer::bindInstanceBuffer(BufferHandle buffer, std::uint64_t offset) {
    m_instance_buffer = buffer;
    m_instance_offset = offset;

    BufferSlot const* slot = m_device.bufferSlot(buffer);
    PipelineSlot const* pipeline = m_device.pipelineSlot(m_pipeline);
    if (slot == nullptr || pipeline == nullptr || pipeline->instance_layout.stride == 0) {
        return;
    }
    glVertexArrayVertexBuffer(pipeline->vao, 1, slot->id, static_cast<GLintptr>(offset),
                              static_cast<GLsizei>(pipeline->instance_layout.stride));
}

void GlCommandBuffer::bindIndexBuffer(BufferHandle buffer, bool wide_indices, std::uint64_t offset) {
    BufferSlot const* slot = m_device.bufferSlot(buffer);
    PipelineSlot const* pipeline = m_device.pipelineSlot(m_pipeline);
    if (slot == nullptr || pipeline == nullptr) {
        return;
    }
    glVertexArrayElementBuffer(pipeline->vao, slot->id);
    m_index_type = wide_indices ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
    m_index_offset = offset;
}

void GlCommandBuffer::bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) {
    BufferSlot const* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        return;
    }
    glBindBufferBase(GL_UNIFORM_BUFFER, binding, slot->id);
}

void GlCommandBuffer::bindTexture(TextureHandle texture, std::uint32_t binding) {
    TextureSlot const* slot = m_device.textureSlot(texture);
    if (slot == nullptr) {
        return;
    }
    glBindTextureUnit(binding, slot->id);
    // SPIR-V 的采样器是独立资源：只绑纹理的话，驱动要么沿用这个单元上次的采样器对象，
    // 要么回落到纹理自带参数——两条都不确定。这里把纹理自己的采样器对象一并绑上。
    glBindSampler(binding, slot->sampler);
}

void GlCommandBuffer::bindStorageBuffer(BufferHandle buffer, std::uint32_t binding, std::uint64_t offset) {
    // binding 是 set 2 内的编号；GL 侧直接用 set * 16 + binding 当绑定点，
    // 和 rhi.hpp 里写的 layout(binding = 32) 对应。
    if (binding >= 8) {
        g_log.error("bindStorageBuffer(): binding {} 超出 set 2 的 0..7 范围，已忽略", binding);
        return;
    }
    BufferSlot* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        g_log.error("bindStorageBuffer(): 无效的缓冲句柄，已忽略");
        return;
    }
    // 拿普通顶点/索引缓冲当 SSBO 绑定，GL 不一定报错，但写入位置由驱动决定；
    // 在绑定处拒绝，问题就会停在"作者忘了加 Storage"这一层，而不是变成花屏。
    if (!hasFlag(slot->usage, BufferUsage::Storage)) {
        g_log.error("bindStorageBuffer(): 缓冲不是以 BufferUsage::Storage 创建的，已忽略这次绑定");
        return;
    }
    // offset == size 会让范围长度为 0，GL 会报 INVALID_VALUE；一并挡掉。
    if (offset >= slot->size) {
        g_log.error("bindStorageBuffer(): offset {} 超出缓冲大小 {}，已忽略", offset, slot->size);
        return;
    }
    glBindBufferRange(GL_SHADER_STORAGE_BUFFER, globalBinding(2, binding), slot->id, static_cast<GLintptr>(offset),
                      static_cast<GLsizeiptr>(slot->size - offset));
}

void GlCommandBuffer::bindComputePipeline(ComputePipelineHandle pipeline) {
    ComputePipelineSlot const* slot = m_device.computePipelineSlot(pipeline);
    if (slot == nullptr) {
        g_log.error("bindComputePipeline(): 无效的计算管线句柄，已忽略");
        return;
    }
    m_compute_pipeline = pipeline;
    m_compute_pipeline_bound = true;
    // 计算管线的 push constant 也落在 globalBinding(0, 2) 上。
    // program 留到 dispatch 再 glUseProgram：bind 只负责记录，避免中途切 program
    // 影响同一帧里随后的图形绘制。
    if (slot->push_ubo != 0) {
        glBindBufferBase(GL_UNIFORM_BUFFER, globalBinding(0, 2), slot->push_ubo);
    }
}

void GlCommandBuffer::dispatch(std::uint32_t group_count_x, std::uint32_t group_count_y, std::uint32_t group_count_z) {
    ComputePipelineSlot const* pipeline = m_device.computePipelineSlot(m_compute_pipeline);
    if (pipeline == nullptr) {
        g_log.error("dispatch(): 当前没有绑定计算管线，已忽略");
        return;
    }
    glUseProgram(pipeline->program);
    glDispatchCompute(group_count_x, group_count_y, group_count_z);
}

void GlCommandBuffer::memoryBarrier(MemoryBarrierKind kind) {
    switch (kind) {
        case MemoryBarrierKind::ComputeToGraphics:
            // dispatch 写完 SSBO 后，顶点读取、索引读取、间接绘制参数、
            // UBO 与纹理取样都可能立刻读它；只挂一半 bit 会出现"有时候是旧数据"。
            glMemoryBarrier(GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT | GL_ELEMENT_ARRAY_BARRIER_BIT | GL_COMMAND_BARRIER_BIT |
                            GL_SHADER_STORAGE_BARRIER_BIT | GL_UNIFORM_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
            break;
        case MemoryBarrierKind::GraphicsToCompute:
            // 反方向：图形/传输刚写完的 SSBO、顶点数据与纹理，下一条 dispatch 要看见。
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT |
                            GL_TEXTURE_UPDATE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            break;
    }
}

void GlCommandBuffer::pushConstants(std::span<const std::byte> data) {
    // 图形与计算的 push constant 在 GL 侧是两块独立的 UBO，这里按"最后绑的是
    // 哪类管线"选一块写。两份都写看似保险，实则会互相覆盖，出错时更难查。
    GLuint ubo = 0;
    std::uint32_t capacity = 0;
    if (m_compute_pipeline_bound) {
        ComputePipelineSlot const* pipeline = m_device.computePipelineSlot(m_compute_pipeline);
        if (pipeline != nullptr) {
            ubo = pipeline->push_ubo;
            capacity = pipeline->push_size;
        }
    } else {
        PipelineSlot const* pipeline = m_device.pipelineSlot(m_pipeline);
        if (pipeline != nullptr) {
            ubo = pipeline->push_ubo;
            capacity = pipeline->push_size;
        }
    }
    if (ubo == 0) {
        return;
    }
    // 多出来的字节没有落点，截断而不是写穿 UBO。
    const std::size_t size = std::min<std::size_t>(data.size(), capacity);
    if (size == 0) {
        return;
    }
    glNamedBufferSubData(ubo, 0, static_cast<GLsizeiptr>(size), data.data());
}

void GlCommandBuffer::clearColorAndDepth(const float color[4], float depth) {
    // 清屏必须无视此前留下的着色状态：深度写在 UI 那种 depth_write=false 的管线之后
    // 会一直是关的（glClear 尊重 glDepthMask），裁剪框还开着就只清了一小块。
    // 症状是深度缓冲留着上一帧的内容，转动视角时旧几何把新几何挡掉——"画面闪烁、
    // 转几下地形就消失了"。这里临时全部放开，清完再还原。
    GLboolean depth_mask = GL_TRUE;
    GLboolean color_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    const GLboolean scissor_was_on = glIsEnabled(GL_SCISSOR_TEST);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
    glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);

    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);

    glClearColor(color[0], color[1], color[2], color[3]);
    glClearDepth(depth);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glDepthMask(depth_mask);
    glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
    if (scissor_was_on == GL_TRUE) {
        glEnable(GL_SCISSOR_TEST);
    }
}

void GlCommandBuffer::beginRenderPass(TextureHandle color, TextureHandle depth) {
    // 空的颜色句柄 = 默认 framebuffer（窗口/后备缓冲）。
    // 场景层里"画到屏幕上"就是这么表达的：pass 不传目标，继承帧的目标（空）。
    if (!color.valid()) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, static_cast<GLsizei>(m_device.frameWidth()), static_cast<GLsizei>(m_device.frameHeight()));
        m_target_height = m_device.frameHeight();
        m_in_render_pass = true;
        return;
    }

    TextureSlot const* color_slot = m_device.textureSlot(color);
    if (color_slot == nullptr || !hasFlag(color_slot->usage, TextureUsage::RenderTarget)) {
        g_log.debug("beginRenderPass: color texture is not a render target");
        return;
    }
    TextureSlot const* depth_slot = depth.valid() ? m_device.textureSlot(depth) : nullptr;
    if (depth.valid() && (depth_slot == nullptr || !hasFlag(depth_slot->usage, TextureUsage::DepthTarget))) {
        g_log.debug("beginRenderPass: depth texture is not a depth target");
        return;
    }
    if (depth_slot != nullptr && (depth_slot->width != color_slot->width || depth_slot->height != color_slot->height)) {
        // 尺寸不一致是作者的错，且各驱动处理不一——直接拒绝，别画出一半的帧。
        g_log.debug("beginRenderPass: color {}x{} and depth {}x{} size mismatch", color_slot->width, color_slot->height,
                    depth_slot->width, depth_slot->height);
        return;
    }

    const GLuint fbo = m_device.framebufferFor(color, depth);
    if (fbo == 0) {
        return;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, static_cast<GLsizei>(color_slot->width), static_cast<GLsizei>(color_slot->height));
    m_target_height = color_slot->height;
    m_in_render_pass = true;
}

void GlCommandBuffer::endRenderPass() {
    if (!m_in_render_pass) {
        return;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, static_cast<GLsizei>(m_device.frameWidth()), static_cast<GLsizei>(m_device.frameHeight()));
    m_target_height = m_device.frameHeight();
    m_in_render_pass = false;
}

void GlCommandBuffer::setViewport(float x, float y, float width, float height, float min_depth, float max_depth) {
    // 引擎约定 (x, y) 是左上角、y 向下。glClipControl(GL_UPPER_LEFT) 只把裁剪空间到
    // 窗口空间的方向翻了过来，**视口的 y 偏移仍按窗口坐标的左下角为原点**，所以这里
    // 要再换算一次，否则 y 越大画面越靠上。
    const auto flipped_y = static_cast<GLint>(static_cast<float>(m_target_height) - y - height);
    glViewport(static_cast<GLint>(x), flipped_y, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    glDepthRange(min_depth, max_depth);
}

void GlCommandBuffer::setScissor(std::int32_t x, std::int32_t y, std::uint32_t width, std::uint32_t height) {
    glEnable(GL_SCISSOR_TEST);
    // 引擎约定 (x, y) 是左上角；glScissor 恒按左下角解释，这里做一次换算。
    const auto flipped_y = static_cast<GLint>(m_target_height) - static_cast<GLint>(y) - static_cast<GLint>(height);
    glScissor(x, flipped_y, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
}

void GlCommandBuffer::draw(std::uint32_t vertex_count, std::uint32_t instance_count, std::uint32_t first_vertex,
                           std::uint32_t first_instance) {
    glDrawArraysInstancedBaseInstance(GL_TRIANGLES, static_cast<GLint>(first_vertex),
                                      static_cast<GLsizei>(vertex_count), static_cast<GLsizei>(instance_count),
                                      first_instance);
}

void GlCommandBuffer::drawIndexed(std::uint32_t index_count, std::uint32_t instance_count, std::uint32_t first_index,
                                  std::int32_t vertex_offset, std::uint32_t first_instance) {
    // 以前这里无条件 while(glGetError()) 清空错误队列；那会在 debug 关闭时也调 glGetError，
    // 还会在 debug 打开时把真正的错误静默吞掉。现在唯一读错误队列的地方是 glCheckErr（debug 门控）。
    const std::uint32_t index_size = (m_index_type == GL_UNSIGNED_INT) ? 4U : 2U;
    const std::uint64_t byte_offset = m_index_offset + (static_cast<std::uint64_t>(first_index) * index_size);
    glDrawElementsInstancedBaseVertexBaseInstance(
        GL_TRIANGLES, static_cast<GLsizei>(index_count), m_index_type,
        // NOLINTNEXTLINE(performance-no-int-to-ptr) GL 的索引偏移只能是 void*，没有整数重载
        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(byte_offset)), static_cast<GLsizei>(instance_count),
        vertex_offset, first_instance);
}

void GlCommandBuffer::drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset, std::uint32_t draw_count,
                                          std::uint32_t stride) {
    BufferSlot const* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        return;
    }
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, slot->id);
    // 索引类型跟着 bindIndexBuffer 走：之前写死 GL_UNSIGNED_INT，遇到 uint16 索引
    // 会把索引缓冲读成两倍长，画出来是乱码。
    glMultiDrawElementsIndirect(GL_TRIANGLES, m_index_type,
                                // NOLINTNEXTLINE(performance-no-int-to-ptr) 同 drawIndexed，GL 只给 void*
                                reinterpret_cast<const void*>(static_cast<std::uintptr_t>(offset)),
                                static_cast<GLsizei>(draw_count), static_cast<GLsizei>(stride));
}

// =============================================================================
// 工厂
// =============================================================================

bool isOpenGlAvailable() noexcept {
    return true;  // 桌面/GLES 都至少有一个可用的 GL
}

Expected<std::shared_ptr<IDevice>> createOpenGlDevice(const DeviceDesc& desc) {
    // 隐式前提：窗口必须以 WindowDesc::GraphicsApi::OpenGL 创建，
    // 否则 SDL 不会为它建 GL 上下文，SDL_GL_CreateContext 会失败。
    if (desc.window == nullptr || desc.window->nativeHandle() == nullptr) {
        return failAs<std::shared_ptr<IDevice>>("createDevice(OpenGL) requires a valid window");
    }

    auto device = std::make_shared<GlDevice>(desc);
    if (device->info().name.empty()) {
        return failAs<std::shared_ptr<IDevice>>("OpenGL device creation failed");
    }
    device->setSelf(device);  // 供 Ref 回查设备
    return device;
}

// =============================================================================
// 注册
//
// 静态初始化期往注册表里塞一条。这依赖 mc-rhi 用 WHOLE_ARCHIVE 链接本库：
// 这个 TU 里没有别的符号被外部引用，普通链接会把整个 .obj 丢掉，注册也就不会跑。
// =============================================================================

namespace {

const bool g_backendRegistrar = []() noexcept {
    return detail::registerBackend(detail::BackendEntry{
        .backend = Backend::OpenGL,
        .available = &isOpenGlAvailable,
        .create = &createOpenGlDevice,
    });
}();

}  // namespace

}  // namespace mc
