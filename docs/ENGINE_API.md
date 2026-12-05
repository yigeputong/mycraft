# MyCraft 引擎 API

引擎目录 `mycraft/`，游戏目录 `mycraft-game/`，命名空间统一 `mc`，公开头一律在
`mycraft/include/MyCraft/`。

命名规矩：类型大驼峰、方法小驼峰、成员变量 `m_` + 下划线、自由变量/参数下划线。

本文只讲**有什么 API**；按正确顺序把它们用起来（生命周期、帧循环、场景层、
着色器约定、踩坑清单）见 [`DEVELOPMENT.md`](DEVELOPMENT.md)。

---

## 1. 总览

```
                    ┌──────────┐
                    │ core.hpp │  错误 / 日志 / 生命周期
                    └────┬─────┘
          ┌──────────────┼──────────────┬────────────┐
          │              │              │            │
    ┌─────▼─────┐  ┌─────▼─────┐  ┌─────▼─────┐ ┌────▼────┐
    │platform   │  │window     │  │rhi        │ │ecs      │
    │ 平台/时钟 │  │ 窗口/输入 │  │ 微内核    │ │ 实体系统│
    │ 文件      │  └─────┬─────┘  └─────┬─────┘ └─────────┘
    └───────────┘        │              │
                         │        ┌─────▼─────┐  ┌────────────┐
                         └───────►│scene      │  │data        │
                                  │ 场景层    │  │ 数据层     │
                                  └─────┬─────┘  └────────────┘
                                        │
                             ┌──────────┴──────────┐
                        ┌────▼────┐          ┌─────▼──────┐
                        │asset    │          │imgui       │
                        │ 资产    │          │ /renderer  │
                        └─────────┘          └────────────┘
```

`data.hpp` 只依赖 `core.hpp`；`ecs.hpp` 不依赖引擎内任何头；`scene.hpp` 依赖
`rhi.hpp`，`rhi.hpp` 不反向依赖 `scene.hpp`——这条单向性是渲染分层的底线。`math.hpp` 不依赖任何东西，被 `rhi.hpp`（投影矩阵）和业务层共用。

**两世代共存**：仓库里还有旧引擎（`Engine.hpp` / `IGame.hpp`，命名空间 `Eng`）。
新旧同名概念语义不同，同一个 TU 里不能同时用，R7 会整体拆掉旧的。

### 1.1 版本号

唯一真相在 `mycraft/CMakeLists.txt`：

```cmake
set(MYCRAFT_ENGINE_VERSION "0.5.0")
set(MYCRAFT_ENGINE_VERSION_MAJOR 0)
set(MYCRAFT_ENGINE_VERSION_MINOR 5)
set(MYCRAFT_ENGINE_VERSION_PATCH 0)
```

这三个定义以 `PUBLIC` 挂在 `mce-core` 上，C++ 侧只能通过 `core.hpp` 读取：

```cpp
inline constexpr std::string_view kEngineVersion      = MYCRAFT_ENGINE_VERSION;
inline constexpr std::uint32_t    kEngineVersionMajor = MYCRAFT_ENGINE_VERSION_MAJOR;
inline constexpr std::uint32_t    kEngineVersionMinor = MYCRAFT_ENGINE_VERSION_MINOR;
inline constexpr std::uint32_t    kEngineVersionPatch = MYCRAFT_ENGINE_VERSION_PATCH;
```

`Config::version` 默认就取 `MYCRAFT_ENGINE_VERSION`，`VK_MAKE_VERSION(...)` 取三段整数。
代码里**不允许**再出现 `"0.5.0"` 这样的字面量；缺宏时 `core.hpp` 直接 `#error`。

### 1.2 线程安全

| 模块 | 线程安全 | 说明 |
|---|---|---|
| `core.hpp` | 部分 | `init`/`shutdown`/`config`/`features` 主线程；`Logger` 与 `addSink`/`flushSinks` 任意线程 |
| `platform.hpp` | 是 | 查询与文件 IO 无共享状态；例外 `setAssetsRoot()` 须在启动时调用；`Clock` 每线程一个 |
| `window.hpp` | 否 | 主线程独占，事件回调同步执行 |
| `rhi.hpp` | 否 | 录制线程唯一：`create*`/`destroy*`/录制/`submit` 同线程；`readBuffer`/`waitIdle` 同步阻塞 |
| `scene.hpp` | 否 | `append` 与 `record` 同线程；并行收集应各持一个 `SceneFrame` 再合并 |
| `asset.hpp` | 部分 | `loadImage` 纯函数可并发；`createTextureArray`/`loadShader` 走设备，须录制线程 |
| `imgui.hpp` | 否 | 主线程独占，ImGui 上下文是全局单例 |
| `imgui_renderer.hpp` | 否 | 主线程，且必须在 `ImGui::Render()` 之后 |
| `ecs.hpp` | 否 | freelist/generation 表无锁；要并行就按实体分片，别给存储加锁 |
| `net.hpp` | 否 | 每个 `NetChannel` 归一个线程；服务端多连接时每个连接一个 channel，分别轮询 |
| `data.hpp` | 部分 | `GameData` 加载后只读，`const` 查询可并发；`Load`/`SetLanguage`/`RefreshItemStackComponents` 不可 |
| `math.hpp` | 是 | 纯值类型与纯函数，无全局状态；可以随便并发 |

