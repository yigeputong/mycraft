# AI_CONTEXT — Mycraft 交接说明（2026-12-12 · v0.5.0 已发布）

> 新对话先读这份，再读 `AGENTS.md`。内容以仓库当前 HEAD 为准。
> 如果你是接手工作的 AI：先跑 §1 的验收命令确认基线，再动代码。

## 0. 一分钟上手

- 仓库：`C:\Dev\projects\mycraft`（Windows 主仓），开发分支 **`dev`**；日常开发在 `dev` 上提交，`main` 只在发版时接收 `dev` 合并并打 tag；HEAD 以 `git rev-parse --short HEAD` 为准（不在此写死 sha），工作树应干净。
- **`v0.5.0` 已发布**：tag 指向 `8c52563`，已 push；GitHub Release 正文用 `CHANGELOG.md` 的 `[0.5.0]` 段。
- 工作树应干净；`git status` 是唯一真相（本仓库历史上多次出现"工具报成功但文件没落盘"，每次写完立刻查）。
- 日常开发与验收留在 Windows（本机实际验证的平台）。Linux/macOS 是可选平台，由使用者在自己的系统上验证，不依赖 WSL 或特定 Linux 发行版，也不是 Windows 的验收门槛。`scripts/verify-linux.sh` 仍是一个可选的 Linux 构建辅助脚本，不在自动验收链里。
- 版本号在根 `CMakeLists.txt` 的 `project(mycraft VERSION 0.5.0)`；引擎版本 `MYCRAFT_ENGINE_VERSION` 同值。
- 引擎 `mycraft/`（命名空间 `mc`，C++23，**禁异常/RTTI**），游戏 `mycraft-game/`。第三方库以静态库编入；Windows 发布由真共享库 `MyCraft.dll` 静态吸收 SDL3/imgui/引擎实现，MSVC CRT 动态链接（triplet `x64-windows-static-md`、`/MD`）。Linux/macOS 仍走静态引擎路径。

## 1. 构建 / 测试 / 运行（验收脚本）

```powershell
# Windows 共享默认（RelWithDebInfo 是发布/验收口径；打包脚本仍默认 Release）
# CMake 探测默认编译器（通常 MSVC/cl）；普通 PowerShell 可能需先进入 Visual Studio 开发环境
cmake --preset windows
cmake --build build\windows --config RelWithDebInfo --parallel 1
ctest --test-dir build\windows -C RelWithDebInfo --output-on-failure  # 必须带 -C，23 项
.\build\windows\RelWithDebInfo\mc-smoke.exe --headless               # 应输出 ui : ok / pixels : ok
.\build\windows\RelWithDebInfo\mc-smoke.exe --vulkan --headless
.\build\windows\RelWithDebInfo\MyCraftGame.exe --play --headless --frames 8 --vulkan --screenshot shot.png
```

显式工具链/ASan/headless 与全部旧 buildPresets 已迁进本地 `CMakeUserPresets.json`（被忽略，不入库）；保留该文件时旧名与原目录照常可用，例如本机 `windows-clang` 仍指向 `build\clang`，`cmake --build --preset windows-clang-relwithdebinfo` 仍有效。本机验收也使用这套旧名；并行构建的 `--parallel 1` 对 clang-cl 尤其必要（并发会 OOM）。Linux/macOS 为可选的平台预设（`linux`/`macos`，CMake 探测该平台默认编译器），用法见 `docs/PLATFORMS.md`，由使用者自行验证，不属于 Windows 验收门槛。

