// =============================================================================
// Vulkan 后端（RHI 微内核的第二个实现）
//
// 设计约束（与 rhi.hpp 顶部的六条隐式行为一致）：
//   - 固定两个描述符 set：set0 = 全局 UBO 数组，set1 = 采样器数组，
//     编号统一走 mc::globalBinding(set, binding)。
//   - 每帧一个持久的 primary command buffer（数量 = frames_in_flight）。
//   - push constant 用 Vulkan 原生的，不落 UBO。
//   - beginFrame() 里做 acquire；swapchain 需要重建时直接重建并返回 false，
//     调用方跳过这一帧（不要继续录制）。
//   - 资源句柄池的 generation 自增，旧句柄立即失效。
//
// 渲染用的是 Vulkan 1.3 的 dynamic rendering（不需要 VkRenderPass / VkFramebuffer）。
// =============================================================================

#include <volk.h>
#include <vk_mem_alloc.h>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "MyCraft/log.hpp"
#include "MyCraft/rhi.hpp"
#include "MyCraft/window.hpp"
#include "backend.hpp"

namespace mc {
namespace {

// 描述符槽位上限：set0 最多 8 个 UBO，set1 最多 16 个采样器。
// 需要更多时改这两个数字并重建 pipeline layout 即可。
constexpr std::uint32_t kMaxUniformBindings = 8;
constexpr std::uint32_t kMaxTextureBindings = 16;
constexpr std::uint32_t kMaxFramesInFlight = 3;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;

Logger& vkLog() {
    static Logger logger{"vulkan"};
    return logger;
}

bool check(VkResult result, const char* what) {
    if (result == VK_SUCCESS) {
        return true;
    }
    vkLog().debug("{} failed (VkResult {})", what, static_cast<int>(result));
    return false;
}

VkFormat toVkFormat(TextureFormat format) {
    switch (format) {
        case TextureFormat::RGBA8_UNorm: return VK_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::RGBA16_SFloat: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case TextureFormat::R8_UNorm: return VK_FORMAT_R8_UNORM;
        case TextureFormat::D32_SFloat: return VK_FORMAT_D32_SFLOAT;
    }
    return VK_FORMAT_R8G8B8A8_UNORM;
}

VkCompareOp toVkCompare(CompareOp op) {
    switch (op) {
        case CompareOp::Never: return VK_COMPARE_OP_NEVER;
        case CompareOp::Less: return VK_COMPARE_OP_LESS;
        case CompareOp::Equal: return VK_COMPARE_OP_EQUAL;
        case CompareOp::LessOrEqual: return VK_COMPARE_OP_LESS_OR_EQUAL;
        case CompareOp::Greater: return VK_COMPARE_OP_GREATER;
        case CompareOp::NotEqual: return VK_COMPARE_OP_NOT_EQUAL;
        case CompareOp::GreaterOrEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case CompareOp::Always: return VK_COMPARE_OP_ALWAYS;
    }
    return VK_COMPARE_OP_LESS_OR_EQUAL;
}

VkBlendFactor toVkBlendFactor(BlendFactor factor) {
    switch (factor) {
        case BlendFactor::Zero: return VK_BLEND_FACTOR_ZERO;
        case BlendFactor::One: return VK_BLEND_FACTOR_ONE;
        case BlendFactor::SrcColor: return VK_BLEND_FACTOR_SRC_COLOR;
        case BlendFactor::OneMinusSrcColor: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case BlendFactor::SrcAlpha: return VK_BLEND_FACTOR_SRC_ALPHA;
        case BlendFactor::OneMinusSrcAlpha: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::DstColor: return VK_BLEND_FACTOR_DST_COLOR;
        case BlendFactor::OneMinusDstColor: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case BlendFactor::DstAlpha: return VK_BLEND_FACTOR_DST_ALPHA;
        case BlendFactor::OneMinusDstAlpha: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}

VkBlendOp toVkBlendOp(BlendOp op) {
    switch (op) {
        case BlendOp::Add: return VK_BLEND_OP_ADD;
        case BlendOp::Subtract: return VK_BLEND_OP_SUBTRACT;
        case BlendOp::ReverseSubtract: return VK_BLEND_OP_REVERSE_SUBTRACT;
        case BlendOp::Min: return VK_BLEND_OP_MIN;
        case BlendOp::Max: return VK_BLEND_OP_MAX;
    }
    return VK_BLEND_OP_ADD;
}

VkCullModeFlags toVkCullMode(CullMode mode) {
    switch (mode) {
        case CullMode::None: return VK_CULL_MODE_NONE;
        case CullMode::Front: return VK_CULL_MODE_FRONT_BIT;
        case CullMode::Back: return VK_CULL_MODE_BACK_BIT;
    }
    return VK_CULL_MODE_NONE;
}

VkFrontFace toVkFrontFace(FrontFace face) {
    return face == FrontFace::Clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
}

VkPrimitiveTopology toVkTopology(PrimitiveTopology topology) {
    switch (topology) {
        case PrimitiveTopology::TriangleList: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case PrimitiveTopology::TriangleStrip: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case PrimitiveTopology::LineList: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case PrimitiveTopology::PointList: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    }
    return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}

VkFilter toVkFilter(Filter filter) {
    return filter == Filter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
}

VkSamplerMipmapMode toVkMipmapMode(Filter filter) {
    return filter == Filter::Nearest ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
}

VkSamplerAddressMode toVkWrap(WrapMode wrap) {
    switch (wrap) {
        case WrapMode::Repeat: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case WrapMode::ClampToEdge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case WrapMode::MirrorRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    }
    return VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

VkImageUsageFlags toVkUsage(TextureUsage usage) {
    VkImageUsageFlags flags = 0;
    if (hasFlag(usage, TextureUsage::Sampled)) {
        flags |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (hasFlag(usage, TextureUsage::RenderTarget)) {
        flags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (hasFlag(usage, TextureUsage::DepthTarget)) {
        flags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    if (hasFlag(usage, TextureUsage::TransferDst)) {
        flags |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    return flags;
}

VkBufferUsageFlags toVkBufferUsage(BufferUsage usage) {
    VkBufferUsageFlags flags = 0;
    if (hasFlag(usage, BufferUsage::Vertex)) {
        flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    }
    if (hasFlag(usage, BufferUsage::Index)) {
        flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    }
    if (hasFlag(usage, BufferUsage::Uniform)) {
        flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    }
    if (hasFlag(usage, BufferUsage::Indirect)) {
        flags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    }
    return flags;
}

// =============================================================================
// 句柄池：slots[0] 空槽，generation 在销毁时自增，旧句柄随即失效。
// =============================================================================

template <typename SlotT>
class Pool {
public:
    Pool() { m_slots.resize(1); }

    std::uint32_t alloc(SlotT slot) {
        if (!m_free.empty()) {
            const std::uint32_t index = m_free.back();
            m_free.pop_back();
            slot.generation = m_slots[index].generation;
            m_slots[index] = std::move(slot);
            return index;
        }
        m_slots.push_back(std::move(slot));
        const std::uint32_t index = static_cast<std::uint32_t>(m_slots.size() - 1);
        m_slots[index].generation = 1;
        return index;
    }

    void reclaim(std::uint32_t index) {
        if (index == 0 || index >= m_slots.size()) {
            return;
        }
        const std::uint32_t next_generation = m_slots[index].generation + 1;
        m_slots[index] = SlotT{};
        m_slots[index].generation = next_generation;
        m_free.push_back(index);
    }

    [[nodiscard]] SlotT* get(std::uint32_t index, std::uint32_t generation) noexcept {
        if (index == 0 || index >= m_slots.size()) {
            return nullptr;
        }
        if (m_slots[index].generation != generation) {
            return nullptr;
        }
        return &m_slots[index];
    }

    [[nodiscard]] std::uint32_t generationOf(std::uint32_t index) const noexcept {
        if (index == 0 || index >= m_slots.size()) {
            return 0;
        }
        return m_slots[index].generation;
    }

private:
    std::vector<SlotT> m_slots;
    std::vector<std::uint32_t> m_free;
};

struct BufferSlot {
    std::uint32_t generation = 0;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    void* mapped = nullptr;
    std::uint64_t size = 0;
    bool dynamic = false;
};

struct TextureSlot {
    std::uint32_t generation = 0;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    TextureFormat format = TextureFormat::RGBA8_UNorm;
    // 上传要用它算 copy region 的 extent；少了这两个字段，
    // vkCmdCopyBufferToImage 的 region 就是 0×0，一行都不会拷进去（贴图全黑）。
    std::uint32_t width = 1;
    std::uint32_t height = 1;
    std::uint32_t layers = 1;
    std::uint32_t mips = 1;
    bool sampled = false;
    TextureUsage usage = TextureUsage::Sampled;
};

struct ShaderSlot {
    std::uint32_t generation = 0;
    VkShaderModule module = VK_NULL_HANDLE;
};

struct PipelineSlot {
    std::uint32_t generation = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VertexLayout vertex_layout;
    std::uint32_t push_constant_size = 0;
    // 正面绕序记在槽里：离屏目标不翻转视口，光栅化后的绕序与窗口那趟相反，
    // 必须把 frontFace 一起反过来，否则背面剔除会把几何体整个剔掉。
    VkFrontFace front_face = VK_FRONT_FACE_COUNTER_CLOCKWISE;
};

class VkDeviceImpl;
class VkCommandBufferImpl;

struct CommandBufferSlot {
    std::uint32_t generation = 0;
    VkCommandBuffer buffer = VK_NULL_HANDLE;
    // 录制入口：createCommandBuffer() 建出来的缓冲必须有一个可调 begin/draw 的对象，
    // 否则句柄虽然存在却没法往里录（接口只能通过 ICommandBuffer& 使用它）。
    std::unique_ptr<VkCommandBufferImpl> object;
};

class VkDeviceImpl;
class VkCommandBufferImpl;

void destroyBufferThunk(IDevice& device, BufferHandle handle) { device.destroyBuffer(handle); }
void destroyTextureThunk(IDevice& device, TextureHandle handle) { device.destroyTexture(handle); }
void destroyShaderThunk(IDevice& device, ShaderHandle handle) { device.destroyShader(handle); }
void destroyPipelineThunk(IDevice& device, PipelineHandle handle) { device.destroyPipeline(handle); }
void destroyCommandBufferThunk(IDevice& device, CommandBufferHandle handle) {
    device.destroyCommandBuffer(handle);
}

// =============================================================================
// 命令缓冲
// =============================================================================

class VkCommandBufferImpl final : public ICommandBuffer {
public:
    VkCommandBufferImpl(VkDeviceImpl& device, VkCommandBuffer buffer, std::uint32_t frame_index);

    void begin() override;
    void end() override;

    void bindPipeline(PipelineHandle pipeline) override;
    void bindVertexBuffer(BufferHandle buffer, std::uint64_t offset = 0) override;
    void bindInstanceBuffer(BufferHandle buffer, std::uint64_t offset = 0) override;
    void bindIndexBuffer(BufferHandle buffer, bool wide_indices = false,
                         std::uint64_t offset = 0) override;
    void bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) override;
    void bindTexture(TextureHandle texture, std::uint32_t binding) override;

    void pushConstants(std::span<const std::byte> data) override;

    void clearColorAndDepth(const float color[4], float depth = 1.0f) override;

    void setViewport(float x, float y, float width, float height, float min_depth = 0.0f,
                     float max_depth = 1.0f) override;
    void setScissor(std::int32_t x, std::int32_t y, std::uint32_t width,
                    std::uint32_t height) override;

    void draw(std::uint32_t vertex_count, std::uint32_t instance_count = 1,
              std::uint32_t first_vertex = 0, std::uint32_t first_instance = 0) override;
    void drawIndexed(std::uint32_t index_count, std::uint32_t instance_count = 1,
                     std::uint32_t first_index = 0, std::int32_t vertex_offset = 0,
                     std::uint32_t first_instance = 0) override;
    void drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset, std::uint32_t draw_count,
                             std::uint32_t stride = sizeof(DrawIndirectCommand)) override;

    void beginRenderPass(TextureHandle color, TextureHandle depth) override;
    void endRenderPass() override;

    // 由设备在 beginFrame 时调用：记下这一帧的交换链图像下标。
    void prepareFrame(std::uint32_t image_index);

    // 设备在提交本帧时需要拿到裸句柄（submit() 只接受 ICommandBuffer&）。
    VkCommandBuffer handle() const { return m_buffer; }

private:
    void ensureRendering();
    void applyFrontFace();
    void finishRendering();
    void flushBindings();
    // 一次性绑定两条顶点流（binding 0 = 顶点、binding 1 = 实例）。
    // 分成两条流是管线布局决定的：漏绑 binding 1 的后果是实例属性全读到 0。
    void bindVertexStreams();

    VkDeviceImpl& m_device;
    VkCommandBuffer m_buffer = VK_NULL_HANDLE;
    std::uint32_t m_frame_index = 0;
    std::uint32_t m_image_index = 0;

    bool m_recording = false;
    bool m_rendering = false;
    // 这一帧的窗口渲染是否还没清过屏（见 ensureRendering 的 loadOp 选择）。
    bool m_swapchain_clear_pending = true;
    // 当前渲染目标的尺寸：视口/裁剪框换算用它，而不是永远用窗口尺寸。
    VkExtent2D m_target_extent{};
    // 当前目标是否是"上下翻转"的（窗口翻转、离屏不翻转，见 ensureRendering）。
    bool m_flip_viewport = true;
    // 当前管线的正面绕序（动态状态，每帧/每目标都要重新下发）。
    VkFrontFace m_front_face = VK_FRONT_FACE_COUNTER_CLOCKWISE;

    // 离屏渲染期间的目标：为空表示写交换链。
    bool m_offscreen = false;
    TextureHandle m_target_color{};
    TextureHandle m_target_depth{};

    float m_clear_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float m_clear_depth = 1.0f;

    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkPipelineLayout m_pipeline_layout = VK_NULL_HANDLE;
    std::uint32_t m_push_size = 0;

    VkBuffer m_vertex_buffer = VK_NULL_HANDLE;
    VkDeviceSize m_vertex_offset = 0;
    // 实例流（binding 1）。
    VkBuffer m_instance_buffer = VK_NULL_HANDLE;
    VkDeviceSize m_instance_offset = 0;
    VkBuffer m_index_buffer = VK_NULL_HANDLE;
    VkIndexType m_index_type = VK_INDEX_TYPE_UINT32;

    std::array<VkBuffer, kMaxUniformBindings> m_uniform_buffers{};
    std::array<std::uint64_t, kMaxUniformBindings> m_uniform_offsets{};
    std::array<VkImageView, kMaxTextureBindings> m_textures{};
    std::array<VkSampler, kMaxTextureBindings> m_samplers{};
    bool m_bindings_dirty = false;

    VkDescriptorSet m_set0 = VK_NULL_HANDLE;
    VkDescriptorSet m_set1 = VK_NULL_HANDLE;
};

// =============================================================================
// 设备
// =============================================================================

class VkDeviceImpl final : public IDevice {
public:
    explicit VkDeviceImpl(const DeviceDesc& desc);
    ~VkDeviceImpl() override;

    [[nodiscard]] Backend backend() const noexcept override { return Backend::Vulkan; }
    [[nodiscard]] const DeviceInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] ShaderLanguage preferredShaderLanguage() const noexcept override {
        return ShaderLanguage::SpirV;
    }
    [[nodiscard]] bool supports(ShaderLanguage language) const noexcept override {
        return language == ShaderLanguage::SpirV;
    }

    [[nodiscard]] BufferRef createBuffer(const BufferDesc& desc) override;
    [[nodiscard]] TextureRef createTexture(const TextureDesc& desc) override;
    [[nodiscard]] ShaderRef createShader(const ShaderDesc& desc) override;
    [[nodiscard]] PipelineRef createPipeline(const PipelineDesc& desc) override;
    [[nodiscard]] CommandBufferRef createCommandBuffer() override;
    [[nodiscard]] ICommandBuffer& commandBuffer(CommandBufferHandle handle) override;

    void destroyBuffer(BufferHandle handle) override;
    void destroyTexture(TextureHandle handle) override;
    void destroyShader(ShaderHandle handle) override;
    void destroyPipeline(PipelineHandle handle) override;
    void destroyCommandBuffer(CommandBufferHandle handle) override;

    void updateBuffer(BufferHandle handle, std::uint64_t offset,
                      std::span<const std::byte> data) override;
    void updateTexture(TextureHandle handle, std::uint32_t layer, std::uint32_t mip_level,
                       std::span<const std::byte> data) override;
    void generateMipmaps(TextureHandle handle) override;

    bool beginFrame() override;
    void endFrame() override;
    [[nodiscard]] ICommandBuffer& frameCommandBuffer() override;
    void submit(ICommandBuffer& commands) override;
    void waitIdle() override;

    [[nodiscard]] std::uint32_t frameWidth() const noexcept override { return m_extent.width; }
    [[nodiscard]] std::uint32_t frameHeight() const noexcept override { return m_extent.height; }

    void setSelf(const std::shared_ptr<IDevice>& self) { m_self = self; }

    // ---- 供 VkCommandBufferImpl 使用 ----
    [[nodiscard]] VkDevice device() const noexcept { return m_device; }
    [[nodiscard]] VkCommandBuffer frameBuffer(std::uint32_t frame_index) const noexcept {
        return m_command_buffers[frame_index];
    }
    [[nodiscard]] VkDescriptorSet allocDescriptorSet(std::uint32_t frame_index,
                                                     std::uint32_t set_index);
    [[nodiscard]] VkDescriptorSetLayout setLayout(std::uint32_t set_index) const noexcept {
        return m_set_layouts[set_index];
    }
    [[nodiscard]] VkImageView swapchainView(std::uint32_t image_index) const noexcept {
        return image_index < m_swap_views.size() ? m_swap_views[image_index] : VK_NULL_HANDLE;
    }
    [[nodiscard]] VkImage swapchainImage(std::uint32_t image_index) const noexcept {
        return image_index < m_swap_images.size() ? m_swap_images[image_index] : VK_NULL_HANDLE;
    }
    [[nodiscard]] VkImage depthImage() const noexcept { return m_depth_image; }
    [[nodiscard]] bool valid() const noexcept {
        return m_device != VK_NULL_HANDLE && m_swapchain != VK_NULL_HANDLE;
    }
    [[nodiscard]] VkImageView depthView() const noexcept { return m_depth_view; }
    [[nodiscard]] VkExtent2D extent() const noexcept { return m_extent; }
    [[nodiscard]] VkFormat colorFormat() const noexcept { return m_color_format; }
    [[nodiscard]] VkFormat depthFormat() const noexcept { return kDepthFormat; }
    [[nodiscard]] VkSampler fallbackSampler() const noexcept { return m_white_sampler; }
    [[nodiscard]] VkImageView fallbackView() const noexcept { return m_white_view; }
    [[nodiscard]] VkBuffer fallbackUniform() const noexcept { return m_fallback_ubo; }
    [[nodiscard]] BufferSlot* bufferSlot(BufferHandle handle) noexcept;
    [[nodiscard]] TextureSlot* textureSlot(TextureHandle handle) noexcept;
    [[nodiscard]] PipelineSlot* pipelineSlot(PipelineHandle handle) noexcept;

    void transitionImage(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                         VkImageAspectFlags aspect, std::uint32_t layers = 1,
                         std::uint32_t mips = 1);

    VkCommandBuffer beginSingleTime();
    void endSingleTime(VkCommandBuffer cmd);

private:
    void createInstance();
    void createSurface();
    void pickPhysicalDevice();
    void createDevice();
    void createAllocator();
    void createSwapchain();
    void createSwapchainViews();
    void createDepthResources();
    void createDescriptorLayouts();
    void createDescriptorPools();
    void createFrameResources();
    void createFallbackResources();
    void destroySwapchain();
    void recreateSwapchain();

    DeviceDesc m_desc{};
    Window* m_window = nullptr;
    std::shared_ptr<IDevice> m_self;
    DeviceInfo m_info{};

    VkInstance m_instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_debug_messenger = VK_NULL_HANDLE;
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkPhysicalDevice m_physical = VK_NULL_HANDLE;
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueue m_queue = VK_NULL_HANDLE;
    std::uint32_t m_queue_family = 0;
    VmaAllocator m_allocator = nullptr;

    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    VkFormat m_color_format = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D m_extent{0, 0};
    std::vector<VkImage> m_swap_images;
    std::vector<VkImageView> m_swap_views;

    VkImage m_depth_image = VK_NULL_HANDLE;
    VmaAllocation m_depth_allocation = nullptr;
    VkImageView m_depth_view = VK_NULL_HANDLE;

    VkDescriptorSetLayout m_set_layouts[2]{};
    VkDescriptorPool m_descriptor_pools[kMaxFramesInFlight]{};

    VkCommandPool m_command_pool = VK_NULL_HANDLE;
    std::uint32_t m_frames_in_flight = 2;
    std::uint32_t m_frame_index = 0;
    std::uint32_t m_image_index = 0;

    std::array<VkCommandBuffer, kMaxFramesInFlight> m_command_buffers{};
    std::array<VkSemaphore, kMaxFramesInFlight> m_image_available{};
    std::array<VkSemaphore, kMaxFramesInFlight> m_render_finished{};
    std::array<VkFence, kMaxFramesInFlight> m_in_flight{};

    std::array<std::unique_ptr<VkCommandBufferImpl>, kMaxFramesInFlight> m_frame_objects;

    // submit() 追加进来的次级命令缓冲：本帧提交时跟在主缓冲后面一起提交，提交后清空。
    // 它们的内容（录制）在 begin() 时就已确定，这里只决定"什么时候执行"。
    std::vector<VkCommandBuffer> m_secondary_commands;

    Pool<BufferSlot> m_buffers;
    Pool<TextureSlot> m_textures;
    Pool<ShaderSlot> m_shaders;
    Pool<PipelineSlot> m_pipelines;
    Pool<CommandBufferSlot> m_command_buffer_pool;

    VkBuffer m_fallback_ubo = VK_NULL_HANDLE;
    VmaAllocation m_fallback_ubo_allocation = nullptr;
    VkImage m_white_image = VK_NULL_HANDLE;
    VmaAllocation m_white_allocation = nullptr;
    VkImageView m_white_view = VK_NULL_HANDLE;
    VkSampler m_white_sampler = VK_NULL_HANDLE;

    bool m_frame_open = false;
};

// -----------------------------------------------------------------------------
// VkCommandBufferImpl
// -----------------------------------------------------------------------------

VkCommandBufferImpl::VkCommandBufferImpl(VkDeviceImpl& device, VkCommandBuffer buffer,
                                         std::uint32_t frame_index)
    : m_device(device), m_buffer(buffer), m_frame_index(frame_index) {}

void VkCommandBufferImpl::prepareFrame(std::uint32_t image_index) {
    m_image_index = image_index;
    m_recording = false;
    m_rendering = false;
    m_swapchain_clear_pending = true;
    m_offscreen = false;
    m_target_color = {};
    m_target_depth = {};
}

void VkCommandBufferImpl::begin() {
    if (m_recording) {
        return;  // 设备已经在 beginFrame() 里打开过一次
    }
    m_recording = true;
    m_rendering = false;
    m_pipeline = VK_NULL_HANDLE;
    m_pipeline_layout = VK_NULL_HANDLE;
    m_vertex_buffer = VK_NULL_HANDLE;
    m_vertex_offset = 0;
    m_instance_buffer = VK_NULL_HANDLE;
    m_instance_offset = 0;
    m_index_buffer = VK_NULL_HANDLE;
    m_uniform_buffers.fill(VK_NULL_HANDLE);
    m_uniform_offsets.fill(0);
    m_textures.fill(VK_NULL_HANDLE);
    m_samplers.fill(VK_NULL_HANDLE);
    m_bindings_dirty = true;
    m_set0 = m_device.allocDescriptorSet(m_frame_index, 0);
    m_set1 = m_device.allocDescriptorSet(m_frame_index, 1);
}

void VkCommandBufferImpl::ensureRendering() {
    if (m_rendering || !m_recording) {
        return;
    }

    // 目标是交换链还是离屏贴图，只影响"用哪张图、多大、转成什么布局"。
    TextureSlot* target_slot = m_offscreen ? m_device.textureSlot(m_target_color) : nullptr;
    TextureSlot* target_depth = (m_offscreen && m_target_depth.valid())
                                    ? m_device.textureSlot(m_target_depth)
                                    : nullptr;

    VkImage color_image = VK_NULL_HANDLE;
    VkImageView color_view = VK_NULL_HANDLE;
    VkImage depth_image = VK_NULL_HANDLE;
    VkImageView depth_view = VK_NULL_HANDLE;
    VkExtent2D target_extent{};
    std::uint32_t color_aspect = VK_IMAGE_ASPECT_COLOR_BIT;

    if (target_slot != nullptr) {
        color_image = target_slot->image;
        color_view = target_slot->view;
        target_extent = {target_slot->width, target_slot->height};
        if (target_depth != nullptr) {
            depth_image = target_depth->image;
            depth_view = target_depth->view;
        }
    } else {
        color_image = m_device.swapchainImage(m_image_index);
        color_view = m_device.swapchainView(m_image_index);
        target_extent = m_device.extent();
        depth_image = m_device.depthImage();
        depth_view = m_device.depthView();
    }

    VkImageMemoryBarrier barriers[2]{};
    barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    // UNDEFINED 表示"内容可以丢弃"：每帧都清屏，所以不需要把上一帧的内容带过来。
    barriers[0].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barriers[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].image = color_image;
    barriers[0].subresourceRange = {color_aspect, 0, 1, 0, 1};
    barriers[0].srcAccessMask = 0;
    // 注意：阶段掩码属于 vkCmdPipelineBarrier 的参数，不属于 barrier 结构体本身。
    barriers[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    std::uint32_t barrier_count = 1;
    if (depth_image != VK_NULL_HANDLE) {
        barriers[1] = barriers[0];
        barriers[1].image = depth_image;
        barriers[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        barriers[1].subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        barriers[1].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        barrier_count = 2;
    }

    vkCmdPipelineBarrier(m_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                         0, 0, nullptr, 0, nullptr, barrier_count, barriers);

    VkRenderingAttachmentInfo color{};
    color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView = color_view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    // 窗口那一趟一帧只清一次：离屏渲染结束后会重新 beginRendering，
    // 第二次若再 CLEAR，就会把这一帧先前画好的东西擦掉。
    const bool clear_now = m_offscreen || m_swapchain_clear_pending;
    color.loadOp = clear_now ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{m_clear_color[0], m_clear_color[1], m_clear_color[2],
                               m_clear_color[3]}};

    VkRenderingAttachmentInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth.imageView = depth_view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = clear_now ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {m_clear_depth, 0};

    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = {{0, 0}, target_extent};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    rendering.pDepthAttachment = (depth_image != VK_NULL_HANDLE) ? &depth : nullptr;
    vkCmdBeginRendering(m_buffer, &rendering);
    m_rendering = true;

    const float target_height = static_cast<float>(target_extent.height);
    // 负高度视口 = 把 Vulkan 的 "NDC 里 Y 向下" 翻成 OpenGL 的 "Y 向上"。
    // 但这只对**窗口**目标成立：离屏贴图要的是"行序与 GL 一致"，
    // 也就是 clip 空间的底边落在贴图第 0 行。若对离屏也翻转，
    // 贴图里存的就是上下颠倒的内容，采样出来必然镜像。
    const bool flip = target_slot == nullptr;
    // 视口/裁剪框的换算要按当前目标的尺寸与方向来（离屏时都不是窗口那一套）。
    m_target_extent = target_extent;
    m_flip_viewport = flip;
    if (!m_offscreen) {
        m_swapchain_clear_pending = false;
    }

    const VkViewport viewport{
        0.0f, flip ? target_height : 0.0f, static_cast<float>(target_extent.width),
        flip ? -target_height : target_height, 0.0f, 1.0f};
    vkCmdSetViewport(m_buffer, 0, 1, &viewport);
    VkRect2D scissor{{0, 0}, target_extent};
    vkCmdSetScissor(m_buffer, 0, 1, &scissor);
    // frontFace 是动态状态，每换一次目标都要按新方向重新下发。
    applyFrontFace();
}

void VkCommandBufferImpl::finishRendering() {
    if (!m_rendering) {
        return;
    }
    vkCmdEndRendering(m_buffer);
    m_rendering = false;

    TextureSlot* target_slot = m_offscreen ? m_device.textureSlot(m_target_color) : nullptr;

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    // 离屏图之后要被采样，交换链图之后要交给呈现引擎。
    barrier.newLayout = (target_slot != nullptr) ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                 : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = (target_slot != nullptr) ? target_slot->image
                                             : m_device.swapchainImage(m_image_index);
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = (target_slot != nullptr) ? VK_ACCESS_SHADER_READ_BIT : 0;
    vkCmdPipelineBarrier(m_buffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         (target_slot != nullptr) ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                                  : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &barrier);
}

void VkCommandBufferImpl::beginRenderPass(TextureHandle color, TextureHandle depth) {
    // 空的颜色句柄 = 回到交换链（"画到屏幕上"）。场景层用 pass 不传目标来表达这件事。
    if (!color.valid()) {
        finishRendering();
        m_offscreen = false;
        m_target_color = {};
        m_target_depth = {};
        ensureRendering();
        return;
    }

    TextureSlot* color_slot = m_device.textureSlot(color);
    if (color_slot == nullptr || !hasFlag(color_slot->usage, TextureUsage::RenderTarget)) {
        vkLog().debug("beginRenderPass: color texture is not a render target");
        return;
    }
    TextureSlot* depth_slot = depth.valid() ? m_device.textureSlot(depth) : nullptr;
    if (depth.valid() &&
        (depth_slot == nullptr || !hasFlag(depth_slot->usage, TextureUsage::DepthTarget))) {
        vkLog().debug("beginRenderPass: depth texture is not a depth target");
        return;
    }
    if (depth_slot != nullptr &&
        (depth_slot->width != color_slot->width || depth_slot->height != color_slot->height)) {
        vkLog().debug("beginRenderPass: color {}x{} and depth {}x{} size mismatch",
                      color_slot->width, color_slot->height, depth_slot->width, depth_slot->height);
        return;
    }

    // 先把窗口那一趟收尾（如果已经开了），再切到离屏目标。
    finishRendering();
    m_offscreen = true;
    m_target_color = color;
    m_target_depth = depth;
    ensureRendering();
}

void VkCommandBufferImpl::endRenderPass() {
    if (!m_offscreen) {
        return;
    }
    // finishRendering 会把离屏图转到 SHADER_READ_ONLY，之后才能被采样。
    finishRendering();
    m_offscreen = false;
    m_target_color = {};
    m_target_depth = {};
}

void VkCommandBufferImpl::end() {
    if (!m_recording) {
        return;
    }
    ensureRendering();
    finishRendering();
    vkEndCommandBuffer(m_buffer);
    m_recording = false;
}

void VkCommandBufferImpl::bindPipeline(PipelineHandle pipeline) {
    PipelineSlot* slot = m_device.pipelineSlot(pipeline);
    if (slot == nullptr) {
        return;
    }
    m_pipeline = slot->pipeline;
    m_pipeline_layout = slot->layout;
    m_push_size = slot->push_constant_size;
    m_front_face = slot->front_face;
    // 管线里的 frontFace 是动态状态，必须在这里显式下发一次；
    // 离屏目标不翻转视口，光栅化绕序与窗口那趟相反，所以要跟着翻过来。
    if (m_rendering) {
        applyFrontFace();
    }
}

void VkCommandBufferImpl::bindVertexBuffer(BufferHandle buffer, std::uint64_t offset) {
    BufferSlot* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        return;
    }
    m_vertex_buffer = slot->buffer;
    m_vertex_offset = offset;
}

void VkCommandBufferImpl::bindVertexStreams() {
    if (m_vertex_buffer == VK_NULL_HANDLE) {
        return;
    }
    VkBuffer buffers[2] = {m_vertex_buffer, m_instance_buffer};
    VkDeviceSize offsets[2] = {m_vertex_offset, m_instance_offset};
    const std::uint32_t count = m_instance_buffer != VK_NULL_HANDLE ? 2u : 1u;
    vkCmdBindVertexBuffers(m_buffer, 0, count, buffers, offsets);
}

void VkCommandBufferImpl::bindInstanceBuffer(BufferHandle buffer, std::uint64_t offset) {
    BufferSlot* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        return;
    }
    m_instance_buffer = slot->buffer;
    m_instance_offset = offset;
}

void VkCommandBufferImpl::bindIndexBuffer(BufferHandle buffer, bool wide_indices,
                                          std::uint64_t offset) {
    BufferSlot* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        return;
    }
    m_index_buffer = slot->buffer;
    m_index_type = wide_indices ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    (void)offset;
    ensureRendering();
    vkCmdBindIndexBuffer(m_buffer, slot->buffer, 0, m_index_type);
}

void VkCommandBufferImpl::bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) {
    if (binding >= kMaxUniformBindings) {
        vkLog().debug("bindUniformBuffer binding {} exceeds {}", binding, kMaxUniformBindings);
        return;
    }
    BufferSlot* slot = m_device.bufferSlot(buffer);
    m_uniform_buffers[binding] = slot != nullptr ? slot->buffer : VK_NULL_HANDLE;
    m_uniform_offsets[binding] = 0;
    m_bindings_dirty = true;
}

void VkCommandBufferImpl::bindTexture(TextureHandle texture, std::uint32_t binding) {
    if (binding >= kMaxTextureBindings) {
        vkLog().debug("bindTexture binding {} exceeds {}", binding, kMaxTextureBindings);
        return;
    }
    TextureSlot* slot = m_device.textureSlot(texture);
    m_textures[binding] = slot != nullptr ? slot->view : m_device.fallbackView();
    m_samplers[binding] = slot != nullptr ? slot->sampler : m_device.fallbackSampler();
    m_bindings_dirty = true;
}

void VkCommandBufferImpl::flushBindings() {
    if (!m_bindings_dirty || m_set0 == VK_NULL_HANDLE) {
        return;
    }

    VkDescriptorBufferInfo buffer_infos[kMaxUniformBindings]{};
    VkDescriptorImageInfo image_infos[kMaxTextureBindings]{};
    VkWriteDescriptorSet writes[kMaxUniformBindings + kMaxTextureBindings]{};
    std::uint32_t write_count = 0;

    for (std::uint32_t i = 0; i < kMaxUniformBindings; ++i) {
        buffer_infos[i].buffer =
            m_uniform_buffers[i] != VK_NULL_HANDLE ? m_uniform_buffers[i] : m_device.fallbackUniform();
        buffer_infos[i].offset = m_uniform_offsets[i];
        buffer_infos[i].range = VK_WHOLE_SIZE;

        VkWriteDescriptorSet& write = writes[write_count++];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_set0;
        write.dstBinding = i;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &buffer_infos[i];
    }

    for (std::uint32_t i = 0; i < kMaxTextureBindings; ++i) {
        image_infos[i].imageView = m_textures[i] != VK_NULL_HANDLE ? m_textures[i]
                                                                   : m_device.fallbackView();
        image_infos[i].sampler = m_samplers[i] != VK_NULL_HANDLE ? m_samplers[i]
                                                                 : m_device.fallbackSampler();
        image_infos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet& write = writes[write_count++];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_set1;
        write.dstBinding = i;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image_infos[i];
    }

    vkUpdateDescriptorSets(m_device.device(), write_count, writes, 0, nullptr);
    m_bindings_dirty = false;

    if (m_pipeline_layout != VK_NULL_HANDLE) {
        const VkDescriptorSet sets[2] = {m_set0, m_set1};
        vkCmdBindDescriptorSets(m_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline_layout, 0, 2,
                                sets, 0, nullptr);
    }
}

void VkCommandBufferImpl::pushConstants(std::span<const std::byte> data) {
    if (m_pipeline_layout == VK_NULL_HANDLE) {
        return;
    }
    const std::uint32_t size = static_cast<std::uint32_t>(
        std::min<std::size_t>(data.size(), m_push_size));
    vkCmdPushConstants(m_buffer, m_pipeline_layout,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, size,
                       data.data());
}

void VkCommandBufferImpl::clearColorAndDepth(const float color[4], float depth) {
    for (int i = 0; i < 4; ++i) {
        m_clear_color[i] = color[i];
    }
    m_clear_depth = depth;
    if (m_rendering) {
        VkClearAttachment attachments[2]{};
        attachments[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachments[0].colorAttachment = 0;
        attachments[0].clearValue.color = {{color[0], color[1], color[2], color[3]}};
        attachments[1].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        attachments[1].clearValue.depthStencil = {depth, 0};
        VkClearRect rect{};
        rect.rect = {{0, 0}, m_device.extent()};
        rect.layerCount = 1;
        vkCmdClearAttachments(m_buffer, 2, attachments, 1, &rect);
    }
}

void VkCommandBufferImpl::setViewport(float x, float y, float width, float height, float min_depth,
                                     float max_depth) {
    ensureRendering();
    // 视口 y 按 GL 习惯：给出的 (x, y) 是**左下角**。
    // 窗口目标是翻转的，锚点 = 高度 - y、高度取负；
    // 离屏目标不翻转，锚点就是 y、高度取正。
    const float target_height = static_cast<float>(m_target_extent.height);
    const float anchor = m_flip_viewport ? (target_height - y) : y;
    const float signed_height = m_flip_viewport ? -height : height;
    const VkViewport viewport{x, anchor, width, signed_height, min_depth, max_depth};
    vkCmdSetViewport(m_buffer, 0, 1, &viewport);
}

void VkCommandBufferImpl::applyFrontFace() {
    // 视口翻转时，光栅化后的绕序和 clip 空间一致；不翻转时整个画面被上下镜像，
    // 绕序也跟着反过来。所以"正面"要按目标方向取反，否则背面剔除会剔错一半几何体。
    const VkFrontFace opposite = m_front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE
                                     ? VK_FRONT_FACE_CLOCKWISE
                                     : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    vkCmdSetFrontFace(m_buffer, m_flip_viewport ? m_front_face : opposite);
}

void VkCommandBufferImpl::setScissor(std::int32_t x, std::int32_t y, std::uint32_t width,
                                     std::uint32_t height) {
    ensureRendering();
    // 视口被翻过来了，裁剪框也要跟着换算：GL 的 y 从底边算，Vulkan 的从顶边算。
    const std::int32_t target_height = static_cast<std::int32_t>(m_target_extent.height);
    const std::int32_t rect_y = m_flip_viewport ? target_height - y - static_cast<std::int32_t>(height) : y;
    VkRect2D rect{{x, rect_y}, {width, height}};
    vkCmdSetScissor(m_buffer, 0, 1, &rect);
}

void VkCommandBufferImpl::draw(std::uint32_t vertex_count, std::uint32_t instance_count,
                               std::uint32_t first_vertex, std::uint32_t first_instance) {
    ensureRendering();
    if (m_pipeline == VK_NULL_HANDLE) {
        return;
    }
    vkCmdBindPipeline(m_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
    flushBindings();
    bindVertexStreams();
    vkCmdDraw(m_buffer, vertex_count, instance_count, first_vertex, first_instance);
}

void VkCommandBufferImpl::drawIndexed(std::uint32_t index_count, std::uint32_t instance_count,
                                      std::uint32_t first_index, std::int32_t vertex_offset,
                                      std::uint32_t first_instance) {
    ensureRendering();
    if (m_pipeline == VK_NULL_HANDLE || m_index_buffer == VK_NULL_HANDLE) {
        return;
    }
    vkCmdBindPipeline(m_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
    flushBindings();
    bindVertexStreams();
    vkCmdDrawIndexed(m_buffer, index_count, instance_count, first_index, vertex_offset,
                     first_instance);
}

void VkCommandBufferImpl::drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset,
                                              std::uint32_t draw_count, std::uint32_t stride) {
    ensureRendering();
    BufferSlot* slot = m_device.bufferSlot(buffer);
    if (m_pipeline == VK_NULL_HANDLE || slot == nullptr) {
        return;
    }
    vkCmdBindPipeline(m_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
    flushBindings();
    bindVertexStreams();
    vkCmdDrawIndexedIndirect(m_buffer, slot->buffer, offset, draw_count, stride);
}

// -----------------------------------------------------------------------------
// 设备实现
// -----------------------------------------------------------------------------

VkDeviceImpl::VkDeviceImpl(const DeviceDesc& desc) : m_desc(desc), m_window(desc.window) {
    m_frames_in_flight = std::clamp<std::uint32_t>(desc.frames_in_flight, 1, kMaxFramesInFlight);
    m_info.backend = Backend::Vulkan;
    m_info.shading_language = "SPIR-V";

    // 每个阶段都自检前置条件：任何一步失败就停在这里，不再带着半初始化的
    // 设备往下走——后面每个 vk* 调用都会解引用空句柄，崩溃点会漂到很远的地方。
    createInstance();
    if (m_instance == VK_NULL_HANDLE) {
        vkLog().debug("Vulkan: instance creation failed, device is not usable");
        return;
    }
    createSurface();
    if (m_surface == VK_NULL_HANDLE) {
        vkLog().debug("Vulkan: surface creation failed, device is not usable");
        return;
    }
    pickPhysicalDevice();
    if (m_physical == VK_NULL_HANDLE) {
        vkLog().debug("Vulkan: no suitable physical device, device is not usable");
        return;
    }
    createDevice();
    if (m_device == VK_NULL_HANDLE) {
        vkLog().debug("Vulkan: logical device creation failed, device is not usable");
        return;
    }
    createAllocator();
    if (m_allocator == nullptr) {
        vkLog().debug("Vulkan: VMA allocator creation failed, device is not usable");
        return;
    }
    createSwapchain();
    if (m_swapchain == VK_NULL_HANDLE) {
        vkLog().debug("Vulkan: swapchain creation failed, device is not usable");
        return;
    }
    createSwapchainViews();
    createDepthResources();
    createDescriptorLayouts();
    createDescriptorPools();
    createFrameResources();
    createFallbackResources();
}

VkDeviceImpl::~VkDeviceImpl() {
    if (m_device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(m_device);
    }

    if (m_white_sampler != VK_NULL_HANDLE) {
        vkDestroySampler(m_device, m_white_sampler, nullptr);
    }
    if (m_white_view != VK_NULL_HANDLE) {
        vkDestroyImageView(m_device, m_white_view, nullptr);
    }
    if (m_white_image != VK_NULL_HANDLE && m_allocator != nullptr) {
        vmaDestroyImage(m_allocator, m_white_image, m_white_allocation);
    }
    if (m_fallback_ubo != VK_NULL_HANDLE && m_allocator != nullptr) {
        vmaDestroyBuffer(m_allocator, m_fallback_ubo, m_fallback_ubo_allocation);
    }

    for (std::uint32_t i = 0; i < m_frames_in_flight; ++i) {
        if (m_in_flight[i] != VK_NULL_HANDLE) {
            vkDestroyFence(m_device, m_in_flight[i], nullptr);
        }
        if (m_render_finished[i] != VK_NULL_HANDLE) {
            vkDestroySemaphore(m_device, m_render_finished[i], nullptr);
        }
        if (m_image_available[i] != VK_NULL_HANDLE) {
            vkDestroySemaphore(m_device, m_image_available[i], nullptr);
        }
        if (m_descriptor_pools[i] != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(m_device, m_descriptor_pools[i], nullptr);
        }
    }

    for (std::unique_ptr<VkCommandBufferImpl>& frame : m_frame_objects) {
        frame.reset();
    }

    if (m_command_pool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(m_device, m_command_pool, nullptr);
    }
    for (VkDescriptorSetLayout layout : m_set_layouts) {
        if (layout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(m_device, layout, nullptr);
        }
    }

    destroySwapchain();

    if (m_allocator != nullptr) {
        vmaDestroyAllocator(m_allocator);
    }
    if (m_device != VK_NULL_HANDLE) {
        vkDestroyDevice(m_device, nullptr);
    }
    if (m_surface != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
    }
    if (m_debug_messenger != VK_NULL_HANDLE) {
        auto destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroy_messenger != nullptr) {
            destroy_messenger(m_instance, m_debug_messenger, nullptr);
        }
    }
    if (m_instance != VK_NULL_HANDLE) {
        vkDestroyInstance(m_instance, nullptr);
    }
}

void VkDeviceImpl::createInstance() {
    // SDL 必须先加载 Vulkan 加载器：后面 SDL_Vulkan_GetInstanceExtensions /
    // SDL_Vulkan_CreateSurface 都建立在"SDL 已经持有 loader 句柄"这个前提上。
    // 传 nullptr 表示用系统默认的 vulkan-1.dll。
    if (!SDL_Vulkan_LoadLibrary(nullptr)) {
        vkLog().debug("SDL_Vulkan_LoadLibrary failed: {}", SDL_GetError());
        return;
    }
    if (volkInitialize() != VK_SUCCESS) {
        vkLog().debug("volkInitialize failed: no Vulkan loader on this machine");
        return;
    }

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "MyCraft";
    app.applicationVersion = VK_MAKE_VERSION(0, 5, 0);
    app.pEngineName = "mc";
    app.engineVersion = VK_MAKE_VERSION(0, 5, 0);
    app.apiVersion = VK_API_VERSION_1_3;

    std::uint32_t extension_count = 0;
    const char* const* sdl_extensions = SDL_Vulkan_GetInstanceExtensions(&extension_count);
    if (sdl_extensions == nullptr) {
        vkLog().debug("SDL_Vulkan_GetInstanceExtensions failed: {}", SDL_GetError());
        return;
    }
    std::vector<const char*> extensions(sdl_extensions, sdl_extensions + extension_count);

    const bool validation = m_desc.validation;
    if (validation) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    if (validation) {
        const char* layers[] = {"VK_LAYER_KHRONOS_validation"};
        info.enabledLayerCount = 1;
        info.ppEnabledLayerNames = layers;
    }

    if (!check(vkCreateInstance(&info, nullptr, &m_instance), "vkCreateInstance")) {
        return;
    }
    volkLoadInstance(m_instance);

    if (!validation) {
        return;
    }
    auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
    if (create_messenger == nullptr) {
        return;
    }
    VkDebugUtilsMessengerCreateInfoEXT messenger{};
    messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    messenger.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                   VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data,
                                   void*) -> VkBool32 {
        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
            vkLog().debug("[validation] {}", data->pMessage);
        } else {
            vkLog().debug("[validation] {}", data->pMessage);
        }
        return VK_FALSE;
    };
    create_messenger(m_instance, &messenger, nullptr, &m_debug_messenger);
}

void VkDeviceImpl::createSurface() {
    if (m_instance == VK_NULL_HANDLE || m_window == nullptr) {
        return;
    }
    if (!SDL_Vulkan_CreateSurface(m_window->nativeHandle(), m_instance, nullptr, &m_surface)) {
        vkLog().debug("SDL_Vulkan_CreateSurface failed: {}", SDL_GetError());
    }
}

void VkDeviceImpl::pickPhysicalDevice() {
    if (m_instance == VK_NULL_HANDLE || m_surface == VK_NULL_HANDLE) {
        return;
    }
    std::uint32_t count = 0;
    vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
    if (count == 0) {
        vkLog().debug("no Vulkan physical device");
        return;
    }
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(m_instance, &count, devices.data());

    for (VkPhysicalDevice candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_3) {
            continue;
        }

        std::uint32_t family_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &family_count, nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &family_count, families.data());