## 2. 模块开关 → target

| CMake 选项 | target | 公开头 |
|---|---|---|
| （总是启用） | `mce-core` | `core.hpp` |
| （总是启用） | `mce-data` | `data.hpp` |
| `MC_ENABLE_WINDOW` | `mce-window` | `window.hpp`、`platform.hpp` |
| `MC_ENABLE_NET` | `mce-net` | `net.hpp` |
| `MC_ENABLE_IMGUI` | `mce-imgui` | `imgui.hpp` |
| `MC_ENABLE_RHI_GL` / `MC_ENABLE_RHI_VK` | `mce-rhi`（**入口，装全部已启用后端**） | `rhi.hpp` |
| `MC_ENABLE_RHI_GL` | `mce-rhi-gl`（公开，可单独链） | —（OpenGL 后端实现） |
| `MC_ENABLE_RHI_VK` | `mce-rhi-vk`（公开，可单独链） | —（Vulkan 后端实现） |
| `MC_ENABLE_IMGUI` + 任一 RHI | `mce-ui` | `imgui_renderer.hpp` |
| 任一 RHI | `mce-asset` | `asset.hpp` |

聚合 target：`mc`（全量）、`mc-headless`（`mce-core` + `mce-data`）。未启用模块的公开头
会 `#error`，不会静默缺符号。

---

## 3. `core.hpp` — 错误、日志、生命周期

```cpp
// ---- 类型别名 ----
using Expected = std::expected<T, Error>;
using Status = Expected<void>;

// ---- 结构体 ----
struct Error {
    std::string message;
    explicit Error(std::string_view text);
};

struct Config {
    std::string app_name;
    std::string org_name;
    std::string version;
    std::string assets_root;
    Feature features;
    LogLevel log_level;
};

// ---- 枚举 ----
enum class LogLevel : std::uint8_t { Debug, Info, Warn, Error, Fatal };
enum class Feature : std::uint8_t { None = 0, Video, Audio, Network };

// ---- 函数 ----
Status ok();
Status fail(std::string_view message);
Expected<T> failAs(std::string_view message);          // 模板
const char* errorText(const Error& error);
const char* logLevelName(LogLevel level);
void addSink(std::shared_ptr<LogSink> sink);
void removeAllSinks();
void flushSinks();
Status init(const Config& config);
void shutdown();
bool initialized();
Feature features();
const Config& config();
bool hasFeature(Feature set, Feature flag);

// ---- 类 ----
class LogSink {
    void write(LogLevel level, std::string_view line);
    void flush();
};

class ConsoleSink : public LogSink {
    explicit ConsoleSink(bool use_color = true);
};

class FileSink : public LogSink {
    explicit FileSink(std::string path);
    bool valid();
};

class Logger {
    explicit Logger(std::string_view module, LogLevel level = LogLevel::Info);
    void setLevel(LogLevel level);
    LogLevel level() const;
    const std::string& module() const;
    bool enabled(LogLevel level) const;
    void debug(std::format_string<Args...> fmt, Args&&... args);   // 模板，同 info/warn/error/fatal
    void flush() const;
};
```

要点：`init()` **不挂任何 sink**（隐式行为一律不做），要日志就自己 `addSink`；
`Feature` 是位掩码；`Logger` 是值语义，放在 TU 或成员里都行。

## 4. `platform.hpp` — 平台、时钟、文件

```cpp
// ---- 函数 ----
bool isMobile();
std::string executableDirectory();
std::string currentWorkingDirectory();
std::string pathJoin(std::string_view base, std::string_view leaf);
void setAssetsRoot(std::string root);
std::string assetPath(std::string_view relative);

Expected<std::string> readFileText(std::string_view path);
Expected<std::vector<std::byte>> readFileBytes(std::string_view path);
Status writeFileText(std::string_view path, std::string_view text);
Status writeFileBytes(std::string_view path, std::span<const std::byte> bytes);
bool fileExists(std::string_view path);
Status ensureDirectory(std::string_view path);
std::vector<std::string> listFiles(std::string_view directory, std::string_view extension);
Status removeFile(std::string_view path);

// ---- 类 ----
class Clock {
    double tick();                 // 秒
    std::uint64_t tickNanoseconds();
    double elapsed() const;
};
```

