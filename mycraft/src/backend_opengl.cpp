#include "MyCraft/rhi.hpp"

#include <SDL3/SDL.h>
#include <glad/glad.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "MyCraft/log.hpp"
#include "MyCraft/window.hpp"
#include "backend.hpp"

namespace mc {
namespace {

Logger g_log{"rhi.gl"};

template <typename HandleT, typename Slot>
struct Pool {
    std::vector<Slot> slots;  // slots[0] 保留为空槽
    std::vector<std::uint32_t> freeList;

    Pool() { slots.emplace_back(); }

    // 取右值：槽位里可能有 unique_ptr（命令缓冲），拷贝构造是删除的。
    std::uint32_t alloc(Slot&& slot) {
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
    GLenum target = GL_ARRAY_BUFFER;
    std::uint64_t size = 0;
    bool dynamic = false;
};

struct TextureSlot {
    std::uint32_t generation = 0;
    GLuint id = 0;
    TextureFormat format = TextureFormat::RGBA8_UNorm;
    std::uint32_t layers = 1;
    std::uint32_t mip_levels = 1;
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
};

struct CommandBufferSlot {
    std::uint32_t generation = 0;
    // 用接口类型持有：GlCommandBuffer 在本文件后半段才定义，
    // 在匿名 namespace 里写 `class GlCommandBuffer` 会前向声明出一个不同的类型。
    std::unique_ptr<ICommandBuffer> object;
};

[[nodiscard]] GLenum toGlTarget(BufferUsage usage) noexcept {
    if (hasFlag(usage, BufferUsage::Index)) {
        return GL_ELEMENT_ARRAY_BUFFER;
    }
    if (hasFlag(usage, BufferUsage::Uniform)) {
        return GL_UNIFORM_BUFFER;
    }
    if (hasFlag(usage, BufferUsage::Indirect)) {
        return GL_DRAW_INDIRECT_BUFFER;
    }
    return GL_ARRAY_BUFFER;
}

[[nodiscard]] GLenum toGlInternalFormat(TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::RGBA8_UNorm: return GL_RGBA8;
        case TextureFormat::RGBA16_SFloat: return GL_RGBA16F;
        case TextureFormat::R8_UNorm: return GL_R8;
        case TextureFormat::D32_SFloat: return GL_DEPTH_COMPONENT32F;
    }
    return GL_RGBA8;
}

[[nodiscard]] GLenum toGlFormat(TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::RGBA8_UNorm: return GL_RGBA;
        case TextureFormat::RGBA16_SFloat: return GL_RGBA;
        case TextureFormat::R8_UNorm: return GL_RED;
        case TextureFormat::D32_SFloat: return GL_DEPTH_COMPONENT;
    }
    return GL_RGBA;
}

[[nodiscard]] GLenum toGlType(TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::RGBA8_UNorm: return GL_UNSIGNED_BYTE;
        case TextureFormat::RGBA16_SFloat: return GL_FLOAT;
        case TextureFormat::R8_UNorm: return GL_UNSIGNED_BYTE;
        case TextureFormat::D32_SFloat: return GL_FLOAT;
    }
    return GL_UNSIGNED_BYTE;
}

[[nodiscard]] GLenum toGlCompare(CompareOp op) noexcept {
    switch (op) {
        case CompareOp::Never: return GL_NEVER;
        case CompareOp::Less: return GL_LESS;
        case CompareOp::Equal: return GL_EQUAL;
        case CompareOp::LessOrEqual: return GL_LEQUAL;
        case CompareOp::Greater: return GL_GREATER;
        case CompareOp::NotEqual: return GL_NOTEQUAL;
        case CompareOp::GreaterOrEqual: return GL_GEQUAL;
        case CompareOp::Always: return GL_ALWAYS;
    }
    return GL_LEQUAL;
}