        std::uint32_t chosen = std::numeric_limits<std::uint32_t>::max();
        for (std::uint32_t i = 0; i < family_count; ++i) {
            if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
                continue;
            }
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, m_surface, &present);
            if (present == VK_TRUE) {
                chosen = i;
                break;
            }
        }
        if (chosen == std::numeric_limits<std::uint32_t>::max()) {
            continue;
        }

        VkPhysicalDeviceVulkan13Features features13{};
        features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        VkPhysicalDeviceFeatures2 features2{};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &features13;
        vkGetPhysicalDeviceFeatures2(candidate, &features2);
        if (features13.dynamicRendering != VK_TRUE) {
            continue;
        }

        m_physical = candidate;
        m_queue_family = chosen;
        m_info.name = properties.deviceName;
        m_info.api_major = VK_API_VERSION_MAJOR(properties.apiVersion);
        m_info.api_minor = VK_API_VERSION_MINOR(properties.apiVersion);
        break;
    }

    if (m_physical == VK_NULL_HANDLE) {
        vkLog().debug("no Vulkan 1.3 device with dynamic rendering and a present queue");
    }
}

void VkDeviceImpl::createDevice() {
    if (m_physical == VK_NULL_HANDLE) {
        return;
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{};
    queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue.queueFamilyIndex = m_queue_family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;

    VkPhysicalDeviceVulkan13Features features13{};
    features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    features13.dynamicRendering = VK_TRUE;
    features13.synchronization2 = VK_TRUE;

    VkPhysicalDeviceFeatures features10{};
    features10.samplerAnisotropy = VK_TRUE;
    features10.independentBlend = VK_TRUE;

    VkPhysicalDeviceFeatures2 features2{};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.features = features10;
    features2.pNext = &features13;

    const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.pNext = &features2;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = extensions;

    if (!check(vkCreateDevice(m_physical, &info, nullptr, &m_device), "vkCreateDevice")) {
        return;
    }
    volkLoadDevice(m_device);
    vkGetDeviceQueue(m_device, m_queue_family, 0, &m_queue);

    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(m_physical, &properties);
    VkPhysicalDeviceDriverProperties driver{};
    driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    VkPhysicalDeviceProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2.pNext = &driver;
    vkGetPhysicalDeviceProperties2(m_physical, &properties2);
    m_info.driver = driver.driverName;
}

void VkDeviceImpl::createAllocator() {
    if (m_device == VK_NULL_HANDLE) {
        return;
    }

    VmaVulkanFunctions functions{};
    functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo info{};
    info.vulkanApiVersion = VK_API_VERSION_1_3;
    info.instance = m_instance;
    info.physicalDevice = m_physical;
    info.device = m_device;
    info.pVulkanFunctions = &functions;
    if (vmaCreateAllocator(&info, &m_allocator) != VK_SUCCESS) {
        vkLog().debug("vmaCreateAllocator failed");
        m_allocator = nullptr;
    }
}

void VkDeviceImpl::createSwapchain() {
    if (m_device == VK_NULL_HANDLE || m_window == nullptr || m_surface == VK_NULL_HANDLE) {
        return;
    }

    VkSurfaceCapabilitiesKHR capabilities{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physical, m_surface, &capabilities);

    std::uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical, m_surface, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical, m_surface, &format_count, formats.data());

    VkSurfaceFormatKHR chosen = formats.empty() ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}
                                                : formats.front();
    for (const VkSurfaceFormatKHR& candidate : formats) {
        if (candidate.format == VK_FORMAT_B8G8R8A8_UNORM) {
            chosen = candidate;
            break;
        }
    }
    m_color_format = chosen.format;

    m_extent = capabilities.currentExtent;
    if (m_extent.width == std::numeric_limits<std::uint32_t>::max()) {
        m_extent.width = static_cast<std::uint32_t>(m_window->width());
        m_extent.height = static_cast<std::uint32_t>(m_window->height());
    }
    m_extent.width = std::clamp(m_extent.width, capabilities.minImageExtent.width,
                               capabilities.maxImageExtent.width);
    m_extent.height = std::clamp(m_extent.height, capabilities.minImageExtent.height,
                                capabilities.maxImageExtent.height);

    std::uint32_t image_count = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && image_count > capabilities.maxImageCount) {
        image_count = capabilities.maxImageCount;
    }

    VkSwapchainCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = m_surface;
    info.minImageCount = image_count;
    info.imageFormat = chosen.format;
    info.imageColorSpace = chosen.colorSpace;
    info.imageExtent = m_extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = capabilities.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode = m_desc.vsync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
    info.clipped = VK_TRUE;

    if (!check(vkCreateSwapchainKHR(m_device, &info, nullptr, &m_swapchain), "vkCreateSwapchainKHR")) {
        return;
    }

    std::uint32_t swap_image_count = 0;
    vkGetSwapchainImagesKHR(m_device, m_swapchain, &swap_image_count, nullptr);
    m_swap_images.resize(swap_image_count);
    vkGetSwapchainImagesKHR(m_device, m_swapchain, &swap_image_count, m_swap_images.data());
}