要点：`listFiles` **不解析相对路径**，返回绝对路径；调用方传 `assetPath(...)`。
文件 IO 底座是 SDL_IOStream，没有 `std::fstream` / `std::filesystem`（Android 上不可靠）。

## 5. `window.hpp` — 窗口与输入

```cpp
// ---- 枚举 ----
enum class Key : std::uint16_t { ... };
enum class MouseButton : std::uint8_t { Left, Right, Middle, X1, X2 };
enum class EventType : std::uint8_t { ... };            // 18 种

// ---- 结构体 ----
struct Event {
    EventType type;
    std::uint32_t window_id;
    // ... 各事件的字段（滚轮、按键、窗口尺寸、文本输入 ...）
};

// ---- 类型别名 ----
using EventHandler = std::function<bool(const Event&)>;  // 返回 true = 已消费

// ---- 函数 ----
const char* keyName(Key key);
void pollEvents();

// ---- 类 ----
class Window {
    Expected<void> create(const WindowDesc& desc);
    void destroy();
    bool valid() const;
    void swapBuffers();                                   // GL 后端用
    void setEventHandler(EventHandler handler);
    std::uint32_t id() const;
    std::uint32_t width() const;                          // 物理像素
    std::uint32_t height() const;
    void* nativeHandle() const;                           // SDL_Window*
};
```

`WindowDesc` 里的 `GraphicsApi`（`Auto` / `Vulkan` / `OpenGL`）决定共享库请求哪套上下文。
所有尺寸都是**物理像素**，DPI 缩放在平台层吸收。

## 6. `rhi.hpp` — 渲染微内核

