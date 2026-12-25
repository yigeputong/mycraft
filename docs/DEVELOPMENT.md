# MyCraft 开发文档

面向"要在 MyCraft 上写游戏"或"要改引擎"的人。API 逐条声明见 [`ENGINE_API.md`](ENGINE_API.md)，
这里讲的是**怎么把它们按正确顺序用起来**，以及那些踩过才知道的坑。

## 0. 项目约定与验收基线

项目状态与协作约定统一看这里和根目录 [`AGENTS.md`](../AGENTS.md)，不再维护单独的 AI 上下文快照。

- **仓库与分支**：主仓在 Windows；日常开发在 `dev` 上提交，`main` 只在发版时接收 `dev` 合并并打 tag。
  HEAD 以 `git rev-parse --short HEAD` 为准，不在文档里写死；`git status` 和磁盘上的实际文件才是真相，写完立刻核对。
- **版本与发布**：版本号在根 `CMakeLists.txt` 的 `project(mycraft VERSION ...)`；用户可见的改动记在 `CHANGELOG.md`。
- **平台**：Windows 是本机实际验证与验收平台。Linux/macOS 是可选平台，由使用者本机验证，不依赖 WSL 或特定发行版，
  也不作为 Windows 验收门槛。
- **配置口径**：开发与验收统一用 `RelWithDebInfo`；`Release` 是打包配置（`scripts/package.ps1` / `.sh` 默认 Release）。

验收基线（以共享默认预设 `windows` 的 `build\windows` 为例；本机 `CMakeUserPresets.json` 里的显式工具链预设走旧目录，
只要配置和结果口径一致即可）：

```powershell
cmake --preset windows
cmake --build build\windows --config RelWithDebInfo --parallel 1
ctest --test-dir build\windows -C RelWithDebInfo --output-on-failure
.\build\windows\RelWithDebInfo\mc-smoke.exe --headless
.\build\windows\RelWithDebInfo\mc-smoke.exe --vulkan --headless
.\build\windows\RelWithDebInfo\MyCraftGame.exe --play --headless --frames 8 --vulkan --screenshot shot.png
```

基线要求：构建 0 warning；`ctest` 全过（用例以 CTest 当前列表为准）；GL/VK smoke 都要 `ui : ok` 与 `pixels : ok`；
截图正常并符合 1280×720，涉及画面的改动还要人眼复核。`--parallel 1` 对 clang-cl 是必须的（并发会 OOM）。
本地显式工具链、ASan、headless 等变体见 9.1。

联机的最小入口（target 名仍是 `mycraft` / `mycraft-server`，产物是 `MyCraftGame.exe` / `MyCraftGameServer.exe`）：

```powershell
.\build\windows\RelWithDebInfo\MyCraftGameServer.exe --world world_test --port 47811 --name Host
.\build\windows\RelWithDebInfo\MyCraftGame.exe --play --connect 127.0.0.1
```

全部调试开关以 `MyCraftGame.exe --help` 为准，摘要见下节。

---

## 1. 快速开始

```powershell
# Windows 共享默认（CMake 探测默认编译器；通常 MSVC/cl，普通 PowerShell 可能需先进入 Visual Studio 开发环境）
# 完整构建（引擎 + 新客户端 + 两个后端）；Linux/macOS 分别用 --preset linux / macos
cmake --preset windows
cmake --build build\windows --config RelWithDebInfo --target mycraft

# 本机保留的显式工具链与变体在 CMakeUserPresets.json（忽略、不入库），旧名与原目录照常可用
cmake --preset windows-clang
cmake --build build\clang --config RelWithDebInfo --target mycraft

# 只构建引擎内核（不需要 Vulkan SDK / GPU）；headless 属于本地显式变体
cmake --preset windows-clang-headless
cmake --build build\clang-headless --config RelWithDebInfo --target mc-data
```


冒烟测试是"新引擎长什么样"的可运行样本，**改引擎之后先跑它**：

```powershell
cd build\windows\RelWithDebInfo
.\mc-smoke.exe                       # OpenGL，跑 120 帧后自动退出
.\mc-smoke.exe --headless            # 跑 6 帧、窗口隐藏，CI 用
.\mc-smoke.exe --vulkan --headless   # 同一份业务代码，换后端
.\mc-smoke.exe --screenshot shot.png  # 抓一帧写 PNG 后自动退出
.\mc-smoke.exe --frames 0            # 一直跑，Esc/关窗退出（手动看画面用）
.\mc-smoke.exe --net                 # 传输层回环（默认不跑，避免防火墙弹窗）
```

十一个用例（`math` / `ui` / `atlas` / `water` / `quad` / `inst` / `indirect` / `rtt` / `cube` / `cull` / `compute`）
必须全 `ok`；GL/VK 的 `--headless` 与裸跑还会在第 2 帧回读帧缓冲，打印
`pixels : ok (绘制 N / 底色 M)`（清屏色与间接绘制的几何各需占 5% 以上可视面积）。
**注意：用例全绿只证明"没崩、管线建成了"，不能证明画面是对的**——
方向反了、纹理采到黑，用例照样 ok。涉及坐标系的改动必须人眼确认。

### `mycraft` 的调试开关

`MyCraftGame.exe --help`（target 名仍是 `mycraft`）会打印完整清单（以它为准）。按用途分：