void VkDeviceImpl::createSwapchainViews() {
    m_swap_views.resize(m_swap_images.size(), VK_NULL_HANDLE);
    for (std::size_t i = 0; i < m_swap_images.size(); ++i) {
        VkImageViewCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        info.image = m_swap_images[i];
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = m_color_format;
        info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (!check(vkCreateImageView(m_device, &info, nullptr, &m_swap_views[i]),
                   "vkCreateImageView(swapchain)")) {
            return;
        }
    }
}

void VkDeviceImpl::createDepthResources() {
    if (m_allocator == nullptr) {
        return;
    }

    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = kDepthFormat;
    info.extent = {m_extent.width, m_extent.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    if (vmaCreateImage(m_allocator, &info, &allocation, &m_depth_image, &m_depth_allocation,
                       nullptr) != VK_SUCCESS) {
        vkLog().debug("depth image creation failed");
        return;
    }

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = m_depth_image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = kDepthFormat;
    view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    check(vkCreateImageView(m_device, &view, nullptr, &m_depth_view), "vkCreateImageView(depth)");
}

void VkDeviceImpl::createDescriptorLayouts() {
    if (m_device == VK_NULL_HANDLE) {
        return;
    }
    VkDescriptorSetLayoutBinding bindings[kMaxUniformBindings]{};
    for (std::uint32_t i = 0; i < kMaxUniformBindings; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorCount = 1;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bindings[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo set0{};
    set0.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set0.bindingCount = kMaxUniformBindings;
    set0.pBindings = bindings;

    VkDescriptorSetLayoutBinding texture_bindings[kMaxTextureBindings]{};
    for (std::uint32_t i = 0; i < kMaxTextureBindings; ++i) {
        texture_bindings[i].binding = i;
        texture_bindings[i].descriptorCount = 1;
        texture_bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        texture_bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo set1{};
    set1.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set1.bindingCount = kMaxTextureBindings;
    set1.pBindings = texture_bindings;

    check(vkCreateDescriptorSetLayout(m_device, &set0, nullptr, &m_set_layouts[0]),
          "vkCreateDescriptorSetLayout(set0)");
    check(vkCreateDescriptorSetLayout(m_device, &set1, nullptr, &m_set_layouts[1]),
          "vkCreateDescriptorSetLayout(set1)");
}

void VkDeviceImpl::createDescriptorPools() {
    if (m_device == VK_NULL_HANDLE) {
        return;
    }
    for (std::uint32_t i = 0; i < m_frames_in_flight; ++i) {
        const VkDescriptorPoolSize sizes[2] = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kMaxUniformBindings},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextureBindings},
        };
        VkDescriptorPoolCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        info.maxSets = 2;
        info.poolSizeCount = 2;
        info.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(m_device, &info, nullptr, &m_descriptor_pools[i]),
              "vkCreateDescriptorPool");
    }
}