```cpp
// ---- 枚举 ----
enum class Backend : std::uint8_t { Vulkan, OpenGL };
enum class VertexFormat : std::uint8_t { Float, Vec2, Vec3, Vec4, Mat1x1, Mat2x2, Mat3x3, Mat4x4 };
enum class PrimitiveTopology : std::uint8_t { TriangleList, TriangleStrip, LineList, PointList };
enum class CullMode : std::uint8_t { None, Front, Back };
enum class FrontFace : std::uint8_t { CounterClockwise, Clockwise };
enum class CompareOp : std::uint8_t { Never, Less, Equal, LessOrEqual, Greater, NotEqual, GreaterOrEqual, Always };
enum class BlendFactor : std::uint8_t { Zero, One, SrcColor, OneMinusSrcColor, SrcAlpha, OneMinusSrcAlpha, DstColor, OneMinusDstColor, DstAlpha, OneMinusDstAlpha };
enum class BlendOp : std::uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
enum class BufferUsage : std::uint8_t { None, Vertex, Index, Uniform, Indirect, Readback, Storage };  // 位标志
enum class TextureFormat : std::uint8_t { RGBA8_UNorm, RGBA16_SFloat, R8_UNorm, D32_SFloat };
enum class TextureUsage : std::uint8_t { Sampled, RenderTarget, DepthTarget, TransferDst };           // 位标志
enum class Filter : std::uint8_t { Nearest, Linear };
enum class WrapMode : std::uint8_t { Repeat, ClampToEdge, MirrorRepeat };
enum class ShaderStage : std::uint8_t { Vertex, Fragment, Compute };
enum class ShaderLanguage : std::uint8_t { SpirV, Glsl, Hlsl, Msl };
enum class MemoryBarrierKind : std::uint8_t { ComputeToGraphics, GraphicsToCompute };

// ---- 句柄 ----
template <typename Tag> struct Handle {
    std::uint32_t index;
    std::uint32_t generation;
    bool valid() const;
};
using BufferHandle = Handle<BufferTag>;
using TextureHandle = Handle<TextureTag>;
using ShaderHandle = Handle<ShaderTag>;
using PipelineHandle = Handle<PipelineTag>;
using ComputePipelineHandle = Handle<ComputePipelineTag>;
using CommandBufferHandle = Handle<CommandBufferTag>;

// ---- 结构体 ----
struct VertexAttribute { std::uint32_t location; VertexFormat format; std::uint32_t offset; };
struct VertexLayout    { std::vector<VertexAttribute> attributes; std::uint32_t stride; bool valid() const; };
struct RasterizerState { PrimitiveTopology topology; CullMode cull_mode; FrontFace front_face; bool wireframe; float depth_bias_constant; float depth_bias_slope; float line_width; };
struct DepthStencilState { bool depth_test; bool depth_write; CompareOp depth_compare; bool stencil_test; };
struct BlendState      { bool enabled; BlendFactor src_color; BlendFactor dst_color; BlendOp color_op; BlendFactor src_alpha; BlendFactor dst_alpha; BlendOp alpha_op; std::uint8_t write_mask; };
struct GraphicsPipelineState { RasterizerState rasterizer; DepthStencilState depth_stencil; BlendState blend; };
struct BufferDesc      { std::uint64_t size; BufferUsage usage; bool dynamic; std::string debug_name; };
struct SamplerDesc     { Filter min_filter; Filter mag_filter; Filter mipmap_filter; WrapMode wrap_u; WrapMode wrap_v; float anisotropy; };
struct TextureDesc     { std::uint32_t width; std::uint32_t height; std::uint32_t array_layers; std::uint32_t mip_levels; TextureFormat format; TextureUsage usage; SamplerDesc sampler; std::string debug_name; };
struct ShaderDesc      { ShaderStage stage; ShaderLanguage language; std::string entry_point; std::span<const std::byte> bytecode; std::string debug_name; };
struct PipelineDesc    { ShaderHandle vertex_shader; ShaderHandle fragment_shader; VertexLayout vertex_layout; VertexLayout instance_layout; GraphicsPipelineState state; TextureFormat color_format; TextureFormat depth_format; std::uint32_t push_constant_size; std::string debug_name; };
struct ComputePipelineDesc { ShaderHandle shader; std::uint32_t push_constant_size; std::string debug_name; };
struct DrawIndirectCommand { std::uint32_t index_count; std::uint32_t instance_count; std::uint32_t first_index; std::int32_t vertex_offset; std::uint32_t first_instance; };
struct DeviceInfo      { Backend backend; std::string name; std::string driver; std::uint32_t api_major; std::uint32_t api_minor; std::string shading_language; };
struct DeviceDesc      { Window* window; bool validation; bool vsync; std::uint32_t frames_in_flight; };

// ---- 函数 ----
std::uint32_t componentCount(VertexFormat format);
std::uint32_t locationCount(VertexFormat format);
std::uint32_t formatSizeBytes(VertexFormat format);
bool vertexStreamsConflict(const VertexLayout& vertex, const VertexLayout& instance);
std::uint32_t globalBinding(std::uint32_t set, std::uint32_t binding);   // set*16+binding
Expected<std::shared_ptr<IDevice>> createDevice(Backend backend, const DeviceDesc& desc);
Mat4 makePerspective(float fov_y_radians, float aspect, float near_plane, float far_plane);

// ---- 类 ----
template <typename HandleT> class Ref {          // 独占所有权的 RAII，只能移动
    HandleT handle() const;
    bool valid() const;
    void reset();
};

class ICommandBuffer {
    void begin();
    void end();
    void bindPipeline(PipelineHandle pipeline);
    void bindVertexBuffer(BufferHandle buffer, std::uint64_t offset = 0);
    void bindInstanceBuffer(BufferHandle buffer, std::uint64_t offset = 0);
    void bindIndexBuffer(BufferHandle buffer, bool wide_indices = false, std::uint64_t offset = 0);
    void bindUniformBuffer(BufferHandle buffer, std::uint32_t binding);
    void bindTexture(TextureHandle texture, std::uint32_t binding);
    void bindStorageBuffer(BufferHandle buffer, std::uint32_t binding, std::uint64_t offset = 0);
    void bindComputePipeline(ComputePipelineHandle pipeline);
    void dispatch(std::uint32_t group_count_x, std::uint32_t group_count_y = 1, std::uint32_t group_count_z = 1);
    void memoryBarrier(MemoryBarrierKind kind);
    void pushConstants(std::span<const std::byte> data);
    void clearColorAndDepth(const float color[4], float depth = 1.0f);
    void beginRenderPass(TextureHandle color, TextureHandle depth = {});
    void endRenderPass();
    void setViewport(float x, float y, float width, float height, float min_depth = 0.0f, float max_depth = 1.0f);
    void setScissor(std::int32_t x, std::int32_t y, std::uint32_t width, std::uint32_t height);
    void draw(std::uint32_t vertex_count, std::uint32_t instance_count = 1, std::uint32_t first_vertex = 0, std::uint32_t first_instance = 0);
    void drawIndexed(std::uint32_t index_count, std::uint32_t instance_count = 1, std::uint32_t first_index = 0, std::int32_t vertex_offset = 0, std::uint32_t first_instance = 0);
    void drawIndexedIndirect(BufferHandle buffer, std::uint64_t offset, std::uint32_t draw_count, std::uint32_t stride = sizeof(DrawIndirectCommand));
};

class IDevice {
    Backend backend() const;
    const DeviceInfo& info() const;
    ShaderLanguage preferredShaderLanguage() const;
    bool supports(ShaderLanguage language) const;
    BufferRef createBuffer(const BufferDesc& desc);
    TextureRef createTexture(const TextureDesc& desc);
    ShaderRef createShader(const ShaderDesc& desc);
    PipelineRef createPipeline(const PipelineDesc& desc);
    ComputePipelineRef createComputePipeline(const ComputePipelineDesc& desc);
    CommandBufferRef createCommandBuffer();
    ICommandBuffer& commandBuffer(CommandBufferHandle handle);
    void destroyBuffer(BufferHandle handle);            // 同 texture / shader / pipeline / compute / commandbuffer
    void updateBuffer(BufferHandle handle, std::uint64_t offset, std::span<const std::byte> data);
    void updateTexture(TextureHandle handle, std::uint32_t layer, std::uint32_t mip_level, std::span<const std::byte> data);
    void readBuffer(BufferHandle handle, std::uint64_t offset, std::span<std::byte> out);   // 阻塞
    void generateMipmaps(TextureHandle handle);
    bool beginFrame();
    void endFrame();
    ICommandBuffer& frameCommandBuffer();
    void submit(ICommandBuffer& commands);
    void waitIdle();
    std::uint32_t frameWidth() const;
    std::uint32_t frameHeight() const;
    static bool isAvailable(Backend backend);
};
```