[[nodiscard]] GLenum toGlBlendFactor(BlendFactor factor) noexcept {
    switch (factor) {
        case BlendFactor::Zero: return GL_ZERO;
        case BlendFactor::One: return GL_ONE;
        case BlendFactor::SrcColor: return GL_SRC_COLOR;
        case BlendFactor::OneMinusSrcColor: return GL_ONE_MINUS_SRC_COLOR;
        case BlendFactor::SrcAlpha: return GL_SRC_ALPHA;
        case BlendFactor::OneMinusSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::DstColor: return GL_DST_COLOR;
        case BlendFactor::OneMinusDstColor: return GL_ONE_MINUS_DST_COLOR;
        case BlendFactor::DstAlpha: return GL_DST_ALPHA;
        case BlendFactor::OneMinusDstAlpha: return GL_ONE_MINUS_DST_ALPHA;
    }
    return GL_ONE;
}

[[nodiscard]] GLenum toGlBlendOp(BlendOp op) noexcept {
    switch (op) {
        case BlendOp::Add: return GL_FUNC_ADD;
        case BlendOp::Subtract: return GL_FUNC_SUBTRACT;
        case BlendOp::ReverseSubtract: return GL_FUNC_REVERSE_SUBTRACT;
        case BlendOp::Min: return GL_MIN;
        case BlendOp::Max: return GL_MAX;
    }
    return GL_FUNC_ADD;
}

[[nodiscard]] GLenum toGlStage(ShaderStage stage) noexcept {
    return stage == ShaderStage::Vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
}

// Ref 的销毁函数是普通函数指针，成员函数要过一层 thunk。
void destroyBufferThunk(IDevice& device, BufferHandle handle) { device.destroyBuffer(handle); }
void destroyTextureThunk(IDevice& device, TextureHandle handle) { device.destroyTexture(handle); }
void destroyShaderThunk(IDevice& device, ShaderHandle handle) { device.destroyShader(handle); }
void destroyPipelineThunk(IDevice& device, PipelineHandle handle) { device.destroyPipeline(handle); }
void destroyCommandBufferThunk(IDevice& device, CommandBufferHandle handle) {
    device.destroyCommandBuffer(handle);
}

}  // namespace

class GlCommandBuffer final : public ICommandBuffer {
public:
    explicit GlCommandBuffer(class GlDevice& device) : m_device(device) {}

    void begin() override;
    void end() override {}

    void bindPipeline(PipelineHandle pipeline) override;
    void bindVertexBuffer(BufferHandle buffer, std::uint64_t offset) override;
    void bindIndexBuffer(BufferHandle buffer, bool wide_indices,
                         std::uint64_t offset) override;
    void bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) override;
    void bindTexture(TextureHandle texture, std::uint32_t binding) override;

    void pushConstants(std::span<const std::byte> data) override;
    void clearColorAndDepth(const float color[4], float depth) override;

    void setViewport(float x, float y, float width, float height, float min_depth,
                     float max_depth) override;
    void setScissor(std::int32_t x, std::int32_t y, std::uint32_t width,
                    std::uint32_t height) override;

    void draw(std::uint32_t vertex_count, std::uint32_t instance_count,
              std::uint32_t first_vertex, std::uint32_t first_instance) override;
    void drawIndexed(std::uint32_t index_count, std::uint32_t instance_count,
                     std::uint32_t first_index, std::int32_t vertex_offset,
                     std::uint32_t first_instance) override;
    void drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset,
                             std::uint32_t draw_count, std::uint32_t stride) override;

private:
    class GlDevice& m_device;
    PipelineHandle m_pipeline{};
};

class GlDevice final : public IDevice {
public:
    explicit GlDevice(const DeviceDesc& desc);
    ~GlDevice() override;

    // 命令缓冲要应用管线状态、绑布局；这两件事只有设备知道怎么做，
    // 所以开给 GlCommandBuffer，而不是把实现细节暴露到公开接口。
    friend class GlCommandBuffer;