- 期望基线：构建 **0 warning**；`ctest` **23/23**；smoke GL/VK `ui : ok`、`pixels : ok`；截图 1280x720。
- **验收配置统一为 RelWithDebInfo**：依据 `AGENTS.md:18` 与 `AGENTS.md:42` 都写的是 `-C RelWithDebInfo`（Release 只用于打包出包，见本节下面那条 `scripts/package.ps1`）。
- `clang-tidy`：`.clang-tidy` 只开缺陷类（bugprone/performance/concurrency/clang-analyzer/cert）。
  **基线只剩约定排除项**——历史数字如下（2026-12-13 首测）：`clang-tidy -p build\iwyu <file.cpp>`（`build\iwyu` 是 PCH 关闭的
  同源构建目录，源码与 `build\clang` 完全同一份）跑完 45 个非测试 `.cpp`，**257 条命中、19 个文件 exit 1**，
  总耗时 1112 s；大头是 `bugprone-signed-bitwise` 155 条、`bugprone-narrowing-conversions` 36 条、
  `bugprone-unchecked-optional-access` 31 条，逐文件 exit code / 命中数在 `build/tidy-baseline.txt`。
  **2026-12-13 第 6 轮**：又清掉 36 条 narrowing 与 2 条 branch-clone，命中 **257 → 219**（45 文件、18 个 exit 1、
  1081 s），`bugprone-narrowing-conversions` 与 `bugprone-branch-clone` 归零，signed-bitwise 仍是 155。
  **2026-12-13 第 7 轮**：清掉全部 155 条 `bugprone-signed-bitwise`，命中 **219 → 64**（45 文件、12 个 exit 1、
  1133.9 s），其余检查项计数一条未涨；ImGui 侧走新增的 `mycraft/include/MyCraft/imgui_util.hpp`
  （`mcCol32` 是全文唯一一处 `NOLINT`）。批量核查单文件时注意：`build\clang\compile_commands.json` 是
  多配置库、首条是**从未构建过的 Debug** 条目，直接 `clang-tidy -p build\clang` 会因缺 Debug PCH 报
  `clang-diagnostic-error`；要么用 `build\iwyu`，要么用只保留 RelWithDebInfo 条目的过滤库（第 7/8 轮用后者，见
  `build/tidy-db/compile_commands.json`）。
  **2026-12-13 第 8 轮**：清掉剩余 64 条，命中 **64 → 2**（46 文件、1 个 exit 1），只剩 `platform_other.cpp` 的 2 条
  约定排除项，未新增任何 `NOLINT`；跑法固化成 `scripts/tidy.ps1`：`-File <x.cpp>` 单文件复核（自动生成/复用
  `build/tidy-db`）、`-Full` 全量写 `build/tidy-baseline.txt`（旧版另存 `build/tidy-baseline-r7.txt`）。
  文件数是 46 而不是历史口径的 45：旧脚本枚举用 `git ls-files "mycraft-game/src/**/*.cpp"`，而 git 的 `**/` 不匹配
  零层目录，漏掉了 `clientMain.cpp`/`serverMain.cpp`，同时没算 `stb_impl.cpp`；现在四个模式（两目录各加 `*.cpp` +
  `**/*.cpp`）并上就是 46 个。
  `platform_other.cpp` 的 2 条 `clang-diagnostic-error` 是"只在 Linux/macOS 编译的 TU 在 Windows 上必然缺
  POSIX 符号"造成的，**按约定排除在门禁之外**（该 TU 只在非 Windows 构建里编译：`mycraft/CMakeLists.txt:53-57`
  按 `WIN32` 二选一；跨平台代码用 POSIX 符号前先看 `config.hpp` 的平台开关）。
  之所以用 `build\iwyu` 而不是 `build\clang`：后者 PCH 开着会把漏写的 include 藏起来，且
  `compile_commands.json` 里的命令带 `/Yu`、`/Fp`、`/FI`，手工拼单文件命令时不要删这几个参数。
- 打包：`scripts/package.ps1`（默认 Release）→ `dist/mycraft-v0.5.0-win64.zip`，归档根**只有** `assets/`、`MyCraft.dll`、`MyCraftGame.exe`、`MyCraftGameServer.exe`；脚本用固定白名单逐个校验存在性并回读 zip，缺任一项失败，不附文档/PDB/额外 DLL/静态库。`scripts/package.sh` 同步为新入口名与严格白名单（Windows/MSYS 才有 `MyCraft.dll`；Linux/macOS 的引擎仍静态链入，不要求引擎库）。
- 服务端：`MyCraftGameServer.exe --world world_test --port 47811 --name Host`（target 仍是 `mycraft-server`）；客户端 `MyCraftGame.exe --play --connect 127.0.0.1`（target `mycraft`）。
- 全部调试开关见 `--help`（`--host/--connect/--tp/--screenshot/--verify-light/--light-stress/--paused/--inventory/--hit-pig/--spawn-item/--frames/...`）。

## 2. 代码地图（改东西先看这里）