**引擎对作者的承诺**（详见头文件 `# CategoryRHI`）：裁剪空间按 D3D/Vulkan 约定（Y 向下、
深度 [0,1]）、视口与裁剪框的 (x, y) 是矩形左上角、贴图恒为 2D 数组、贴图坐标
(0,0) 是数据首行首列且第 0 行就是画面上边、正面绕序按 NDC 里的顶点顺序判定、
裁剪框不自动复原。

**描述符编号**：set0 = uniform 0..7、set1 = 采样贴图 0..15、set2 = 存储缓冲 0..7；
GL 侧直接用 `set*16+binding` 当 binding 号。

## 7. `scene.hpp` — 场景层

```cpp
// ---- 常量 ----
inline constexpr std::uint32_t kMaxPacketTextures = 4;
inline constexpr std::uint32_t kMaxPushConstantBytes = 128;

// ---- 结构体 ----
struct RenderPacket {
    PipelineHandle pipeline;
    BufferHandle vertex_buffer;
    BufferHandle index_buffer;
    BufferHandle instance_buffer;
    std::uint64_t vertex_offset;
    std::uint64_t index_offset;
    std::uint64_t instance_offset;
    std::uint32_t index_count;
    std::uint32_t first_index;
    std::int32_t base_vertex;
    std::uint32_t instance_count;
    std::uint32_t first_instance;
    bool wide_indices;
    std::uint32_t texture_count;
    TextureHandle textures[kMaxPacketTextures];
    std::uint32_t push_size;
    std::byte push_constants[kMaxPushConstantBytes];
    BufferHandle indirect_buffer;
    std::uint32_t indirect_count;
    std::uint32_t indirect_stride;
    float depth;
    bool has_bounds;
    float bounds_min[3];
    float bounds_max[3];
    std::int32_t scissor_x;
    std::int32_t scissor_y;
    std::uint32_t scissor_width;
    std::uint32_t scissor_height;
};

struct Frustum {
    float planes[6][4];
    static Frustum fromViewProjection(const float* m);
    bool testAabb(const float* minimum, const float* maximum) const;
};

// ---- 函数 ----
bool opaqueLess(const RenderPacket& left, const RenderPacket& right);
bool transparentLess(const RenderPacket& left, const RenderPacket& right);
bool canMergePackets(const RenderPacket& head, const RenderPacket& next, std::uint32_t merged_index_count);

// ---- 类 ----
class RenderPass {
    void clear();
    void setTarget(TextureHandle color, TextureHandle depth = {});
    void setClearColor(float red, float green, float blue, float alpha);
    void setClearDepth(float depth);
    void setDepthDistanceSort(bool enabled);
    RenderPacket& append();
    void sortPackets();
    const std::string& name() const;
    TextureHandle color() const;
    TextureHandle depth() const;
    bool clearsColor() const;
    bool clearsDepth() const;
    const float* clearColor() const;
    float clearDepth() const;
    const std::vector<RenderPacket>& packets() const;
};

class SceneFrame {
    void begin();
    void setRenderTarget(TextureHandle color, TextureHandle depth = {});
    RenderPass& addPass(std::string name, TextureHandle color = {}, TextureHandle depth = {});
    void setTargetExtent(std::uint32_t width, std::uint32_t height);
    void record(ICommandBuffer& commands, const Frustum* frustum = nullptr);
    std::size_t lastDrawCount() const;
    std::size_t passCount() const;
    const std::vector<RenderPass>& passes() const;
    RenderPass& passAt(std::size_t index);
};
```

边界：packet 帧内有效、不持资源所有权；本层不加载资源、不建材质变体、不做 RenderGraph。