    [[nodiscard]] Backend backend() const noexcept override { return Backend::OpenGL; }
    [[nodiscard]] const DeviceInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] ShaderLanguage preferredShaderLanguage() const noexcept override {
        return ShaderLanguage::SpirV;
    }
    [[nodiscard]] bool supports(ShaderLanguage language) const noexcept override {
        return language == ShaderLanguage::SpirV || language == ShaderLanguage::Glsl;
    }

    BufferRef createBuffer(const BufferDesc& desc) override;
    TextureRef createTexture(const TextureDesc& desc) override;
    ShaderRef createShader(const ShaderDesc& desc) override;
    PipelineRef createPipeline(const PipelineDesc& desc) override;
    CommandBufferRef createCommandBuffer() override;

    void destroyBuffer(BufferHandle handle) override;
    void destroyTexture(TextureHandle handle) override;
    void destroyShader(ShaderHandle handle) override;
    void destroyPipeline(PipelineHandle handle) override;
    void destroyCommandBuffer(CommandBufferHandle handle) override;

    void updateBuffer(BufferHandle handle, std::uint64_t offset,
                      std::span<const std::byte> data) override;
    void updateTexture(TextureHandle handle, std::uint32_t layer, std::uint32_t mip_level,
                       std::span<const std::byte> data) override;

    bool beginFrame() override;
    void endFrame() override;
    [[nodiscard]] ICommandBuffer& frameCommandBuffer() override;
    void submit(ICommandBuffer& commands) override;
    void waitIdle() override;

    [[nodiscard]] std::uint32_t frameWidth() const noexcept override;
    [[nodiscard]] std::uint32_t frameHeight() const noexcept override;

    BufferSlot* bufferSlot(BufferHandle handle) { return m_buffers.get(handle); }
    TextureSlot* textureSlot(TextureHandle handle) { return m_textures.get(handle); }
    PipelineSlot* pipelineSlot(PipelineHandle handle) { return m_pipelines.get(handle); }

    // 由工厂在构造之后调用：Ref 需要 weak_ptr 回查设备。
    void setSelf(std::weak_ptr<IDevice> self) { m_self = std::move(self); }

private:
    // 用"驱动编译出来的事实"对账顶点布局与 push constant。
    // 布局与着色器是两次独立编写的，漂移不会在创建时报错，只会画出错误的东西：
    // 属性恒 0、读到相邻属性的字节、矩阵错位。返回 false 表示存在会让着色器
    // 读到越界数据的偏差，调用方必须丢弃这条管线。
    bool validatePipelineProgram(std::uint32_t program, const PipelineDesc& desc);

    void applyPipelineState(const PipelineSlot& pipeline);
    void bindPipelineLayout(const PipelineSlot& pipeline);

    Window* m_window = nullptr;
    SDL_GLContext m_context = nullptr;
    DeviceInfo m_info{};
    SDL_Window* m_sdl_window = nullptr;

    std::weak_ptr<IDevice> m_self;
    Pool<BufferHandle, BufferSlot> m_buffers;
    Pool<TextureHandle, TextureSlot> m_textures;
    Pool<ShaderHandle, ShaderSlot> m_shaders;
    Pool<PipelineHandle, PipelineSlot> m_pipelines;
    Pool<CommandBufferHandle, CommandBufferSlot> m_command_buffers;

    std::unique_ptr<GlCommandBuffer> m_frame_commands;
};

// =============================================================================
// GlDevice
// =============================================================================

GlDevice::GlDevice(const DeviceDesc& desc) : m_window(desc.window), m_sdl_window(desc.window ? desc.window->nativeHandle() : nullptr) {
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
    m_info.shading_language = glsl_version != nullptr ? std::string("GLSL ") + glsl_version
                                                      : std::string("GLSL");

    m_frame_commands = std::make_unique<GlCommandBuffer>(*this);

    g_log.debug("OpenGL device ready: {} ({}), GL {}.{}", m_info.name, m_info.driver,
               m_info.api_major, m_info.api_minor);
}