void VkDeviceImpl::createFrameResources() {
    if (m_device == VK_NULL_HANDLE) {
        return;
    }
    VkCommandPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = m_queue_family;
    if (!check(vkCreateCommandPool(m_device, &pool, nullptr, &m_command_pool),
               "vkCreateCommandPool")) {
        return;
    }

    for (std::uint32_t i = 0; i < m_frames_in_flight; ++i) {
        VkCommandBufferAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        alloc.commandPool = m_command_pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(m_device, &alloc, &m_command_buffers[i]),
              "vkAllocateCommandBuffers");

        VkSemaphoreCreateInfo semaphore{};
        semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        check(vkCreateSemaphore(m_device, &semaphore, nullptr, &m_image_available[i]),
              "vkCreateSemaphore");
        check(vkCreateSemaphore(m_device, &semaphore, nullptr, &m_render_finished[i]),
              "vkCreateSemaphore");

        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        check(vkCreateFence(m_device, &fence, nullptr, &m_in_flight[i]), "vkCreateFence");

        m_frame_objects[i] =
            std::make_unique<VkCommandBufferImpl>(*this, m_command_buffers[i], i);
    }
}

void VkDeviceImpl::createFallbackResources() {
    if (m_allocator == nullptr || m_device == VK_NULL_HANDLE) {
        return;
    }

    VkBufferCreateInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.size = 256;
    buffer.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;

    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
    allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo allocation_info{};
    if (vmaCreateBuffer(m_allocator, &buffer, &allocation, &m_fallback_ubo,
                        &m_fallback_ubo_allocation, &allocation_info) == VK_SUCCESS) {
        if (allocation_info.pMappedData != nullptr) {
            std::memset(allocation_info.pMappedData, 0, 256);
        }
    }

    // 1x1 白色贴图：没绑定贴图时描述符里放它，避免写入空句柄。
    VkImageCreateInfo image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R8G8B8A8_UNORM;
    image.extent = {1, 1, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo image_allocation{};
    image_allocation.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    if (vmaCreateImage(m_allocator, &image, &image_allocation, &m_white_image, &m_white_allocation,
                       nullptr) != VK_SUCCESS) {
        vkLog().debug("white texture creation failed");
        return;
    }

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = m_white_image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_R8G8B8A8_UNORM;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    check(vkCreateImageView(m_device, &view, nullptr, &m_white_view), "vkCreateImageView(white)");

    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    check(vkCreateSampler(m_device, &sampler, nullptr, &m_white_sampler), "vkCreateSampler");

    // 把白色贴图写成 1x1 白像素（这里不能走 updateTexture：它是给已注册句柄用的）。
    {
        const std::uint32_t white = 0xFFFFFFFFu;
        VkBufferCreateInfo staging_info{};
        staging_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        staging_info.size = sizeof(white);
        staging_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo staging_allocation{};
        staging_allocation.usage = VMA_MEMORY_USAGE_CPU_ONLY;
        // 必须带 MAPPED：没有这个标志 vmaCreateBuffer 不会帮你映射，
        // 返回的 VmaAllocationInfo::pMappedData 是空指针（直接 memcpy 就是写 0 地址）。
        staging_allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VkBuffer staging = VK_NULL_HANDLE;
        VmaAllocation staging_memory = nullptr;
        VmaAllocationInfo staging_mapped{};
        if (vmaCreateBuffer(m_allocator, &staging_info, &staging_allocation, &staging,
                            &staging_memory, &staging_mapped) == VK_SUCCESS &&
            staging_mapped.pMappedData != nullptr) {
            std::memcpy(staging_mapped.pMappedData, &white, sizeof(white));
            VkCommandBuffer cmd = beginSingleTime();
            transitionImage(cmd, m_white_image, VK_IMAGE_LAYOUT_UNDEFINED,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1,
                            1);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            vkCmdCopyBufferToImage(cmd, staging, m_white_image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            transitionImage(cmd, m_white_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
                            1, 1);
            endSingleTime(cmd);
            vmaDestroyBuffer(m_allocator, staging, staging_memory);
        }
    }
}

VkDescriptorSet VkDeviceImpl::allocDescriptorSet(std::uint32_t frame_index,
                                                 std::uint32_t set_index) {
    VkDescriptorPool pool = m_descriptor_pools[frame_index];
    VkDescriptorSetLayout layout = m_set_layouts[set_index];
    if (pool == VK_NULL_HANDLE || layout == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    info.descriptorPool = pool;
    info.descriptorSetCount = 1;
    info.pSetLayouts = &layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(m_device, &info, &set) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return set;
}

void VkDeviceImpl::transitionImage(VkCommandBuffer cmd, VkImage image, VkImageLayout from,
                                   VkImageLayout to, VkImageAspectFlags aspect,
                                   std::uint32_t layers, std::uint32_t mips) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {aspect, 0, mips, 0, layers};

    VkPipelineStageFlags source_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkPipelineStageFlags destination_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    if (from == VK_IMAGE_LAYOUT_UNDEFINED && to == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        source_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        destination_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (from == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL &&
               to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        source_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        destination_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    } else {
        barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    }

    vkCmdPipelineBarrier(cmd, source_stage, destination_stage, 0, 0, nullptr, 0, nullptr, 1,
                         &barrier);
}

VkCommandBuffer VkDeviceImpl::beginSingleTime() {
    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = m_command_pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(m_device, &alloc, &cmd) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    return cmd;
}

void VkDeviceImpl::endSingleTime(VkCommandBuffer cmd) {
    if (cmd == VK_NULL_HANDLE) {
        return;
    }
    vkEndCommandBuffer(cmd);
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    vkQueueSubmit(m_queue, 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(m_queue);
    vkFreeCommandBuffers(m_device, m_command_pool, 1, &cmd);
}

void VkDeviceImpl::destroySwapchain() {
    for (VkImageView view : m_swap_views) {
        if (view != VK_NULL_HANDLE) {
            vkDestroyImageView(m_device, view, nullptr);
        }
    }
    m_swap_views.clear();
    m_swap_images.clear();

    if (m_depth_view != VK_NULL_HANDLE) {
        vkDestroyImageView(m_device, m_depth_view, nullptr);
        m_depth_view = VK_NULL_HANDLE;
    }
    if (m_depth_image != VK_NULL_HANDLE) {
        vmaDestroyImage(m_allocator, m_depth_image, m_depth_allocation);
        m_depth_image = VK_NULL_HANDLE;
        m_depth_allocation = nullptr;
    }
    if (m_swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(m_device, m_swapchain, nullptr);
        m_swapchain = VK_NULL_HANDLE;
    }
}

void VkDeviceImpl::recreateSwapchain() {
    vkDeviceWaitIdle(m_device);
    destroySwapchain();
    createSwapchain();
    createSwapchainViews();
    createDepthResources();
}

BufferSlot* VkDeviceImpl::bufferSlot(BufferHandle handle) noexcept {
    return m_buffers.get(handle.index, handle.generation);
}

TextureSlot* VkDeviceImpl::textureSlot(TextureHandle handle) noexcept {
    return m_textures.get(handle.index, handle.generation);
}

PipelineSlot* VkDeviceImpl::pipelineSlot(PipelineHandle handle) noexcept {
    return m_pipelines.get(handle.index, handle.generation);
}

BufferRef VkDeviceImpl::createBuffer(const BufferDesc& desc) {
    if (m_allocator == nullptr || desc.size == 0) {
        return {};
    }

    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = desc.size;
    info.usage = toVkBufferUsage(desc.usage);
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocation{};
    allocation.usage = desc.dynamic ? VMA_MEMORY_USAGE_CPU_TO_GPU : VMA_MEMORY_USAGE_AUTO;
    allocation.flags = desc.dynamic ? (VMA_ALLOCATION_CREATE_MAPPED_BIT |
                                       VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT)
                                    : VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;

    BufferSlot slot{};
    slot.size = desc.size;
    slot.dynamic = desc.dynamic;
    VmaAllocationInfo allocation_info{};
    if (vmaCreateBuffer(m_allocator, &info, &allocation, &slot.buffer, &slot.allocation,
                        &allocation_info) != VK_SUCCESS) {
        vkLog().debug("createBuffer failed ({} bytes)", desc.size);
        return {};
    }
    slot.mapped = allocation_info.pMappedData;

    const std::uint32_t index = m_buffers.alloc(std::move(slot));
    const BufferHandle handle{index, m_buffers.generationOf(index)};
    return BufferRef(m_self, handle, &destroyBufferThunk);
}

TextureRef VkDeviceImpl::createTexture(const TextureDesc& desc) {
    if (m_allocator == nullptr) {
        return {};
    }

    TextureSlot slot{};
    slot.format = desc.format;
    slot.width = std::max(1u, desc.width);
    slot.height = std::max(1u, desc.height);
    slot.layers = std::max(1u, desc.array_layers);
    slot.mips = std::max(1u, desc.mip_levels);
    slot.sampled = hasFlag(desc.usage, TextureUsage::Sampled);
    slot.usage = desc.usage;

    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = toVkFormat(desc.format);
    info.extent = {desc.width, desc.height, 1};
    info.mipLevels = slot.mips;
    info.arrayLayers = slot.layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    // TRANSFER_DST 是上传用的；mip 链要靠 blit 从上一级读，所以多级时还要 TRANSFER_SRC。
    info.usage = toVkUsage(desc.usage) | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (slot.mips > 1) {
        info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    if (vmaCreateImage(m_allocator, &info, &allocation, &slot.image, &slot.allocation, nullptr) !=
        VK_SUCCESS) {
        vkLog().debug("createTexture failed ({}x{})", desc.width, desc.height);
        return {};
    }

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = slot.image;
    // 视图类型跟着引擎的约定走：贴图一律按 2D 数组暴露（层数 1 也是数组），
    // 这样 sampler2DArray 在两边的语义完全一致。
    view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view.format = toVkFormat(desc.format);
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, slot.mips, 0, slot.layers};
    vkCreateImageView(m_device, &view, nullptr, &slot.view);

    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = toVkFilter(desc.sampler.mag_filter);
    sampler.minFilter = toVkFilter(desc.sampler.min_filter);
    sampler.mipmapMode = toVkMipmapMode(desc.sampler.mipmap_filter);
    sampler.addressModeU = toVkWrap(desc.sampler.wrap_u);
    sampler.addressModeV = toVkWrap(desc.sampler.wrap_v);
    sampler.addressModeW = toVkWrap(desc.sampler.wrap_u);
    sampler.maxLod = static_cast<float>(slot.mips);
    vkCreateSampler(m_device, &sampler, nullptr, &slot.sampler);

    if (slot.sampled) {
        VkCommandBuffer cmd = beginSingleTime();
        transitionImage(cmd, slot.image, VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
                        slot.layers, slot.mips);
        endSingleTime(cmd);
    }

    const std::uint32_t index = m_textures.alloc(std::move(slot));
    TextureHandle result{index, m_textures.generationOf(index)};
    return TextureRef(m_self, result, &destroyTextureThunk);
}

ShaderRef VkDeviceImpl::createShader(const ShaderDesc& desc) {
    if (desc.language != ShaderLanguage::SpirV) {
        vkLog().debug("createShader: Vulkan 后端只接受 SPIR-V，收到 GLSL/HLSL/MSL");
        return {};
    }
    if (desc.bytecode.empty()) {
        return {};
    }

    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = desc.bytecode.size();
    info.pCode = reinterpret_cast<const std::uint32_t*>(desc.bytecode.data());

    ShaderSlot slot{};
    if (vkCreateShaderModule(m_device, &info, nullptr, &slot.module) != VK_SUCCESS) {
        vkLog().debug("vkCreateShaderModule failed ({})", desc.debug_name);
        return {};
    }

    const std::uint32_t index = m_shaders.alloc(std::move(slot));
    ShaderHandle result{index, m_shaders.generationOf(index)};
    return ShaderRef(m_self, result, &destroyShaderThunk);
}

PipelineRef VkDeviceImpl::createPipeline(const PipelineDesc& desc) {
    ShaderSlot* vertex = m_shaders.get(desc.vertex_shader.index, desc.vertex_shader.generation);
    ShaderSlot* fragment =
        m_shaders.get(desc.fragment_shader.index, desc.fragment_shader.generation);
    if (vertex == nullptr || fragment == nullptr) {
        vkLog().debug("createPipeline: shader handle is stale");
        return {};
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex->module;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment->module;
    stages[1].pName = "main";

    std::vector<VkVertexInputBindingDescription> bindings;
    std::vector<VkVertexInputAttributeDescription> attributes;

    if (vertexStreamsConflict(desc.vertex_layout, desc.instance_layout)) {
        vkLog().debug("createPipeline: vertex layout and instance layout share a location ({})",
                      desc.debug_name);
        return {};
    }
    const auto append_stream = [&](const VertexLayout& layout, std::uint32_t binding_index,
                                   VkVertexInputRate rate) {
        if (!layout.valid() || layout.attributes.empty()) {
            return;
        }
        VkVertexInputBindingDescription binding{};
        binding.binding = binding_index;
        binding.stride = layout.stride;
        binding.inputRate = rate;
        bindings.push_back(binding);

        for (const VertexAttribute& attribute : layout.attributes) {
            const std::uint32_t locations = locationCount(attribute.format);
            for (std::uint32_t row = 0; row < locations; ++row) {
                VkVertexInputAttributeDescription description{};
                description.location = attribute.location + row;
                description.binding = binding_index;
                description.format = VK_FORMAT_R32G32B32A32_SFLOAT;
                const std::uint32_t components = componentCount(attribute.format);
                switch (components) {
                    case 1: description.format = VK_FORMAT_R32_SFLOAT; break;
                    case 2: description.format = VK_FORMAT_R32G32_SFLOAT; break;
                    case 3: description.format = VK_FORMAT_R32G32B32_SFLOAT; break;
                    default: description.format = VK_FORMAT_R32G32B32A32_SFLOAT; break;
                }
                description.offset = attribute.offset + row * components * sizeof(float);
                attributes.push_back(description);
            }
        }
    };

    append_stream(desc.vertex_layout, 0, VK_VERTEX_INPUT_RATE_VERTEX);
    append_stream(desc.instance_layout, 1, VK_VERTEX_INPUT_RATE_INSTANCE);

    VkPipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex_input.vertexBindingDescriptionCount = static_cast<std::uint32_t>(bindings.size());
    vertex_input.pVertexBindingDescriptions = bindings.data();
    vertex_input.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
    vertex_input.pVertexAttributeDescriptions = attributes.data();

    VkPipelineInputAssemblyStateCreateInfo input_assembly{};
    input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    input_assembly.topology = toVkTopology(desc.state.rasterizer.topology);

    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.polygonMode = desc.state.rasterizer.wireframe ? VK_POLYGON_MODE_LINE
                                                             : VK_POLYGON_MODE_FILL;
    rasterizer.cullMode = toVkCullMode(desc.state.rasterizer.cull_mode);
    rasterizer.frontFace = toVkFrontFace(desc.state.rasterizer.front_face);
    // frontFace 是动态状态（下面的 dynamic_states 里声明了），这里填的值只是初始值，
    // 真正生效的是 ensureRendering()/bindPipeline() 里按目标方向调 vkCmdSetFrontFace。
    rasterizer.lineWidth = desc.state.rasterizer.line_width;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = desc.state.depth_stencil.depth_test ? VK_TRUE : VK_FALSE;
    depth.depthWriteEnable = desc.state.depth_stencil.depth_write ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp = toVkCompare(desc.state.depth_stencil.depth_compare);

    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.blendEnable = desc.state.blend.enabled ? VK_TRUE : VK_FALSE;
    blend_attachment.srcColorBlendFactor = toVkBlendFactor(desc.state.blend.src_color);
    blend_attachment.dstColorBlendFactor = toVkBlendFactor(desc.state.blend.dst_color);
    blend_attachment.colorBlendOp = toVkBlendOp(desc.state.blend.color_op);
    blend_attachment.srcAlphaBlendFactor = toVkBlendFactor(desc.state.blend.src_alpha);
    blend_attachment.dstAlphaBlendFactor = toVkBlendFactor(desc.state.blend.dst_alpha);
    blend_attachment.alphaBlendOp = toVkBlendOp(desc.state.blend.alpha_op);
    blend_attachment.colorWriteMask = desc.state.blend.write_mask & 0x01 ? VK_COLOR_COMPONENT_R_BIT : 0;
    if (desc.state.blend.write_mask & 0x02) {
        blend_attachment.colorWriteMask |= VK_COLOR_COMPONENT_G_BIT;
    }
    if (desc.state.blend.write_mask & 0x04) {
        blend_attachment.colorWriteMask |= VK_COLOR_COMPONENT_B_BIT;
    }
    if (desc.state.blend.write_mask & 0x08) {
        blend_attachment.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
    }

    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;

    const VkDynamicState dynamic_states[3] = {VK_DYNAMIC_STATE_VIEWPORT,
                                              VK_DYNAMIC_STATE_SCISSOR,
                                              VK_DYNAMIC_STATE_FRONT_FACE};
    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 3;
    dynamic.pDynamicStates = dynamic_states;

    VkPipelineLayoutCreateInfo layout_info{};
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount = 2;
    layout_info.pSetLayouts = m_set_layouts;

    VkPushConstantRange push_range{};
    if (desc.push_constant_size > 0) {
        push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        push_range.offset = 0;
        push_range.size = desc.push_constant_size;
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges = &push_range;
    }

    PipelineSlot slot{};
    slot.vertex_layout = desc.vertex_layout;
    slot.push_constant_size = desc.push_constant_size;
    slot.front_face = toVkFrontFace(desc.state.rasterizer.front_face);

    if (!check(vkCreatePipelineLayout(m_device, &layout_info, nullptr, &slot.layout),
               "vkCreatePipelineLayout")) {
        return {};
    }

    VkPipelineRenderingCreateInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &m_color_format;
    rendering.depthAttachmentFormat = kDepthFormat;

    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex_input;
    info.pInputAssemblyState = &input_assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &rasterizer;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = slot.layout;

    if (!check(vkCreateGraphicsPipelines(m_device, VK_NULL_HANDLE, 1, &info, nullptr,
                                        &slot.pipeline),
               "vkCreateGraphicsPipelines")) {
        vkDestroyPipelineLayout(m_device, slot.layout, nullptr);
        return {};
    }

    const std::uint32_t index = m_pipelines.alloc(std::move(slot));
    PipelineHandle result{index, m_pipelines.generationOf(index)};
    return PipelineRef(m_self, result, &destroyPipelineThunk);
}

CommandBufferRef VkDeviceImpl::createCommandBuffer() {
    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = m_command_pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;

    CommandBufferSlot slot{};
    if (vkAllocateCommandBuffers(m_device, &alloc, &slot.buffer) != VK_SUCCESS) {
        return {};
    }
    slot.object = std::make_unique<VkCommandBufferImpl>(*this, slot.buffer, m_frame_index);

    const std::uint32_t index = m_command_buffer_pool.alloc(std::move(slot));
    CommandBufferHandle result{index, m_command_buffer_pool.generationOf(index)};
    return CommandBufferRef(m_self, result, &destroyCommandBufferThunk);
}

void VkDeviceImpl::destroyBuffer(BufferHandle handle) {
    BufferSlot* slot = bufferSlot(handle);
    if (slot == nullptr || m_allocator == nullptr) {
        return;
    }
    vmaDestroyBuffer(m_allocator, slot->buffer, slot->allocation);
    m_buffers.reclaim(handle.index);
}

void VkDeviceImpl::destroyTexture(TextureHandle handle) {
    TextureSlot* slot = textureSlot(handle);
    if (slot == nullptr) {
        return;
    }
    if (slot->sampler != VK_NULL_HANDLE) {
        vkDestroySampler(m_device, slot->sampler, nullptr);
    }
    if (slot->view != VK_NULL_HANDLE) {
        vkDestroyImageView(m_device, slot->view, nullptr);
    }
    vmaDestroyImage(m_allocator, slot->image, slot->allocation);
    m_textures.reclaim(handle.index);
}

void VkDeviceImpl::destroyShader(ShaderHandle handle) {
    if (ShaderSlot* slot = m_shaders.get(handle.index, handle.generation)) {
        if (slot->module != VK_NULL_HANDLE) {
            vkDestroyShaderModule(m_device, slot->module, nullptr);
        }
        m_shaders.reclaim(handle.index);
    }
}

void VkDeviceImpl::destroyPipeline(PipelineHandle handle) {
    if (PipelineSlot* slot = m_pipelines.get(handle.index, handle.generation)) {
        if (slot->pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(m_device, slot->pipeline, nullptr);
        }
        if (slot->layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(m_device, slot->layout, nullptr);
        }
        m_pipelines.reclaim(handle.index);
    }
}

void VkDeviceImpl::destroyCommandBuffer(CommandBufferHandle handle) {
    if (CommandBufferSlot* slot =
            m_command_buffer_pool.get(handle.index, handle.generation)) {
        // 先销毁录制对象，再归还底层 VkCommandBuffer（对象析构不负责释放 buffer）。
        slot->object.reset();
        if (slot->buffer != VK_NULL_HANDLE) {
            vkFreeCommandBuffers(m_device, m_command_pool, 1, &slot->buffer);
        }
        m_command_buffer_pool.reclaim(handle.index);
    }
}

ICommandBuffer& VkDeviceImpl::commandBuffer(CommandBufferHandle handle) {
    if (CommandBufferSlot* slot =
            m_command_buffer_pool.get(handle.index, handle.generation)) {
        if (slot->object != nullptr) {
            return *slot->object;
        }
    }
    // 无效句柄：返回本帧主缓冲，让误用退化成"往主缓冲里录"而不是空指针崩溃。
    vkLog().error("commandBuffer(): 无效的命令缓冲句柄，已退回本帧主缓冲");
    return *m_frame_objects[m_frame_index];
}

void VkDeviceImpl::updateBuffer(BufferHandle handle, std::uint64_t offset,
                                std::span<const std::byte> data) {
    BufferSlot* slot = bufferSlot(handle);
    if (slot == nullptr || data.empty()) {
        return;
    }
    if (slot->mapped != nullptr) {
        const std::uint64_t limit = std::min<std::uint64_t>(data.size(), slot->size - offset);
        std::memcpy(static_cast<std::byte*>(slot->mapped) + offset, data.data(),
                    static_cast<std::size_t>(limit));
        return;
    }

    // 非持久映射的缓冲走 staging：建临时 buffer、拷数据、立即提交。
    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = data.size();
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation staging_allocation = nullptr;
    VmaAllocationInfo allocation_info{};
    if (vmaCreateBuffer(m_allocator, &buffer_info, &allocation, &staging, &staging_allocation,
                        &allocation_info) != VK_SUCCESS ||
        allocation_info.pMappedData == nullptr) {
        if (staging != VK_NULL_HANDLE) {
            vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        }
        return;
    }
    std::memcpy(allocation_info.pMappedData, data.data(), data.size());

    VkCommandBuffer cmd = beginSingleTime();
    VkBufferCopy copy{};
    copy.size = data.size();
    copy.dstOffset = offset;
    vkCmdCopyBuffer(cmd, staging, slot->buffer, 1, &copy);
    endSingleTime(cmd);
    vmaDestroyBuffer(m_allocator, staging, staging_allocation);
}

void VkDeviceImpl::updateTexture(TextureHandle handle, std::uint32_t layer,
                                 std::uint32_t mip_level, std::span<const std::byte> data) {
    TextureSlot* slot = textureSlot(handle);
    if (slot == nullptr) {
        return;
    }
    if (data.empty()) {
        return;
    }

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = data.size();
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation staging_allocation = nullptr;
    VmaAllocationInfo allocation_info{};
    if (vmaCreateBuffer(m_allocator, &buffer_info, &allocation, &staging, &staging_allocation,
                        &allocation_info) != VK_SUCCESS ||
        allocation_info.pMappedData == nullptr) {
        if (staging != VK_NULL_HANDLE) {
            vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        }
        return;
    }
    std::memcpy(allocation_info.pMappedData, data.data(), data.size());

    VkCommandBuffer cmd = beginSingleTime();
    transitionImage(cmd, slot->image, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
                    slot->layers, slot->mips);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip_level, layer, 1};
    // extent 必须显式给足，否则是 0×0×0 的空拷贝——命令合法、什么都不拷，
    // 结果就是"上传成功但贴图全黑"，排查起来比崩溃还难受。
    region.imageExtent = {slot->width, slot->height, 1};
    vkCmdCopyBufferToImage(cmd, staging, slot->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                           &region);

    transitionImage(cmd, slot->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT,
                    slot->layers, slot->mips);
    endSingleTime(cmd);
    vmaDestroyBuffer(m_allocator, staging, staging_allocation);
}

void VkDeviceImpl::generateMipmaps(TextureHandle handle) {
    TextureSlot* slot = textureSlot(handle);
    if (slot == nullptr || slot->mips <= 1 || slot->image == VK_NULL_HANDLE) {
        return;
    }

    VkCommandBuffer cmd = beginSingleTime();

    const auto barrier = [&](std::uint32_t level, VkImageLayout old_layout,
                             VkImageLayout new_layout, VkAccessFlags src, VkAccessFlags dst) {
        VkImageMemoryBarrier info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        info.srcAccessMask = src;
        info.dstAccessMask = dst;
        info.oldLayout = old_layout;
        info.newLayout = new_layout;
        info.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        info.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        info.image = slot->image;
        info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, slot->layers};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &info);
    };

    // 整张图先离开"可采样"布局：level 0 变成复制源，其余成为复制目标。
    for (std::uint32_t level = 0; level < slot->mips; ++level) {
        if (level == 0) {
            barrier(level, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                    VK_ACCESS_TRANSFER_READ_BIT);
        } else {
            barrier(level, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT);
        }
    }

    std::int32_t width = static_cast<std::int32_t>(slot->width);
    std::int32_t height = static_cast<std::int32_t>(slot->height);
    for (std::uint32_t level = 1; level < slot->mips; ++level) {
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, slot->layers};
        blit.srcOffsets[1] = {width, height, 1};
        const std::int32_t next_width = width > 1 ? width / 2 : 1;
        const std::int32_t next_height = height > 1 ? height / 2 : 1;
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, slot->layers};
        blit.dstOffsets[1] = {next_width, next_height, 1};
        vkCmdBlitImage(cmd, slot->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot->image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

        width = next_width;
        height = next_height;

        // 本级写完要成为下一级的读源；同时保证上一级的写对之后的读可见。
        barrier(level, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
    }

    // 全链回落到可采样布局（最后一级停在 TRANSFER_SRC，其余也是）。
    for (std::uint32_t level = 0; level < slot->mips; ++level) {
        barrier(level, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_SHADER_READ_BIT);
    }

    endSingleTime(cmd);
}

bool VkDeviceImpl::beginFrame() {
    if (m_device == VK_NULL_HANDLE || m_swapchain == VK_NULL_HANDLE) {
        return false;
    }

    const std::uint32_t frame = m_frame_index;
    vkWaitForFences(m_device, 1, &m_in_flight[frame], VK_TRUE, UINT64_MAX);

    VkResult result = vkAcquireNextImageKHR(m_device, m_swapchain, UINT64_MAX,
                                            m_image_available[frame], VK_NULL_HANDLE,
                                            &m_image_index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        recreateSwapchain();
        return false;
    }
    if (result != VK_SUCCESS) {
        vkLog().debug("vkAcquireNextImageKHR failed ({})", static_cast<int>(result));
        return false;
    }

    vkResetFences(m_device, 1, &m_in_flight[frame]);
    vkResetDescriptorPool(m_device, m_descriptor_pools[frame], 0);

    VkCommandBuffer buffer = m_command_buffers[frame];
    vkResetCommandBuffer(buffer, 0);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!check(vkBeginCommandBuffer(buffer, &begin), "vkBeginCommandBuffer")) {
        return false;
    }

    m_frame_objects[frame]->prepareFrame(m_image_index);
    m_frame_objects[frame]->begin();
    // 次级命令缓冲一帧内有效：上一帧提交过的已经执行完，句柄不再受理。
    m_secondary_commands.clear();
    m_frame_open = true;
    return true;
}

void VkDeviceImpl::endFrame() {
    if (!m_frame_open) {
        return;
    }

    const std::uint32_t frame = m_frame_index;

    // 用户可能已经调用过 end()，这里再调一次是幂等的（end() 内部有 m_recording 判断）。
    m_frame_objects[frame]->end();

    // 主缓冲在前，submit() 追加的次级缓冲按提交顺序跟在后面，一次性进队。
    std::vector<VkCommandBuffer> buffers;
    buffers.reserve(1 + m_secondary_commands.size());
    buffers.push_back(m_command_buffers[frame]);
    buffers.insert(buffers.end(), m_secondary_commands.begin(), m_secondary_commands.end());

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    const VkSemaphore wait_semaphores[1] = {m_image_available[frame]};
    const VkPipelineStageFlags wait_stages[1] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = wait_semaphores;
    submit.pWaitDstStageMask = wait_stages;
    submit.commandBufferCount = static_cast<std::uint32_t>(buffers.size());
    submit.pCommandBuffers = buffers.data();
    const VkSemaphore signal_semaphores[1] = {m_render_finished[frame]};
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = signal_semaphores;

    const bool submitted = check(vkQueueSubmit(m_queue, 1, &submit, m_in_flight[frame]),
                                 "vkQueueSubmit");
    m_secondary_commands.clear();
    if (!submitted) {
        m_frame_open = false;
        return;
    }

    VkPresentInfoKHR present{};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = signal_semaphores;
    present.swapchainCount = 1;
    present.pSwapchains = &m_swapchain;
    present.pImageIndices = &m_image_index;

    const VkResult result = vkQueuePresentKHR(m_queue, &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        recreateSwapchain();
    }

    m_frame_index = (m_frame_index + 1) % m_frames_in_flight;
    m_frame_open = false;
}

ICommandBuffer& VkDeviceImpl::frameCommandBuffer() {
    return *m_frame_objects[m_frame_index];
}

void VkDeviceImpl::submit(ICommandBuffer& commands) {
    // 语义：把这条命令缓冲**追加到本帧**，与主缓冲一起在 endFrame() 提交。
    // 不在这里立即 vkQueueSubmit——那样会绕开帧同步（信号量/围栏按帧轮转）。
    VkCommandBufferImpl* object = dynamic_cast<VkCommandBufferImpl*>(&commands);
    if (object == nullptr) {
        vkLog().error("submit(ICommandBuffer&): 命令缓冲不属于本后端，已忽略");
        return;
    }
    // 提交前必须先结束渲染段，否则它带着未关闭的 render area 进队。
    object->end();
    m_secondary_commands.push_back(object->handle());
}

void VkDeviceImpl::waitIdle() {
    if (m_device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(m_device);
    }
}

}  // namespace

bool isVulkanAvailable() noexcept {
    if (volkInitialize() != VK_SUCCESS) {
        return false;
    }
    std::uint32_t count = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS) {
        return false;
    }
    std::vector<VkExtensionProperties> extensions(count);
    vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data());
    for (const VkExtensionProperties& extension : extensions) {
        if (std::strcmp(extension.extensionName, VK_KHR_SURFACE_EXTENSION_NAME) == 0) {
            return true;
        }
    }
    return false;
}

Expected<std::shared_ptr<IDevice>> createVulkanDevice(const DeviceDesc& desc) {
    if (desc.window == nullptr || desc.window->nativeHandle() == nullptr) {
        return failAs<std::shared_ptr<IDevice>>("createDevice(Vulkan) requires a valid window");
    }

    auto device = std::make_shared<VkDeviceImpl>(desc);
    if (!device->valid()) {
        return failAs<std::shared_ptr<IDevice>>("Vulkan device creation failed");
    }
    device->setSelf(device);
    return device;
}

}  // namespace mc