## 8. `asset.hpp` — 资产

```cpp
// ---- 结构体 ----
struct Image {
    std::uint32_t width;
    std::uint32_t height;
    std::vector<std::byte> rgba;
};

// ---- 函数 ----
Expected<Image> loadImage(std::string_view path);
Expected<TextureRef> createTextureArray(IDevice& device, const std::vector<Image>& images, std::uint32_t mip_levels, const SamplerDesc& sampler);
Expected<ShaderRef> loadShader(IDevice& device, Backend backend, std::string_view name, ShaderStage stage);
```

`loadShader` 按后端拼 `.vk.spv` / `.gl.spv` 后缀，路径统一走 `assetPath("shaders/...")`。

## 9. `imgui.hpp` / `imgui_renderer.hpp`

```cpp
// imgui.hpp
Status initImGui(Window& window, IDevice& device);
void shutdownImGui();
void beginImGuiFrame();
void rebuildFonts(float dpi_scale);

// imgui_renderer.hpp
class ImGuiRenderer {
    void initialize(IDevice& device, Backend backend);
    void addPass(SceneFrame& frame, std::uint32_t width, std::uint32_t height);
    void shutdown();
    bool ready() const;
};
```

`mce-imgui` **不依赖** RHI；把 UI 画进场景是 `mce-ui` 的事，模块边界据此成立。

## 10. `ecs.hpp` — 实体系统

```cpp
// ---- 类型别名 ----
using ECSEntityId = std::uint64_t;
using ECSEntityIndex = std::uint32_t;         // 函数，见下

// ---- 常量 ----
inline constexpr ECSEntityId ECS_INVALID_ENTITY = 0;

// ---- 函数 ----
ECSEntityIndex ECSEntityIndex(ECSEntityId id);
std::uint32_t ECSEntityGeneration(ECSEntityId id);
ECSEntityId ECSMakeEntityId(ECSEntityIndex index, std::uint32_t generation);

// ---- 模板类 ----
template <typename ECSEntityT> class ECSEntityStore {
    ECSEntityId create();
    void destroy(ECSEntityId id);
    bool alive(ECSEntityId id) const;
    ECSEntityT* get(ECSEntityId id);
    const ECSEntityT* get(ECSEntityId id) const;
    std::size_t size() const;
    template <typename Fn> void forEach(Fn&& fn);
};

template <typename WorldT, typename ContextT> class ECSISystemT {
    virtual void update(WorldT& world, ContextT& context, float delta_seconds) = 0;
};

template <typename WorldT, typename ContextT> class ECSSystemScheduler {
    void add(std::unique_ptr<ECSISystemT<WorldT, ContextT>> system);
    void update(WorldT& world, ContextT& context, float delta_seconds);
};
```

非线程安全（1A 决策）；实体 id 带 generation，句柄复用不会串数据；槽位复用时业务侧
必须 `ResetComponents()`。

## 11. `data.hpp` — 数据层