GlDevice::~GlDevice() {
    m_frame_commands.reset();
    for (auto& slot : m_pipelines.slots) {
        if (slot.generation != 0 && slot.program != 0) {
            glDeleteProgram(slot.program);
        }
    }
    for (auto& slot : m_textures.slots) {
        if (slot.generation != 0 && slot.id != 0) {
            glDeleteTextures(1, &slot.id);
        }
    }
    for (auto& slot : m_buffers.slots) {
        if (slot.generation != 0 && slot.id != 0) {
            glDeleteBuffers(1, &slot.id);
        }
    }
    for (auto& slot : m_shaders.slots) {
        if (slot.generation != 0 && slot.id != 0) {
            glDeleteShader(slot.id);
        }
    }
    if (m_context != nullptr) {
        SDL_GL_DestroyContext(m_context);
    }
}

BufferRef GlDevice::createBuffer(const BufferDesc& desc) {
    BufferSlot slot;
    slot.target = toGlTarget(desc.usage);
    slot.size = desc.size;
    slot.dynamic = desc.dynamic;

    glCreateBuffers(1, &slot.id);
    glNamedBufferData(slot.id, static_cast<GLsizeiptr>(desc.size), nullptr,
                      desc.dynamic ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
    glBindBufferBase(slot.target, 0, slot.id);

    const std::uint32_t index = m_buffers.alloc(std::move(slot));
    const BufferHandle handle{index, m_buffers.slots[index].generation};
    return BufferRef{m_self, handle, destroyBufferThunk};
}

TextureRef GlDevice::createTexture(const TextureDesc& desc) {
    TextureSlot slot;
    slot.format = desc.format;
    slot.layers = std::max(1u, desc.array_layers);
    slot.mip_levels = std::max(1u, desc.mip_levels);

    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &slot.id);
    glTextureStorage3D(slot.id, static_cast<GLsizei>(slot.mip_levels),
                       toGlInternalFormat(desc.format), static_cast<GLsizei>(desc.width),
                       static_cast<GLsizei>(desc.height),
                       static_cast<GLsizei>(slot.layers));

    glTextureParameteri(slot.id, GL_TEXTURE_MIN_FILTER,
                        desc.sampler.min_filter == Filter::Linear
                            ? (slot.mip_levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR)
                            : (slot.mip_levels > 1 ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST));
    glTextureParameteri(slot.id, GL_TEXTURE_MAG_FILTER,
                        desc.sampler.mag_filter == Filter::Linear ? GL_LINEAR : GL_NEAREST);
    glTextureParameteri(slot.id, GL_TEXTURE_WRAP_S,
                        desc.sampler.wrap_u == WrapMode::Repeat
                            ? GL_REPEAT
                            : (desc.sampler.wrap_u == WrapMode::MirrorRepeat ? GL_MIRRORED_REPEAT
                                                                             : GL_CLAMP_TO_EDGE));
    glTextureParameteri(slot.id, GL_TEXTURE_WRAP_T,
                        desc.sampler.wrap_v == WrapMode::Repeat
                            ? GL_REPEAT
                            : (desc.sampler.wrap_v == WrapMode::MirrorRepeat ? GL_MIRRORED_REPEAT
                                                                             : GL_CLAMP_TO_EDGE));
    if (desc.sampler.anisotropy > 1.0f) {
        GLfloat maxAniso = 1.0f;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxAniso);
        glTextureParameterf(slot.id, GL_TEXTURE_MAX_ANISOTROPY,
                            std::min(desc.sampler.anisotropy, maxAniso));
    }

    const std::uint32_t index = m_textures.alloc(std::move(slot));
    const TextureHandle handle{index, m_textures.slots[index].generation};
    return TextureRef{m_self, handle, destroyTextureThunk};
}