| 你想改 | 去这里 |
|---|---|
| 引擎总入口/日志/文件/平台 | `mycraft/src/{init,log,file,platform}.cpp`、`platform_win.cpp`、`platform_other.cpp`，开关在 `include/MyCraft/config.hpp` |
| RHI 接口 / GL / Vulkan | `include/MyCraft/rhi.hpp`、`src/{rhi,rhi_gl}.cpp`（GL 用 `backend_opengl.cpp`）、`src/backend_vulkan.cpp` + `vulkan_common.hpp`/`vulkan_swapchain.*`/`vma_raii.hpp` |
| 贴图/着色器/glTF | `src/{asset,gltf}.cpp`、`include/MyCraft/{asset,gltf}.hpp`；shader 在 `mycraft-game/shaders/`（CMake `mc_add_shaders`） |
| 场景合批/游戏循环调度 | `include/MyCraft/scene.hpp`、`mycraft-game/src/client/MyCraftClient.cpp` |
| 地形/光照/流式/LOD | `game/world/TerrainWorld.*`、`TerrainView.*`、`ChunkMesher.*`、`LodRenderer.*`/`LodMath.h`、`game/server/WorldGenerator.*` |
| 存档/世界管理 | `game/app/{AppSettings,WorldStore}.cpp`（`level.json`/`player.json`/`blocks.bin`、`changes.json` 导入） |
| 联机 | `game/net/Protocol.h`（v1 消息）、`net/NetSession.*`、`MyCraftClient.cpp` 的 syncNetwork/updateEntities |
| UI / 物品图标 / 语言 | `game/ui/Ui.cpp`、`game/world/{IconSheet,ModelRenderer,PlayerRenderer,ItemDropRenderer}.*`、`assets/lang/*.json`、`assets/data/**` |
| 生物 | `game/entity/PigWorld.*`（AI/受击/掉落）、`game/world/ModelRenderer.*`+`gltf.*`（模型/动画） |
| 两个入口 | `src/clientMain.cpp`（游戏，MyCraftClient 组合根）、`src/serverMain.cpp`（无窗口专用服） |
| 构建脚本 / CMake 模块 | `cmake/ProjectOptions.cmake`（选项与依赖查找）、`cmake/CompilerOptions.cmake`（`project_options`、警告/优化/架构基线）、`cmake/Sanitizers.cmake`（`project_sanitizer`）；根 `CMakeLists.txt` 只保留入口、全局设置和 include；`cmake/Pch.cmake`（`mc_enable_pch(<target>)` 挂预编译头）、`cmake/FindStb.cmake`（没有 CMake 包配置时按头文件找 stb）、`mycraft/include/MyCraft/pch.hpp`（预编译头本体）；另有 `mycraft/CMakeLists.txt` 的 WIN32 `MyCraft` 共享库/导出清单与 `mc-runtime` 薄壳接口、`mycraft/src/dll.cpp` 导出锚点、`cmake/GenerateEngineExports.cmake`（用 llvm-nm 收集静态归档符号生成 `.def`） |

新增方块/物品：`mycraft-game/assets/data/` 下 JSON + `textures/block/*.png` + `lang` 键；方块行为在 `game/data/GameData.h`（`tile_*` 字段）。
新增模块：引擎侧 `mycraft/`，游戏侧 `mycraft-game/`，**都要在 `mycraft/tests/` 或 `mycraft-game/tests/` 加 `mc-test-<module>`**（AGENTS 强制）。

## 3. 架构要点

- **引擎分层**：`mc-core`/`mc-data`/`mc-net`/`mc-window`/`mc-imgui`/`mc-ui`/`mc-asset`/`mc-rhi`(+`mc-rhi-impl`/`-gl`/`-vk`)，聚合目标 `mc`、`mc-headless`；公开头只依赖标准库 + glm。
- **Windows 发布边界**：`MyCraft`（SHARED，输出 `MyCraft.dll`）把启用的静态引擎归档、SDL3/SDL3_net/imgui 以 WHOLE_ARCHIVE 合进一个真 DLL，并由生成的全量导出清单导出；`mc-runtime` INTERFACE 只负责包含路径/宏并链接该 DLL，`mycraft`→`MyCraftGame.exe`、`mycraft-server`→`MyCraftGameServer.exe`、`mc-smoke` 都走 `mc-runtime`。静态 `mc-*` 库仍供单元测试；非 Windows `mc-runtime` 仍等价于 `mc`。
- **贴图解编码**：`stb_image` / `stb_image_write`（实现集中在 `mycraft/src/stb_impl.cpp` 的唯一 TU），
  不再依赖 `sdl3-image`；因此不支持 WebP/AVIF。