```cpp
// ---- 类型别名 ----
using BlockId = uint16_t;
using ItemId = uint16_t;

// ---- 常量 ----
constexpr BlockId AIR_ID = 0;
constexpr BlockId UNKNOWN_ID = 0xFFFF;
constexpr ItemId NO_ITEM = 0;

// ---- 枚举 ----
enum class ToolType : uint8_t { None, Pickaxe, Axe, Shovel, Hoe, Sword };
enum class TintMode : uint8_t { None = 0, Grass, Foliage, Water };
enum class Severity : std::uint8_t { Info, Warning, Error };
enum class DataComponentType : std::uint8_t { MaxStackSize };

// ---- 结构体 ----
struct ResourceLocation {
    std::string ns;
    std::string path;
    explicit ResourceLocation(const std::string& full);
    ResourceLocation(std::string n, std::string p);
    std::string toString() const;
    bool isGlobal() const;
    bool isMycraft() const;
};

struct BlockFaceTex { std::string tile; TintMode tint; };
struct BlockRender  { BlockFaceTex all; BlockFaceTex top; BlockFaceTex bottom; BlockFaceTex side; bool isOpaque; bool isCross; bool isLiquid; bool isLeaves; int luminance;
                      const BlockFaceTex& ForTop() const; const BlockFaceTex& ForBottom() const; const BlockFaceTex& ForSide() const; };
struct BlockProperties { bool isSolid; float hardness; ToolType bestTool; int harvestTier; };
struct BlockDefinition { BlockId id; ResourceLocation location; std::string displayName; BlockRender render; BlockProperties props; bool providesItem; };
struct ItemDefinition  { ItemId id; ResourceLocation location; std::string displayName; BlockId placeBlock; int maxStackSize; bool IsBlockItem() const; };
struct Diagnostic      { Severity severity; std::string source; std::string message; };
struct ItemStack       { ItemId type; int count; DataComponentMap components; int getMaxStackSize() const; bool isEmpty() const; };
struct ClickContainerPacket { int32_t stateId; int16_t slot; uint8_t button; uint8_t mode; };

// ---- 函数 ----
const char* ToString(Severity s);
ItemStack MakeItemStack(const GameData& gameData, ItemId type, int count = 1);
void RefreshItemStackComponents(const GameData& gameData, ItemStack& stack);
void LogDiagnostics(const std::vector<Diagnostic>& diagnostics);

// ---- 类 ----
class GameData {                                   // 只读快照，可多线程读
    const BlockDefinition& Get(BlockId id) const;
    const BlockDefinition& Get(const ResourceLocation& loc) const;
    const BlockDefinition& Get(const std::string& idStr) const;
    bool IsSolid(BlockId id) const;
    bool IsPhysicsSolid(BlockId id) const;
    bool IsOpaque(BlockId id) const;
    std::unordered_map<std::string, std::string> CollectTileTints() const;
    std::size_t Count() const;
    const std::vector<BlockId>& AllIds() const;
    const ItemDefinition& GetItem(ItemId id) const;
    const ItemDefinition* FindItem(const ResourceLocation& loc) const;
    const ItemDefinition* FindItem(const std::string& idStr) const;
    ItemId GetItemForBlock(BlockId block) const;
    std::size_t ItemCount() const;
    const std::vector<ItemId>& AllItemIds() const;
    std::string DisplayNameForBlock(BlockId id) const;
    std::string DisplayNameForItem(ItemId id) const;
    const std::string* FindLang(const std::string& key) const;
    const std::vector<std::string>& AvailableLanguages() const;
    const std::string& Language() const;
    bool SetLanguage(std::string_view code);
    std::string_view Lang(std::string_view key) const;
    const char* LangCStr(std::string_view key) const;
    std::string LangF(std::string_view key, Args&&... args) const;   // 模板
    std::uint64_t Hash() const;
    bool IsLoaded() const;
};

class DataLoader {
    static std::vector<Diagnostic> Load(const std::string& assetsRoot, GameData& out);
};

template <> struct std::hash<mc::ResourceLocation> {
    size_t operator()(const mc::ResourceLocation& rl) const;
};
```

三条硬约定：数字 id 由加载顺序决定、**绝不进存档**；方块与物品是两套 id 空间；
`mycraft:air` 恒 0、物品 0 恒为 `NO_ITEM`。

## 12. `math.hpp` — 向量与矩阵

公开头零第三方依赖（**不引 glm**）。矩阵是列主序、64 字节，可以直接当 push constant 或 uniform 上传，不需要任何转换。

```cpp
inline constexpr float kPi = 3.14159265358979323846f;  // 圆周率
float radians(float degrees) noexcept;                  // 角度 → 弧度
float degrees(float radians) noexcept;                  // 弧度 → 角度

struct Vec2 { float x, y; };
struct Vec3 { float x, y, z; };                         // 12 字节，可直接进顶点布局
struct Vec4 { float x, y, z, w; };                      // 16 字节，std140 友好
Vec3 operator+(Vec3 a, Vec3 b) noexcept;                // 逐分量运算，另有 - * / 与 Vec2/Vec4 同形版本
float dot(Vec3 a, Vec3 b) noexcept;                     // 点积
Vec3 cross(Vec3 a, Vec3 b) noexcept;                    // 叉积
float length(Vec3 v) noexcept;                          // 长度
Vec3 normalize(Vec3 v) noexcept;                        // 归一化；零向量返回零（不是 NaN）
Vec3 lerp(Vec3 a, Vec3 b, float t) noexcept;            // 线性插值

struct Mat4 {
    std::array<float, 16> v{};                          // 列主序：v[column * 4 + row]
    float* data() noexcept;                             // 给 push constant / uniform 直接读
    const float* data() const noexcept;                 // 同上，只读
    static Mat4 identity() noexcept;                    // 单位矩阵
};
Mat4 operator*(const Mat4& a, const Mat4& b) noexcept;  // 与 GLSL 的 mat4 乘法同序
Mat4 translation(Vec3 offset) noexcept;                 // 平移
Mat4 scaling(Vec3 factor) noexcept;                     // 缩放
Mat4 rotationX(float radians) noexcept;                 // 绕 X 轴
Mat4 rotationY(float radians) noexcept;                 // 绕 Y 轴
Mat4 rotationZ(float radians) noexcept;                 // 绕 Z 轴
Vec3 transformPoint(const Mat4& m, Vec3 point) noexcept;      // 作用在点上：带上平移，最后除 w
Vec3 transformDirection(const Mat4& m, Vec3 dir) noexcept;    // 作用在方向上：w = 0，忽略平移
Mat4 inverse(const Mat4& m) noexcept;                         // 逆矩阵；奇异时返回单位阵
Mat4 lookAt(Vec3 eye, Vec3 center, Vec3 up) noexcept;         // 视图矩阵（右手系）

enum class ClipDepth : std::uint8_t {
    NegativeOneToOne,  // OpenGL：深度 [-1, 1]
    ZeroToOne,         // Vulkan / D3D：深度 [0, 1]
};
Mat4 perspective(float fov_y_radians, float aspect, float near_plane, float far_plane,
                 ClipDepth clip) noexcept;              // 透视投影
```