ShaderRef GlDevice::createShader(const ShaderDesc& desc) {
    ShaderSlot slot;
    slot.stage = desc.stage;
    slot.id = glCreateShader(toGlStage(desc.stage));

    if (desc.language == ShaderLanguage::SpirV) {
        glShaderBinary(1, &slot.id, GL_SHADER_BINARY_FORMAT_SPIR_V,
                       desc.bytecode.data(), static_cast<GLsizei>(desc.bytecode.size()));
        glSpecializeShader(slot.id, desc.entry_point.c_str(), 0, nullptr, nullptr);
    } else {
        const char* source = reinterpret_cast<const char*>(desc.bytecode.data());
        const GLint length = static_cast<GLint>(desc.bytecode.size());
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

    const std::uint32_t index = m_shaders.alloc(std::move(slot));
    const ShaderHandle handle{index, m_shaders.slots[index].generation};
    return ShaderRef{m_self, handle, destroyShaderThunk};
}

PipelineRef GlDevice::createPipeline(const PipelineDesc& desc) {
    ShaderSlot* vs = m_shaders.get(desc.vertex_shader);
    ShaderSlot* fs = m_shaders.get(desc.fragment_shader);
    if (vs == nullptr || fs == nullptr) {
        g_log.debug("pipeline '{}' references an invalid shader", desc.debug_name);
        return {};
    }

    PipelineSlot slot;
    slot.state = desc.state;
    slot.layout = desc.vertex_layout;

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

    glCreateVertexArrays(1, &slot.vao);
    for (const VertexAttribute& attribute : desc.vertex_layout.attributes) {
        const std::uint32_t locations = locationCount(attribute.format);
        for (std::uint32_t row = 0; row < locations; ++row) {
            const std::uint32_t location = attribute.location + row;
            const std::uint32_t offset =
                attribute.offset + row * componentCount(attribute.format) * sizeof(float);
            glEnableVertexArrayAttrib(slot.vao, location);
            glVertexArrayAttribFormat(slot.vao, location, static_cast<GLint>(componentCount(attribute.format)),
                                      GL_FLOAT, GL_FALSE, offset);
            glVertexArrayAttribBinding(slot.vao, location, 0);
        }
    }

    slot.push_size = desc.push_constant_size;
    if (slot.push_size > 0) {
        glCreateBuffers(1, &slot.push_ubo);
        glNamedBufferData(slot.push_ubo, static_cast<GLsizeiptr>(slot.push_size), nullptr,
                          GL_DYNAMIC_DRAW);
    }

    const std::uint32_t index = m_pipelines.alloc(std::move(slot));
    const PipelineHandle handle{index, m_pipelines.slots[index].generation};
    return PipelineRef{m_self, handle, destroyPipelineThunk};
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
            return {1, 1};
        case GL_FLOAT_VEC2:
            return {2, 1};
        case GL_FLOAT_VEC3:
            return {3, 1};
        case GL_FLOAT_VEC4:
            return {4, 1};
        case GL_FLOAT_MAT2:
            return {2, 2};
        case GL_FLOAT_MAT3:
            return {3, 3};
        case GL_FLOAT_MAT4:
            return {4, 4};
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
        glGetActiveAttrib(program, static_cast<GLuint>(i), static_cast<GLsizei>(sizeof(name)), &length,
                          &array_size, &type, name);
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
    for (const VertexAttribute& attribute : desc.vertex_layout.attributes) {
        const int components = static_cast<int>(componentCount(attribute.format));
        const int locations = static_cast<int>(locationCount(attribute.format));
        for (int row = 0; row < locations; ++row) {
            declared[static_cast<int>(attribute.location) + row] = components;
        }
    }

    for (const auto& [location, components] : declared) {
        const auto it = used.find(location);
        if (it == used.end()) {
            // 着色器把这个输入优化掉了：无害，只是多传了一点数据。
            continue;
        }
        if (it->second.components != components) {
            g_log.debug(
                "pipeline '{}' rejected: vertex attribute {} is {} in the layout but {} in the shader",
                desc.debug_name, location, inputTypeName(components), inputTypeName(it->second.components));
            ok = false;
        }
    }

    int unused = 0;
    for (const auto& [location, shape] : used) {
        if (!declared.contains(location)) {
            // 着色器要读一个布局里没有的输入：读到的是上一次绘制的残留，必须拒绝。
            g_log.debug("pipeline '{}' rejected: shader reads vertex attribute {} ({}) but the layout "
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
    // Vulkan 侧它是 push constant；GL 侧由引擎落成一个 UBO。
    // 作者不会给这个块写 binding（Vulkan 的 push constant 没有 binding），
    // 所以"binding 仍为 0 的 uniform 块"就是它——顺手绑到 globalBinding(0, 2)，
    // 否则 PushConstants 写进去的 UBO 永远到不了着色器。
    const GLuint push_index = static_cast<GLuint>(globalBinding(0, 2));
    GLint push_block_size = -1;
    GLint block_count = 0;
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &block_count);
    for (GLint i = 0; i < block_count; ++i) {
        GLint binding = 0;
        GLint size = 0;
        glGetActiveUniformBlockiv(program, static_cast<GLuint>(i), GL_UNIFORM_BLOCK_BINDING, &binding);
        glGetActiveUniformBlockiv(program, static_cast<GLuint>(i), GL_UNIFORM_BLOCK_DATA_SIZE, &size);
        if (binding == 0) {
            glUniformBlockBinding(program, static_cast<GLuint>(i), push_index);
            push_block_size = size;
        } else if (binding == static_cast<GLint>(push_index)) {
            push_block_size = size;
        }
    }

    if (push_block_size >= 0) {
        if (desc.push_constant_size == 0) {
            // 着色器要读 push constant，但引擎没给这块数据留位置。
            g_log.debug("pipeline '{}' rejected: shader reads a push constant block of {} byte(s) but "
                        "push_constant_size is 0",
                        desc.debug_name, push_block_size);
            ok = false;
        } else if (static_cast<std::uint32_t>(push_block_size) > desc.push_constant_size) {
            // 块比声明的范围大：多出来的部分读到的是 UBO 之外的内存。
            g_log.debug("pipeline '{}' rejected: push constant size mismatch (declared {}, shader block "
                        "is {})",
                        desc.debug_name, desc.push_constant_size, push_block_size);
            ok = false;
        } else if (static_cast<std::uint32_t>(push_block_size) < desc.push_constant_size) {
            g_log.debug("pipeline '{}' warning: push constant size {} exceeds the shader block {}; the "
                       "extra bytes are unused",
                       desc.debug_name, desc.push_constant_size, push_block_size);
        }
    } else if (desc.push_constant_size > 0) {
        g_log.debug("pipeline '{}' warning: push_constant_size is {} but the shader declares no uniform "
                   "block for it",
                   desc.debug_name, desc.push_constant_size);
    }

    return ok;
}

CommandBufferRef GlDevice::createCommandBuffer() {
    CommandBufferSlot slot;
    slot.object = std::make_unique<GlCommandBuffer>(*this);
    const std::uint32_t index = m_command_buffers.alloc(std::move(slot));
    const CommandBufferHandle handle{index, m_command_buffers.slots[index].generation};
    return CommandBufferRef{m_self, handle, destroyCommandBufferThunk};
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
        glDeleteTextures(1, &slot->id);
        slot->id = 0;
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

void GlDevice::destroyCommandBuffer(CommandBufferHandle handle) {
    if (CommandBufferSlot* slot = m_command_buffers.get(handle); slot != nullptr) {
        slot->object.reset();
        m_command_buffers.release(handle);
    }
}

void GlDevice::updateBuffer(BufferHandle handle, std::uint64_t offset,
                            std::span<const std::byte> data) {
    BufferSlot* slot = m_buffers.get(handle);
    if (slot == nullptr) {
        return;
    }
    glNamedBufferSubData(slot->id, static_cast<GLintptr>(offset),
                         static_cast<GLsizeiptr>(data.size()), data.data());
}

void GlDevice::updateTexture(TextureHandle handle, std::uint32_t layer,
                             std::uint32_t mip_level,
                             std::span<const std::byte> data) {
    TextureSlot* slot = m_textures.get(handle);
    if (slot == nullptr) {
        return;
    }
    // 上传时按 1 层一块调用，尺寸由 mip 层级反推。
    GLint width = 0;
    GLint height = 0;
    glGetTextureLevelParameteriv(slot->id, static_cast<GLint>(mip_level),
                                 GL_TEXTURE_WIDTH, &width);
    glGetTextureLevelParameteriv(slot->id, static_cast<GLint>(mip_level),
                                 GL_TEXTURE_HEIGHT, &height);
    glTextureSubImage3D(slot->id, static_cast<GLint>(mip_level), 0, 0,
                        static_cast<GLint>(layer), width, height, 1,
                        toGlFormat(slot->format), toGlType(slot->format), data.data());
}

bool GlDevice::beginFrame() {
    if (m_context == nullptr) {
        return false;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, static_cast<GLsizei>(frameWidth()), static_cast<GLsizei>(frameHeight()));
    glDisable(GL_SCISSOR_TEST);
    m_frame_commands->begin();
    return true;
}

void GlDevice::endFrame() {
    if (m_sdl_window != nullptr) {
        SDL_GL_SwapWindow(m_sdl_window);
    }
}

ICommandBuffer& GlDevice::frameCommandBuffer() { return *m_frame_commands; }

void GlDevice::submit(ICommandBuffer& commands) { commands.end(); }

void GlDevice::waitIdle() { glFinish(); }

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
        glBlendFuncSeparate(toGlBlendFactor(state.blend.src_color),
                            toGlBlendFactor(state.blend.dst_color),
                            toGlBlendFactor(state.blend.src_alpha),
                            toGlBlendFactor(state.blend.dst_alpha));
        glBlendEquationSeparate(toGlBlendOp(state.blend.color_op),
                                toGlBlendOp(state.blend.alpha_op));
    } else {
        glDisable(GL_BLEND);
    }
    glColorMask((state.blend.write_mask & 0x1) != 0, (state.blend.write_mask & 0x2) != 0,
                (state.blend.write_mask & 0x4) != 0, (state.blend.write_mask & 0x8) != 0);

    if (state.rasterizer.cull_mode == CullMode::None) {
        glDisable(GL_CULL_FACE);
    } else {
        glEnable(GL_CULL_FACE);
        glCullFace(state.rasterizer.cull_mode == CullMode::Back ? GL_BACK : GL_FRONT);
        glFrontFace(state.rasterizer.front_face == FrontFace::Clockwise ? GL_CW : GL_CCW);
    }

    glPolygonMode(GL_FRONT_AND_BACK, state.rasterizer.wireframe ? GL_LINE : GL_FILL);

    if (state.rasterizer.depth_bias_constant != 0.0f ||
        state.rasterizer.depth_bias_slope != 0.0f) {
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

void GlCommandBuffer::begin() { m_pipeline = PipelineHandle{}; }

void GlCommandBuffer::bindPipeline(PipelineHandle pipeline) {
    PipelineSlot* slot = m_device.pipelineSlot(pipeline);
    if (slot == nullptr) {
        return;
    }
    m_pipeline = pipeline;
    m_device.applyPipelineState(*slot);
    m_device.bindPipelineLayout(*slot);
}

void GlCommandBuffer::bindVertexBuffer(BufferHandle buffer, std::uint64_t offset) {
    BufferSlot* slot = m_device.bufferSlot(buffer);
    PipelineSlot* pipeline = m_device.pipelineSlot(m_pipeline);
    if (slot == nullptr || pipeline == nullptr) {
        return;
    }
    glVertexArrayVertexBuffer(pipeline->vao, 0, slot->id, static_cast<GLintptr>(offset),
                              static_cast<GLsizei>(pipeline->layout.stride));
}

void GlCommandBuffer::bindIndexBuffer(BufferHandle buffer, bool wide_indices,
                                      std::uint64_t offset) {
    BufferSlot* slot = m_device.bufferSlot(buffer);
    PipelineSlot* pipeline = m_device.pipelineSlot(m_pipeline);
    if (slot == nullptr || pipeline == nullptr) {
        return;
    }
    glVertexArrayElementBuffer(pipeline->vao, slot->id);
    (void)wide_indices;  // GL 的索引类型随 draw 调用给出，这里不需要
    (void)offset;
}

void GlCommandBuffer::bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) {
    BufferSlot* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        return;
    }
    glBindBufferBase(GL_UNIFORM_BUFFER, binding, slot->id);
}

void GlCommandBuffer::bindTexture(TextureHandle texture, std::uint32_t binding) {
    TextureSlot* slot = m_device.textureSlot(texture);
    if (slot == nullptr) {
        return;
    }
    glBindTextureUnit(binding, slot->id);
}

void GlCommandBuffer::pushConstants(std::span<const std::byte> data) {
    PipelineSlot* pipeline = m_device.pipelineSlot(m_pipeline);
    if (pipeline == nullptr || pipeline->push_ubo == 0) {
        return;
    }
    const std::size_t size = std::min<std::size_t>(data.size(), pipeline->push_size);
    glNamedBufferSubData(pipeline->push_ubo, 0, static_cast<GLsizeiptr>(size), data.data());
}

void GlCommandBuffer::clearColorAndDepth(const float color[4], float depth) {
    glClearColor(color[0], color[1], color[2], color[3]);
    glClearDepth(depth);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

void GlCommandBuffer::setViewport(float x, float y, float width, float height,
                                  float min_depth, float max_depth) {
    glViewport(static_cast<GLint>(x), static_cast<GLint>(y), static_cast<GLsizei>(width),
               static_cast<GLsizei>(height));
    glDepthRange(min_depth, max_depth);
}

void GlCommandBuffer::setScissor(std::int32_t x, std::int32_t y, std::uint32_t width,
                                 std::uint32_t height) {
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, y, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
}

void GlCommandBuffer::draw(std::uint32_t vertex_count, std::uint32_t instance_count,
                           std::uint32_t first_vertex, std::uint32_t first_instance) {
    glDrawArraysInstancedBaseInstance(GL_TRIANGLES, static_cast<GLint>(first_vertex),
                                      static_cast<GLsizei>(vertex_count),
                                      static_cast<GLsizei>(instance_count), first_instance);
}

void GlCommandBuffer::drawIndexed(std::uint32_t index_count, std::uint32_t instance_count,
                                  std::uint32_t first_index, std::int32_t vertex_offset,
                                  std::uint32_t first_instance) {
    glDrawElementsInstancedBaseVertexBaseInstance(
        GL_TRIANGLES, static_cast<GLsizei>(index_count), GL_UNSIGNED_INT,
        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(first_index) * sizeof(std::uint32_t)),
        static_cast<GLsizei>(instance_count), vertex_offset, first_instance);
}

void GlCommandBuffer::drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset,
                                          std::uint32_t draw_count, std::uint32_t stride) {
    BufferSlot* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        return;
    }
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, slot->id);
    glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT,
                                reinterpret_cast<const void*>(static_cast<std::uintptr_t>(offset)),
                                static_cast<GLsizei>(draw_count),
                                static_cast<GLsizei>(stride));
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

}  // namespace mc