| 用途 | 开关 |
|---|---|
| 启动方式 | `--play`（跳过菜单）、`--headless`（隐藏窗口）、`--vulkan`、`--world <id>`（读 `saves/<id>` 存档与玩家） |
| 截图/日志 | `--screenshot <path>`、`--screenshot-frame N`、`--log-frames` |
| 定位 | `--tp x y z`、`--look yaw pitch`、`--find-water`、`--seed N`、`--assets <dir>` |
| 世界改动 | `--dig`、`--place`、`--shaft`、`--pool`、`--drop-test`（模拟按 Q 丢出快捷栏整组）、`--hit-pig N`（对第一只猪连打 N 下，验证受击闪红/击退/掉落） |
| 半径/光照 | `--radius N`（旧语义：可见=流式）、`--view N`（只覆盖可见）、`--verify-light`、`--light-stress N` |
| 画面/UI | `--spin DEG`、`--time S`（水面相位）、`--anim S`（模型动画相位）、`--tod H`（天空时刻，0-24，默认 8）、`--fly`（不落重力，俯瞰/看远景 LOD 用）、`--no-depth`、`--paused`、`--inventory` |
| RHI 调试 | `--rhi-debug`（默认关；Vulkan 启用 `VK_LAYER_KHRONOS_validation` + debug messenger，日志以 `[validation]` 前缀输出；OpenGL 在每个 RHI 入口/出口调 `glCheckErr`，带错误码名/数值/位置，前 3 条逐条报、之后限流并在设备销毁时汇总） |
| 联机 | `--host [PORT]`（本机开服并作为房主，默认端口 47811）、`--connect HOST[:PORT]`（连到房主，客户端先握手拿种子再建世界，掉落物同样 host 权威广播；猪的位置/朝向/生死也由 host 广播，10Hz）、`--name NAME`（玩家名）、`--port N`、`--frames N`（headless 跑 N 帧再退出，联调时让进程多活一会儿）、`--player-list`（进世界即打开在线玩家列表，截图核对用）、`--spawn-item NAME`（开局在身侧 3 格生成一件掉落物，联机拾取验证用） |

`--paused`/`--inventory` 存在的原因：headless 下按不了键，而游戏内设置菜单与背包只能靠按键打开——
没有它们就无法在 CI 或截图流程里验证这两个面板。`--drop-test` 同理：`Q` 丢物品只能靠按键触发，
这个开关在 headless 里走一遍"扣背包 → 生成掉落物 → 飞行/落地 → 捡回"的完整链路。

未知参数现在会打 `WARN 未知参数：...`（以前静默忽略，拼错参数很难发现）。

`--rhi-debug` 也可传给 `mc-smoke`（如 `mc-smoke.exe --vulkan --rhi-debug --headless`）。Vulkan 校验层要求
loader 能找到 `VK_LAYER_KHRONOS_validation`：若装了 Vulkan SDK 但层没有注册，把 `VK_LAYER_PATH` 指到 SDK
的 `Bin` 目录（其中要有 `VkLayer_khronos_validation.json` 与同名 DLL）；找不到层或创建 messenger 失败时
日志会打 `error` 并继续用普通实例，不会让设备创建失败。这个开关只用于定位问题，默认关闭时行为不变。


## 单元测试（CTest）

纯 CPU 的模块测试按模块拆成独立可执行文件，用 CTest 统一跑：

```powershell
cmake --build build\windows --config RelWithDebInfo --target mc-test-core  # 或全部构建
ctest --test-dir build\windows -C RelWithDebInfo --output-on-failure
ctest --test-dir build\windows -C RelWithDebInfo -R ecs                    # 只跑一个模块
```

| 可执行文件 | 覆盖 |
|---|---|
| `mc-test-core` | Error / Expected / Logger 级别与 FileSink / init-shutdown |
| `mc-test-ecs` | 实体生命周期、槽位复用与 generation、调度器顺序 |
| `mc-test-platform` | 路径函数、Clock 单调、文件读写与目录操作 |
| `mc-test-data` | 方块表解析：缺字段拒绝、最小合法表 |
| `mc-test-asset` | PNG 解码字节序、损坏文件错误路径（需图形后端） |
| `mc-test-scene` | 场景层合并/剔除/scissor/排序（mock 命令缓冲，无需 GPU） |

新增模块：在 `mycraft/tests/` 放 `<module>_tests.cpp`，在 `mycraft/tests/CMakeLists.txt`
里 `mc_add_unit_test(<module> <依赖>)`；测试资产放 `mycraft/tests/assets/`，通过
`MC_TEST_ASSETS_DIR` 宏访问。