`rhi.hpp` 的 `makePerspective(...)` 固定用 `ClipDepth::ZeroToOne`：三个后端统一，业务只写一份投影矩阵，不需要知道跑在哪。

裁剪空间一律按 D3D/Vulkan 约定（Y 向下、深度 [0,1]、正面按 NDC 逆时针）。GL 后端用
`glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE)` 把自己摆成同样的形态，所以投影矩阵只有一份，
矩阵里也不做任何 Y 翻转。
## 13. `net.hpp` — 传输层

只搬传输，不含协议。线上格式固定为 `| length(4 字节, 大端) | payload |`，
单条上限 `kNetMaxMessageBytes`（8 MiB）。半帧由接收侧内部缓冲吸收，调用方
拿到的永远是整条消息。

```cpp
inline constexpr std::uint32_t kNetMaxMessageBytes = 8U * 1024U * 1024U;  // 单条载荷上限
inline constexpr std::uint32_t kNetFrameHeaderBytes = 4U;                 // 分帧头字节数

enum class NetPoll : std::uint8_t { Empty, Message, Closed };             // 轮询结果

class NetChannel {
    NetChannel() noexcept;                                   ~NetChannel();
    NetChannel(NetChannel&&) noexcept;                       NetChannel& operator=(NetChannel&&) noexcept;
    [[nodiscard]] bool valid() const noexcept;               void close() noexcept;
    Status send(std::span<const std::byte> payload);         // 自动加分帧头；超限直接失败
    NetPoll receive(std::vector<std::byte>& payload,        // 非阻塞或限时取一条完整消息
                    std::chrono::milliseconds timeout = std::chrono::milliseconds{0});
    static Expected<NetChannel> connect(std::string_view host, std::uint16_t port,
                                        std::chrono::milliseconds timeout = std::chrono::milliseconds{5000});
};

class NetListener {
    NetListener() noexcept;                                  ~NetListener();
    NetListener(NetListener&&) noexcept;                     NetListener& operator=(NetListener&&) noexcept;
    [[nodiscard]] bool valid() const noexcept;               void close() noexcept;
    static Expected<NetListener> open(std::string_view host, std::uint16_t port,
                                      std::chrono::milliseconds timeout = std::chrono::milliseconds{5000});
    NetPoll accept(NetChannel& out,                          // Message = 接到了；Empty = 还没人
                   std::chrono::milliseconds timeout = std::chrono::milliseconds{0});
};
```

`SDL3_net` 的初始化是引用计数的：第一个 `NetListener::open` / `NetChannel::connect`
时 `NET_Init`，最后一个销毁时 `NET_Quit`。调用方不需要（也不应该）自己初始化网络。

冒烟用例 ⑪ 用回环验证：`mc-smoke --net`（默认不跑，避免开发时弹防火墙）。

## 14. 旧引擎（待拆，R7）

| 文件 | 内容 | 去向 |
|---|---|---|
| `Engine.hpp` | `Eng::Engine` 单例、`Eng::IGame`、`Eng::service::{IRenderService, AssetService, InputService}` | 删，功能已由 `mc::init` + 各模块取代 |
| `tool/*.h` | `Eng::tool::{Log, FileTool, Platform, ...}` | 删，对应 `core.hpp` / `platform.hpp` |

## 15. 已知空白

- `rhi.hpp` 没有 storage image（只支持 SSBO 读写）；没有多颜色附件、没有 MSAA。
- `scene.hpp` 不建材质、不做 RenderGraph、透明 pass 的 `transparentLess` 尚未被真实使用。
- `data.hpp` 没有公开的校验入口（`--validate-data` 的 `DataValidation` 仍在游戏侧）。
- `math.hpp` 只有 2D/3D 刚体需要的部分：没有四元数、没有欧拉角互转、没有几何相交测试（视锥剔除的 `Frustum` 在 `scene.hpp` 里自己算）。
- 没有任何 `install()` / `export()` 目标，外部工程无法 `find_package`；也没有着色器构建的公开入口（`glslc` 规则现在写在 `mycraft/CMakeLists.txt` 里）。
