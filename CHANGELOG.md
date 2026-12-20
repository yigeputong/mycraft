# Changelog

格式基于 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，
并且本项目遵循 [语义化版本](https://semver.org/lang/zh-CN/)。
完整更新日志: [v0.4.0...v0.5.0](https://github.com/yigeputong/mycraft/compare/v0.4.0...v0.5.0)

## [未发布]

### 新增

- 新增 RHI 调试开关 `--rhi-debug`（`mc-smoke` 与 `mycraft` 均支持，`DeviceDesc::validation` 更名为
  `debug=false`）：Vulkan 启用 `VK_LAYER_KHRONOS_validation` 与 debug messenger，校验消息以 `[validation]`
  前缀写入日志，层缺失/messenger 失败时 `error` 明示；OpenGL 在 RHI 入口/出口执行 `glCheckErr`，报错带
  GL 错误码名、数值与位置，同一错误码前 3 条后限流、设备销毁时汇总。默认关闭。

### 变更

- 地形生成：默认 overworld 路径改用多噪声气候（域扭曲温/湿/大陆性/侵蚀）连续解析高度场，生成海洋、沙滩海岸、平原/森林、沙漠、寒冷雪地、裸岩雪峰/高山，独立河谷/内陆湖盆自然下切到海平面以下并填水；气候决定群落、坡度露岩与地表层（草上土下石、沙滩/海底沙、雪线/高山裸岩），树冠留在区块内且完整。新增 `mc-test-terrain-generation` 契约/尺度和区块计时测试；普通游玩与存档覆盖格式未变，旧世界地形按新种子生成。
- 地形视觉调整：校准草/叶/水色板，新增原创灰度+alpha 的草方块侧面草沿叠加贴图；地形/水面/LOD 着色器改用分面方向明暗、柔和 AO、与天空日照一致的远景雾，水面改为蓝绿半透明、视角相关透明度与细波纹；新增 `--photo` 纯场景截图（隐藏 HUD 与手持），照片模式下接入 `--tp/--look/--fly/--tod/--time` 与 `--pool` 沙岸水池取景，普通游玩行为不变。
- 客户端去掉 `GameApp` 外壳，`MyCraftClient` 成为唯一组合根并直接持有全部状态、帧循环与失败回收；资产根只解析一次，原有初始化/更新/渲染/存档日志与退出顺序保持不变。
- Windows 运行期改为真正的引擎共享库边界：新增 `MyCraft` SHARED 目标与 `mycraft/src/dll.cpp` 导出锚点，由 `cmake/GenerateEngineExports.cmake` 扫描归档生成完整导出清单，把全部启用的引擎静态库与 SDL3/imgui 合为一个 `MyCraft.dll`；新增 `mc-runtime` 薄壳链接接口，入口不再静态复制引擎。客户端/服务端输出改名为 `MyCraftGame.exe` / `MyCraftGameServer.exe`（CMake target 仍为 `mycraft` / `mycraft-server`）；`mc-smoke` 与单测行为不变。Windows vcpkg 三元组由 `x64-windows-static` 改为 `x64-windows-static-md`、MSVC CRT 由静态改为动态（`/MD`），以避免 exe/DLL 双堆并让跨边界分配释放安全。`scripts/package.ps1` 与 `scripts/package.sh` 改为固定白名单，Windows 发布 zip 根只有 `assets/`、`MyCraft.dll`、`MyCraftGame.exe`、`MyCraftGameServer.exe`，不附文档、PDB、静态库或额外 DLL；缺项即失败并回读 zip 校验。Linux/macOS 仍保留静态引擎路径。

- `vcpkg.json` 的 `builtin-baseline` 从 `5d68747adeb88f05aac8ca4d18d29e50296509b1` 升到
  `d07e37a8b507a250a09696253b41e1a82df0240e`：实际变动只有 **imgui 1.93.0 → 1.93.1** 与
  **SDL3 3.4.20 → 3.4.22** 两个补丁级升级；`egl-registry` 顺带由 2025-05-27 变为 2026-11-06（glad 生成
  要读的注册表数据，实测生成的 glad 头文件与 `glad.lib` 大小均未变），其余依赖版本不变；构建产物
  0 warning，smoke 像素与 ctest 全绿。
- ImGui 从 vendored（`mycraft/lib/imgui`，1.93.0）换成 vcpkg 依赖（`vcpkg.json` 新增 `ui` feature，
  `imgui[sdl3-binding]`）：删掉 `mycraft/lib/` 整个目录与 6 个 vendored 编译单元，`mc-imgui` 只剩本仓的
  `src/imgui.cpp`；`Ui.cpp` 的 `misc/cpp/imgui_stdlib.h` 改成 vcpkg 摊平到 include 根的 `imgui_stdlib.h`；
  顺手删掉 `CMakeLists.txt` 里已经无主的 `IMGUI_IMPL_VULKAN_USE_VOLK` 宏（全仓没有 imgui_impl_vulkan 编译单元）。
  当时依赖解析到 vcpkg 的 1.93.0（baseline 锁定，后随下一条的 baseline 升级到 1.93.1），与 vendored 副本逐字节同源，UI 行为零变化。
- 贴图编解码从 `sdl3-image` 换成 `stb`（`stb_image` + `stb_image_write`）：`image` feature 依赖改为
  `stb`，贴图加载与截图落盘的画质、方向、通道序都不变；实现集中在 `mycraft/src/stb_impl.cpp` 这一个
  TU。副作用是不再支持 WebP/AVIF（此前 sdl3-image 也只开了 JPEG/PNG，实际能力无损）。
- 收敛 `clang-tidy` 基线：清掉 36 条 `bugprone-narrowing-conversions`（只用 `static_cast`，不改函数签名与
  `std::uint32_t` 字段类型）和 2 条 `bugprone-branch-clone`，命中 **257 → 219**、exit!=0 文件 **19 → 18**；
  `bugprone-signed-bitwise`（155）与 `bugprone-unchecked-optional-access`（31）本轮不动。
- 清掉 `clang-tidy` 基线里全部 `bugprone-signed-bitwise`（**155 → 0**）：ImGui 的颜色宏与标志位集中到新增的
  `mycraft/include/MyCraft/imgui_util.hpp`（`mcCol32` 内是全文唯一一处 `NOLINT`，宏体在第三方头里不能改；
  `mcOrFlags` 显式转 `unsigned` 再折叠）；Vulkan 的 `VK_*` 与 VMA 标志位逐处 `static_cast<VkFlags>`；
  纯位模式的局部量与移位量改无符号，其余按需显式 `static_cast`。命中 **219 → 64**、exit!=0 文件 **18 → 12**，
  其余检查项一条未涨。
- 修复 `.clang-tidy` 的门禁配置：`Checks: >-` 的折叠标量把首项 `-*` 与下一行折成
  `-* bugprone-*` 一个匹配不到东西的模式，导致 `bugprone-*`（108 条检查）从未生效——
  门禁"解析通过"却一直是假活。补上逗号后 `clang-tidy --list-checks` 从 196 条回到 304 条。
- 收敛 `clang-tidy` 基线到只剩约定排除项：清掉剩余 64 条（`bugprone-unchecked-optional-access` 31、
  `bugprone-unused-return-value` 10、`implicit/misplaced-widening` 14、`invalid-enum-default-initialization` 5、
  `performance-move-const-arg` 2），命中 **64 → 2**（只剩 `platform_other.cpp` 在 Windows 上必然缺 POSIX 符号的
  2 条 `clang-diagnostic-error`，按约定排除），未新增任何 `NOLINT`；tidy 跑法固化成 `scripts/tidy.ps1`
  （`-File` 单文件复核、`-Full` 全量基线）。
- 文档与致谢修正：`AI_CONTEXT.md` 的开发分支口径改为 `dev`（`main` 只在发版时合并/打 tag）、WSL/Linux
  验证标为可选构建回归而非验收门槛；删除设置-关于里未实际使用的 Assimp 致谢条目。

### 修复

- 修复 `--rhi-debug` 下 OpenGL 后端的真实 RHI 错误：`GlDevice::createBuffer` 不再对 Vertex/Index/Indirect
  用途调用 `glBindBufferBase`（仅 Uniform/Storage 做索引绑定，其余靠 VAO/专用 target 绑定），
  `glCheckErr` 的限流只在进入抑制时提示一次，不再每条被抑制的错误都写一条 INFO；debug GL smoke
  的 `GL_INVALID_ENUM` 从每次 10 条降到 0。
- 修复 Vulkan 后端在 `--rhi-debug` 下暴露的校验错误（validation ERROR 196 条降到 0）：交换链与离屏目标
  分别使用匹配附件格式的管线、未采样的离屏目标不转 `SHADER_READ_ONLY`、清屏矩形使用当前目标 extent 且
  无深度附件时不发深度清除、图形 push constant range 只含 Vertex/Fragment、深度纹理视图使用 Depth
  aspect、mipmap barrier 的 stage 与 access 匹配、`drawIndexedIndirect` 逐条下发、描述符绑定/池/layout
  启用 `UPDATE_AFTER_BIND`（并探测、启用 Vulkan 1.2 对应的三项功能）。上述管线与 `--rhi-debug` 用法不变。

## [0.5.0] - 2026-12-12

本版本主题为 **引擎重写 + 客户端/服务端拆分**：游戏整体迁移到 `mycraft/` 的新引擎（`mc-*` 模块），
旧引擎与旧客户端一并删除；联机、LOD、生物、物品图标等旧客户端能力全部在新客户端上重做，
并补上静态链接、无异常/RTTI、跨平台与发布流程。

### 新增

- **分层引擎**：`mc-core`（日志/文件/平台/时钟）、`mc-data`（方块/物品/语言）、`mc-window`、
  `mc-imgui`、`mc-rhi`（RHI 抽象 + OpenGL / Vulkan 双后端）、`mc-asset`（PNG/贴图/着色器）、
  `mc-ui`、`mc-net`；公开头只依赖标准库与 glm。
- **Vulkan-Hpp / vk::raii**：instance、device、swapchain、VMA buffer/image、命令池/缓冲、
  描述符池/set、同步对象、管线/布局/采样器/shader 模块全部由 RAII 句柄持有，去掉 volk
  （Windows 用 `/DELAYLOAD` 延迟加载 `vulkan-1.dll`，缺 loader 时降级到 OpenGL）。
- **场景渲染合批**：`RenderPacket` 合并、视锥/距离剔除、透明排序，GL/VK 行为一致。
- **截图与无窗口**：`IDevice::captureFrame` 两后端均实现（Vulkan 提前提交本帧）；
  `--headless` 不创建可见窗口，`--screenshot` 配合 `--screenshot-frame` 可复现画面。
- **UI 与本地化**：ImGui 渲染器（GL/VK 共用顶点格式）、中英即时切换、物品图标（16px 方块图标表）、
  键位改绑页面。
- **测试体系**：doctest + CTest，按模块拆分 `mc-test-*`（14 个测试目标）；`mc-smoke` 增加像素回读
  （`--vulkan` 也校验），clang-tidy 门禁（缺陷类检查，0 warning）。
- **地形与光照**：分块流式加载/卸载与渲染半径解耦（`--radius`/`--view`）；MC 语义的增量加/减 BFS
  光照、跨区块传播、`--verify-light` 全量对拍、`--light-stress` 压测。
- **昼夜天空与水面**：渐变/辉光/日盘/星空（一天 300s，`--tod` 可复现）；水面 UV 扰动/漂移/高光，
  时间经 push constant 传入。
- **LOD**：环形 LOD 单元、按帧预算生成、与区块流式共用图集与地形管线；设置里可开关与调距离。
- **模型与生物**：自研 glTF 2.0 加载器（GLB/JSON、外部/内嵌 buffer、纹理、节点、动画采样、动画合并）；
  猪的 glTF 模型、走路动画、随机游走/转向/跳跃/卡死检测、受击闪红/击退/死亡掉落猪排。
- **玩法**：背包（27+9，`E`）、暂停菜单（`Esc`）、HUD（坐标/朝向/命中方块/区块数/时间）、
  手持方块与挥手、掉落物（重力/碰撞/延迟拾取/同类先叠/超时消失）、`Q` 丢出（`Shift/Ctrl+Q` 整组）、
  物品图标与 tint（草/叶/水与图集同源）。
- **存档**：`saves/<id>/level.json` + `player.json`（坐标/朝向/飞行/快捷栏/背包）+ `blocks.bin`
  （方块改动覆盖层；0.3.3 的 `changes.json` 首次打开可自动导入）；进世界/回菜单/切世界/退出与每 10 秒
  自动保存。
- **联机**：`--host` 内建主机与独立 `mycraft-server`；客户端按服务器种子生成世界，玩家/方块/掉落物/
  猪全部 host 权威同步（含晚加入快照、玩家插值、Tab 在线名单、拾取请求与确认、丢出同步）。
- **设置**：渲染距离、FOV、LOD、AO/Mipmap/各向异性（运行时重建图集）、VSync（运行中重建交换链）、
  全屏（F5/F11/设置页）、按键绑定（10 个动作，存 `settings.json`）、语言。
- **平台与构建**：Windows 全静态（`x64-windows-static`，运行时只依赖系统 DLL）；Linux
  `x64-linux-static`（glibc + 静态三方库）与 `x64-linux-musl-static`（全静态）三元组；
  `scripts/package.ps1`（Windows）与 `scripts/package.sh`（Linux/macOS）；`scripts/wsl-verify.sh`
  一键在 WSL 里同步、构建、跑测试与截图。
- **工程规范**：`config.hpp` 收敛平台/模块开关（禁用裸 `#ifdef`）；全局关闭异常与 RTTI
  （`MC_ENABLE_EXCEPTIONS`/`MC_ENABLE_RTTI`，JSON 走 `accept` 预校验）；控制台输出固定 UTF-8。

### 变更

- 可执行文件与目标重命名：`mycraft-next` → `mycraft`，引擎库 `mce-*` → `mc-*`（聚合目标 `mc`/`mc-headless`）；
  新增 `clientMain.cpp` / `serverMain.cpp` 两个入口。
- 游戏客户端重构为 `GameApp` 类：状态私有化，事件、更新、渲染、存档分层，`main()` 只剩启动/循环/收尾剧本。
- 区块生成移到工作线程：`ensureAround` 只排队，主线程按帧并入并算光照；跑图最低帧率从 136 提升到 158。
- 设置项诚实化：渲染距离上限 8（`kMaxViewDistance`），不再提供无效开关。
- 打包默认 Release，产物带 `mycraft-server.exe` 与完整 assets。

### 移除

- 旧引擎与旧客户端：`mc-client`/`game-server`、`Engine.hpp`/`IGame.hpp`、`service/*`、`tool/*`、
  Assimp 模型管线、旧 ImGui 后端、`mycraft-android`。
- 依赖：assimp、libiconv、volk、sccache（改手动 launcher）。
- 脚本：`rename-phase1/2.ps1`、旧兼容说明 `docs/COMPAT_0.3.3.md`（导入逻辑保留在代码里）。

### 修复

- ImGui 图集子矩形上传按 packed 尺寸却用行跨度读，llvmpipe 下越界崩溃；改为按 `pitch*(h-1)+w*4` 拷贝
  并在 span 不足时回退。
- Vulkan 退出期偶发 `0xC0000005`：设备/窗口在 `mc::shutdown` 前释放、工作线程 join、队列句柄先于设备析构，
  均已修正；smoke 与客户端反复启停 0 崩溃。
- Vulkan 模型渲染看到猪就挂死：片元着色器纹理绑定写错描述符集（`space0` 应为 `space1`）。
- Vulkan 截图挂死：抓帧前等 in-flight fence；`setVsync` 同值直接返回避免空重建。
- Vulkan 交换链 image view 双重释放（手写 `vkDestroyImageView` 与 raii 析构叠加）。
- 增量光照 1 级移除跳过导致边界少光（压测定位）。
- 联机：掉落物拾取在正上方差 0.02 格拾不起（半径 1.6→1.8）；客户端断开后 pump 使用已释放通道；
  服务端边遍历边删容器；晚加入拿不到在线名单。
- 存档：`--frames 1` 早退时存档目录为空串、`blocks.bin` 条目长度算错、`FileWriter` 目录不存在。
- 其余：Linux `-fno-exceptions` 下 `try/catch` 编译失败、Windows 盘符路径判断在 Linux 误判、
  `sccache` 挂起导致构建假失败、`--help` 文本跨行写坏等。

### 安全

- 无。

### 预编译包

Windows x64：`mycraft-v0.5.0-win64.zip`（`mycraft.exe` + `mycraft-server.exe` + assets + 文档，
解压即玩；Vulkan 需要系统 Vulkan loader，没有则自动用 OpenGL）。
Linux/macOS 请自行构建（见 `docs/PLATFORMS.md` 与 `scripts/package.sh`）。

## [0.4.0] 及更早

v0.4.0 的发布说明见 GitHub Release；更早版本记录见 git 历史。
