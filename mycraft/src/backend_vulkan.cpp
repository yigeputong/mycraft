// =============================================================================
// Vulkan 后端（RHI 微内核的第二个实现）
//
// 设计约束（与 rhi.hpp 顶部的六条隐式行为一致）：
//   - 固定三个描述符 set：set0 = 全局 UBO 数组，set1 = 采样器数组，
//     set2 = 存储缓冲（SSBO）数组，编号统一走 mc::globalBinding(set, binding)。
//   - 每帧一个持久的 primary command buffer（数量 = frames_in_flight）。
//   - push constant 用 Vulkan 原生的，不落 UBO。
//   - beginFrame() 里做 acquire；swapchain 需要重建时直接重建并返回 false，
//     调用方跳过这一帧（不要继续录制）。
//   - 资源句柄池的 generation 自增，旧句柄立即失效。
//
// 渲染用的是 Vulkan 1.3 的 dynamic rendering（不需要 VkRenderPass / VkFramebuffer）。
// =============================================================================

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_loadso.h>
#include <SDL3/SDL_vulkan.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>
// VMA 的RAII 包装（包含 vulkan_common.hpp 的头文件顺序约定）
#include "vma_raii.hpp"
#include "vulkan/vulkan.hpp"

// 动态 dispatcher 的唯一实例：初始化时用 loader 的 vkGetInstanceProcAddr 填充。
namespace vk::detail {
DispatchLoaderDynamic defaultDispatchLoaderDynamic;
}

namespace {

#if defined(_WIN32)
constexpr const char* kVulkanLoaderName = "vulkan-1.dll";
#else
constexpr const char* kVulkanLoaderName = "libvulkan.so.1";
#endif

// 延迟加载的 Vulkan loader：进程内只 LoadLibrary 一次，句柄故意不释放（进程级运行时）。
void* vulkanLoaderHandle() {
    static void* const loader = SDL_LoadObject(kVulkanLoaderName);
    return loader;
}

}  // namespace
#include "MyCraft/core.hpp"
#include "MyCraft/rhi.hpp"
#include "MyCraft/window.hpp"
#include "backend.hpp"