- **预编译头（PCH）**：头文件是 `mycraft/include/MyCraft/pch.hpp`，**只放标准库 + glm**（第三方头会把自己的宏注入每个 TU，见 `docs/DEVELOPMENT.md` 9.3）。挂载统一走 `cmake/Pch.cmake` 的 `mc_enable_pch(<target>)`，当前 7 个 target：`mc-core`/`mc-asset`（`mycraft/CMakeLists.txt:76`、`:229`）、`mycraft`/`mycraft-server`/`mc-test-world`/`mc-test-entity`/`mc-test-pig`（`mycraft-game/CMakeLists.txt:52`、`:220`、`:116`、`:134`、`:163`）。`mc-imgui` 只剩 `src/imgui.cpp` 一个 TU，ImgUi 本体来自 vcpkg，故不挂 PCH。只有一个 `.cpp` 的 target 不挂（编 PCH 的开销抵不过省下的一次解析）。**每个 `.cpp` 仍必须写全自己用到的 include**——PCH 只是加速，不是 include 的来源。
- **RHI**：`IDevice` 纯虚；句柄 `BufferRef/TextureRef/PipelineRef/...` 带 generation；Scene 层只依赖 `rhi.hpp`。GL 用 UBO binding 2 模拟 push constant，VK 用原生 push constant。
- **Vulkan**：全量 Vulkan-Hpp `vk::raii`（instance/device/swapchain/VMA/命令池/描述符/同步对象/管线/采样器/view/surface/submit），**volk 已删**；Windows `/DELAYLOAD:vulkan-1.dll` + 运行期探测，缺 loader 自动回 GL；`MYCRAFT_VULKAN_GPU` 选卡，默认独显优先。单次命令缓冲用栈式 owner（可嵌套）。
- **游戏**：`clientMain → MyCraftClient`（`game/client/MyCraftClient.hpp` + `MyCraftClient.cpp`）；`MyCraftClient` 唯一持有引擎生命周期与全部客户端状态，事件/更新/渲染/存档分层；模块 `AppSettings/AppOptions/WorldStore/IconSheet/Pigs/WorldSession` 仍在 `game/app`。
- **世界/存档**：种子重生成 + 覆盖层 `blocks.bin`（12B 头 +16B/格，原子替换，10s 自动存）；`player.json`；旧 `changes.json` 自动导入；**无区块级持久化**。
- **自然地形生成**：默认路径（`WorldGenerator.cpp::ComputeNaturalHeight`）已由旧 3D 密度改为多噪声气候解析高度：域扭曲的温/湿/大陆性/侵蚀驱动海洋 `30→61`、海岸/平原 `67..79`、中频起伏丘陵与折叠山脊（实测最高约 150–156，雪线来自高度/温度）；另用独立中频零等值线切河谷、宽噪声压平并下切内陆湖盆至 `SEA_LEVEL=64` 以下，低于 64 的自然水柱统一填 `water`，未改 `--pool` 之外的任何玩法；`IsInlandWater` 用于 survey 区分陆地气候盆地水与海水。显式 `LoadFromJson(density)` 仍回退旧 `m_finalDensity`。方块集合有限：无 gravel/deepslate/terracotta/sandstone 资源时对应规则占位为 stone/sand（不伪称全量原版）。`mc-test-terrain-generation` 5 条契约测试覆盖高度谱/三 seed 水柱/内陆湖计数/层序/确定性/树冠/耗时，survey 输出用 `MC_TERRAIN_SURVEY=1` 跑测试查看。
- **联机**：1 字节消息类型 + 小端字段；host 权威（方块、掉落物、猪、玩家状态 20Hz）；加入补发快照；客户端位置插值 + Tab 名单；无聊天。
- **地形外观**：`TerrainView` 图集按色板调色，`ChunkMesher` 通过顶点 `light.z` 传草侧面叠加层号+1；`terrain/water/lod` 共享 72..190 距离雾，`sky.frag` 与 `Renderer.cpp` 共用日照强度公式；`--photo` 仅用于无 HUD/手持取景，`--pool` 只在临时世界照片模式生成沙岸水池，不写存档、不影响普通游玩。
- **规范**：平台/模块开关只允许在 `config.hpp`（`kPlatformXxx/kEnableXxx` constexpr）；错误用 `std::expected`；接口 `string_view/span`；`nlohmann::JSON_NOEXCEPTION` + `accept()` 预校验；`std::format` 失败 terminate。

## 4. 已完成（0.5.0 全部内容）

地形流式/视距解耦 → 增量光照 → 水面动画 → captureFrame → 背包/暂停/HUD → 掉落物/手持/挥手 → 天空 → 猪模型/动画/AI/受击掉落 → 联机（玩家/方块/掉落物/猪）→ F3/F11 → 物品图标/最近邻 → LOD → AO/Mipmap/各向异性 → VSync/全屏热切 → 键位绑定 → 区块生成线程化（min fps 136→158）→ GameApp 拆分（后在客户端模块化后合并回 MyCraftClient）→ 静态发布/UTF-8/关异常/宏收敛 → vk_raii + 去 volk → Linux 构建/测试/软渲染 → 文档/CHANGELOG/发布。