要在一台新机器上从零开始，先看 [9.1 从零装环境](#91-从零装环境)。

---

## 2. 模块与 target

| CMake 选项 | target | 公开头 | PCH |
|---|---|---|---|
| 总是 | `mc-core` | `core.hpp`（错误/日志/生命周期） | ✓ |
| 总是 | `mc-data` | `data.hpp`（方块/物品/语言） | — |
| `MC_ENABLE_NET` | `mc-net` | `net.hpp`（传输层） | — |
| `MC_ENABLE_WINDOW` | `mc-window` | `window.hpp`、`platform.hpp` | — |
| `MC_ENABLE_IMGUI` | `mc-imgui` | `imgui.hpp` | ✓ |
| `MC_ENABLE_RHI_GL` / `_VK` | `mc-rhi`（入口，装全部已启用后端） | `rhi.hpp` | — |
| `MC_ENABLE_RHI_GL` | `mc-rhi-gl`（公开，可单独链） | —（OpenGL 后端实现） | — |
| `MC_ENABLE_RHI_VK` | `mc-rhi-vk`（公开，可单独链） | —（Vulkan 后端实现） | — |
| `MC_ENABLE_IMGUI` + 任一 RHI | `mc-ui` | `imgui_renderer.hpp` | — |
| 任一 RHI | `mc-asset` | `asset.hpp` | ✓ |
| `MYCRAFT_BUILD_GAME`（默认开） | `mycraft`（游戏客户端） | —（入口在 `mycraft-game/src/clientMain.cpp`） | ✓ |
| `MYCRAFT_BUILD_GAME`（默认开） | `mycraft-server`（专用服务端） | —（入口在 `mycraft-game/src/serverMain.cpp`） | ✓ |
| `MYCRAFT_BUILD_TESTS` | `mc-test-world` | —（游戏侧单测） | ✓ |
| `MYCRAFT_BUILD_TESTS` | `mc-test-entity` | —（游戏侧单测） | ✓ |
| `MYCRAFT_BUILD_TESTS` | `mc-test-pig` | —（游戏侧单测） | ✓ |

`PCH` 列 ✓ = 调过 `mc_enable_pch`；只有一个 `.cpp` 的 target 一律 —，理由见下面 9.3「预编译头」。

聚合 target：`mc`（全量）、`mc-headless`（core + data）。

RHI 有三层，名字别记混了：

- `mc-rhi-impl` —— `rhi.cpp` 的实现（句柄池、设备分发），**不是给用户链的**；
- `mc-rhi-gl` / `mc-rhi-vk` —— 两个后端，各自独立成库，公开可见；
- `mc-rhi` —— **用户入口**，把实现和"当前构建里所有已启用的后端"装在一起。

所以只链 `mc-rhi` 就够了。

后端不是靠 `#ifdef` 分发的，而是**静态注册表**：每个后端在自己的 TU 里于静态
初始化期登记一条记录（可用性探测 + 创建函数），`createDevice` 只查表。链接行上
有哪个后端，表里就有哪一条；没有的查表得到 nullptr，返回一条能看懂的错误：

```
createDevice failed: this graphics backend was not linked into the engine
(link mc, or mc-rhi which brings every enabled backend)
```

这也是 `mc-rhi` 用 `WHOLE_ARCHIVE` 链接后端的唯一原因：后端 TU 里没有被别处
引用的符号，普通链接会把整个 `.obj` 丢掉，登记就不会发生。加后端时记得这条。

未启用模块的公开头会 `#error`，所以"我忘了开开关"会在编译期暴露，不会在运行期变成空指针。

---

## 3. 程序骨架

### 3.1 完整顺序

```cpp
#include <MyCraft/main.hpp>     // 必须在唯一一个含 main 的 TU 里包含
#include <MyCraft/core.hpp>
#include <MyCraft/platform.hpp>
#include <MyCraft/window.hpp>
#include <MyCraft/rhi.hpp>
#include <MyCraft/scene.hpp>

int main(int argc, char* argv[]) {
    mc::addSink(std::make_shared<mc::ConsoleSink>(true));   // init 不挂 sink，自己挂

    mc::Config config;
    config.app_name = "demo";
    config.features = mc::Feature::Video;
    if (mc::Status status = mc::init(config); !status) {
        return 1;
    }

    {   // ← 这个作用域就是生命周期：资源和设备必须在窗口之前消失
        mc::Window window{{ .title = "demo", .width = 1280, .height = 720 }};
        if (!window.valid()) {
            mc::shutdown();
            return 1;
        }

        auto device_result = mc::createDevice(mc::Backend::Vulkan, mc::DeviceDesc{.window = &window});
        if (!device_result) {
            mc::shutdown();
            return 1;
        }
        const std::shared_ptr<mc::IDevice> device = std::move(*device_result);

        // 资源（纹理/管线/缓冲）写在这里：它们必须比 device 活得短
        bool running = true;
        window.setEventHandler([&running](const mc::Event& event) {
            if (event.type == mc::Event::Type::Quit ||
                event.type == mc::Event::Type::WindowClosed) {
                running = false;
            }
            return true;                    // true = 已消费
        });

        while (running) {
            mc::pollEvents();               // 事件在回调里处理，无返回值
            if (!device->beginFrame()) {
                continue;                   // swapchain 正在重建，本帧跳过
            }
            mc::ICommandBuffer& commands = device->frameCommandBuffer();

            mc::SceneFrame scene;
            scene.setTargetExtent(device->frameWidth(), device->frameHeight());
            // … 往 scene 里 addPass / 塞 packet …

            scene.record(commands);
            commands.end();
            device->endFrame();
        }

        device->waitIdle();                 // 资源在 device 析构前必须先释放
    }                                       // device → window 依次析构

    mc::shutdown();
    return 0;
}
```

### 3.2 析构顺序（最容易写错的地方）

```
资源（纹理/缓冲/管线/Ref）   ← 最先销毁
  ↓
IDevice                      ← 它持有 GL 上下文 / VkDevice
  ↓
Window                       ← 它持有原生窗口，上下文挂在它上面
  ↓
mc::shutdown()               ← 最后
```

三条推论：

1. **任何 `TextureRef` / `BufferRef` / `PipelineRef` 都必须比 `device` 先销毁**。
   `Ref` 内部持 `weak_ptr<IDevice>`，设备已经没了就析构不了，句柄泄漏（Vulkan 上还会报校验层错误）。
2. **不要在 `Window` 之后还碰 `device`**。GL 的 `glDelete*` 需要上下文，上下文挂在窗口上。
3. **类成员按声明逆序析构**：如果 `struct Game { Window window; Ref<Device> device; }`，
   实际顺序是 `device` 先、`window` 后——**顺序正好反了会崩**。写类的时候让
   "资源 → 设备 → 窗口" 按声明顺序排列，析构时自然逆序正确。

### 3.3 SDL 的归属

`mc::init()` 内部调用 `SDL_Init`，`mc::shutdown()` 调用 `SDL_Quit`。**全进程只允许一套**。
旧引擎已在 0.5.0 删除，仓库里只有这一套；外部接入时不要自己再初始化 SDL。

---

## 4. 帧循环的约定

| 约定 | 原因 |
|---|---|
| `beginFrame()` 返回 `false` 就 `continue` | swapchain/`OUT_OF_DATE` 重建中，此时没有可用的帧命令缓冲 |
| 每帧一个 `frameCommandBuffer()` | 它是持久对象，不要缓存引用到下一帧 |
| 命令必须 `end()` | 漏掉会有未结束的渲染过程，Vulkan 校验层直接报错 |
| **`scene.record()` 之后不要再录命令** | 场景层已经把 pass 收尾、恢复满目标裁剪框；再录就是在"pass 之外"画 |
| 视口/裁剪框要在 pass 内设置，并成对恢复 | 它们是命令流状态，不继承、不自动复原 |

最后一条是踩过的坑：曾经把"离屏预览"直接录在 `record()` 之后，OpenGL 上表现为
"画在 UI 上层"，Vulkan 上直接导致后续 pass 失效（动态渲染要求 draw 必须在 render pass 内）。
现在 `RenderPass` 自带 `setViewport()`，预览框变成了一个普通 pass。

---

## 5. 场景层怎么用

```
SceneFrame            一帧
 ├─ RenderPass("rtt")  一个渲染目标 + 有序 packet
 ├─ RenderPass("world")
 └─ RenderPass("ui")
```

- **packet 是一次 draw 的全部输入**（管线、三条缓冲、贴图、push constant、包围盒、裁剪框）。
  它是纯值类型，帧内有效，不持资源所有权。
- **相邻并且状态完全相同的 packet 会被自动合并**，所以顺序有语义：同材质的连在一起能少 draw。
- **`has_bounds` 不填就不参与剔除**。填了之后 `record(commands, &frustum)` 会剔除视锥外的包。
- 合并与剔除是联动的：合并候选也必须可见，否则会出现"状态相同就把视锥外的包顺手并进来"的 bug。

---

## 6. 着色器

### 6.1 源语言是 HLSL，产物是两套

```
xxx.vert.hlsl ──dxc──→ xxx.vert.vk.spv     (Vulkan)
             └─dxc─→ (中间 .gl.spv) ──spirv-cross──→ xxx.vert.gl.glsl  (OpenGL)
```

为什么 OpenGL 不直接用 SPIR-V：DXC 把 `Texture2DArray` 和 `SamplerState` 编成**两个独立资源**，
而 GL 的 `ARB_gl_spirv` 对"同一 binding 上两个变量"处理不了，实测采样恒为黑。
spirv-cross 生成的 GLSL 会把它们合并成 `sampler2DArray`，这条路才通。

### 6.2 命名即契约

`quad.vert.hlsl` → `quad.vert.vk.spv` / `quad.vert.gl.glsl`，
运行时用 `loadShader(device, backend, "quad", ShaderStage::Vertex)` 找它——**名字不带扩展名**。

### 6.3 绑定契约

| set | 内容 | GL 侧落点 |
|---|---|---|
| 0 | uniform / push constant | `binding 2`（push constant 用 UBO 顶替） |
| 1 | 采样贴图 0..15 | `binding 0..15` |
| 2 | 存储缓冲（SSBO） | `binding 32..39` |

即 `globalBinding(set, binding) = set * 16 + binding`。

写 push constant 的模板：

```hlsl
struct PushConstantsData { float4 tint; };
#ifdef USE_OPENGL
ConstantBuffer<PushConstantsData> pushConstants : register(b2, space0);
#else
[[vk::push_constant]] ConstantBuffer<PushConstantsData> pushConstants;
#endif
```

`[[vk::push_constant]]` **不能直接修饰 cbuffer**，必须先有 struct（DXC 报
`'push_constant' attribute only applies to global variables of struct type`）。

### 6.4 改了着色器要重新链接 exe

`mc_add_shaders` 的产物挂在 `LINK_DEPENDS` 上。没有这条时，只改 `.hlsl` 不会触发重链接，
`POST_BUILD` 的拷贝也就不会跑——你改了半小时，跑的一直是第一版（这个坑踩过两次）。

---

## 7. 日志与错误

```cpp
constexpr mc::Logger log{"renderer"};     // 值对象：模块名 + 级别，零分配
log.info("pipeline '{}' created", name);
```

- **日志对象按模块持有**，不要做全局单例；全局的只有 sink 列表。
- `debug()` 只在 `MC_DETAIL_LOGS` 打开的构建里存在（Debug / RelWithDebInfo），
  Release 下整段被丢掉，**参数也不会被求值**——可以放心写昂贵的表达式。
- 失败不要抛异常，用 `Status` / `Expected<T>`：

```cpp
mc::Expected<mc::TextureRef> load(const std::string& path) {
    auto image = mc::loadImage(mc::assetPath(path));
    if (!image) {
        return mc::failAs<mc::TextureRef>(image.error().message);
    }
    // …
}
```

---

## 8. 代码约定

| 项 | 约定 |
|---|---|
| 命名空间 | 引擎在 `mc`，游戏在 `mg`（客户端用 `mg::client`、`mg::app` 等分域，不再套一层 `core`/`render`） |
| 命名 | 类型大驼峰 `RenderPass`；方法小驼峰 `addPass()`；成员变量 `m_` 前缀；常量 `kMaxPacketTextures` |
| 头文件 | 公开头 `.hpp` 放 `mycraft/include/MyCraft/`，实现 `.cpp` 放 `mycraft/src/` |
| 注释 | Doxygen，`# CategoryXxx` 开头，`\param` / `\returns` / `\threadsafety` |
| 第三方 | 公开头只依赖标准库 + glm；需要出现 SDL/ImGui/Vulkan 类型时只允许在 `imgui.hpp` / `main.hpp` 这类明确的边界头 |
| 错误 | 不抛异常；构造失败用 `Expected`，运行期错误用 `Status` |
| 魔法数字 | 具名常量，`inline constexpr` |

`clang-tidy` 的检查集在 `.clang-tidy`，`bugprone-*` 与 `performance-*` 视为错误。
跑法固定用 `scripts/tidy.ps1`：`-File <x.cpp>` 复核单个文件（自动生成/复用 `build/tidy-db` 过滤库），
`-Full` 跑全量 46 个非测试 `.cpp` 并写 `build/tidy-baseline.txt`（旧版自动另存 `build/tidy-baseline-r7.txt`）。
**不要全量跑 `--fix`**：它在"多行语句 + 类型推断"上会生成非法代码（实测把
`m_buffers.alloc(slot)` 改成 `m_buffers.alloc(slot) = 0`）。按单检查、单文件修。
全量基线现在只剩 `platform_other.cpp` 在 Windows 上必然缺 POSIX 符号的 2 条 `clang-diagnostic-error`，按约定排除在门禁外；
其余检查应为 0。不要直接 `clang-tidy -p build\clang`：多配置库首条是未构建过的 Debug 条目，会因缺 Debug PCH 报错；
`scripts/tidy.ps1` 已封装过滤库 `build/tidy-db`，单文件复核和全量基线都用它。

---

## 9. 构建系统

### 9.1 从零装环境

要装的东西不多，但少一个就配置不过去。

| 工具 | 用途 | 备注 |
|---|---|---|
| CMake ≥ 3.25 | 配置与构建 | presets 是 version 6，用 `Ninja Multi-Config` |
| Ninja | 生成器后端 | Multi-Config 必须 |
| Windows 默认编译器（通常 MSVC/cl） | 共享 `windows` 默认配置 | 由 CMake 探测；普通 PowerShell 可能需先进入 Visual Studio 开发环境 |
| clang-cl + lld-link | 本地显式 `windows-clang` 等工具链与 tidy | LLVM 发行版自带；clang-cl 必须能在 PATH 找到 |
| clang-format / clang-tidy | 格式化与静态检查 | 同一份 LLVM 安装 |
| MSVC 生成工具 | 提供 Windows SDK 头与库 | 默认 `windows` 通常直接用其 `cl`；clang-cl 链接也需这套 SDK |
| Vulkan SDK | 提供 `dxc.exe`、`spirv-cross.exe`、`glslc.exe` | 只编 headless 时不装也能配置 |
| vcpkg | 所有第三方依赖 | 见 9.2 |
| Git | 版本管理 | — |

**不用单独装的**：SDL3、stb、SDL3_net、vulkan-headers、VMA、glm、
nlohmann-json、glad、imgui —— 全部由 vcpkg 拉。

两个环境变量：

```powershell
$env:VULKAN_SDK = "C:\Dev\VulkanSDK\1.4.363.1"   # mc_add_shaders 从这里找 dxc / spirv-cross
$env:VCPKG_ROOT = "C:\Dev\vcpkg"
```

自检（十条都有输出即齐）：

```powershell
cmake --version | Select-Object -First 1; ninja --version; clang-cl --version | Select-Object -First 1
clang-format --version
(clang-tidy --version 2>&1 | Select-String 'version' | Select-Object -First 1).Line
dxc --version 2>&1 | Select-Object -First 1
spirv-cross --version 2>&1 | Select-Object -First 1
echo $env:VULKAN_SDK; vcpkg version | Select-Object -First 1
```

（`clang-tidy --version` 的第一行是 `LLVM (http://llvm.org/):`，版本号在第二行，
所以上面用 `Select-String` 挑出来。）

共享 `CMakePresets.json` 只保留 hidden base 与三个平台默认 configure（`windows` / `linux` / `macos`，目录 `build/windows`、`build/linux`、`build/macos`），不含 `buildPresets`，也不写死 `CMAKE_C_COMPILER` / `CMAKE_CXX_COMPILER` / `CC` / `CXX` / toolset：默认由 CMake 探测——Windows 通常是 MSVC/cl，普通 PowerShell 可能需先进入 Visual Studio 开发环境；Linux 通常是 GCC；macOS 是 AppleClang。

原有 15 个显式工具链/变体 configure 与 21 个 buildPresets 原样迁入仓库根的本地 `CMakeUserPresets.json`（被 `.gitignore` 忽略、不随仓库分发），仍继承共享的 hidden base，旧名与旧目录照常可用：例如 `windows-clang` → `build\clang`、`windows-clang-headless` → `build\clang-headless`、`windows-clang-asan` → `build\clang-asan`、`linux-gcc` → `build/gcc`、`linux-clang` → `build/clang`、`linux-musl` → `build/musl`、`macos-appleclang` → `build/appleclang`。`windows-clang` 仍写 `"CMAKE_CXX_COMPILER": "clang-cl"`（不是绝对路径），所以使用它时 **`clang-cl` 必须能在 PATH 里按这个名字找到**。

根 `CMakeLists.txt` 只保留全局入口、设置与三个模块的 `include`；选项/依赖查找在 `cmake/ProjectOptions.cmake`，`project_options`、警告、优化与架构基线在 `cmake/CompilerOptions.cmake`，`SANITIZER` 与 `project_sanitizer` 在 `cmake/Sanitizers.cmake`；`cmake/Pch.cmake`、`cmake/FindStb.cmake` 原位。三个模块在 `add_subdirectory` 之前以同样的目录作用域执行，逻辑从原根文件整段迁出。

Windows 的发布链接边界是真正的共享库：`mycraft/CMakeLists.txt` 的 `MyCraft` SHARED 目标把启用的引擎静态归档及 SDL3/SDL3_net/imgui 以 `WHOLE_ARCHIVE` 合为 `MyCraft.dll`；`mycraft/src/dll.cpp` 是导出锚点，`cmake/GenerateEngineExports.cmake` 用 `llvm-nm` 扫全部归档符号生成 `.def`（`WINDOWS_EXPORT_ALL_SYMBOLS` 看不到被整体链入的静态归档，不能替代这一步；Release 的 LTCG 归档在 `llvm-nm` 里以连字符代替地址，生成器同样接受这种输出，否则会漏导出整批引擎符号）。`mc-runtime` INTERFACE 只传播包含路径/宏并链接 `MyCraft.dll`；两个入口与 `mc-smoke` 用它，`mycraft`→`MyCraftGame.exe`、`mycraft-server`→`MyCraftGameServer.exe`（CMake target 名不改）。静态 `mc-*` 归档仍供单元测试；非 Windows 的 `mc-runtime` 仍链静态 `mc`。Windows 预设据此改用 `x64-windows-static-md` + 动态 MSVC CRT（`/MD`），避免 `/MT` 在 exe 与 DLL 之间出现两个堆。

### 9.2 依赖与缓存

- **编译缓存**：默认不启用（实测收益不明显，且 sccache 服务端崩过）。需要时
  传 `-DMYCRAFT_COMPILER_LAUNCHER=ccache`（或任意启动器）。
- **依赖分层**（`vcpkg.json` features）：

  | feature | 内容 |
  |---|---|
  | （默认） | `nlohmann-json`、`libiconv`、`sdl3` |
  | `image` | `stb`（`stb_image` / `stb_image_write`，只支持 PNG/JPEG） |
  | `graphics-gl` | `glad[extensions]` |
  | `graphics-vk` | `vulkan-headers`、`vulkan-memory-allocator`、`sdl3[vulkan]`（loader 用系统 `vulkan-1.dll`/`libvulkan.so.1`） |
  | `net` | `sdl3-net` |
  | `ui` | `imgui[sdl3-binding]`（imgui 本体的源码、`misc/cpp` 的 `std::string` 版 InputText、SDL3 平台后端都编在 `imgui.lib` 里；渲染后端仍是本仓自写的 `imgui_renderer.cpp`） |

  本地显式的 `windows-clang-headless` 预设用 `VCPKG_MANIFEST_NO_DEFAULT_FEATURES` 只装默认那一组，
  所以**没有 Vulkan SDK 的机器也能配置和编译内核**。

- **两个构建目录不要共享 `VCPKG_INSTALLED_DIR`**：vcpkg 会按当前特性集清理该目录，
  把另一个构建需要的包装删掉。

### 9.3 预编译头

PCH 头只有一个：`mycraft/include/MyCraft/pch.hpp`，**只放标准库 + glm**。第三方头
（SDL3 / imgui / nlohmann / vulkan / stb）一律不放：它们会把自己的宏注入每一个 TU，
让某个文件能不能编过取决于它是不是最后改的，也会把 include 顺序变成隐式契约。

挂载统一走 `cmake/Pch.cmake` 里的 `mc_enable_pch(<target>)`，在 `add_library` /
`add_executable` 之后写一行就够：

```cmake
mc_enable_pch(mc-core)
```

函数内部做两件事：先判断 target 是否存在（子目录里被 `MC_ENABLE_*` 裁掉时只打一条警告，
不让 `target_precompile_headers` 抛难懂的错误），再
`target_precompile_headers(<target> PRIVATE <pch.hpp 绝对路径>)`。绝对路径在
`cmake/Pch.cmake:14` 用 `get_filename_component` 算好，所以 `mycraft/`、`mycraft-game/`、
测试三个目录里的调用点写法完全一样；根 `CMakeLists.txt:10` 用绝对路径 include，不依赖
`CMAKE_MODULE_PATH` 的搜索顺序。

**只有一个 `.cpp` 的 target 一律不挂**（`mc-data` / `mc-net` / `mc-window` /
`mc-rhi-impl` / `mc-rhi-gl` / `mc-rhi-vk` / `mc-ui` / `mc-smoke` / 单文件单测）：编一次 PCH
的开销和它省下的那一次头文件解析相抵，净亏。

量收益别猜，用 CMake 的全局开关在同一个构建目录上做 A/B（切一次会触发全量重编）：

```powershell
cmake -S . -B build\windows -DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON    # 关掉 PCH
cmake -S . -B build\windows -DCMAKE_DISABLE_PRECOMPILE_HEADERS=OFF   # 恢复
```

实测（RelWithDebInfo、`--parallel 1`、取 3 次中位数）：只改 `mycraft/src/gltf.cpp` 后
重编 `mc-asset` 4.08 s → 3.20 s；只改 `mycraft/src/platform.cpp` 后重编 `mc-core`
1.09 s → 0.35 s；干净构建 234.18 s → 202.34 s。

PCH 也会掩盖问题：某个 `.cpp` 明明没写 `#include <vector>` 却编过了，是因为 PCH 把
`<vector>` 先塞进了每个 TU。所以**每个 `.cpp` 仍必须写全自己用到的 include**——验证办法
就是上面的开关关掉 PCH 再编一次。

---

## 10. 踩坑清单（都是真发生过的）

| 症状 | 真实原因 |
|---|---|
| `no template named '_Iter_diff_t'` 一堆标准库错误 | 某个头文件的 `namespace` 括号没配平 |
| `SDL_main` 未定义符号 | `main` 写成了 `int main(int, char* const*)`，被 `#define main SDL_main` 改名后签名不匹配 |
| `explicit specialization of 'std::hash<...>' after instantiation` | `std::hash` 特化放在了第一次使用之后 |
| UI 文字跑到屏幕下半部分 | `glScissor` 的 y 原点不受 `glClipControl` 影响，仍是左下角 |
| 视口位置整体上下颠倒 | 同上，`glViewport` 的 y 偏移也是左下角 |
| 贴图全黑（GL） | 独立 `SamplerState` 没有对应的 GL 采样器对象；或 `sampler2DArray` 用了 `sampler2D` |
| 改了着色器没生效 | 没有 `LINK_DEPENDS`，exe 不重链接，`POST_BUILD` 不跑 |
| 顶点属性找不到 | GL 侧有反射校验会报错；Vulkan 没有反射，只会画糊 |
| 整屏消失（Vulkan） | 正面绕序与视口翻转方向不匹配，三角形被当背面剔除 |
| `mc-core` 编不过 / 找不到窗口符号 | `MC_ENABLE_*` 的宏必须定义在**读它的 TU 所属 target** 上 |
| `include could not find requested file: Pch.cmake`（配置期就报） | 子目录里写 `include(Pch.cmake)` 依赖 `CMAKE_MODULE_PATH` 的搜索时机，不可靠；根 `CMakeLists.txt:10` 改成绝对路径 `include("…/cmake/Pch.cmake")` 后消失 |
| 关掉 PCH 就编不过（缺 `#include <vector>` 之类） | PCH 把标准库头"借"给了每个 TU，掩盖了 `.cpp` 自己漏写的 include；用 `-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON` 编一次就能揪出来 |
| 打开 PCH 后个别 TU 行为变了 / 宏冲突 | PCH 头里放了第三方头，宏被注入所有 TU；PCH 只放标准库 + glm |

---

## 11. 还要做的事

- `mc-net` 只有传输层，协议（握手、版本、断线）留在游戏侧。
- 旧引擎已在 0.5.0 删除（`mc-client`/`game-server`、`mycraft-android` 一并移除）；现在只剩 `mycraft` 一个客户端。
- 打包用 `scripts/package.ps1`（版本从根 `CMakeLists.txt` 解析，默认 Release/BuildDir `build\clang`）：只接受固定的 `MyCraft.dll`、`MyCraftGame.exe`、`MyCraftGameServer.exe` 与 `assets/`，缺任一项失败，压缩后回读 zip 确保根只有这四项、没有文档/PDB/静态库/额外 DLL；不按 `*.dll` 通配。`scripts/package.sh` 同样按固定入口名与 assets 白名单，Windows/MSYS 才要求 `MyCraft.dll`。
- 没有 `install()` / `export()`，所以现在还不能被外部项目 `find_package`。
- 没有应用循环门面（`app.hpp`）——按约定，骨架照第 3 节自己写。
- **include 卫生（IWYU）还没做**：PCH 只是加速，不会帮你删多余的 `#include`，也不会补漏写的。现状是每个 `.cpp` 手写全，靠 9.3 里"关掉 PCH 再编一次"兜底；要系统清理得用 `clang-tidy` 的 `misc-include-cleaner` 按文件分批跑（Windows 上比 include-what-you-use 现实），改完必须关 PCH 再编一次验证。
- **性能**：GPU 剔除与 indirect、LOD 单元生成移到后台、区块网格化移出主线程仍在待办；先用 `--profile` 定位真实瓶颈，再动手改结构。
- **联机**：聊天、位置插值曲线（现为线性 mix）；`--host` 与 `mycraft-server` 的公共编排可抽成 `ServerHost`。
- **内容**：更多生物、物品栏拖拽/合成、区块级持久化、音频；HUD 的 Player ID / 服务器 tick 目前仍是 0。

`mycraft-server` 是仅桌面端的专用服务端目标：`mc::Feature::Network`（不启 Video），入口在
`mycraft-game/src/serverMain.cpp`，构建后会把 `assets/` 复制到 exe 旁。

---

## 12. 代码地图

| 你想改什么 | 先看哪里 |
|---|---|
| 引擎总入口 / 日志 / 文件 / 平台 | `mycraft/src/{init,log,file,platform,clock}.cpp`、`platform_win.cpp`、`platform_other.cpp`；开关在 `mycraft/include/MyCraft/config.hpp` |
| RHI / OpenGL / Vulkan | `mycraft/include/MyCraft/rhi.hpp`；`mycraft/src/rhi.cpp`、`backend_opengl.cpp`、`backend_vulkan.cpp`，Vulkan 辅助 `vulkan_common.hpp` / `vma_raii.hpp` / `vma_impl.cpp` |
| 贴图 / glTF / 图片编解码 | `mycraft/src/{asset,gltf,stb_impl}.cpp`、`mycraft/include/MyCraft/{asset,gltf}.hpp`；shader 在 `mycraft-game/shaders/`，由 `mc_add_shaders` 编译 |
| 场景合批 / 帧循环入口 | `mycraft/include/MyCraft/scene.hpp`；客户端 `mycraft-game/src/client/MyCraftClient.cpp` |
| 地形 / 光照 / 流式 / LOD | `mycraft-game/include/game/world/TerrainWorld.h`、`ChunkMesher.*`、`TerrainView.*`、`LodMath.h`、`LodRenderer.*`；生成器在 `game/server/WorldGenerator.*`、`DensityFunctionJson.*` |
| 存档 / 世界管理 | `game/app/{AppSettings,WorldStore,WorldSession}.*`；会话状态、自动保存与切换时机在 `game/client/Session.*` |
| 联机 | `game/net/Protocol.h`（消息定义）、`NetSession.*`；客户端副本与账本在 `game/client/Replication.*`，同步编排仍在 `MyCraftClient.cpp` |
| UI / 图标 / 语言 | 客户端 UI 状态与 ImGui 资源在 `game/client/Ui.*`，界面绘制在 `game/ui/Ui.cpp`；图标在 `game/app/IconSheet.*`；语言与内容数据在 `mycraft-game/assets/lang/*.json`、`assets/data/**` |
| 生物 / 模型动画 | `game/entity/PigWorld.*`（AI / 受击 / 掉落）、`game/world/ModelRenderer.*`、`game/world/PlayerRenderer.*`、`game/world/ItemDropRenderer.*`、引擎 `gltf.cpp` |
| 玩家 / 输入 / 渲染装配 | `game/client/LocalPlayer.*`、`Input.*`、`Renderer.*`、`FrameProfiler.*`；本地玩家预测与输入快照由 `LocalPlayer` / `Input` 持有 |
| 两个入口 | `mycraft-game/src/clientMain.cpp`（客户端，组合根是 `mg::MyCraftClient`）、`serverMain.cpp`（无窗口专用服） |
| 构建脚本 / CMake 模块 | `cmake/ProjectOptions.cmake`（选项与依赖查找）、`CompilerOptions.cmake`（警告/优化/架构基线）、`Sanitizers.cmake`、`Pch.cmake`、`FindStb.cmake`、`GenerateEngineExports.cmake`；发布边界见 9.1 |

新增方块 / 物品：`mycraft-game/assets/data/` 下的 JSON + `textures/block/*.png` + `lang` 键，玩法字段在 `game/data/GameData.h`。
新增模块：引擎侧测试放 `mycraft/tests/`，游戏侧放 `mycraft-game/tests/`，都接进 CTest；不要塞进 `mc-smoke`。

### 12.1 当前架构要点

- **命名空间**：引擎 `mc`；游戏 `mg`（`mg::client`、`mg::app` 等直接分域，不加多余的 `core`/`render` 层级）。`mg::client` 的类型不再加 `Client` 前缀（`Renderer` / `Ui` / `Input` / `Session` / `Level` / `Replication` / `LocalPlayer` / `ScreenStack`），`MyCraftClient` 是组合根专名。
- **客户端组合**：`mg::MyCraftClient` 持有引擎生命周期并编排帧循环；各领域状态已拆给 `mg::client` 的小类。UI 持有 ImGui 资源与回调表，`Input` 只产出输入命令，`ScreenStack` 管顶层画面，`Level` 管当前世界的三个子世界，`Renderer` 管渲染器装配，`Session` 管世界身份与保存时机，`LocalPlayer` 管本地玩家状态与一次性意向，`Replication` 管联机副本/待确认账本，`FrameProfiler` 管分段计时。`game/app` 保留设置、存档 IO、世界枚举等外围模块。
- **Windows 发布边界**：`MyCraft` 是真正的 SHARED 引擎库（`MyCraft.dll`），把启用的静态 `mc-*` 与 SDL3 / SDL3_net / imgui 整存档链入并导出；两个 exe 与 `mc-smoke` 通过 `mc-runtime` 链接。CRT 动态 `/MD`，避免 exe 与 DLL 各持一个堆；因此目标机要有对应 MSVC x64 运行库。非 Windows 仍把引擎静态链入程序。细节见 9.1。
- **图片与模型**：贴图解码用 `stb_image` / `stb_image_write`，实现集中在 `mycraft/src/stb_impl.cpp` 一个 TU，不再依赖 `sdl3-image`，不支持 WebP/AVIF。glTF 用自写核心解析（只支持 2.0 所需的子集），不引 assimp。
- **RHI**：`IDevice` 纯虚；`BufferRef` / `TextureRef` / `PipelineRef` 等句柄带 generation；Scene 层只依赖 `rhi.hpp`。GL 用 UBO binding 2 模拟 push constant，Vulkan 用原生 push constant。Vulkan 的资源所有权用 `vk::raii`，loader 与函数表由 volk 在运行期加载（`vcpkg` 提供 volk 与 Vulkan 头，不链接系统 `vulkan-1`）；缺 loader 时设备探测失败，客户端自动退回 GL；`MYCRAFT_VULKAN_GPU` 可按名字或序号选卡，默认独显优先。
- **存档**：世界按种子重生成 + 覆盖层 `blocks.bin`（12 字节头 + 16 字节/格，原子替换，10 秒自动保存）；玩家状态 `player.json`；旧 `changes.json` 自动导入；没有区块级持久化。离开/切换/自动保存的先后顺序由 `Session` 与其回调约定，不要随意改。
- **联机**：1 字节消息类型 + 小端字段；host 权威（方块、掉落物、猪、玩家状态 20Hz）；加入时补发快照；客户端做位置插值并有 Tab 玩家名单；暂无聊天。
- **地形生成（当前默认）**：`WorldGenerator.cpp::ComputeNaturalHeight` 用多噪声气候（域扭曲的温度 / 湿度 / 大陆性 / 侵蚀）解析高度：海洋、海岸/平原、中频丘陵、折叠山脊，独立零等值线切河谷与内陆湖盆，低于 `SEA_LEVEL=64` 的自然水柱填水；高度决定雪线，气候决定群落与地表层。显式 `LoadFromJson(density)` 仍走旧 density 路径；原版 JSON 求值器实验代码不等于默认路径。方块资源有限，无 gravel / deepslate / terracotta / sandstone 时用 stone/sand 占位。`mc-test-terrain-generation` 契约测试可用 `MC_TERRAIN_SURVEY=1` 输出分布调查。
- **地形外观**：`TerrainView` 图集按色板调色；`ChunkMesher` 通过顶点 `light.z` 传草侧面叠加层号 +1；`terrain/water/lod` 共享距离雾，`sky.frag` 与 `Renderer.cpp` 用同一日照公式；地面、水面、叶片有独立着色的明暗与 AO。`--photo` 只用于无 HUD/手持取景，`--pool` 只在临时世界照片模式生成沙岸水池，不写存档、不影响普通游玩。
- **规范性约定**：平台/模块开关只允许在 `config.hpp` 的 `kPlatformXxx` / `kEnableXxx` constexpr；错误用 `Status` / `std::expected`；接口优先 `string_view` / `span`；JSON 用 `nlohmann::JSON_NOEXCEPTION` + `accept()` 预校验；引擎不开异常和 RTTI（`std::format` 失败 terminate 属可接受）。

## 13. 关键决策（为什么）

- **自写 glTF 核心解析而非 assimp**：体积、构建成本可控，只需要 glTF 2.0 子集。
- **关异常 / RTTI**：错误统一 `std::expected` / `Status`，JSON 用 `accept()` 预校验；失败路径可预期，二进制和构建都更轻。
- **Windows 发布用真共享引擎 `MyCraft.dll` + `/MD`**：静态引擎无法形成真实库边界；而 `/MT` 下 exe 与 DLL 各有 CRT 堆，跨边界分配释放 STL 对象不安全。代价是目标机需安装 MSVC x64 运行库（不随包附带）；Linux/macOS 暂不要求同等共享库边界。
- **Vulkan 资源用 `vk::raii`，loader 用 volk**：资源所有权清晰，volk 负责运行期加载与选卡；一次性 staging 仍用原生即用即弃调用以降低噪音。
- **覆盖层 `blocks.bin` 而非区块持久化**：改动少、回放简单，旧 `changes.json` 可自动迁移；代价是区块数据不保存，只保存玩家改过的方块。
- **独立 `mycraft-server` 且保留 `--host`**：专用服与单机一键开房共用一套协议，二者部分编排重复是已知可清理项。
- **当前主线未采用 C++ 模块**：仍是普通 include + PCH；模块化需要同时处理 CMake/BMI、clang-tidy 与单线程构建的约束，若要做必须单独评估和立轮，不能和普通重构混在一起。