namespace mc {
namespace {

// 描述符槽位上限：set0 最多 8 个 UBO，set1 最多 16 个采样器，set2 最多 8 个 SSBO。
// 需要更多时改这些数字并重建 pipeline layout 即可。
constexpr std::uint32_t kMaxUniformBindings = 8;
constexpr std::uint32_t kMaxTextureBindings = 16;
constexpr std::uint32_t kMaxStorageBindings = 8;
constexpr std::uint32_t kMaxFramesInFlight = 3;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;

const Logger& vkLog() {
    // static：Logger 是值对象，返回引用要求它活得比调用者久；少 static 即悬垂。
    static const Logger logger{"vulkan"};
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
        case TextureFormat::RGBA8_UNorm:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::RGBA16_SFloat:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        case TextureFormat::R8_UNorm:
            return VK_FORMAT_R8_UNORM;
        case TextureFormat::D32_SFloat:
            return VK_FORMAT_D32_SFLOAT;
    }
    return VK_FORMAT_R8G8B8A8_UNORM;
}

VkCompareOp toVkCompare(CompareOp op) {
    switch (op) {
        case CompareOp::Never:
            return VK_COMPARE_OP_NEVER;
        case CompareOp::Less:
            return VK_COMPARE_OP_LESS;
        case CompareOp::Equal:
            return VK_COMPARE_OP_EQUAL;
        case CompareOp::LessOrEqual:
            return VK_COMPARE_OP_LESS_OR_EQUAL;
        case CompareOp::Greater:
            return VK_COMPARE_OP_GREATER;
        case CompareOp::NotEqual:
            return VK_COMPARE_OP_NOT_EQUAL;
        case CompareOp::GreaterOrEqual:
            return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case CompareOp::Always:
            return VK_COMPARE_OP_ALWAYS;
    }
    return VK_COMPARE_OP_LESS_OR_EQUAL;
}

VkBlendFactor toVkBlendFactor(BlendFactor factor) {
    switch (factor) {
        case BlendFactor::Zero:
            return VK_BLEND_FACTOR_ZERO;
        case BlendFactor::One:
            return VK_BLEND_FACTOR_ONE;
        case BlendFactor::SrcColor:
            return VK_BLEND_FACTOR_SRC_COLOR;
        case BlendFactor::OneMinusSrcColor:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case BlendFactor::SrcAlpha:
            return VK_BLEND_FACTOR_SRC_ALPHA;
        case BlendFactor::OneMinusSrcAlpha:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case BlendFactor::DstColor:
            return VK_BLEND_FACTOR_DST_COLOR;
        case BlendFactor::OneMinusDstColor:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case BlendFactor::DstAlpha:
            return VK_BLEND_FACTOR_DST_ALPHA;
        case BlendFactor::OneMinusDstAlpha:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}

VkBlendOp toVkBlendOp(BlendOp op) {
    switch (op) {
        case BlendOp::Add:
            return VK_BLEND_OP_ADD;
        case BlendOp::Subtract:
            return VK_BLEND_OP_SUBTRACT;
        case BlendOp::ReverseSubtract:
            return VK_BLEND_OP_REVERSE_SUBTRACT;
        case BlendOp::Min:
            return VK_BLEND_OP_MIN;
        case BlendOp::Max:
            return VK_BLEND_OP_MAX;
    }
    return VK_BLEND_OP_ADD;
}

VkCullModeFlags toVkCullMode(CullMode mode) {
    switch (mode) {
        case CullMode::None:
            return VK_CULL_MODE_NONE;
        case CullMode::Front:
            return VK_CULL_MODE_FRONT_BIT;
        case CullMode::Back:
            return VK_CULL_MODE_BACK_BIT;
    }
    return VK_CULL_MODE_NONE;
}

VkFrontFace toVkFrontFace(FrontFace face) {
    return face == FrontFace::Clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
}

VkPrimitiveTopology toVkTopology(PrimitiveTopology topology) {
    switch (topology) {
        case PrimitiveTopology::TriangleList:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case PrimitiveTopology::TriangleStrip:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case PrimitiveTopology::LineList:
            return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case PrimitiveTopology::PointList:
            return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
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
        case WrapMode::Repeat:
            return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case WrapMode::ClampToEdge:
            return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case WrapMode::MirrorRepeat:
            return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    }
    return VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

VkImageUsageFlags toVkUsage(TextureUsage usage) {
    VkImageUsageFlags flags = 0;
    if (hasFlag(usage, TextureUsage::Sampled)) {
        flags |= static_cast<VkFlags>(VK_IMAGE_USAGE_SAMPLED_BIT);
    }
    if (hasFlag(usage, TextureUsage::RenderTarget)) {
        flags |= static_cast<VkFlags>(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    }
    if (hasFlag(usage, TextureUsage::DepthTarget)) {
        flags |= static_cast<VkFlags>(VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    }
    if (hasFlag(usage, TextureUsage::TransferDst)) {
        flags |= static_cast<VkFlags>(VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    }
    return flags;
}

VkBufferUsageFlags toVkBufferUsage(BufferUsage usage) {
    VkBufferUsageFlags flags = 0;
    if (hasFlag(usage, BufferUsage::Vertex)) {
        flags |= static_cast<VkFlags>(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    }
    if (hasFlag(usage, BufferUsage::Index)) {
        flags |= static_cast<VkFlags>(VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    }
    if (hasFlag(usage, BufferUsage::Uniform)) {
        flags |= static_cast<VkFlags>(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    }
    if (hasFlag(usage, BufferUsage::Indirect)) {
        flags |= static_cast<VkFlags>(VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    }
    if (hasFlag(usage, BufferUsage::Storage)) {
        flags |= static_cast<VkFlags>(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        // SSBO 是 GPU 生成的结果：updateBuffer 要能拷进去，readBuffer 要能拷出来。
        // 两个传输位不能少，否则 beginSingleTime 里的 vkCmdCopyBuffer 描述符不合法。
        flags |= static_cast<VkFlags>(VK_BUFFER_USAGE_TRANSFER_SRC_BIT) |
                 static_cast<VkFlags>(VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    }
    if (hasFlag(usage, BufferUsage::Readback)) {
        flags |= static_cast<VkFlags>(VK_BUFFER_USAGE_TRANSFER_SRC_BIT) |
                 static_cast<VkFlags>(VK_BUFFER_USAGE_TRANSFER_DST_BIT);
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

    std::uint32_t alloc(SlotT&& slot) {
        if (!m_free.empty()) {
            const std::uint32_t index = m_free.back();
            m_free.pop_back();
            slot.generation = m_slots[index].generation;
            m_slots[index] = std::move(slot);
            return index;
        }
        m_slots.push_back(std::move(slot));
        const auto index = static_cast<std::uint32_t>(m_slots.size() - 1);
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
    std::vector<SlotT> m_slots{};
    std::vector<std::uint32_t> m_free;
};

struct BufferSlot {
    std::uint32_t generation = 0;
    // 所有权在 owner 里；buffer/allocation 只是给现有代码用的别名。
    std::optional<detail::VmaBuffer> owner;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    void* mapped = nullptr;
    std::uint64_t size = 0;
    bool dynamic = false;
    // 用法记在槽里：bindStorageBuffer 必须拒绝"不是以 Storage 创建的缓冲"，
    // 光看 VkBuffer 是看不出来的（vertex 缓冲也能被写成 STORAGE 描述符，然后什么都不发生）。
    BufferUsage usage = BufferUsage::None;
};

struct TextureSlot {
    std::uint32_t generation = 0;
    std::optional<detail::VmaImage> owner;
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    std::optional<vk::raii::ImageView> view_owner;
    VkImageView view = VK_NULL_HANDLE;
    std::optional<vk::raii::Sampler> sampler_owner;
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
    std::optional<vk::raii::ShaderModule> module_owner;
    VkShaderModule module = VK_NULL_HANDLE;
    // 计算管线要按着色器声明的入口名建 stage；图形管线历史上写死 "main"，
    // 入口名存下来两条路径都能用同一份信息，不必再让调用方重复传一次。
    std::string entry_point = "main";
    ShaderStage stage = ShaderStage::Vertex;
};

struct PipelineSlot {
    std::uint32_t generation = 0;
    // 交换链那趟用的管线（颜色格式 = m_color_format）。
    VkPipeline pipeline = VK_NULL_HANDLE;
    std::optional<vk::raii::PipelineLayout> layout_owner;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::optional<vk::raii::Pipeline> pipeline_owner;
    // 离屏那趟用 PipelineDesc::color_format 建的管线；和交换链格式相同时直接复用 pipeline。
    VkPipeline offscreen_pipeline = VK_NULL_HANDLE;
    std::optional<vk::raii::Pipeline> offscreen_pipeline_owner;
    VertexLayout vertex_layout;
    std::uint32_t push_constant_size = 0;
    // 正面绕序记在槽里：离屏目标不翻转视口，光栅化后的绕序与窗口那趟相反，
    // 必须把 frontFace 一起反过来，否则背面剔除会把几何体整个剔掉。
    VkFrontFace front_face = VK_FRONT_FACE_COUNTER_CLOCKWISE;
};

// 计算管线单独一种槽：它没有顶点输入/固定状态，但有自己的 VkPipelineLayout
// （三条 set 布局与图形管线一致，push constant range 只声明 COMPUTE 阶段）。
struct ComputePipelineSlot {
    std::uint32_t generation = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    std::optional<vk::raii::PipelineLayout> layout_owner;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::optional<vk::raii::Pipeline> pipeline_owner;
    std::uint32_t push_constant_size = 0;
};

class VkDeviceImpl;
class VkCommandBufferImpl;

struct CommandBufferSlot {
    std::uint32_t generation = 0;
    std::optional<vk::raii::CommandBuffer> owner;
    VkCommandBuffer buffer = VK_NULL_HANDLE;
    // 录制入口：createCommandBuffer() 建出来的缓冲必须有一个可调 begin/draw 的对象，
    // 否则句柄虽然存在却没法往里录（接口只能通过 ICommandBuffer& 使用它）。
    std::unique_ptr<VkCommandBufferImpl> object;
};

class VkDeviceImpl;
class VkCommandBufferImpl;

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
void destroyCommandBufferThunk(IDevice& device, CommandBufferHandle handle) {
    device.destroyCommandBuffer(handle);
}
void destroyComputePipelineThunk(IDevice& device, ComputePipelineHandle handle) {
    device.destroyComputePipeline(handle);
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
    void bindIndexBuffer(BufferHandle buffer, bool wide_indices = false, std::uint64_t offset = 0) override;
    void bindUniformBuffer(BufferHandle buffer, std::uint32_t binding) override;
    void bindTexture(TextureHandle texture, std::uint32_t binding) override;

    // ---- 计算 ----
    void bindStorageBuffer(BufferHandle buffer, std::uint32_t binding, std::uint64_t offset = 0) override;
    void bindComputePipeline(ComputePipelineHandle pipeline) override;
    void dispatch(std::uint32_t group_count_x, std::uint32_t group_count_y = 1,
                  std::uint32_t group_count_z = 1) override;
    void memoryBarrier(MemoryBarrierKind kind) override;

    void pushConstants(std::span<const std::byte> data) override;

    void clearColorAndDepth(const float color[4], float depth = 1.0F) override;

    void setViewport(float x, float y, float width, float height, float min_depth = 0.0F,
                     float max_depth = 1.0F) override;
    void setScissor(std::int32_t x, std::int32_t y, std::uint32_t width, std::uint32_t height) override;

    void draw(std::uint32_t vertex_count, std::uint32_t instance_count = 1, std::uint32_t first_vertex = 0,
              std::uint32_t first_instance = 0) override;
    void drawIndexed(std::uint32_t index_count, std::uint32_t instance_count = 1, std::uint32_t first_index = 0,
                     std::int32_t vertex_offset = 0, std::uint32_t first_instance = 0) override;
    void drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset, std::uint32_t draw_count,
                             std::uint32_t stride = sizeof(DrawIndirectCommand)) override;

    void beginRenderPass(TextureHandle color, TextureHandle depth) override;
    void endRenderPass() override;

    // 由设备在 beginFrame 时调用：记下这一帧的交换链图像下标。
    void prepareFrame(std::uint32_t image_index);

    // 设备在提交本帧时需要拿到裸句柄（submit() 只接受 ICommandBuffer&）。
    [[nodiscard]] VkCommandBuffer handle() const { return m_buffer; }

private:
    void ensureRendering();
    void applyFrontFace();
    void finishRendering();
    // 把脏的绑定写进三张描述符集；"写描述符"和"绑到命令缓冲"拆开，
    // 因为图形走 GRAPHICS 绑定点、计算走 COMPUTE 绑定点，互不覆盖。
    void writeBindings();
    void bindDescriptorSets(VkPipelineBindPoint bind_point, VkPipelineLayout layout);
    void flushBindings();
    // 一次性绑定两条顶点流（binding 0 = 顶点、binding 1 = 实例）。
    // 分成两条流是管线布局决定的：漏绑 binding 1 的后果是实例属性全读到 0。
    void bindVertexStreams();

    // 引用而不是指针：命令缓冲不能活得比设备久，引用把"绝不空"写进类型里。
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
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
    // 当前管线的正面绕序（动态状态，每帧/每目标都要重新下发）。
    VkFrontFace m_front_face = VK_FRONT_FACE_COUNTER_CLOCKWISE;

    // 最近一次绑定的是哪类管线：push constant 的 stage 掩码与 layout 按它来选。
    enum class BoundPipeline : std::uint8_t { None, Graphics, Compute };
    BoundPipeline m_bound = BoundPipeline::None;

    // 离屏渲染期间的目标：为空表示写交换链。
    bool m_offscreen = false;
    TextureHandle m_target_color{};
    TextureHandle m_target_depth{};

    float m_clear_color[4] = {0.0F, 0.0F, 0.0F, 1.0F};
    float m_clear_depth = 1.0F;

    VkPipeline m_pipeline = VK_NULL_HANDLE;
    // 离屏那趟用按 PipelineDesc::color_format 建的变体，见 PipelineSlot。
    VkPipeline m_offscreen_pipeline = VK_NULL_HANDLE;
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

    // set2 的待绑定状态：buffer + offset + 整个缓冲的大小（描述符 range = size - offset）。
    std::array<VkBuffer, kMaxStorageBindings> m_storage_buffers{};
    std::array<std::uint64_t, kMaxStorageBindings> m_storage_offsets{};
    std::array<std::uint64_t, kMaxStorageBindings> m_storage_sizes{};
    bool m_bindings_dirty = false;

    VkDescriptorSet m_set0 = VK_NULL_HANDLE;
    VkDescriptorSet m_set1 = VK_NULL_HANDLE;
    VkDescriptorSet m_set2 = VK_NULL_HANDLE;

    // 计算管线的状态与图形那套分开：dispatch 时绑 COMPUTE 绑定点，不能借用图形 layout。
    VkPipeline m_compute_pipeline = VK_NULL_HANDLE;
    VkPipelineLayout m_compute_layout = VK_NULL_HANDLE;
    std::uint32_t m_compute_push_size = 0;
};

// =============================================================================
// 设备
// =============================================================================

class VkDeviceImpl final : public IDevice {
public:
    explicit VkDeviceImpl(const DeviceDesc& desc);
    ~VkDeviceImpl() override;

    // 设备独占地持有 VkInstance / VkDevice / VMA 分配器与全部对象池，
    // 复制或移动都只会得到两份指向同一批句柄的池子。显式关闭。
    VkDeviceImpl(const VkDeviceImpl&) = delete;
    VkDeviceImpl& operator=(const VkDeviceImpl&) = delete;
    VkDeviceImpl(VkDeviceImpl&&) = delete;
    VkDeviceImpl& operator=(VkDeviceImpl&&) = delete;

    [[nodiscard]] Backend backend() const noexcept override { return Backend::Vulkan; }
    [[nodiscard]] const DeviceInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] ShaderLanguage preferredShaderLanguage() const noexcept override { return ShaderLanguage::SpirV; }
    [[nodiscard]] bool supports(ShaderLanguage language) const noexcept override {
        return language == ShaderLanguage::SpirV;
    }

    [[nodiscard]] BufferRef createBuffer(const BufferDesc& desc) override;
    [[nodiscard]] TextureRef createTexture(const TextureDesc& desc) override;
    [[nodiscard]] ShaderRef createShader(const ShaderDesc& desc) override;
    [[nodiscard]] PipelineRef createPipeline(const PipelineDesc& desc) override;
    [[nodiscard]] ComputePipelineRef createComputePipeline(const ComputePipelineDesc& desc) override;
    [[nodiscard]] CommandBufferRef createCommandBuffer() override;
    [[nodiscard]] ICommandBuffer& commandBuffer(CommandBufferHandle handle) override;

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
    void generateMipmaps(TextureHandle handle) override;
    void readBuffer(BufferHandle handle, std::uint64_t offset, std::span<std::byte> out) override;

    bool beginFrame() override;
    void endFrame() override;
    [[nodiscard]] ICommandBuffer& frameCommandBuffer() override;
    void submit(ICommandBuffer& commands) override;
    bool captureFrame(std::vector<std::byte>& out, std::uint32_t& width, std::uint32_t& height) override;

    void waitIdle() override;

    bool setVsync(bool vsync) override;

    [[nodiscard]] std::uint32_t frameWidth() const noexcept override { return m_extent.width; }
    [[nodiscard]] std::uint32_t frameHeight() const noexcept override { return m_extent.height; }

    void setSelf(const std::shared_ptr<IDevice>& self) { m_self = self; }

    // ---- 供 VkCommandBufferImpl 使用 ----
    [[nodiscard]] VkDevice device() const noexcept { return m_device; }
    [[nodiscard]] VkCommandBuffer frameBuffer(std::uint32_t frame_index) const noexcept {
        return m_command_buffers[frame_index];
    }
    [[nodiscard]] VkDescriptorSet allocDescriptorSet(std::uint32_t frame_index, std::uint32_t set_index);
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
    [[nodiscard]] bool valid() const noexcept { return m_device != VK_NULL_HANDLE && m_swapchain != VK_NULL_HANDLE; }
    [[nodiscard]] VkImageView depthView() const noexcept { return m_depth_view; }
    [[nodiscard]] VkExtent2D extent() const noexcept { return m_extent; }
    [[nodiscard]] VkFormat colorFormat() const noexcept { return m_color_format; }
    [[nodiscard]] static VkFormat depthFormat() noexcept { return kDepthFormat; }
    [[nodiscard]] VkSampler fallbackSampler() const noexcept { return m_white_sampler; }
    [[nodiscard]] VkImageView fallbackView() const noexcept { return m_white_view; }
    [[nodiscard]] VkBuffer fallbackUniform() const noexcept { return m_fallback_ubo; }
    [[nodiscard]] BufferSlot* bufferSlot(BufferHandle handle) noexcept;
    [[nodiscard]] TextureSlot* textureSlot(TextureHandle handle) noexcept;
    [[nodiscard]] PipelineSlot* pipelineSlot(PipelineHandle handle) noexcept;
    [[nodiscard]] ComputePipelineSlot* computePipelineSlot(ComputePipelineHandle handle) noexcept;

    static void transitionImage(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                                VkImageAspectFlags aspect, std::uint32_t layers = 1, std::uint32_t mips = 1);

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
    // instance 的所有权：raii 负责销毁，m_instance 只是给 volk/其余代码用的别名。
    vk::raii::Context m_vk_context;
    std::optional<vk::raii::Instance> m_instance_owner;
    VkDebugUtilsMessengerEXT m_debug_messenger = VK_NULL_HANDLE;
    std::optional<vk::raii::SurfaceKHR> m_surface_owner;
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkPhysicalDevice m_physical = VK_NULL_HANDLE;
    VkDevice m_device = VK_NULL_HANDLE;
    // device 的所有权：raii 负责销毁，m_device 仍是 volk/其余代码的别名。
    std::optional<vk::raii::Device> m_device_owner;
    // 排在 device 之后声明，保证先于 device 析构。
    std::optional<vk::raii::Queue> m_queue_owner;
    VkQueue m_queue = VK_NULL_HANDLE;
    std::uint32_t m_queue_family = 0;
    VmaAllocator m_allocator = nullptr;

    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    // raii 所有权：view 先于 swapchain 销毁（reset 顺序反过来会碰无效句柄）。
    std::optional<vk::raii::SwapchainKHR> m_swapchain_owner;
    VkFormat m_color_format = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D m_extent{.width = 0, .height = 0};
    std::vector<VkImage> m_swap_images;
    std::vector<VkImageView> m_swap_views;
    std::vector<vk::raii::ImageView> m_swap_view_owners;

    std::optional<detail::VmaImage> m_depth_owner;
    VkImage m_depth_image = VK_NULL_HANDLE;
    VmaAllocation m_depth_allocation = nullptr;
    std::optional<vk::raii::ImageView> m_depth_view_owner;
    VkImageView m_depth_view = VK_NULL_HANDLE;

    VkDescriptorSetLayout m_set_layouts[3]{};
    std::array<std::optional<vk::raii::DescriptorSetLayout>, 3> m_set_layout_owners{};
    VkDescriptorPool m_descriptor_pools[kMaxFramesInFlight]{};
    std::array<std::optional<vk::raii::DescriptorPool>, kMaxFramesInFlight> m_descriptor_pool_owners{};

    std::optional<vk::raii::CommandPool> m_command_pool_owner;
    // beginSingleTime 会被嵌套调用（上传 → 生成 mipmap），用栈保存每一层的一次性命令缓冲。
    std::vector<vk::raii::CommandBuffers> m_single_time_stack;
    VkCommandPool m_command_pool = VK_NULL_HANDLE;
    std::uint32_t m_frames_in_flight = 2;
    std::uint32_t m_frame_index = 0;
    std::uint32_t m_image_index = 0;

    std::array<VkCommandBuffer, kMaxFramesInFlight> m_command_buffers{};
    std::array<std::optional<vk::raii::CommandBuffer>, kMaxFramesInFlight> m_command_buffer_owners{};
    std::array<VkSemaphore, kMaxFramesInFlight> m_image_available{};
    std::array<VkSemaphore, kMaxFramesInFlight> m_render_finished{};
    std::array<VkFence, kMaxFramesInFlight> m_in_flight{};
    std::array<std::optional<vk::raii::Semaphore>, kMaxFramesInFlight> m_image_available_owners{};
    std::array<std::optional<vk::raii::Semaphore>, kMaxFramesInFlight> m_render_finished_owners{};
    std::array<std::optional<vk::raii::Fence>, kMaxFramesInFlight> m_in_flight_owners{};

    std::array<std::unique_ptr<VkCommandBufferImpl>, kMaxFramesInFlight> m_frame_objects{};

    // submit() 追加进来的次级命令缓冲：本帧提交时跟在主缓冲后面一起提交，提交后清空。
    // 它们的内容（录制）在 begin() 时就已确定，这里只决定"什么时候执行"。
    std::vector<VkCommandBuffer> m_secondary_commands;

    Pool<BufferSlot> m_buffers;
    Pool<TextureSlot> m_textures;
    Pool<ShaderSlot> m_shaders;
    Pool<PipelineSlot> m_pipelines;
    Pool<ComputePipelineSlot> m_compute_pipelines;
    Pool<CommandBufferSlot> m_command_buffer_pool;

    std::optional<detail::VmaBuffer> m_fallback_owner;
    VkBuffer m_fallback_ubo = VK_NULL_HANDLE;
    VmaAllocation m_fallback_ubo_allocation = nullptr;
    std::optional<detail::VmaImage> m_white_owner;
    VkImage m_white_image = VK_NULL_HANDLE;
    VmaAllocation m_white_allocation = nullptr;
    std::optional<vk::raii::ImageView> m_white_view_owner;
    VkImageView m_white_view = VK_NULL_HANDLE;
    std::optional<vk::raii::Sampler> m_white_sampler_owner;
    VkSampler m_white_sampler = VK_NULL_HANDLE;

    bool m_frame_open = false;
    // captureFrame() 为了同步读回，会提前把本帧提交并等待；endFrame() 看到它只做 present。
    bool m_frame_submitted = false;
};

// -----------------------------------------------------------------------------
// VkCommandBufferImpl
// -----------------------------------------------------------------------------

VkCommandBufferImpl::VkCommandBufferImpl(VkDeviceImpl& device, VkCommandBuffer buffer, std::uint32_t frame_index)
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
    m_offscreen_pipeline = VK_NULL_HANDLE;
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
    m_storage_buffers.fill(VK_NULL_HANDLE);
    m_storage_offsets.fill(0);
    m_storage_sizes.fill(0);
    m_compute_pipeline = VK_NULL_HANDLE;
    m_compute_layout = VK_NULL_HANDLE;
    m_compute_push_size = 0;
    m_bound = BoundPipeline::None;
    m_bindings_dirty = true;
    m_set0 = m_device.allocDescriptorSet(m_frame_index, 0);
    m_set1 = m_device.allocDescriptorSet(m_frame_index, 1);
    // set2 与另外两张同批分配：三者必须在同一帧的池里，否则跨帧重置后句柄就悬空了。
    m_set2 = m_device.allocDescriptorSet(m_frame_index, 2);
}

void VkCommandBufferImpl::ensureRendering() {
    if (m_rendering || !m_recording) {
        return;
    }

    // 目标是交换链还是离屏贴图，只影响"用哪张图、多大、转成什么布局"。
    TextureSlot const* target_slot = m_offscreen ? m_device.textureSlot(m_target_color) : nullptr;
    TextureSlot const* target_depth =
        (m_offscreen && m_target_depth.valid()) ? m_device.textureSlot(m_target_depth) : nullptr;

    VkImage color_image = VK_NULL_HANDLE;
    VkImageView color_view = VK_NULL_HANDLE;
    VkImage depth_image = VK_NULL_HANDLE;
    VkImageView depth_view = VK_NULL_HANDLE;
    VkExtent2D target_extent{};
    std::uint32_t color_aspect = VK_IMAGE_ASPECT_COLOR_BIT;

    if (target_slot != nullptr) {
        color_image = target_slot->image;
        color_view = target_slot->view;
        target_extent = {.width = target_slot->width, .height = target_slot->height};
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
    barriers[0].subresourceRange = {
        .aspectMask = color_aspect,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    barriers[0].srcAccessMask = 0;
    // 注意：阶段掩码属于 vkCmdPipelineBarrier 的参数，不属于 barrier 结构体本身。
    barriers[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    std::uint32_t barrier_count = 1;
    if (depth_image != VK_NULL_HANDLE) {
        barriers[1] = barriers[0];
        barriers[1].image = depth_image;
        barriers[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        barriers[1].subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        };
        barriers[1].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        barrier_count = 2;
    }

    vkCmdPipelineBarrier(m_buffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         static_cast<VkFlags>(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT) |
                             static_cast<VkFlags>(VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT),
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
    color.clearValue.color = {
        {
            m_clear_color[0],
            m_clear_color[1],
            m_clear_color[2],
            m_clear_color[3],
        },
    };

    VkRenderingAttachmentInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth.imageView = depth_view;
    depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = clear_now ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {.depth = m_clear_depth, .stencil = 0};

    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = {.offset = {.x = 0, .y = 0}, .extent = target_extent};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    rendering.pDepthAttachment = (depth_image != VK_NULL_HANDLE) ? &depth : nullptr;
    vkCmdBeginRendering(m_buffer, &rendering);
    m_rendering = true;

    const auto target_height = static_cast<float>(target_extent.height);
    // 视口/裁剪框的换算要按当前目标的尺寸来（离屏与窗口尺寸不同）。
    m_target_extent = target_extent;
    if (!m_offscreen) {
        m_swapchain_clear_pending = false;
    }

    // 正高度视口：引擎的 NDC 已经是 Y 向下，与 Vulkan 一致，不需要任何翻转。
    const VkViewport viewport{
        .x = 0.0F,
        .y = 0.0F,
        .width = static_cast<float>(target_extent.width),
        .height = target_height,
        .minDepth = 0.0F,
        .maxDepth = 1.0F,
    };
    vkCmdSetViewport(m_buffer, 0, 1, &viewport);
    VkRect2D const scissor{.offset = {.x = 0, .y = 0}, .extent = target_extent};
    vkCmdSetScissor(m_buffer, 0, 1, &scissor);
    applyFrontFace();
}

void VkCommandBufferImpl::finishRendering() {
    if (!m_rendering) {
        return;
    }
    vkCmdEndRendering(m_buffer);
    m_rendering = false;

    TextureSlot const* target_slot = m_offscreen ? m_device.textureSlot(m_target_color) : nullptr;
    // 只有声明为可采样的离屏目标才转去 SHADER_READ_ONLY；纯渲染目标没有 SAMPLED 用法位。
    const bool sampled_target = target_slot != nullptr && target_slot->sampled;

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    // 离屏图之后要被采样，交换链图之后要交给呈现引擎。
    if (sampled_target) {
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    } else if (target_slot != nullptr) {
        barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    } else {
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    }
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = (target_slot != nullptr) ? target_slot->image : m_device.swapchainImage(m_image_index);
    barrier.subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = sampled_target ? VK_ACCESS_SHADER_READ_BIT : 0;
    vkCmdPipelineBarrier(m_buffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         sampled_target ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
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

    TextureSlot const* color_slot = m_device.textureSlot(color);
    if (color_slot == nullptr || !hasFlag(color_slot->usage, TextureUsage::RenderTarget)) {
        vkLog().debug("beginRenderPass: color texture is not a render target");
        return;
    }
    TextureSlot const* depth_slot = depth.valid() ? m_device.textureSlot(depth) : nullptr;
    if (depth.valid() && (depth_slot == nullptr || !hasFlag(depth_slot->usage, TextureUsage::DepthTarget))) {
        vkLog().debug("beginRenderPass: depth texture is not a depth target");
        return;
    }
    if (depth_slot != nullptr && (depth_slot->width != color_slot->width || depth_slot->height != color_slot->height)) {
        vkLog().debug("beginRenderPass: color {}x{} and depth {}x{} size mismatch", color_slot->width,
                      color_slot->height, depth_slot->width, depth_slot->height);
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
    PipelineSlot const* slot = m_device.pipelineSlot(pipeline);
    if (slot == nullptr) {
        return;
    }
    m_pipeline = slot->pipeline;
    m_offscreen_pipeline = slot->offscreen_pipeline;
    m_pipeline_layout = slot->layout;
    m_push_size = slot->push_constant_size;
    m_front_face = slot->front_face;
    m_bound = BoundPipeline::Graphics;
    // 管线里的 frontFace 是动态状态，必须在这里显式下发一次；
    // 离屏目标不翻转视口，光栅化绕序与窗口那趟相反，所以要跟着翻过来。
    if (m_rendering) {
        applyFrontFace();
    }
}

void VkCommandBufferImpl::bindVertexBuffer(BufferHandle buffer, std::uint64_t offset) {
    BufferSlot const* slot = m_device.bufferSlot(buffer);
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
    VkBuffer const buffers[2] = {m_vertex_buffer, m_instance_buffer};
    VkDeviceSize offsets[2] = {m_vertex_offset, m_instance_offset};
    const std::uint32_t count = m_instance_buffer != VK_NULL_HANDLE ? 2U : 1U;
    vkCmdBindVertexBuffers(m_buffer, 0, count, buffers, offsets);
}

void VkCommandBufferImpl::bindInstanceBuffer(BufferHandle buffer, std::uint64_t offset) {
    BufferSlot const* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        return;
    }
    m_instance_buffer = slot->buffer;
    m_instance_offset = offset;
}

void VkCommandBufferImpl::bindIndexBuffer(BufferHandle buffer, bool wide_indices, std::uint64_t offset) {
    BufferSlot const* slot = m_device.bufferSlot(buffer);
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
    BufferSlot const* slot = m_device.bufferSlot(buffer);
    m_uniform_buffers[binding] = slot != nullptr ? slot->buffer : VK_NULL_HANDLE;
    m_uniform_offsets[binding] = 0;
    m_bindings_dirty = true;
}

void VkCommandBufferImpl::bindTexture(TextureHandle texture, std::uint32_t binding) {
    if (binding >= kMaxTextureBindings) {
        vkLog().debug("bindTexture binding {} exceeds {}", binding, kMaxTextureBindings);
        return;
    }
    TextureSlot const* slot = m_device.textureSlot(texture);
    m_textures[binding] = slot != nullptr ? slot->view : m_device.fallbackView();
    m_samplers[binding] = slot != nullptr ? slot->sampler : m_device.fallbackSampler();
    m_bindings_dirty = true;
}

void VkCommandBufferImpl::bindStorageBuffer(BufferHandle buffer, std::uint32_t binding, std::uint64_t offset) {
    if (binding >= kMaxStorageBindings) {
        vkLog().error("bindStorageBuffer: binding {} 超出 set2 的范围 0..{}", binding, kMaxStorageBindings - 1);
        return;
    }
    BufferSlot* slot = m_device.bufferSlot(buffer);
    if (slot == nullptr) {
        vkLog().error("bindStorageBuffer: 无效的缓冲句柄（set2 binding {}），已忽略", binding);
        return;
    }
    if (!hasFlag(slot->usage, BufferUsage::Storage)) {
        vkLog().error("bindStorageBuffer: 缓冲不是以 BufferUsage::Storage 创建的（set2 binding {}），已忽略", binding);
        return;
    }
    // offset == size 会让描述符 range 变成 0；0 长度的 STORAGE 描述符是非法写入，
    // 与其让驱动在 dispatch 时报一句看不懂的话，不如在这里拒掉。
    if (offset >= slot->size) {
        vkLog().error("bindStorageBuffer: offset {} 不小于缓冲大小 {}（set2 binding {}），已忽略", offset, slot->size,
                      binding);
        return;
    }
    m_storage_buffers[binding] = slot->buffer;
    m_storage_offsets[binding] = offset;
    m_storage_sizes[binding] = slot->size;
    m_bindings_dirty = true;
}

void VkCommandBufferImpl::writeBindings() {
    if (!m_bindings_dirty) {
        return;
    }

    VkDescriptorBufferInfo buffer_infos[kMaxUniformBindings]{};
    VkDescriptorImageInfo image_infos[kMaxTextureBindings]{};
    VkDescriptorBufferInfo storage_infos[kMaxStorageBindings]{};
    VkWriteDescriptorSet writes[kMaxUniformBindings + kMaxTextureBindings + kMaxStorageBindings]{};
    std::uint32_t write_count = 0;

    for (std::uint32_t i = 0; m_set0 != VK_NULL_HANDLE && i < kMaxUniformBindings; ++i) {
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

    for (std::uint32_t i = 0; m_set1 != VK_NULL_HANDLE && i < kMaxTextureBindings; ++i) {
        image_infos[i].imageView = m_textures[i] != VK_NULL_HANDLE ? m_textures[i] : m_device.fallbackView();
        image_infos[i].sampler = m_samplers[i] != VK_NULL_HANDLE ? m_samplers[i] : m_device.fallbackSampler();
        image_infos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet& write = writes[write_count++];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_set1;
        write.dstBinding = i;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image_infos[i];
    }

    if (m_set2 != VK_NULL_HANDLE) {
        for (std::uint32_t i = 0; i < kMaxStorageBindings; ++i) {
            const bool bound = m_storage_buffers[i] != VK_NULL_HANDLE;
            // 没绑过的槽指向 256 字节的 fallback（它带 STORAGE_BUFFER 用途），而不是写空 buffer：
            // 空 buffer 的 STORAGE 描述符在部分驱动上会让整个 set 失效，连累已绑好的槽。
            storage_infos[i].buffer = bound ? m_storage_buffers[i] : m_device.fallbackUniform();
            storage_infos[i].offset = bound ? m_storage_offsets[i] : 0;
            storage_infos[i].range = bound ? m_storage_sizes[i] - m_storage_offsets[i] : VK_WHOLE_SIZE;

            VkWriteDescriptorSet& write = writes[write_count++];
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = m_set2;
            write.dstBinding = i;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            write.pBufferInfo = &storage_infos[i];
        }
    }

    if (write_count > 0) {
        vkUpdateDescriptorSets(m_device.device(), write_count, writes, 0, nullptr);
    }
    m_bindings_dirty = false;
}

void VkCommandBufferImpl::bindDescriptorSets(VkPipelineBindPoint bind_point, VkPipelineLayout layout) {
    if (m_set0 == VK_NULL_HANDLE || layout == VK_NULL_HANDLE) {
        return;
    }
    // 只能绑连续的前 N 张：set1 分配失败时 set2 也一起放弃（中间的洞是非法绑定）。
    // 少绑一张最多是着色器读不到 SSBO，绑空句柄则是直接非法调用。
    const VkDescriptorSet sets[3] = {m_set0, m_set1, m_set2};
    std::uint32_t count = 0;
    while (count < 3 && sets[count] != VK_NULL_HANDLE) {
        ++count;
    }
    vkCmdBindDescriptorSets(m_buffer, bind_point, layout, 0, count, sets, 0, nullptr);
}

void VkCommandBufferImpl::flushBindings() {
    // 图形路径：先把脏绑定落盘，再绑到 GRAPHICS 绑定点。
    // 这里每次都绑，不再只在本帧第一次绘制时绑：dispatch 只更新 COMPUTE 绑定点，
    // 两个绑定点互不影响，靠 dirty 标志省这次调用会让图形这边拿到上一帧的 set。
    writeBindings();
    bindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline_layout);
    // 走到这里说明当前生效的是图形管线（draw* 系列刚重新 vkCmdBindPipeline 过），
    // 之后紧跟着的 pushConstants 要按图形 layout 的 stageFlags 下发。
    m_bound = BoundPipeline::Graphics;
}

void VkCommandBufferImpl::bindComputePipeline(ComputePipelineHandle pipeline) {
    ComputePipelineSlot const* slot = m_device.computePipelineSlot(pipeline);
    if (slot == nullptr || slot->pipeline == VK_NULL_HANDLE) {
        vkLog().error("bindComputePipeline: 无效的计算管线句柄，已忽略");
        return;
    }
    // 只记状态、不在这里 vkCmdBindPipeline：dispatch 才是真正用到它的地方，
    // 中间可能还会绑别的计算管线，早绑一次纯属浪费。
    m_compute_pipeline = slot->pipeline;
    m_compute_layout = slot->layout;
    m_compute_push_size = slot->push_constant_size;
    m_bound = BoundPipeline::Compute;
}

void VkCommandBufferImpl::dispatch(std::uint32_t group_count_x, std::uint32_t group_count_y,
                                   std::uint32_t group_count_z) {
    if (m_compute_pipeline == VK_NULL_HANDLE || m_compute_layout == VK_NULL_HANDLE) {
        vkLog().error("dispatch: 没有绑定计算管线，已忽略（先 bindComputePipeline）");
        return;
    }
    // 线程组数为 0 的 dispatch 什么也不做，但它在部分校验层下是非法参数；
    // 直接跳过与"提交了 0 个组"语义完全一样。
    if (group_count_x == 0 || group_count_y == 0 || group_count_z == 0) {
        vkLog().debug("dispatch: 线程组数为 0，已忽略");
        return;
    }
    // vkCmdDispatch 不允许出现在 render pass 实例内部（动态渲染也算）。
    // 计算常常紧跟在同一帧的绘制之后录制，所以先把渲染段收尾；
    // finishRendering 本来就会在 end() 时做，提前到这里只是把顺序摆对。
    finishRendering();
    vkCmdBindPipeline(m_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_compute_pipeline);
    // 描述符集是全局的：dispatch 前把 set2 的写入补上，并绑到 COMPUTE 绑定点。
    // 图形那边绑过的是 GRAPHICS 绑定点，两者互不覆盖，必须各绑一次。
    writeBindings();
    bindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, m_compute_layout);
    m_bound = BoundPipeline::Compute;
    vkCmdDispatch(m_buffer, group_count_x, group_count_y, group_count_z);
}

void VkCommandBufferImpl::memoryBarrier(MemoryBarrierKind kind) {
    VkPipelineStageFlags source_stage = 0;
    VkPipelineStageFlags destination_stage = 0;
    VkAccessFlags source_access = 0;
    VkAccessFlags destination_access = 0;

    switch (kind) {
        case MemoryBarrierKind::ComputeToGraphics:
            // dispatch 的写要对"顶点读取 / 间接绘制参数 / 传输读取 / 片元采样"可见。
            source_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            destination_stage = static_cast<VkFlags>(VK_PIPELINE_STAGE_VERTEX_INPUT_BIT) |
                                static_cast<VkFlags>(VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) |
                                static_cast<VkFlags>(VK_PIPELINE_STAGE_TRANSFER_BIT) |
                                static_cast<VkFlags>(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            source_access = VK_ACCESS_SHADER_WRITE_BIT;
            destination_access = static_cast<VkFlags>(VK_ACCESS_SHADER_READ_BIT) |
                                 static_cast<VkFlags>(VK_ACCESS_INDIRECT_COMMAND_READ_BIT) |
                                 static_cast<VkFlags>(VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT) |
                                 static_cast<VkFlags>(VK_ACCESS_TRANSFER_READ_BIT);
            break;
        case MemoryBarrierKind::GraphicsToCompute:
            // 反过来：图形/传输写完之后再 dispatch，不能读到半截数据。
            source_stage = static_cast<VkFlags>(VK_PIPELINE_STAGE_VERTEX_INPUT_BIT) |
                           static_cast<VkFlags>(VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) |
                           static_cast<VkFlags>(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) |
                           static_cast<VkFlags>(VK_PIPELINE_STAGE_TRANSFER_BIT);
            destination_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
            source_access = static_cast<VkFlags>(VK_ACCESS_SHADER_WRITE_BIT) |
                            static_cast<VkFlags>(VK_ACCESS_TRANSFER_WRITE_BIT) |
                            static_cast<VkFlags>(VK_ACCESS_HOST_WRITE_BIT);
            destination_access =
                static_cast<VkFlags>(VK_ACCESS_SHADER_READ_BIT) | static_cast<VkFlags>(VK_ACCESS_SHADER_WRITE_BIT);
            break;
    }

    // 屏障按"当前 set2 里真实绑着的缓冲"逐个下发：offset 用绑定时的偏移，
    // size 取 WHOLE_SIZE，避免因为 range 算窄了而漏掉缓冲尾部。
    VkBufferMemoryBarrier barriers[kMaxStorageBindings]{};
    std::uint32_t barrier_count = 0;
    for (std::uint32_t i = 0; i < kMaxStorageBindings; ++i) {
        if (m_storage_buffers[i] == VK_NULL_HANDLE) {
            continue;
        }
        VkBufferMemoryBarrier& barrier = barriers[barrier_count++];
        barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcAccessMask = source_access;
        barrier.dstAccessMask = destination_access;
        // 同一个队列族内部同步，不需要做所有权转移，但两个字段都必须显式填写。
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = m_storage_buffers[i];
        barrier.offset = m_storage_offsets[i];
        barrier.size = VK_WHOLE_SIZE;
    }

    // 一个 SSBO 都没绑时没有东西要同步（纯图形帧也会调这个接口），不是错误。
    if (barrier_count == 0) {
        return;
    }
    vkCmdPipelineBarrier(m_buffer, source_stage, destination_stage, 0, 0, nullptr, barrier_count, barriers, 0, nullptr);
}

void VkCommandBufferImpl::pushConstants(std::span<const std::byte> data) {
    // 图形与计算各有一套 layout：计算 layout 的 push range 只声明了 COMPUTE 阶段，
    // 用图形 layout 的 stageFlags 去下发（或反过来）都是非法调用，所以按最近绑定的管线选。
    VkPipelineLayout layout = m_pipeline_layout;
    VkShaderStageFlags stages =
        static_cast<VkFlags>(VK_SHADER_STAGE_VERTEX_BIT) | static_cast<VkFlags>(VK_SHADER_STAGE_FRAGMENT_BIT);
    std::uint32_t limit = m_push_size;
    if (m_bound == BoundPipeline::Compute) {
        layout = m_compute_layout;
        stages = VK_SHADER_STAGE_COMPUTE_BIT;
        limit = m_compute_push_size;
    }
    if (layout == VK_NULL_HANDLE) {
        return;
    }
    const auto size = static_cast<std::uint32_t>(std::min<std::size_t>(data.size(), limit));
    vkCmdPushConstants(m_buffer, layout, stages, 0, size, data.data());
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
        attachments[1].clearValue.depthStencil = {.depth = depth, .stencil = 0};
        // 纯颜色离屏目标没有深度附件，不能对它下发 DEPTH 清除。
        const bool has_depth = !m_offscreen || m_target_depth.valid();
        VkClearRect rect{};
        rect.rect = {.offset = {.x = 0, .y = 0}, .extent = m_target_extent};
        rect.layerCount = 1;
        vkCmdClearAttachments(m_buffer, has_depth ? 2U : 1U, attachments, 1, &rect);
    }
}

void VkCommandBufferImpl::setViewport(float x, float y, float width, float height, float min_depth, float max_depth) {
    ensureRendering();
    // (x, y) 是矩形**左上角**，y 向下——与 Vulkan 自己的窗口坐标一致，直接透传。
    const VkViewport viewport{
        .x = x,
        .y = y,
        .width = width,
        .height = height,
        .minDepth = min_depth,
        .maxDepth = max_depth,
    };
    vkCmdSetViewport(m_buffer, 0, 1, &viewport);
}

void VkCommandBufferImpl::applyFrontFace() {
    // 引擎的裁剪空间是 Y 向下，而 Vulkan 的光栅化在 framebuffer 空间（Y 向下）里判定绕序：
    // 同一个顶点序列在"NDC 里逆时针"和"framebuffer 里逆时针"是相反的两个三角形。
    // 所以这里要取反，否则背面剔除会把正面全剔掉（表现为整个场景消失）。
    const VkFrontFace opposite =
        m_front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    vkCmdSetFrontFace(m_buffer, opposite);
}

void VkCommandBufferImpl::setScissor(std::int32_t x, std::int32_t y, std::uint32_t width, std::uint32_t height) {
    ensureRendering();
    // 与视口同一套坐标：左上角锚点、y 向下，直接透传。
    VkRect2D const rect{.offset = {.x = x, .y = y}, .extent = {.width = width, .height = height}};
    vkCmdSetScissor(m_buffer, 0, 1, &rect);
}

void VkCommandBufferImpl::draw(std::uint32_t vertex_count, std::uint32_t instance_count, std::uint32_t first_vertex,
                               std::uint32_t first_instance) {
    ensureRendering();
    VkPipeline const active_pipeline = m_offscreen ? m_offscreen_pipeline : m_pipeline;
    if (active_pipeline == VK_NULL_HANDLE) {
        return;
    }
    vkCmdBindPipeline(m_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, active_pipeline);
    flushBindings();
    bindVertexStreams();
    vkCmdDraw(m_buffer, vertex_count, instance_count, first_vertex, first_instance);
}

void VkCommandBufferImpl::drawIndexed(std::uint32_t index_count, std::uint32_t instance_count,
                                      std::uint32_t first_index, std::int32_t vertex_offset,
                                      std::uint32_t first_instance) {
    ensureRendering();
    VkPipeline const active_pipeline = m_offscreen ? m_offscreen_pipeline : m_pipeline;
    if (active_pipeline == VK_NULL_HANDLE || m_index_buffer == VK_NULL_HANDLE) {
        return;
    }
    vkCmdBindPipeline(m_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, active_pipeline);
    flushBindings();
    bindVertexStreams();
    vkCmdDrawIndexed(m_buffer, index_count, instance_count, first_index, vertex_offset, first_instance);
}

void VkCommandBufferImpl::drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset, std::uint32_t draw_count,
                                              std::uint32_t stride) {
    ensureRendering();
    BufferSlot const* slot = m_device.bufferSlot(buffer);
    VkPipeline const active_pipeline = m_offscreen ? m_offscreen_pipeline : m_pipeline;
    if (active_pipeline == VK_NULL_HANDLE || slot == nullptr) {
        return;
    }
    vkCmdBindPipeline(m_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, active_pipeline);
    flushBindings();
    bindVertexStreams();
    // multiDrawIndirect 未启用时一次只能下发 1 个 draw；逐条提交命令，保持接口语义不变。
    for (std::uint32_t i = 0; i < draw_count; ++i) {
        vkCmdDrawIndexedIndirect(m_buffer, slot->buffer, offset + static_cast<std::uint64_t>(i) * stride, 1, stride);
    }
}

// -----------------------------------------------------------------------------
// 设备实现
// -----------------------------------------------------------------------------

VkDeviceImpl::VkDeviceImpl(const DeviceDesc& desc)
    : m_desc(desc),
      m_window(desc.window),
      m_frames_in_flight(std::clamp<std::uint32_t>(desc.frames_in_flight, 1, kMaxFramesInFlight)) {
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
        if (m_device_owner) {
            if (!m_device_owner->waitIdle()) {
                vkLog().debug("~VkDeviceImpl: vkDeviceWaitIdle 失败");
            }
        }
    }

    m_white_sampler_owner.reset();
    m_white_sampler = VK_NULL_HANDLE;
    // 白色占位 view 由 raii 持有。
    m_white_view_owner.reset();
    m_white_view = VK_NULL_HANDLE;
    m_white_owner.reset();
    m_white_image = VK_NULL_HANDLE;
    m_white_allocation = nullptr;
    m_fallback_owner.reset();
    m_fallback_ubo = VK_NULL_HANDLE;
    m_fallback_ubo_allocation = nullptr;

    for (std::uint32_t i = 0; i < m_frames_in_flight; ++i) {
        m_in_flight_owners[i].reset();
        m_render_finished_owners[i].reset();
        m_image_available_owners[i].reset();
        m_in_flight[i] = VK_NULL_HANDLE;
        m_render_finished[i] = VK_NULL_HANDLE;
        m_image_available[i] = VK_NULL_HANDLE;
        m_descriptor_pool_owners[i].reset();
        m_descriptor_pools[i] = VK_NULL_HANDLE;
    }

    for (std::unique_ptr<VkCommandBufferImpl>& frame : m_frame_objects) {
        frame.reset();
    }

    // raii 缓冲要先于 pool 释放（文档明确要求），顺序反了会碰失效的 pool。
    m_command_buffer_pool = Pool<CommandBufferSlot>{};
    for (auto& owner : m_command_buffer_owners) {
        owner.reset();
    }
    m_command_pool_owner.reset();
    m_command_pool = VK_NULL_HANDLE;
    for (auto& layout : m_set_layout_owners) {
        layout.reset();
    }
    for (VkDescriptorSetLayout& layout : m_set_layouts) {
        layout = VK_NULL_HANDLE;
    }

    destroySwapchain();

    if (m_allocator != nullptr) {
        vmaDestroyAllocator(m_allocator);
    }
    m_device_owner.reset();
    m_device = VK_NULL_HANDLE;
    // surface 的所有权也在 raii；必须在 instance 释放前销毁。
    m_surface_owner.reset();
    m_surface = VK_NULL_HANDLE;
    if (m_debug_messenger != VK_NULL_HANDLE) {
        auto destroy_messenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroy_messenger != nullptr) {
            destroy_messenger(m_instance, m_debug_messenger, nullptr);
        }
    }
    m_instance_owner.reset();
    m_instance = VK_NULL_HANDLE;
}

void VkDeviceImpl::createInstance() {
    // SDL 必须先加载 Vulkan 加载器：后面 SDL_Vulkan_GetInstanceExtensions /
    // SDL_Vulkan_CreateSurface 都建立在"SDL 已经持有 loader 句柄"这个前提上。
    // 传 nullptr 表示用系统默认的 vulkan-1.dll。
    if (!SDL_Vulkan_LoadLibrary(nullptr)) {
        vkLog().debug("SDL_Vulkan_LoadLibrary failed: {}", SDL_GetError());
        return;
    }
    // 延迟加载：先自己探测 loader，缺失时给可读的错误而不是让延迟加载抛 SEH。
    if (vulkanLoaderHandle() == nullptr) {
        vkLog().debug("找不到 Vulkan loader（{}）：本机没有 Vulkan runtime", kVulkanLoaderName);
        return;
    }
    std::uint32_t probe_count = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &probe_count, nullptr) != VK_SUCCESS) {
        vkLog().debug("Vulkan loader 不可用：找不到 vulkan-1 / libvulkan");
        return;
    }
    VULKAN_HPP_DEFAULT_DISPATCHER.init(vkGetInstanceProcAddr);

    vk::ApplicationInfo app{};
    app.sType = vk::StructureType::eApplicationInfo;
    app.pApplicationName = "MyCraft";
    app.applicationVersion =
        VK_MAKE_VERSION(MYCRAFT_ENGINE_VERSION_MAJOR, MYCRAFT_ENGINE_VERSION_MINOR, MYCRAFT_ENGINE_VERSION_PATCH);
    app.pEngineName = "mc";
    app.engineVersion =
        VK_MAKE_VERSION(MYCRAFT_ENGINE_VERSION_MAJOR, MYCRAFT_ENGINE_VERSION_MINOR, MYCRAFT_ENGINE_VERSION_PATCH);
    app.apiVersion = VK_API_VERSION_1_3;

    std::uint32_t extension_count = 0;
    const char* const* sdl_extensions = SDL_Vulkan_GetInstanceExtensions(&extension_count);
    if (sdl_extensions == nullptr) {
        vkLog().debug("SDL_Vulkan_GetInstanceExtensions failed: {}", SDL_GetError());
        return;
    }
    std::vector<const char*> extensions(sdl_extensions, sdl_extensions + extension_count);

    // --rhi-debug：请求校验层之前先问 loader 这层在不在。不在时照常建实例（调试开关不能让设备
    // 创建失败），但必须打 error 明示——这不是静默降级。
    constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";
    bool validation = m_desc.debug;
    if (validation) {
        std::uint32_t layer_count = 0;
        VkResult layer_result = vkEnumerateInstanceLayerProperties(&layer_count, nullptr);
        std::vector<VkLayerProperties> available_layers;
        if (layer_result == VK_SUCCESS && layer_count > 0) {
            available_layers.resize(layer_count);
            layer_result = vkEnumerateInstanceLayerProperties(&layer_count, available_layers.data());
        }
        bool layer_found = false;
        if (layer_result == VK_SUCCESS) {
            for (const VkLayerProperties& layer : available_layers) {
                if (std::strcmp(layer.layerName, kValidationLayer) == 0) {
                    layer_found = true;
                    break;
                }
            }
        }
        if (layer_found) {
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            vkLog().info("[validation] --rhi-debug：实例将启用 {}，并创建 debug messenger", kValidationLayer);
        } else {
            validation = false;
            vkLog().error(
                "[validation] 找不到 Vulkan 校验层 {}，--rhi-debug 只能降级为普通实例：请安装 Vulkan SDK 并"
                "设置 VK_LAYER_PATH 指向含 VkLayer_khronos_validation.json 的目录",
                kValidationLayer);
        }
    }

    vk::InstanceCreateInfo info{};
    info.sType = vk::StructureType::eInstanceCreateInfo;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    if (validation) {
        // 指向静态存储：vkCreateInstance 调用时块内的局部数组已析构，loader 会读成野指针。
        info.enabledLayerCount = 1;
        info.ppEnabledLayerNames = &kValidationLayer;
    }

    {
        // 创建失败由 expected 报告；dispatcher 已在 volkInitialize 之后用 volk 入口初始化。
        auto created = m_vk_context.createInstance(info);
        if (!created) {
            vkLog().error("vkCreateInstance: {}", vk::to_string(created.error()));
            return;
        }
        m_instance = *(*created);
        m_instance_owner = std::move(*created);
    }
    // Vulkan-Hpp 的 dispatcher 直接复用 volk 取到的入口，避免二次加载 loader。
    // 这样后续迁移到 vk::raii 时，raii 对象可以直接用这套函数指针。
    VULKAN_HPP_DEFAULT_DISPATCHER.init(vkGetInstanceProcAddr);
    VULKAN_HPP_DEFAULT_DISPATCHER.init(m_instance, vkGetInstanceProcAddr);

    if (!validation) {
        return;
    }
    auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
    if (create_messenger == nullptr) {
        vkLog().error(
            "[validation] 取不到 vkCreateDebugUtilsMessengerEXT（VK_EXT_debug_utils 未生效），"
            "debug messenger 未创建：校验层消息不会输出");
        return;
    }
    VkDebugUtilsMessengerCreateInfoEXT messenger{};
    messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    messenger.messageSeverity = static_cast<VkFlags>(VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) |
                                static_cast<VkFlags>(VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT);
    messenger.messageType = static_cast<VkFlags>(VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT) |
                            static_cast<VkFlags>(VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) |
                            static_cast<VkFlags>(VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT);
    messenger.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                   const VkDebugUtilsMessengerCallbackDataEXT* data, void* user_data) -> VkBool32 {
        (void)user_data;
        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
            vkLog().error("[validation] {}", data->pMessage);
        } else if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
            vkLog().warn("[validation] {}", data->pMessage);
        } else {
            vkLog().debug("[validation] {}", data->pMessage);
        }
        return VK_FALSE;
    };
    messenger.pUserData = this;
    const VkResult messenger_result = create_messenger(m_instance, &messenger, nullptr, &m_debug_messenger);
    if (messenger_result != VK_SUCCESS) {
        m_debug_messenger = VK_NULL_HANDLE;
        vkLog().error("[validation] vkCreateDebugUtilsMessengerEXT 失败（VkResult {}），校验层消息不会输出",
                      static_cast<int>(messenger_result));
        return;
    }
    vkLog().info(
        "[validation] debug messenger 已创建（实例创建时启用了 VK_LAYER_KHRONOS_validation），消息以 [validation] "
        "前缀输出");
}

void VkDeviceImpl::createSurface() {
    if (m_instance == VK_NULL_HANDLE || m_window == nullptr || !m_instance_owner) {
        return;
    }
    if (!SDL_Vulkan_CreateSurface(m_window->nativeHandle(), m_instance, nullptr, &m_surface)) {
        vkLog().debug("SDL_Vulkan_CreateSurface failed: {}", SDL_GetError());
        return;
    }
    m_surface_owner = vk::raii::SurfaceKHR(*m_instance_owner, vk::SurfaceKHR(m_surface));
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

    // 默认优先独立显卡，其次集显/虚拟/其它；MYCRAFT_VULKAN_GPU 可按名字包含或序号强选。
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
    // NOLINTNEXTLINE(concurrency-mt-unsafe): 仅在创建设备时读一次环境变量，此时还没有其它线程
    const char* wanted_env = std::getenv("MYCRAFT_VULKAN_GPU");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    const std::string wanted = wanted_env != nullptr ? wanted_env : "";
    std::string wanted_lower = wanted;
    for (char& c : wanted_lower) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }

    int best_score = -1;
    VkPhysicalDevice best_device = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties best_properties{};
    std::uint32_t best_family = 0;

    for (std::uint32_t index = 0; index < count; ++index) {
        VkPhysicalDevice candidate = devices[index];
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
            if ((families[i].queueFlags & static_cast<VkFlags>(VK_QUEUE_GRAPHICS_BIT)) == 0) {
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
        VkPhysicalDeviceVulkan12Features features12{};
        features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        features12.pNext = &features13;
        VkPhysicalDeviceFeatures2 features2{};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &features12;
        vkGetPhysicalDeviceFeatures2(candidate, &features2);
        // 同一帧内会重新绑定已绑定的描述符集，需要三组 UPDATE_AFTER_BIND 能力。
        if (features13.dynamicRendering != VK_TRUE ||
            features12.descriptorBindingUniformBufferUpdateAfterBind != VK_TRUE ||
            features12.descriptorBindingSampledImageUpdateAfterBind != VK_TRUE ||
            features12.descriptorBindingStorageBufferUpdateAfterBind != VK_TRUE) {
            continue;
        }

        int score = 1;
        switch (properties.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
                score = 40;
                break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
                score = 20;
                break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
                score = 10;
                break;
            case VK_PHYSICAL_DEVICE_TYPE_CPU:
                score = 1;
                break;
            default:
                score = 5;
                break;
        }

        if (!wanted.empty()) {
            std::string name = properties.deviceName;
            std::string name_lower = name;
            for (char& c : name_lower) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            const bool index_match = std::to_string(index) == wanted;
            if (index_match || name_lower.find(wanted_lower) != std::string::npos) {
                score += 1000;
            }
        }

        if (score > best_score) {
            best_score = score;
            best_device = candidate;
            best_properties = properties;
            best_family = chosen;
        }
    }

    if (best_device == VK_NULL_HANDLE) {
        vkLog().debug("no Vulkan 1.3 device with dynamic rendering and a present queue");
        return;
    }
    m_physical = best_device;
    m_queue_family = best_family;
    m_info.name = best_properties.deviceName;
    m_info.api_major = VK_API_VERSION_MAJOR(best_properties.apiVersion);
    m_info.api_minor = VK_API_VERSION_MINOR(best_properties.apiVersion);
}

void VkDeviceImpl::createDevice() {
    if (m_physical == VK_NULL_HANDLE || !m_instance_owner) {
        return;
    }

    const float priority = 1.0F;
    vk::DeviceQueueCreateInfo queue{};
    queue.queueFamilyIndex = m_queue_family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;

    VkPhysicalDeviceVulkan13Features features13{};
    features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    features13.dynamicRendering = VK_TRUE;
    features13.synchronization2 = VK_TRUE;

    VkPhysicalDeviceVulkan12Features features12{};
    features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    features12.descriptorBindingUniformBufferUpdateAfterBind = VK_TRUE;
    features12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    features12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
    features12.pNext = &features13;

    VkPhysicalDeviceFeatures features10{};
    features10.samplerAnisotropy = VK_TRUE;
    features10.independentBlend = VK_TRUE;

    VkPhysicalDeviceFeatures2 features2{};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.features = features10;
    features2.pNext = &features12;

    const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    vk::DeviceCreateInfo info{};
    info.pNext = &features2;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = extensions;

    // 物理设备在 raii 里要先包一层，才能用 createDevice 拿 expected<raii::Device>。
    vk::raii::PhysicalDevice raii_physical(*m_instance_owner, m_physical);
    auto device_owner = raii_physical.createDevice(info);
    if (!device_owner) {
        vkLog().debug("vkCreateDevice failed");
        return;
    }
    m_device_owner = std::move(*device_owner);
    m_device = static_cast<VkDevice>(*(*m_device_owner));
    VULKAN_HPP_DEFAULT_DISPATCHER.init(m_instance, vkGetInstanceProcAddr, m_device, vkGetDeviceProcAddr);
    vkGetDeviceQueue(m_device, m_queue_family, 0, &m_queue);
    m_queue_owner = m_device_owner->getQueue(m_queue_family, 0);

    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(m_physical, &properties);
    // VkDriverId 没有 0 值枚举，查询会整体覆盖，但值初始化得先给个合法枚举。
    // 值初始化（{}）会被判成非法枚举默认值，改用 memset 清零后显式赋合法值（查询会整体覆盖）。
    VkPhysicalDeviceDriverProperties driver;
    std::memset(&driver, 0, sizeof driver);
    driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    driver.driverID = VK_DRIVER_ID_AMD_PROPRIETARY;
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
    if (m_device == VK_NULL_HANDLE || m_window == nullptr || m_surface == VK_NULL_HANDLE || !m_device_owner) {
        return;
    }

    // currentTransform / supportedCompositeAlpha 都没有 0 值枚举，查询会整体覆盖。
    // 值初始化（{}）会被判成非法枚举默认值，改用 memset 清零后显式赋合法值（查询会整体覆盖）。
    VkSurfaceCapabilitiesKHR capabilities;
    std::memset(&capabilities, 0, sizeof capabilities);
    capabilities.currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    capabilities.supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physical, m_surface, &capabilities);

    std::uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical, m_surface, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_physical, m_surface, &format_count, formats.data());

    VkSurfaceFormatKHR chosen = formats.empty() ? VkSurfaceFormatKHR{.format = VK_FORMAT_B8G8R8A8_UNORM,
                                                                     .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,}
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
    m_extent.width = std::clamp(m_extent.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
    m_extent.height =
        std::clamp(m_extent.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);

    std::uint32_t image_count = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && image_count > capabilities.maxImageCount) {
        image_count = capabilities.maxImageCount;
    }

    vk::SwapchainCreateInfoKHR info{};
    info.surface = vk::SurfaceKHR(m_surface);
    info.minImageCount = image_count;
    info.imageFormat = static_cast<vk::Format>(chosen.format);
    info.imageColorSpace = static_cast<vk::ColorSpaceKHR>(chosen.colorSpace);
    info.imageExtent = vk::Extent2D{.width = m_extent.width, .height = m_extent.height};
    info.imageArrayLayers = 1;
    // TRANSFER_SRC 是 captureFrame() 读回截图的必要条件：没有它，交换链图像不能当拷贝源。
    info.imageUsage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc;
    info.imageSharingMode = vk::SharingMode::eExclusive;
    info.preTransform = static_cast<vk::SurfaceTransformFlagBitsKHR>(capabilities.currentTransform);
    info.compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
    // 关 VSync 时优先 MAILBOX（低延迟、不撕裂），驱动不支持再退 IMMEDIATE，最后 FIFO。
    std::uint32_t present_mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(m_physical, m_surface, &present_mode_count, nullptr);
    std::vector<VkPresentModeKHR> present_modes(present_mode_count);
    if (present_mode_count > 0) {
        vkGetPhysicalDeviceSurfacePresentModesKHR(m_physical, m_surface, &present_mode_count, present_modes.data());
    }
    auto has_present_mode = [&](VkPresentModeKHR mode) {
        return std::find(present_modes.begin(), present_modes.end(), mode) != present_modes.end();
    };
    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!m_desc.vsync) {
        if (has_present_mode(VK_PRESENT_MODE_MAILBOX_KHR)) {
            present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
        } else if (has_present_mode(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
            present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        }
    }
    info.presentMode = static_cast<vk::PresentModeKHR>(present_mode);
    info.clipped = VK_TRUE;

    auto created = m_device_owner->createSwapchainKHR(info);
    if (!created) {
        vkLog().debug("vkCreateSwapchainKHR failed");
        return;
    }
    m_swapchain_owner = std::move(*created);
    m_swapchain = static_cast<VkSwapchainKHR>(*(*m_swapchain_owner));
    auto images_result = m_swapchain_owner->getImages();
    if (!images_result) {
        vkLog().debug("vkGetSwapchainImagesKHR failed");
        return;
    }
    auto& images = *images_result;
    m_swap_images.resize(images.size());
    for (std::size_t i = 0; i < images.size(); ++i) {
        m_swap_images[i] = static_cast<VkImage>(images[i]);
    }
}

void VkDeviceImpl::createSwapchainViews() {
    if (m_device == VK_NULL_HANDLE || !m_device_owner) {
        return;
    }
    m_swap_views.assign(m_swap_images.size(), VK_NULL_HANDLE);
    m_swap_view_owners.clear();
    for (std::size_t i = 0; i < m_swap_images.size(); ++i) {
        vk::ImageViewCreateInfo info{};
        info.image = vk::Image(m_swap_images[i]);
        info.viewType = vk::ImageViewType::e2D;
        info.format = static_cast<vk::Format>(m_color_format);
        info.subresourceRange = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        };
        auto view = m_device_owner->createImageView(info);
        if (!view) {
            vkLog().debug("vkCreateImageView(swapchain) failed");
            return;
        }
        m_swap_view_owners.push_back(std::move(*view));
        m_swap_views[i] = static_cast<VkImageView>(*m_swap_view_owners.back());
    }
}

void VkDeviceImpl::createDepthResources() {
    if (m_allocator == nullptr || !m_device_owner) {
        return;
    }

    // VkSampleCountFlagBits 没有 0 值枚举，值初始化就得给合法值。
    // 值初始化（{}）会被判成非法枚举默认值，改用 memset 清零后显式赋合法值。
    VkImageCreateInfo info;
    std::memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = kDepthFormat;
    info.extent = {.width = m_extent.width, .height = m_extent.height, .depth = 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    auto depth = detail::VmaImage::create(m_allocator, info, allocation);
    if (!depth) {
        vkLog().debug("depth image creation failed");
        return;
    }
    m_depth_owner = std::move(*depth);
    m_depth_image = m_depth_owner->get();
    m_depth_allocation = m_depth_owner->allocation();

    vk::ImageViewCreateInfo view{};
    view.image = vk::Image(m_depth_image);
    view.viewType = vk::ImageViewType::e2D;
    view.format = static_cast<vk::Format>(kDepthFormat);
    view.subresourceRange = vk::ImageSubresourceRange{}
                                .setAspectMask(vk::ImageAspectFlagBits::eDepth)
                                .setBaseMipLevel(0)
                                .setLevelCount(1)
                                .setBaseArrayLayer(0)
                                .setLayerCount(1);
    auto depth_view_owner = m_device_owner->createImageView(view);
    if (!depth_view_owner) {
        vkLog().debug("vkCreateImageView(depth) 失败");
        return;
    }
    m_depth_view_owner = std::move(*depth_view_owner);
    m_depth_view = static_cast<VkImageView>(**m_depth_view_owner);
}

void VkDeviceImpl::createDescriptorLayouts() {
    if (m_device == VK_NULL_HANDLE || !m_device_owner) {
        return;
    }
    std::array<vk::DescriptorSetLayoutBinding, kMaxUniformBindings> bindings{};
    for (std::uint32_t i = 0; i < kMaxUniformBindings; ++i) {
        bindings[i] = vk::DescriptorSetLayoutBinding{}
                          .setBinding(i)
                          .setDescriptorCount(1)
                          .setDescriptorType(vk::DescriptorType::eUniformBuffer)
                          .setStageFlags(vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment);
    }
    vk::DescriptorSetLayoutCreateInfo set0{};
    set0.setBindingCount(kMaxUniformBindings).setPBindings(bindings.data());
    std::array<vk::DescriptorBindingFlags, kMaxUniformBindings> uniform_binding_flags{};
    uniform_binding_flags.fill(vk::DescriptorBindingFlagBits::eUpdateAfterBind);
    vk::DescriptorSetLayoutBindingFlagsCreateInfo uniform_flags_info{};
    uniform_flags_info.setBindingCount(kMaxUniformBindings).setPBindingFlags(uniform_binding_flags.data());
    set0.setFlags(vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool).setPNext(&uniform_flags_info);

    std::array<vk::DescriptorSetLayoutBinding, kMaxTextureBindings> texture_bindings{};
    for (std::uint32_t i = 0; i < kMaxTextureBindings; ++i) {
        texture_bindings[i] = vk::DescriptorSetLayoutBinding{}
                                  .setBinding(i)
                                  .setDescriptorCount(1)
                                  .setDescriptorType(vk::DescriptorType::eCombinedImageSampler)
                                  .setStageFlags(vk::ShaderStageFlagBits::eFragment);
    }
    vk::DescriptorSetLayoutCreateInfo set1{};
    set1.setBindingCount(kMaxTextureBindings).setPBindings(texture_bindings.data());
    std::array<vk::DescriptorBindingFlags, kMaxTextureBindings> texture_binding_flags{};
    texture_binding_flags.fill(vk::DescriptorBindingFlagBits::eUpdateAfterBind);
    vk::DescriptorSetLayoutBindingFlagsCreateInfo texture_flags_info{};
    texture_flags_info.setBindingCount(kMaxTextureBindings).setPBindingFlags(texture_binding_flags.data());
    set1.setFlags(vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool).setPNext(&texture_flags_info);

    std::array<vk::DescriptorSetLayoutBinding, kMaxStorageBindings> storage_bindings{};
    for (std::uint32_t i = 0; i < kMaxStorageBindings; ++i) {
        storage_bindings[i] = vk::DescriptorSetLayoutBinding{}
                                  .setBinding(i)
                                  .setDescriptorCount(1)
                                  .setDescriptorType(vk::DescriptorType::eStorageBuffer)
                                  .setStageFlags(vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment |
                                                 vk::ShaderStageFlagBits::eCompute);
    }
    vk::DescriptorSetLayoutCreateInfo set2{};
    set2.setBindingCount(kMaxStorageBindings).setPBindings(storage_bindings.data());
    std::array<vk::DescriptorBindingFlags, kMaxStorageBindings> storage_binding_flags{};
    storage_binding_flags.fill(vk::DescriptorBindingFlagBits::eUpdateAfterBind);
    vk::DescriptorSetLayoutBindingFlagsCreateInfo storage_flags_info{};
    storage_flags_info.setBindingCount(kMaxStorageBindings).setPBindingFlags(storage_binding_flags.data());
    set2.setFlags(vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool).setPNext(&storage_flags_info);

    const vk::DescriptorSetLayoutCreateInfo infos[3] = {set0, set1, set2};
    for (std::uint32_t i = 0; i < 3; ++i) {
        auto layout = m_device_owner->createDescriptorSetLayout(infos[i]);
        if (!layout) {
            vkLog().debug("vkCreateDescriptorSetLayout failed");
            return;
        }
        m_set_layouts[i] = static_cast<VkDescriptorSetLayout>(**layout);
        m_set_layout_owners[i] = std::move(*layout);
    }
}
void VkDeviceImpl::createDescriptorPools() {
    if (m_device == VK_NULL_HANDLE || !m_device_owner) {
        return;
    }
    const std::array<vk::DescriptorPoolSize, 3> sizes = {
        vk::DescriptorPoolSize{vk::DescriptorType::eUniformBuffer, kMaxUniformBindings},
        vk::DescriptorPoolSize{vk::DescriptorType::eCombinedImageSampler, kMaxTextureBindings},
        vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer, kMaxStorageBindings},
    };
    for (std::uint32_t i = 0; i < m_frames_in_flight; ++i) {
        vk::DescriptorPoolCreateInfo info{};
        // 每帧要三张 set（set0/set1/set2），maxSets 少写一个就会让 set2 分配失败，
        // 而失败是静默的（返回空句柄），现象是"计算什么也没写"。
        info.setMaxSets(3).setPoolSizes(sizes);
        // 同一帧内重新绑定会把已经绑定到命令缓冲的 set 再更新一次，池与布局都要允许这样做。
        info.setFlags(vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind);
        auto pool = m_device_owner->createDescriptorPool(info);
        if (!pool) {
            vkLog().debug("vkCreateDescriptorPool failed");
            return;
        }
        m_descriptor_pools[i] = static_cast<VkDescriptorPool>(**pool);
        m_descriptor_pool_owners[i] = std::move(*pool);
    }
}
void VkDeviceImpl::createFrameResources() {
    if (m_device == VK_NULL_HANDLE || !m_device_owner) {
        return;
    }
    vk::CommandPoolCreateInfo pool{};
    pool.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
    pool.queueFamilyIndex = m_queue_family;
    auto created_pool = m_device_owner->createCommandPool(pool);
    if (!created_pool) {
        vkLog().debug("vkCreateCommandPool failed");
        return;
    }
    m_command_pool_owner = std::move(*created_pool);
    m_command_pool = static_cast<VkCommandPool>(*(*m_command_pool_owner));

    for (std::uint32_t i = 0; i < m_frames_in_flight; ++i) {
        vk::CommandBufferAllocateInfo alloc{};
        alloc.commandPool = vk::CommandPool(m_command_pool);
        alloc.level = vk::CommandBufferLevel::ePrimary;
        alloc.commandBufferCount = 1;
        auto allocated = m_device_owner->allocateCommandBuffers(alloc);
        if (!allocated || allocated->empty()) {
            vkLog().debug("vkAllocateCommandBuffers failed");
            return;
        }
        m_command_buffers[i] = static_cast<VkCommandBuffer>(*(allocated->front()));
        m_command_buffer_owners[i] = std::move(allocated->front());

        VkSemaphoreCreateInfo semaphore{};
        semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        auto image_available = m_device_owner->createSemaphore(vk::SemaphoreCreateInfo{});
        auto render_finished = m_device_owner->createSemaphore(vk::SemaphoreCreateInfo{});
        if (!image_available || !render_finished) {
            vkLog().debug("vkCreateSemaphore failed");
            return;
        }
        m_image_available[i] = static_cast<VkSemaphore>(**image_available);
        m_render_finished[i] = static_cast<VkSemaphore>(**render_finished);
        m_image_available_owners[i] = std::move(*image_available);
        m_render_finished_owners[i] = std::move(*render_finished);

        VkFenceCreateInfo fence{};
        fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        auto in_flight =
            m_device_owner->createFence(vk::FenceCreateInfo{}.setFlags(vk::FenceCreateFlagBits::eSignaled));
        if (!in_flight) {
            vkLog().debug("vkCreateFence failed");
            return;
        }
        m_in_flight[i] = static_cast<VkFence>(**in_flight);
        m_in_flight_owners[i] = std::move(*in_flight);

        m_frame_objects[i] = std::make_unique<VkCommandBufferImpl>(*this, m_command_buffers[i], i);
    }
}

void VkDeviceImpl::createFallbackResources() {
    if (m_allocator == nullptr || m_device == VK_NULL_HANDLE || !m_device_owner) {
        return;
    }

    VkBufferCreateInfo buffer{};
    buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer.size = 256;
    // 这块 256 字节的零缓冲同时当 set0 的空 UBO 和 set2 的空 SSBO 用：
    // STORAGE 描述符要求 buffer 带 STORAGE_BUFFER 用途，少了这一位，
    // writeBindings 里给未绑定槽写 fallback 就是非法描述符。
    buffer.usage = static_cast<VkFlags>(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) |
                   static_cast<VkFlags>(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
    allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    auto fallback = detail::VmaBuffer::create(m_allocator, buffer, allocation);
    if (fallback) {
        m_fallback_owner = std::move(*fallback);
        m_fallback_ubo = m_fallback_owner->get();
        m_fallback_ubo_allocation = m_fallback_owner->allocation();
        void* mapped = nullptr;
        if (vmaMapMemory(m_allocator, m_fallback_ubo_allocation, &mapped) == VK_SUCCESS) {
            std::memset(mapped, 0, 256);
            vmaUnmapMemory(m_allocator, m_fallback_ubo_allocation);
        }
    }

    // 1x1 白色贴图：没绑定贴图时描述符里放它，避免写入空句柄。
    // 值初始化（{}）会被判成非法枚举默认值，改用 memset 清零后显式赋合法值。
    VkImageCreateInfo image;
    std::memset(&image, 0, sizeof image);
    image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R8G8B8A8_UNORM;
    image.extent = {.width = 1, .height = 1, .depth = 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage =
        static_cast<VkFlags>(VK_IMAGE_USAGE_SAMPLED_BIT) | static_cast<VkFlags>(VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo image_allocation{};
    image_allocation.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    auto white = detail::VmaImage::create(m_allocator, image, image_allocation);
    if (!white) {
        vkLog().debug("white texture creation failed");
        return;
    }
    m_white_owner = std::move(*white);
    m_white_image = m_white_owner->get();
    m_white_allocation = m_white_owner->allocation();

    vk::ImageViewCreateInfo view{};
    view.image = vk::Image(m_white_image);
    view.viewType = vk::ImageViewType::e2D;
    view.format = vk::Format::eR8G8B8A8Unorm;
    view.subresourceRange = vk::ImageSubresourceRange{}
                                .setAspectMask(vk::ImageAspectFlagBits::eColor)
                                .setBaseMipLevel(0)
                                .setLevelCount(1)
                                .setBaseArrayLayer(0)
                                .setLayerCount(1);
    auto white_view_owner = m_device_owner->createImageView(view);
    if (!white_view_owner) {
        vkLog().error("vkCreateImageView(white) 失败");
        return;
    }
    m_white_view_owner = std::move(*white_view_owner);
    m_white_view = static_cast<VkImageView>(**m_white_view_owner);

    vk::SamplerCreateInfo white_sampler_info{};
    white_sampler_info.magFilter = vk::Filter::eLinear;
    white_sampler_info.minFilter = vk::Filter::eLinear;
    white_sampler_info.mipmapMode = vk::SamplerMipmapMode::eLinear;
    white_sampler_info.addressModeU = vk::SamplerAddressMode::eRepeat;
    white_sampler_info.addressModeV = vk::SamplerAddressMode::eRepeat;
    white_sampler_info.addressModeW = vk::SamplerAddressMode::eRepeat;
    auto white_sampler_owner = m_device_owner->createSampler(white_sampler_info);
    if (!white_sampler_owner) {
        vkLog().error("vkCreateSampler(white) 失败");
        return;
    }
    m_white_sampler_owner = std::move(*white_sampler_owner);
    m_white_sampler = static_cast<VkSampler>(**m_white_sampler_owner);

    // 把白色贴图写成 1x1 白像素（这里不能走 updateTexture：它是给已注册句柄用的）。
    {
        const std::uint32_t white = 0xFFFFFFFFU;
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
        if (vmaCreateBuffer(m_allocator, &staging_info, &staging_allocation, &staging, &staging_memory,
                            &staging_mapped) == VK_SUCCESS &&
            staging_mapped.pMappedData != nullptr) {
            std::memcpy(staging_mapped.pMappedData, &white, sizeof(white));
            VkCommandBuffer cmd = beginSingleTime();
            transitionImage(cmd, m_white_image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
            const vk::BufferImageCopy region{
                .bufferOffset = 0,
                .bufferRowLength = 0,
                .bufferImageHeight = 0,
                .imageSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                .imageOffset = vk::Offset3D{0, 0, 0},
                .imageExtent = vk::Extent3D{1, 1, 1},
            };
            const vk::CommandBuffer white_cb{cmd};
            white_cb.copyBufferToImage(vk::Buffer(staging), vk::Image(m_white_image),
                                       vk::ImageLayout::eTransferDstOptimal, region);
            transitionImage(cmd, m_white_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
            endSingleTime(cmd);
            vmaDestroyBuffer(m_allocator, staging, staging_memory);
        }
    }
}

VkDescriptorSet VkDeviceImpl::allocDescriptorSet(std::uint32_t frame_index, std::uint32_t set_index) {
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

void VkDeviceImpl::transitionImage(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                                   VkImageAspectFlags aspect, std::uint32_t layers, std::uint32_t mips) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {
        .aspectMask = aspect,
        .baseMipLevel = 0,
        .levelCount = mips,
        .baseArrayLayer = 0,
        .layerCount = layers,
    };

    VkPipelineStageFlags source_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkPipelineStageFlags destination_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    if (from == VK_IMAGE_LAYOUT_UNDEFINED && to == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        source_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        destination_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (from == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        source_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        destination_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    } else {
        barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask =
            static_cast<VkFlags>(VK_ACCESS_MEMORY_READ_BIT) | static_cast<VkFlags>(VK_ACCESS_MEMORY_WRITE_BIT);
    }

    vkCmdPipelineBarrier(cmd, source_stage, destination_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

VkCommandBuffer VkDeviceImpl::beginSingleTime() {
    if (!m_device_owner || !m_command_pool_owner) {
        return VK_NULL_HANDLE;
    }
    vk::CommandBufferAllocateInfo alloc{};
    alloc.commandPool = *m_command_pool_owner;
    alloc.level = vk::CommandBufferLevel::ePrimary;
    alloc.commandBufferCount = 1;
    auto buffers = m_device_owner->allocateCommandBuffers(alloc);
    if (!buffers) {
        return VK_NULL_HANDLE;
    }
    m_single_time_stack.emplace_back(std::move(*buffers));
    const vk::CommandBuffer cmd_handle = m_single_time_stack.back().front();
    vk::CommandBufferBeginInfo begin{};
    begin.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
    if (!cmd_handle.begin(begin)) {
        m_single_time_stack.pop_back();
        return VK_NULL_HANDLE;
    }
    return static_cast<VkCommandBuffer>(cmd_handle);
}

void VkDeviceImpl::endSingleTime(VkCommandBuffer cmd) {
    if (cmd == VK_NULL_HANDLE || m_single_time_stack.empty()) {
        return;
    }
    const vk::CommandBuffer cmd_handle = m_single_time_stack.back().front();
    if (!cmd_handle.end()) {
        vkLog().error("endSingleTime: vkEndCommandBuffer 失败");
    }
    if (m_queue_owner) {
        vk::SubmitInfo submit{};
        submit.setCommandBuffers(cmd_handle);
        if (!m_queue_owner->submit(submit)) {
            vkLog().error("endSingleTime: vkQueueSubmit 失败");
        }
        if (!m_queue_owner->waitIdle()) {
            vkLog().debug("endSingleTime: vkQueueWaitIdle 失败");
        }
    }
    // 析构时 vkFreeCommandBuffers 归还给 command pool。
    m_single_time_stack.pop_back();
}

void VkDeviceImpl::destroySwapchain() {
    // view 由 raii 持有；先销毁 view，再销毁 swapchain（顺序不能反）。
    m_swap_view_owners.clear();
    m_swap_views.clear();
    m_swap_images.clear();

    // 深度 view 由 raii 持有。
    m_depth_view_owner.reset();
    m_depth_view = VK_NULL_HANDLE;
    m_depth_owner.reset();
    m_depth_image = VK_NULL_HANDLE;
    m_depth_allocation = nullptr;
    m_swap_view_owners.clear();
    m_swap_views.clear();
    m_swapchain_owner.reset();
    m_swapchain = VK_NULL_HANDLE;
}

void VkDeviceImpl::recreateSwapchain() {
    if (m_device_owner) {
        if (!m_device_owner->waitIdle()) {
            vkLog().debug("recreateSwapchain: vkDeviceWaitIdle 失败");
        }
    }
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

ComputePipelineSlot* VkDeviceImpl::computePipelineSlot(ComputePipelineHandle handle) noexcept {
    return m_compute_pipelines.get(handle.index, handle.generation);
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

    // SSBO 的常态是"GPU 写、GPU 读"，所以默认放显存（GPU_ONLY）。
    // 只有调用方明确要 dynamic（CPU 每帧写）或 Readback（CPU 要读）时，
    // 才退回主机可见内存；否则会平白多一份映射，还可能掉到不快的堆上。
    const bool storage_gpu_only =
        hasFlag(desc.usage, BufferUsage::Storage) && !desc.dynamic && !hasFlag(desc.usage, BufferUsage::Readback);

    VmaAllocationCreateInfo allocation{};
    if (storage_gpu_only) {
        allocation.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    } else {
        allocation.usage = desc.dynamic ? VMA_MEMORY_USAGE_CPU_TO_GPU : VMA_MEMORY_USAGE_AUTO;
        // VMA 的这组 flag 是无固定底层类型的 enum（底层为 int），直接 | 会被判为有符号位运算；
        // 先转成 VkFlags（uint32）再组合，结果赋给 VmaAllocationCreateFlags 不损失任何位。
        allocation.flags = desc.dynamic ? (static_cast<VkFlags>(VMA_ALLOCATION_CREATE_MAPPED_BIT) |
                                           static_cast<VkFlags>(VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT))
                                        : static_cast<VkFlags>(VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
    }

    BufferSlot slot{};
    slot.size = desc.size;
    slot.dynamic = desc.dynamic;
    slot.usage = desc.usage;
    auto created = detail::VmaBuffer::create(m_allocator, info, allocation);
    if (!created) {
        vkLog().debug("createBuffer failed ({} bytes)", desc.size);
        return {};
    }
    slot.owner = std::move(*created);
    slot.buffer = slot.owner->get();
    slot.allocation = slot.owner->allocation();
    void* mapped = nullptr;
    if (vmaMapMemory(m_allocator, slot.allocation, &mapped) == VK_SUCCESS) {
        slot.mapped = mapped;
        vmaUnmapMemory(m_allocator, slot.allocation);
    }

    const std::uint32_t index = m_buffers.alloc(std::move(slot));
    const BufferHandle handle{.index = index, .generation = m_buffers.generationOf(index)};
    return {m_self, handle, &destroyBufferThunk};
}

TextureRef VkDeviceImpl::createTexture(const TextureDesc& desc) {
    if (m_allocator == nullptr || !m_device_owner) {
        return {};
    }

    TextureSlot slot{};
    slot.format = desc.format;
    slot.width = std::max(1U, desc.width);
    slot.height = std::max(1U, desc.height);
    slot.layers = std::max(1U, desc.array_layers);
    slot.mips = std::max(1U, desc.mip_levels);
    slot.sampled = hasFlag(desc.usage, TextureUsage::Sampled);
    slot.usage = desc.usage;

    // 值初始化（{}）会被判成非法枚举默认值，改用 memset 清零后显式赋合法值。
    VkImageCreateInfo info;
    std::memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = toVkFormat(desc.format);
    info.extent = {.width = desc.width, .height = desc.height, .depth = 1};
    info.mipLevels = slot.mips;
    info.arrayLayers = slot.layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    // TRANSFER_DST 是上传用的；mip 链要靠 blit 从上一级读，所以多级时还要 TRANSFER_SRC。
    info.usage = toVkUsage(desc.usage) | static_cast<VkFlags>(VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    if (slot.mips > 1) {
        info.usage |= static_cast<VkFlags>(VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    }
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    auto created = detail::VmaImage::create(m_allocator, info, allocation);
    if (!created) {
        vkLog().debug("createTexture failed ({}x{})", desc.width, desc.height);
        return {};
    }
    slot.owner = std::move(*created);
    slot.image = slot.owner->get();
    slot.allocation = slot.owner->allocation();

    vk::ImageViewCreateInfo view{};
    view.image = vk::Image(slot.image);
    // 视图类型跟着引擎的约定走：贴图一律按 2D 数组暴露（层数 1 也是数组），
    // 这样 sampler2DArray 在两边的语义完全一致。
    view.viewType = vk::ImageViewType::e2DArray;
    view.format = static_cast<vk::Format>(toVkFormat(desc.format));
    view.subresourceRange =
        vk::ImageSubresourceRange{}
            .setAspectMask(desc.format == TextureFormat::D32_SFloat ? vk::ImageAspectFlagBits::eDepth
                                                                    : vk::ImageAspectFlagBits::eColor)
            .setBaseMipLevel(0)
            .setLevelCount(slot.mips)
            .setBaseArrayLayer(0)
            .setLayerCount(slot.layers);
    auto view_owner = m_device_owner->createImageView(view);
    if (!view_owner) {
        vkLog().error("vkCreateImageView(texture) 失败");
        return TextureRef{};
    }
    slot.view_owner = std::move(*view_owner);
    slot.view = static_cast<VkImageView>(**slot.view_owner);

    vk::SamplerCreateInfo sampler_info{};
    sampler_info.magFilter = static_cast<vk::Filter>(toVkFilter(desc.sampler.mag_filter));
    sampler_info.minFilter = static_cast<vk::Filter>(toVkFilter(desc.sampler.min_filter));
    sampler_info.mipmapMode = static_cast<vk::SamplerMipmapMode>(toVkMipmapMode(desc.sampler.mipmap_filter));
    sampler_info.addressModeU = static_cast<vk::SamplerAddressMode>(toVkWrap(desc.sampler.wrap_u));
    sampler_info.addressModeV = static_cast<vk::SamplerAddressMode>(toVkWrap(desc.sampler.wrap_v));
    sampler_info.addressModeW = static_cast<vk::SamplerAddressMode>(toVkWrap(desc.sampler.wrap_u));
    sampler_info.maxLod = static_cast<float>(slot.mips);
    auto sampler_owner = m_device_owner->createSampler(sampler_info);
    if (!sampler_owner) {
        vkLog().error("vkCreateSampler 失败（{}）", desc.debug_name);
        slot.view_owner.reset();
        slot.view = VK_NULL_HANDLE;
        return {};
    }
    slot.sampler_owner = std::move(*sampler_owner);
    slot.sampler = static_cast<VkSampler>(**slot.sampler_owner);

    if (slot.sampled) {
        VkCommandBuffer cmd = beginSingleTime();
        transitionImage(cmd, slot.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_IMAGE_ASPECT_COLOR_BIT, slot.layers, slot.mips);
        endSingleTime(cmd);
    }

    const std::uint32_t index = m_textures.alloc(std::move(slot));
    TextureHandle const result{.index = index, .generation = m_textures.generationOf(index)};
    return {m_self, result, &destroyTextureThunk};
}

ShaderRef VkDeviceImpl::createShader(const ShaderDesc& desc) {
    if (!m_device_owner) {
        return {};
    }
    if (desc.language != ShaderLanguage::SpirV) {
        vkLog().debug("createShader: Vulkan 后端只接受 SPIR-V，收到 GLSL/HLSL/MSL");
        return {};
    }
    if (desc.bytecode.empty()) {
        return {};
    }

    vk::ShaderModuleCreateInfo info{};
    info.codeSize = desc.bytecode.size();
    info.pCode = reinterpret_cast<const std::uint32_t*>(desc.bytecode.data());

    ShaderSlot slot{};
    // 入口名必须在建 module 时就记下来：图形/计算管线创建时 pName 只能用它，
    // 写死 "main" 会让带自定义入口的着色器在驱动侧直接失败。
    slot.entry_point = desc.entry_point.empty() ? std::string("main") : desc.entry_point;
    slot.stage = desc.stage;
    auto module_owner = m_device_owner->createShaderModule(info);
    if (!module_owner) {
        vkLog().debug("vkCreateShaderModule failed ({})", desc.debug_name);
        return {};
    }
    slot.module_owner = std::move(*module_owner);
    slot.module = static_cast<VkShaderModule>(**slot.module_owner);

    const std::uint32_t index = m_shaders.alloc(std::move(slot));
    ShaderHandle const result{.index = index, .generation = m_shaders.generationOf(index)};
    return {m_self, result, &destroyShaderThunk};
}

PipelineRef VkDeviceImpl::createPipeline(const PipelineDesc& desc) {
    if (!m_device_owner) {
        return {};
    }
    ShaderSlot const* vertex = m_shaders.get(desc.vertex_shader.index, desc.vertex_shader.generation);
    ShaderSlot const* fragment = m_shaders.get(desc.fragment_shader.index, desc.fragment_shader.generation);
    if (vertex == nullptr || fragment == nullptr) {
        vkLog().debug("createPipeline: shader handle is stale");
        return {};
    }

    const std::array<vk::PipelineShaderStageCreateInfo, 2> stages{
        vk::PipelineShaderStageCreateInfo{}
            .setStage(vk::ShaderStageFlagBits::eVertex)
            .setModule(vk::ShaderModule(vertex->module))
            .setPName(vertex->entry_point.c_str()),
        vk::PipelineShaderStageCreateInfo{}
            .setStage(vk::ShaderStageFlagBits::eFragment)
            .setModule(vk::ShaderModule(fragment->module))
            .setPName(fragment->entry_point.c_str()),
    };

    std::vector<vk::VertexInputBindingDescription> bindings;
    std::vector<vk::VertexInputAttributeDescription> attributes;

    if (vertexStreamsConflict(desc.vertex_layout, desc.instance_layout)) {
        vkLog().debug("createPipeline: vertex layout and instance layout share a location ({})", desc.debug_name);
        return {};
    }
    const auto append_stream = [&](const VertexLayout& layout, std::uint32_t binding_index, vk::VertexInputRate rate) {
        if (!layout.valid() || layout.attributes.empty()) {
            return;
        }
        bindings.push_back(
            vk::VertexInputBindingDescription{}.setBinding(binding_index).setStride(layout.stride).setInputRate(rate));

        for (const VertexAttribute& attribute : layout.attributes) {
            const std::uint32_t locations = locationCount(attribute.format);
            for (std::uint32_t row = 0; row < locations; ++row) {
                vk::VertexInputAttributeDescription description{};
                description.location = attribute.location + row;
                description.binding = binding_index;
                description.format = vk::Format::eR32G32B32A32Sfloat;
                const std::uint32_t components = componentCount(attribute.format);
                switch (components) {
                    case 1:
                        description.format = vk::Format::eR32Sfloat;
                        break;
                    case 2:
                        description.format = vk::Format::eR32G32Sfloat;
                        break;
                    case 3:
                        description.format = vk::Format::eR32G32B32Sfloat;
                        break;
                    default:
                        description.format = vk::Format::eR32G32B32A32Sfloat;
                        break;
                }
                description.offset = attribute.offset + (row * components * static_cast<std::uint32_t>(sizeof(float)));
                attributes.push_back(description);
            }
        }
    };

    append_stream(desc.vertex_layout, 0, vk::VertexInputRate::eVertex);
    append_stream(desc.instance_layout, 1, vk::VertexInputRate::eInstance);

    vk::PipelineVertexInputStateCreateInfo vertex_input{};
    vertex_input.setVertexBindingDescriptions(bindings);
    vertex_input.setVertexAttributeDescriptions(attributes);

    vk::PipelineInputAssemblyStateCreateInfo input_assembly{};
    input_assembly.topology = static_cast<vk::PrimitiveTopology>(toVkTopology(desc.state.rasterizer.topology));

    vk::PipelineViewportStateCreateInfo viewport{};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    vk::PipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.polygonMode = desc.state.rasterizer.wireframe ? vk::PolygonMode::eLine : vk::PolygonMode::eFill;
    rasterizer.cullMode = static_cast<vk::CullModeFlags>(toVkCullMode(desc.state.rasterizer.cull_mode));
    rasterizer.frontFace = static_cast<vk::FrontFace>(toVkFrontFace(desc.state.rasterizer.front_face));
    // frontFace 是动态状态（下面的 dynamic_states 里声明了），这里填的值只是初始值，
    // 真正生效的是 ensureRendering()/bindPipeline() 里按目标方向调 vkCmdSetFrontFace。
    rasterizer.lineWidth = desc.state.rasterizer.line_width;

    vk::PipelineMultisampleStateCreateInfo multisample{};
    multisample.rasterizationSamples = vk::SampleCountFlagBits::e1;

    vk::PipelineDepthStencilStateCreateInfo depth{};
    depth.depthTestEnable = desc.state.depth_stencil.depth_test;
    depth.depthWriteEnable = desc.state.depth_stencil.depth_write;
    depth.depthCompareOp = static_cast<vk::CompareOp>(toVkCompare(desc.state.depth_stencil.depth_compare));

    vk::PipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.blendEnable = desc.state.blend.enabled;
    blend_attachment.srcColorBlendFactor = static_cast<vk::BlendFactor>(toVkBlendFactor(desc.state.blend.src_color));
    blend_attachment.dstColorBlendFactor = static_cast<vk::BlendFactor>(toVkBlendFactor(desc.state.blend.dst_color));
    blend_attachment.colorBlendOp = static_cast<vk::BlendOp>(toVkBlendOp(desc.state.blend.color_op));
    blend_attachment.srcAlphaBlendFactor = static_cast<vk::BlendFactor>(toVkBlendFactor(desc.state.blend.src_alpha));
    blend_attachment.dstAlphaBlendFactor = static_cast<vk::BlendFactor>(toVkBlendFactor(desc.state.blend.dst_alpha));
    blend_attachment.alphaBlendOp = static_cast<vk::BlendOp>(toVkBlendOp(desc.state.blend.alpha_op));
    vk::ColorComponentFlags write_mask{};
    if ((static_cast<std::uint32_t>(desc.state.blend.write_mask) & 0x01U) != 0) {
        write_mask |= vk::ColorComponentFlagBits::eR;
    }
    if ((static_cast<std::uint32_t>(desc.state.blend.write_mask) & 0x02U) != 0) {
        write_mask |= vk::ColorComponentFlagBits::eG;
    }
    if ((static_cast<std::uint32_t>(desc.state.blend.write_mask) & 0x04U) != 0) {
        write_mask |= vk::ColorComponentFlagBits::eB;
    }
    if ((static_cast<std::uint32_t>(desc.state.blend.write_mask) & 0x08U) != 0) {
        write_mask |= vk::ColorComponentFlagBits::eA;
    }
    blend_attachment.colorWriteMask = write_mask;

    vk::PipelineColorBlendStateCreateInfo blend{};
    blend.setAttachments(blend_attachment);

    const std::array<vk::DynamicState, 3> dynamic_states{
        vk::DynamicState::eViewport,
        vk::DynamicState::eScissor,
        vk::DynamicState::eFrontFace,
    };
    vk::PipelineDynamicStateCreateInfo dynamic{};
    dynamic.setDynamicStates(dynamic_states);

    // 图形管线也声明 set2：rhi.hpp 约定图形阶段可以读 SSBO，layout 里少一张 set
    // 会让这类着色器在管线创建时被判为不兼容。
    const std::array<vk::DescriptorSetLayout, 3> set_layouts{
        vk::DescriptorSetLayout(m_set_layouts[0]),
        vk::DescriptorSetLayout(m_set_layouts[1]),
        vk::DescriptorSetLayout(m_set_layouts[2]),
    };
    vk::PipelineLayoutCreateInfo layout_info{};
    layout_info.setSetLayouts(set_layouts);

    vk::PushConstantRange push_range{};
    if (desc.push_constant_size > 0) {
        // 图形 layout 只服务 Vertex/Fragment 调用点；多写 COMPUTE 会让 pushConstants 的
        // stageFlags 与 range 不完全重叠（校验层 01796）。计算管线有自己只含 COMPUTE 的 layout。
        push_range.stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment;
        push_range.offset = 0;
        push_range.size = desc.push_constant_size;
        layout_info.setPushConstantRanges(push_range);
    }

    PipelineSlot slot{};
    slot.vertex_layout = desc.vertex_layout;
    slot.push_constant_size = desc.push_constant_size;
    slot.front_face = toVkFrontFace(desc.state.rasterizer.front_face);

    auto layout_owner = m_device_owner->createPipelineLayout(layout_info);
    if (!layout_owner) {
        vkLog().debug("vkCreatePipelineLayout 失败（{}）", desc.debug_name);
        return {};
    }
    slot.layout_owner = std::move(*layout_owner);
    slot.layout = static_cast<VkPipelineLayout>(**slot.layout_owner);

    vk::PipelineRenderingCreateInfo rendering{};
    rendering.depthAttachmentFormat = static_cast<vk::Format>(kDepthFormat);

    vk::GraphicsPipelineCreateInfo info{};
    info.setPNext(&rendering);
    info.setStages(stages);
    info.setPVertexInputState(&vertex_input);
    info.setPInputAssemblyState(&input_assembly);
    info.setPViewportState(&viewport);
    info.setPRasterizationState(&rasterizer);
    info.setPColorBlendState(&blend);
    info.setPMultisampleState(&multisample);
    info.setPDepthStencilState(&depth);
    info.setPDynamicState(&dynamic);
    info.layout = vk::PipelineLayout(slot.layout);

    // 颜色附件格式必须与创建管线时声明的完全一致：交换链那趟用窗口格式，
    // 离屏那趟用调用方在 PipelineDesc::color_format 里声明的格式（通常是 RGBA8）。
    // 两个格式不同就各建一条，绘制时按当前目标选；相同则共用一条。
    const auto create_for_format = [&](vk::Format format) -> std::optional<vk::raii::Pipeline> {
        const std::array<vk::Format, 1> color_formats{format};
        rendering.setColorAttachmentFormats(color_formats);
        auto created = m_device_owner->createGraphicsPipelines(nullptr, info);
        if (!created || created->empty()) {
            return std::nullopt;
        }
        return std::optional<vk::raii::Pipeline>{std::move((*created)[0])};
    };
    auto swapchain_pipeline = create_for_format(static_cast<vk::Format>(m_color_format));
    if (!swapchain_pipeline) {
        vkLog().debug("vkCreateGraphicsPipelines 失败（{}）", desc.debug_name);
        return {};
    }
    slot.pipeline_owner = std::move(*swapchain_pipeline);
    slot.pipeline = static_cast<VkPipeline>(**slot.pipeline_owner);

    const vk::Format declared_format = static_cast<vk::Format>(toVkFormat(desc.color_format));
    if (declared_format == static_cast<vk::Format>(m_color_format)) {
        slot.offscreen_pipeline = slot.pipeline;
    } else {
        auto offscreen_pipeline = create_for_format(declared_format);
        if (!offscreen_pipeline) {
            vkLog().debug("vkCreateGraphicsPipelines(离屏) 失败（{}）", desc.debug_name);
            return {};
        }
        slot.offscreen_pipeline_owner = std::move(*offscreen_pipeline);
        slot.offscreen_pipeline = static_cast<VkPipeline>(**slot.offscreen_pipeline_owner);
    }

    const std::uint32_t index = m_pipelines.alloc(std::move(slot));
    PipelineHandle const result{.index = index, .generation = m_pipelines.generationOf(index)};
    return {m_self, result, &destroyPipelineThunk};
}

ComputePipelineRef VkDeviceImpl::createComputePipeline(const ComputePipelineDesc& desc) {
    if (!m_device_owner) {
        return {};
    }
    ShaderSlot const* shader = m_shaders.get(desc.shader.index, desc.shader.generation);
    if (shader == nullptr || shader->module == VK_NULL_HANDLE) {
        vkLog().error("createComputePipeline: 着色器句柄无效（已销毁或从未创建）");
        return {};
    }
    if (shader->stage != ShaderStage::Compute) {
        // 用错阶段在 Vulkan 上是直接崩，这里提前拦住比事后看驱动报错便宜得多。
        vkLog().error("createComputePipeline: 句柄 {} 不是 Compute 阶段的着色器", desc.debug_name);
        return {};
    }

    // 计算管线单独建 layout：图形 layout 是每个图形管线各自持有的，不存在可复用的设备级 layout。
    // set 布局用同一组 m_set_layouts，所以 set0/set1/set2 的绑定在两条路径上完全兼容。
    const std::array<vk::DescriptorSetLayout, 3> set_layouts{
        vk::DescriptorSetLayout(m_set_layouts[0]),
        vk::DescriptorSetLayout(m_set_layouts[1]),
        vk::DescriptorSetLayout(m_set_layouts[2]),
    };
    vk::PipelineLayoutCreateInfo layout_info{};
    layout_info.setSetLayouts(set_layouts);

    vk::PushConstantRange push_range{};
    if (desc.push_constant_size > 0) {
        push_range.stageFlags = vk::ShaderStageFlagBits::eCompute;
        push_range.offset = 0;
        push_range.size = desc.push_constant_size;
        layout_info.setPushConstantRanges(push_range);
    }

    ComputePipelineSlot slot{};
    slot.push_constant_size = desc.push_constant_size;
    auto layout_owner = m_device_owner->createPipelineLayout(layout_info);
    if (!layout_owner) {
        vkLog().debug("vkCreatePipelineLayout(compute) 失败（{}）", desc.debug_name);
        return {};
    }
    slot.layout_owner = std::move(*layout_owner);
    slot.layout = static_cast<VkPipelineLayout>(**slot.layout_owner);

    vk::ComputePipelineCreateInfo info{};
    info.stage = vk::PipelineShaderStageCreateInfo{}
                     .setStage(vk::ShaderStageFlagBits::eCompute)
                     .setModule(vk::ShaderModule(shader->module))
                     .setPName(shader->entry_point.c_str());
    info.layout = vk::PipelineLayout(slot.layout);
    info.basePipelineHandle = nullptr;
    info.basePipelineIndex = -1;

    auto pipeline_owner = m_device_owner->createComputePipelines(nullptr, info);
    if (!pipeline_owner || pipeline_owner->empty()) {
        // check() 只打 debug；这里必须 error，否则上层拿到空句柄后静默没有计算效果。
        vkLog().error("vkCreateComputePipelines 失败（{}）", desc.debug_name);
        return {};
    }
    slot.pipeline_owner = std::move((*pipeline_owner)[0]);
    slot.pipeline = static_cast<VkPipeline>(**slot.pipeline_owner);

    const std::uint32_t index = m_compute_pipelines.alloc(std::move(slot));
    ComputePipelineHandle const handle{.index = index, .generation = m_compute_pipelines.generationOf(index)};
    return {m_self, handle, &destroyComputePipelineThunk};
}

CommandBufferRef VkDeviceImpl::createCommandBuffer() {
    if (!m_command_pool_owner || !m_device_owner) {
        return {};
    }
    vk::CommandBufferAllocateInfo alloc{};
    alloc.commandPool = vk::CommandPool(m_command_pool);
    alloc.level = vk::CommandBufferLevel::ePrimary;
    alloc.commandBufferCount = 1;

    CommandBufferSlot slot{};
    auto allocated = m_device_owner->allocateCommandBuffers(alloc);
    if (!allocated || allocated->empty()) {
        return {};
    }
    slot.owner = std::move(allocated->front());
    slot.buffer = static_cast<VkCommandBuffer>(*(*slot.owner));
    slot.object = std::make_unique<VkCommandBufferImpl>(*this, slot.buffer, m_frame_index);

    const std::uint32_t index = m_command_buffer_pool.alloc(std::move(slot));
    CommandBufferHandle const result{.index = index, .generation = m_command_buffer_pool.generationOf(index)};
    return {m_self, result, &destroyCommandBufferThunk};
}

void VkDeviceImpl::destroyBuffer(BufferHandle handle) {
    BufferSlot* slot = bufferSlot(handle);
    if (slot == nullptr) {
        return;
    }
    slot->owner.reset();
    slot->buffer = VK_NULL_HANDLE;
    slot->allocation = nullptr;
    slot->mapped = nullptr;
    m_buffers.reclaim(handle.index);
}

void VkDeviceImpl::destroyTexture(TextureHandle handle) {
    TextureSlot* slot = textureSlot(handle);
    if (slot == nullptr) {
        return;
    }

    // 视图由 raii 持有。
    slot->view_owner.reset();
    slot->view = VK_NULL_HANDLE;
    slot->owner.reset();
    slot->image = VK_NULL_HANDLE;
    slot->allocation = nullptr;
    m_textures.reclaim(handle.index);
}

void VkDeviceImpl::destroyShader(ShaderHandle handle) {
    if (m_shaders.get(handle.index, handle.generation) != nullptr) {
        m_shaders.reclaim(handle.index);
    }
}

void VkDeviceImpl::destroyPipeline(PipelineHandle handle) {
    if (m_pipelines.get(handle.index, handle.generation) != nullptr) {
        m_pipelines.reclaim(handle.index);
    }
}

void VkDeviceImpl::destroyComputePipeline(ComputePipelineHandle handle) {
    if (m_compute_pipelines.get(handle.index, handle.generation) != nullptr) {
        m_compute_pipelines.reclaim(handle.index);
    }
}

void VkDeviceImpl::destroyCommandBuffer(CommandBufferHandle handle) {
    if (CommandBufferSlot* slot = m_command_buffer_pool.get(handle.index, handle.generation)) {
        // 先销毁录制对象，再归还底层 VkCommandBuffer（对象析构不负责释放 buffer）。
        slot->object.reset();
        slot->owner.reset();
        slot->buffer = VK_NULL_HANDLE;
        m_command_buffer_pool.reclaim(handle.index);
    }
}

ICommandBuffer& VkDeviceImpl::commandBuffer(CommandBufferHandle handle) {
    const CommandBufferSlot* slot = m_command_buffer_pool.get(handle.index, handle.generation);
    if (slot != nullptr && slot->object != nullptr) {
        return *slot->object;
    }

    // 无效句柄：返回本帧主缓冲，让误用退化成"往主缓冲里录"而不是空指针崩溃。
    vkLog().error("commandBuffer(): 无效的命令缓冲句柄，已退回本帧主缓冲");
    return *m_frame_objects[m_frame_index];
}

void VkDeviceImpl::updateBuffer(BufferHandle handle, std::uint64_t offset, std::span<const std::byte> data) {
    BufferSlot const* slot = bufferSlot(handle);
    if (slot == nullptr || data.empty()) {
        return;
    }
    if (slot->mapped != nullptr) {
        const std::uint64_t limit = std::min<std::uint64_t>(data.size(), slot->size - offset);
        std::memcpy(static_cast<std::byte*>(slot->mapped) + offset, data.data(), static_cast<std::size_t>(limit));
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
    if (vmaCreateBuffer(m_allocator, &buffer_info, &allocation, &staging, &staging_allocation, &allocation_info) !=
            VK_SUCCESS ||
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

void VkDeviceImpl::readBuffer(BufferHandle handle, std::uint64_t offset, std::span<std::byte> out) {
    BufferSlot* slot = bufferSlot(handle);
    if (slot == nullptr) {
        vkLog().error("readBuffer: 无效的缓冲句柄");
        return;
    }
    if (out.empty()) {
        vkLog().error("readBuffer: 目标 span 为空");
        return;
    }
    if (!hasFlag(slot->usage, BufferUsage::Readback) && !hasFlag(slot->usage, BufferUsage::Storage)) {
        // 没有这两个用途之一的缓冲在 Vulkan 上根本不该被回读，
        // 与其让 vkCmdCopyBuffer 撞校验层，不如在入口就拒绝。
        vkLog().error("readBuffer: 缓冲不是 Readback/Storage 用途，拒绝回读");
        return;
    }
    if (offset >= slot->size || out.size() > slot->size - offset) {
        vkLog().error("readBuffer: 越界（offset={}, 请求={}, 缓冲={}）", offset, out.size(), slot->size);
        return;
    }

    // 先把 GPU 手头的活全部做完：这是一次阻塞式读回，语义上就是"等结果落定再取"。
    // 之后建的 staging 拷贝不再需要额外的 memoryBarrier，因为设备已 idle。
    const VkResult idle = vkDeviceWaitIdle(m_device);
    if (idle != VK_SUCCESS) {
        vkLog().error("readBuffer: vkDeviceWaitIdle 失败（VkResult={}）", static_cast<int>(idle));
        return;
    }

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = out.size();
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    // 明确要求 HOST_COHERENT：满足的话 memcpy 前不需要 vmaInvalidateAllocation，
    // 读回路径也就没有"忘了 invalidate 拿到旧数据"这种坑。
    allocation.requiredFlags = static_cast<VkFlags>(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) |
                               static_cast<VkFlags>(VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation staging_allocation = nullptr;
    VmaAllocationInfo allocation_info{};
    const VkResult created =
        vmaCreateBuffer(m_allocator, &buffer_info, &allocation, &staging, &staging_allocation, &allocation_info);
    if (created != VK_SUCCESS || allocation_info.pMappedData == nullptr) {
        vkLog().error("readBuffer: 创建 staging 失败（VkResult={}, {} 字节）", static_cast<int>(created), out.size());
        if (staging != VK_NULL_HANDLE) {
            vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        }
        return;
    }

    VkCommandBuffer cmd = beginSingleTime();
    if (cmd == VK_NULL_HANDLE) {
        vkLog().error("readBuffer: beginSingleTime 分配命令缓冲失败");
        vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        return;
    }
    VkBufferCopy copy{};
    copy.srcOffset = offset;
    copy.dstOffset = 0;
    copy.size = out.size();
    vkCmdCopyBuffer(cmd, slot->buffer, staging, 1, &copy);
    // endSingleTime 内部会 vkQueueWaitIdle，返回时拷贝已经落进映射内存。
    endSingleTime(cmd);

    std::memcpy(out.data(), allocation_info.pMappedData, out.size());
    vmaDestroyBuffer(m_allocator, staging, staging_allocation);
}

void VkDeviceImpl::updateTexture(TextureHandle handle, std::uint32_t layer, std::uint32_t mip_level,
                                 std::span<const std::byte> data) {
    TextureSlot const* slot = textureSlot(handle);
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
    if (vmaCreateBuffer(m_allocator, &buffer_info, &allocation, &staging, &staging_allocation, &allocation_info) !=
            VK_SUCCESS ||
        allocation_info.pMappedData == nullptr) {
        if (staging != VK_NULL_HANDLE) {
            vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        }
        return;
    }
    std::memcpy(allocation_info.pMappedData, data.data(), data.size());

    VkCommandBuffer cmd = beginSingleTime();
    transitionImage(cmd, slot->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_ASPECT_COLOR_BIT, slot->layers, slot->mips);

    const vk::BufferImageCopy region{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, mip_level, layer, 1},
        .imageOffset = vk::Offset3D{0, 0, 0},
        // extent 必须显式给足，否则是 0×0×0 的空拷贝——命令合法、什么都不拷，
        // 结果就是"上传成功但贴图全黑"，排查起来比崩溃还难受。
        .imageExtent = vk::Extent3D{slot->width, slot->height, 1},
    };
    const vk::CommandBuffer upload_cb{cmd};
    upload_cb.copyBufferToImage(vk::Buffer(staging), vk::Image(slot->image), vk::ImageLayout::eTransferDstOptimal,
                                region);

    transitionImage(cmd, slot->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_IMAGE_ASPECT_COLOR_BIT, slot->layers, slot->mips);
    endSingleTime(cmd);
    vmaDestroyBuffer(m_allocator, staging, staging_allocation);
}

void VkDeviceImpl::updateTextureRegion(TextureHandle handle, std::uint32_t layer, std::uint32_t x, std::uint32_t y,
                                       std::uint32_t width, std::uint32_t height, std::span<const std::byte> pixels,
                                       std::uint32_t row_pitch) {
    TextureSlot const* slot = textureSlot(handle);
    if (slot == nullptr || pixels.empty() || width == 0 || height == 0) {
        return;
    }
    // 调用方可能给 packed 子矩形（w*h*4），也可能给整行跨度（pitch*h）。
    // 按 row_pitch 读却拿到 packed 数据会越界读取，llvmpipe 上直接段错误。
    if (pixels.size() >= static_cast<std::size_t>(width) * height * 4U &&
        pixels.size() < static_cast<std::size_t>(row_pitch) * (height - 1U) + static_cast<std::size_t>(width) * 4U) {
        row_pitch = width * 4U;
    }

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = pixels.size();
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation staging_allocation = nullptr;
    VmaAllocationInfo allocation_info{};
    if (vmaCreateBuffer(m_allocator, &buffer_info, &allocation, &staging, &staging_allocation, &allocation_info) !=
            VK_SUCCESS ||
        allocation_info.pMappedData == nullptr) {
        if (staging != VK_NULL_HANDLE) {
            vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        }
        vkLog().error("updateTextureRegion(): 上传缓冲创建失败");
        return;
    }
    std::memcpy(allocation_info.pMappedData, pixels.data(), pixels.size());

    VkCommandBuffer cmd = beginSingleTime();
    // 与整张上传不同，这里贴图已经处于"可采样"布局：离开它、拷完再回来。
    transitionImage(cmd, slot->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_ASPECT_COLOR_BIT, slot->layers, slot->mips);

    const vk::BufferImageCopy region{
        .bufferOffset = 0,
        // bufferRowLength 的单位是纹素。传 0 表示"行宽 = 拷贝宽度"，
        // 而 ImGui 给的是整张图集的跨度，所以必须显式填，否则图像会斜着错开。
        .bufferRowLength = row_pitch / 4U,
        .bufferImageHeight = 0,
        .imageSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, 0, layer, 1},
        .imageOffset = vk::Offset3D{static_cast<std::int32_t>(x), static_cast<std::int32_t>(y), 0},
        .imageExtent = vk::Extent3D{width, height, 1},
    };
    const vk::CommandBuffer upload_cb{cmd};
    upload_cb.copyBufferToImage(vk::Buffer(staging), vk::Image(slot->image), vk::ImageLayout::eTransferDstOptimal,
                                region);

    transitionImage(cmd, slot->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_IMAGE_ASPECT_COLOR_BIT, slot->layers, slot->mips);
    endSingleTime(cmd);
    vmaDestroyBuffer(m_allocator, staging, staging_allocation);
}

void VkDeviceImpl::generateMipmaps(TextureHandle handle) {
    TextureSlot* slot = textureSlot(handle);
    if (slot == nullptr || slot->mips <= 1 || slot->image == VK_NULL_HANDLE) {
        return;
    }

    VkCommandBuffer cmd = beginSingleTime();

    const auto barrier = [&](std::uint32_t level, VkImageLayout old_layout, VkImageLayout new_layout, VkAccessFlags src,
                             VkAccessFlags dst, VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
        VkImageMemoryBarrier info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        info.srcAccessMask = src;
        info.dstAccessMask = dst;
        info.oldLayout = old_layout;
        info.newLayout = new_layout;
        info.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        info.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        info.image = slot->image;
        info.subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel = level,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = slot->layers,
        };
        vkCmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &info);
    };

    // 整张图先离开"可采样"布局：level 0 变成复制源，其余成为复制目标。
    for (std::uint32_t level = 0; level < slot->mips; ++level) {
        if (level == 0) {
            barrier(level, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
        } else {
            barrier(level, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
        }
    }

    auto width = static_cast<std::int32_t>(slot->width);
    auto height = static_cast<std::int32_t>(slot->height);
    for (std::uint32_t level = 1; level < slot->mips; ++level) {
        vk::ImageBlit blit{};
        blit.srcSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, level - 1, 0, slot->layers};
        blit.srcOffsets[1] = vk::Offset3D{width, height, 1};
        const std::int32_t next_width = width > 1 ? width / 2 : 1;
        const std::int32_t next_height = height > 1 ? height / 2 : 1;
        blit.dstSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, level, 0, slot->layers};
        blit.dstOffsets[1] = vk::Offset3D{next_width, next_height, 1};
        const vk::CommandBuffer blit_cb{cmd};
        blit_cb.blitImage(vk::Image(slot->image), vk::ImageLayout::eTransferSrcOptimal, vk::Image(slot->image),
                          vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eLinear);

        width = next_width;
        height = next_height;

        // 本级写完要成为下一级的读源；同时保证上一级的写对之后的读可见。
        barrier(level, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
    }

    // 全链回落到可采样布局（最后一级停在 TRANSFER_SRC，其余也是）。
    for (std::uint32_t level = 0; level < slot->mips; ++level) {
        barrier(level, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    }

    endSingleTime(cmd);
}

bool VkDeviceImpl::beginFrame() {
    if (m_device == VK_NULL_HANDLE || m_swapchain == VK_NULL_HANDLE || !m_device_owner) {
        return false;
    }

    const std::uint32_t frame = m_frame_index;
    (void)m_device_owner->waitForFences(vk::Fence(m_in_flight[frame]), true, UINT64_MAX);

    VkResult const result = vkAcquireNextImageKHR(m_device, m_swapchain, UINT64_MAX, m_image_available[frame],
                                                  VK_NULL_HANDLE, &m_image_index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        recreateSwapchain();
        return false;
    }
    if (result != VK_SUCCESS) {
        vkLog().debug("vkAcquireNextImageKHR failed ({})", static_cast<int>(result));
        return false;
    }

    if (!m_device_owner->resetFences(vk::Fence(m_in_flight[frame]))) {
        vkLog().debug("beginFrame: vkResetFences 失败");
    }
    auto& pool_owner = m_descriptor_pool_owners[frame];
    if (pool_owner) {
        if (!pool_owner->reset({})) {
            vkLog().debug("beginFrame: vkResetDescriptorPool 失败");
        }
    }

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
    // 上一帧的提前提交标记属于上一帧，新帧必须从"未提交"开始。
    m_frame_submitted = false;
    return true;
}

bool VkDeviceImpl::captureFrame(std::vector<std::byte>& out, std::uint32_t& width, std::uint32_t& height) {
    width = 0;
    height = 0;
    if (!m_frame_open || m_swapchain == VK_NULL_HANDLE || m_image_index >= m_swap_images.size()) {
        vkLog().warn("captureFrame: 没有进行中的可抓取帧（只能在 beginFrame() 之后调用）");
        return false;
    }
    // 同一帧抓两次没有意义：第一次抓取已经提交了这一帧，重复提交会撞上已置位的围栏。
    if (m_frame_submitted) {
        vkLog().warn("captureFrame: 本帧已经抓取过，跳过");
        return false;
    }

    const std::uint32_t frame = m_frame_index;
    const VkImage image = m_swap_images[m_image_index];
    const VkDeviceSize size =
        static_cast<VkDeviceSize>(m_extent.width) * static_cast<VkDeviceSize>(m_extent.height) * 4U;

    // ---- 1. CPU 可直接读的抓取缓冲 ----
    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = size;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    allocation.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    // 和 readBuffer 一样明确要求 HOST_COHERENT：读回前不需要再 invalidate。
    allocation.requiredFlags = static_cast<VkFlags>(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) |
                               static_cast<VkFlags>(VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    VkBuffer staging = VK_NULL_HANDLE;
    VmaAllocation staging_allocation = nullptr;
    VmaAllocationInfo allocation_info{};
    if (vmaCreateBuffer(m_allocator, &buffer_info, &allocation, &staging, &staging_allocation, &allocation_info) !=
            VK_SUCCESS ||
        allocation_info.pMappedData == nullptr) {
        vkLog().error("captureFrame: 创建 staging 缓冲失败（{} 字节）", size);
        if (staging != VK_NULL_HANDLE) {
            vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        }
        return false;
    }

    // ---- 2. 抓取命令：PRESENT_SRC → TRANSFER_SRC → 拷贝 → PRESENT_SRC ----
    // 单独一条一次性缓冲，排在主缓冲之后提交；这样调用方是否已经 end() 都不影响。
    VkCommandBuffer copy_commands = beginSingleTime();
    if (copy_commands == VK_NULL_HANDLE) {
        vkLog().error("captureFrame: beginSingleTime 失败");
        vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        return false;
    }

    VkImageMemoryBarrier to_transfer{};
    to_transfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_transfer.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    to_transfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_transfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_transfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_transfer.image = image;
    to_transfer.subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    to_transfer.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    to_transfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(copy_commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &to_transfer);

    const vk::BufferImageCopy region{
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageOffset = vk::Offset3D{0, 0, 0},
        .imageExtent = vk::Extent3D{m_extent.width, m_extent.height, 1},
    };
    const vk::CommandBuffer copy_cb{copy_commands};
    copy_cb.copyImageToBuffer(vk::Image(image), vk::ImageLayout::eTransferSrcOptimal, vk::Buffer(staging), region);

    // 拷贝完把图像交还呈现引擎；不加这一步，present 会拿到 TRANSFER_SRC 的布局。
    VkImageMemoryBarrier to_present = to_transfer;
    to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    to_present.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    to_present.dstAccessMask = 0;
    vkCmdPipelineBarrier(copy_commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                         nullptr, 0, nullptr, 1, &to_present);

    if (!check(vkEndCommandBuffer(copy_commands), "vkEndCommandBuffer(captureFrame)")) {
        vkFreeCommandBuffers(m_device, m_command_pool, 1, &copy_commands);
        vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        return false;
    }

    // ---- 3. 本帧命令 + 抓取命令一次提交，然后用围栏等 GPU 落盘 ----
    m_frame_objects[frame]->end();  // 幂等：调用方已经 end() 过时这里是空操作
    std::vector<vk::CommandBuffer> buffers;
    buffers.reserve(2U + m_secondary_commands.size());
    buffers.push_back(vk::CommandBuffer(m_command_buffers[frame]));
    for (const VkCommandBuffer secondary : m_secondary_commands) {
        buffers.push_back(vk::CommandBuffer(secondary));
    }
    buffers.push_back(vk::CommandBuffer(copy_commands));

    vk::SubmitInfo submit{};
    const vk::Semaphore wait_semaphore{m_image_available[frame]};
    const vk::PipelineStageFlags wait_stage{vk::PipelineStageFlagBits::eColorAttachmentOutput};
    const vk::Semaphore signal_semaphore{m_render_finished[frame]};
    submit.setWaitSemaphores(wait_semaphore);
    submit.setWaitDstStageMask(wait_stage);
    submit.setCommandBuffers(buffers);
    submit.setSignalSemaphores(signal_semaphore);

    const vk::Fence submit_fence{m_in_flight[frame]};
    const auto submit_result = m_queue_owner->submit(submit, submit_fence);
    if (!submit_result) {
        vkLog().error("vkQueueSubmit(captureFrame) 失败：{}", static_cast<int>(submit_result.error()));
        vkFreeCommandBuffers(m_device, m_command_pool, 1, &copy_commands);
        vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        return false;
    }
    // 从这一刻起这一帧已经提交：endFrame() 只负责 present，不能再重复提交。
    m_frame_submitted = true;
    m_secondary_commands.clear();

    if (vkWaitForFences(m_device, 1, &m_in_flight[frame], VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
        vkLog().error("captureFrame: 等待 GPU 完成失败");
        vkFreeCommandBuffers(m_device, m_command_pool, 1, &copy_commands);
        vmaDestroyBuffer(m_allocator, staging, staging_allocation);
        return false;
    }
    vkFreeCommandBuffers(m_device, m_command_pool, 1, &copy_commands);

    // ---- 4. 行序与通道：Vulkan 自顶向下、交换链多为 BGRA；接口约定自底向上 RGBA ----
    width = m_extent.width;
    height = m_extent.height;
    out.resize(static_cast<std::size_t>(size));

    const bool swap_red_blue = m_color_format == VK_FORMAT_B8G8R8A8_UNORM || m_color_format == VK_FORMAT_B8G8R8A8_SRGB;
    const auto* source = static_cast<const std::uint8_t*>(allocation_info.pMappedData);
    auto* target = reinterpret_cast<std::uint8_t*>(out.data());
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4U;
    for (std::uint32_t row = 0; row < height; ++row) {
        const std::uint8_t* source_row = source + row_bytes * row;
        std::uint8_t* target_row = target + row_bytes * (height - 1U - row);
        if (!swap_red_blue) {
            std::memcpy(target_row, source_row, row_bytes);
            continue;
        }
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint8_t* pixel = source_row + static_cast<std::size_t>(x) * 4U;
            std::uint8_t* output = target_row + static_cast<std::size_t>(x) * 4U;
            output[0] = pixel[2];
            output[1] = pixel[1];
            output[2] = pixel[0];
            output[3] = pixel[3];
        }
    }

    vmaDestroyBuffer(m_allocator, staging, staging_allocation);
    vkLog().debug("captureFrame: {}x{} 已读回", width, height);
    return true;
}
void VkDeviceImpl::endFrame() {
    if (!m_frame_open) {
        return;
    }
    if (!m_queue_owner) {
        return;
    }

    const std::uint32_t frame = m_frame_index;

    // 用户可能已经调用过 end()，这里再调一次是幂等的（end() 内部有 m_recording 判断）。
    m_frame_objects[frame]->end();

    // captureFrame() 为了同步读回，已经把本帧连同抓取命令一起提交并等待过了；
    // 这里只剩 present。再提交一次会重复执行帧命令，还会让渲染完成信号量被消费两次。
    const VkSemaphore present_semaphore = m_render_finished[frame];
    if (!m_frame_submitted) {
        // 主缓冲在前，submit() 追加的次级缓冲按提交顺序跟在后面，一次性进队。
        std::vector<vk::CommandBuffer> buffers;
        buffers.reserve(1 + m_secondary_commands.size());
        buffers.push_back(vk::CommandBuffer(m_command_buffers[frame]));
        for (const VkCommandBuffer secondary : m_secondary_commands) {
            buffers.push_back(vk::CommandBuffer(secondary));
        }

        vk::SubmitInfo submit{};
        const vk::Semaphore wait_semaphore{m_image_available[frame]};
        const vk::PipelineStageFlags wait_stage{vk::PipelineStageFlagBits::eColorAttachmentOutput};
        const vk::Semaphore signal_semaphore{present_semaphore};
        submit.setWaitSemaphores(wait_semaphore);
        submit.setWaitDstStageMask(wait_stage);
        submit.setCommandBuffers(buffers);
        submit.setSignalSemaphores(signal_semaphore);

        const vk::Fence submit_fence{m_in_flight[frame]};
        const auto submit_result = m_queue_owner->submit(submit, submit_fence);
        if (!submit_result) {
            vkLog().error("vkQueueSubmit 失败：{}", static_cast<int>(submit_result.error()));
            m_secondary_commands.clear();
            m_frame_open = false;
            m_frame_submitted = false;
            return;
        }
        m_secondary_commands.clear();
    }

    vk::PresentInfoKHR present{};
    const vk::Semaphore present_wait{present_semaphore};
    const vk::SwapchainKHR present_swapchain{m_swapchain};
    present.setWaitSemaphores(present_wait);
    present.setSwapchains(present_swapchain);
    present.setImageIndices(m_image_index);

    const vk::Result result = m_queue_owner->presentKHR(present);
    if (result == vk::Result::eErrorOutOfDateKHR || result == vk::Result::eSuboptimalKHR) {
        recreateSwapchain();
    }

    m_frame_index = (m_frame_index + 1) % m_frames_in_flight;
    m_frame_open = false;
    m_frame_submitted = false;
}

ICommandBuffer& VkDeviceImpl::frameCommandBuffer() {
    return *m_frame_objects[m_frame_index];
}

void VkDeviceImpl::submit(ICommandBuffer& commands) {
    // 语义：把这条命令缓冲**追加到本帧**，与主缓冲一起在 endFrame() 提交。
    // 不在这里立即 vkQueueSubmit——那样会绕开帧同步（信号量/围栏按帧轮转）。
    // 引擎关闭 RTTI：接口约定只传入本后端的命令缓冲。
    auto* object = static_cast<VkCommandBufferImpl*>(&commands);
    // 提交前必须先结束渲染段，否则它带着未关闭的 render area 进队。
    object->end();
    m_secondary_commands.push_back(object->handle());
}

void VkDeviceImpl::waitIdle() {
    if (m_device != VK_NULL_HANDLE) {
        if (m_device_owner) {
            if (!m_device_owner->waitIdle()) {
                vkLog().debug("waitIdle: vkDeviceWaitIdle 失败");
            }
        }
    }
}

bool VkDeviceImpl::setVsync(bool vsync) {
    if (m_device == VK_NULL_HANDLE || m_swapchain == VK_NULL_HANDLE) {
        return false;
    }
    if (m_desc.vsync == vsync) {
        return true;
    }
    const bool previous = m_desc.vsync;
    m_desc.vsync = vsync;
    // present mode 只在交换链创建时生效，只能重建；重建会 waitIdle，必须在两帧之间调。
    recreateSwapchain();
    if (m_swapchain == VK_NULL_HANDLE) {
        m_desc.vsync = previous;
        recreateSwapchain();
        return false;
    }
    return true;
}

}  // namespace

bool isVulkanAvailable() noexcept {
    if (vulkanLoaderHandle() == nullptr) {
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

// 工厂函数在 backend.hpp 里声明、由 rhi.cpp 的 createDevice 调用，必须保持外部链接。
// NOLINTNEXTLINE(misc-use-anonymous-namespace)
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

// =============================================================================
// 注册
//
// 同 backend_opengl.cpp：静态初始化期登记，依赖 mc-rhi 的 WHOLE_ARCHIVE 链接。
// =============================================================================

namespace {

const bool g_backendRegistrar = []() noexcept {
    return detail::registerBackend(detail::BackendEntry{
        .backend = Backend::Vulkan,
        .available = &isVulkanAvailable,
        .create = &createVulkanDevice,
    });
}();

}  // namespace

}  // namespace mc