## 5. 已知问题 / 下一步（按优先级）

1. **性能**：GPU 剔除 + indirect（`indirect_buffer` 已就绪未接）；LOD 单元生成移到后台；区块网格化仍主线程。
2. **联机**：聊天；插值曲线（现为线性 mix）；`--host` 与 `mycraft-server` 逻辑重复，可抽 `ServerHost`。
3. **Linux/macOS（可选）**：由使用者在自己本机验证，不作为 Windows 验收门槛，也不绑定 WSL 或某个发行版。Linux 无独立显卡时可走软件渲染（如 llvmpipe）回归；macOS 使用 Vulkan/MoltenVK。
4. **内容**：更多生物、物品栏拖拽/合成、区块级持久化、音频、HUD 的 Player ID/服务器 tick 仍是 0。

## 6. 踩坑记录（都会再遇到）

- **clang 并行构建 OOM**：一律 `--parallel 1`。
- **PowerShell 多行替换不可靠**（CRLF/反引号/静默失败）：多行结构用 `edit`/整文件写。
- **`git status` 是唯一真相**：写完立刻查；本会话出现过多起"改动没落盘"。
- **ctest 必须 `-C <Config>`**；`mc-smoke` 单独跑。
- **git tag 创建/删除/移动/推送必须先问用户**（AGENTS）。
- **`.clang-tidy` 不要全量开风格项**：会产出近 2000 条机械噪声；风格交给 clang-format。
- **clang-format 目前不可当门禁**：`.clang-format`（Google + 4 空格 + 120 列）在仓库里早就不是干净状态——
  2026-12-13 实测 `clang-format --dry-run --Werror` 扫 127 个 `.cpp/.h/.hpp`，**101 个文件、68424 条违规**
  （现有代码大量手写对齐，clang-format 会把它们全部推倒重排）。所以**不要全量 `-i`**；只保证自己改过的
  行不新增违规（改完对单文件 dry-run 比一下条数即可）。
- **clang-tidy `--fix`** 只在"单检查+单文件"时可靠。
- **Edit 跨注释边界**会切掉 `/**`，改完读回。
- 行尾由 `.gitattributes` 强制 LF（`.ps1` 除外），CRLF 警告可忽略。
- Vulkan 退出期崩溃的三个根因：设备/窗口晚于 `mc::shutdown`、队列句柄先于设备析构、worker 未 join——现状已修，改析构顺序时注意。

## 7. 关键决策（为什么）

- 自写 glTF 核心解析而非 assimp（体积/构建/只支持 2.0 够用）。
- 关异常/RTTI：`std::expected` + JSON `accept()`；`std::format` 失败 terminate 属可接受。
- 发布链接边界：Windows 发布用真共享引擎 `MyCraft.dll`（第三方静态编入 DLL，CRT 动态 `/MD`，triplet `x64-windows-static-md`）。原因：静态引擎无法形成真实引擎库边界；而 `/MT` 下 exe 与 DLL 各有 CRT 堆，跨边界传递/分配释放 STL 对象不安全。代价是目标机需有对应 MSVC x64 运行库（不随包附带）；Linux/macOS 仍保留静态引擎，未实现同等共享库契约。
- vk_raii + 删 volk：所有权清晰、少一层函数表；单次 staging 仍用即用即弃裸调用减少噪音。
- 覆盖层 `blocks.bin` 而非区块持久化：改动少、回放简单；旧数据自动迁移。
- 独立 `mycraft-server` 且保留 `--host`：方便专用服，同时单机可一键开房。
- 不做 C++ 模块 / `import std;`，用 PCH + include 卫生替代：clang-cl + MSVC STL 无法 `import std`（MSVC 的 std BMI 只有 MSVC 编译器能消费），libstdc++ 根本没有 std 模块；模块还会拖慢 `--parallel 1` 的构建，并让 clang-tidy 门槛失效。

## 8. 常用命令

```powershell
git -C C:\Dev\projects\mycraft status --short
git -C C:\Dev\projects\mycraft log --oneline -5
ctest --test-dir C:\Dev\projects\mycraft\build\windows -C RelWithDebInfo --parallel 1
& C:\Dev\projects\mycraft\build\windows\RelWithDebInfo\mc-smoke.exe --headless
& C:\Dev\projects\mycraft\build\windows\RelWithDebInfo\mc-smoke.exe --vulkan --headless
```
