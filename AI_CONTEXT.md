# AI_CONTEXT — Mycraft 现状（2026-12-12）

## 项目坐标

- 仓库：`C:\Dev\projects\mycraft`，分支 `dev`；最新提交用 `git log -1 --oneline` 看（本文件不钉死 hash，免得每次提交都要改一次）。
- 引擎目录 `mycraft/`（命名空间 `mc`），游戏目录 `mycraft-game/`。
- 版本：根 `CMakeLists.txt`、`README.md`、`CHANGELOG.md` 为 **0.5.0**；打包用 `.\scripts\package.ps1`（版本从根 CMakeLists 解析，只带 `mycraft.exe` + DLL + `assets/`，产物 `dist\mycraft-v<版本>-win64.zip`）。
- 构建：`cmake --build build\clang --config RelWithDebInfo --target mycraft`；预设 `windows-clang` 与 `windows-clang-headless`（后者不需要 Vulkan SDK / GPU）。
- 工具链：CMake 4.4.4、Ninja、clang-cl 23.1.7 + clang-tidy/format、Vulkan SDK 1.4.363.1（`dxc.exe`/`spirv-cross.exe`）、sccache、vcpkg（`C:\Dev\vcpkg`）。
- 依赖里没有 `libiconv`：iconv 曾经按"SDL3 的底层依赖"防御性链接，但 SDL3 端口与引擎源码都不用它；`mc-core` 改成 `find_package(Iconv QUIET)` 可选链接（系统里有就链，没有也不影响）。

## 引擎（v0.5，重写完成）

公开头 13 个：`core.hpp`、`platform.hpp`、`window.hpp`、`rhi.hpp`、`scene.hpp`、`asset.hpp`、`gltf.hpp`、`imgui.hpp`、`imgui_renderer.hpp`、`ecs.hpp`、`data.hpp`、`main.hpp`、`net.hpp`。
模块开关 `MC_ENABLE_{WINDOW,IMGUI,RHI_GL,RHI_VK,NET}`，聚合 target `mc` / `mc-headless`。

关键约定：
- 裁剪空间按 **D3D**：Y 向下、深度 [0,1]；GL 后端用 `glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE)`，且 `glScissor`/`glViewport` 自己换算 y。
- 贴图恒为 2D 数组；着色器一律 HLSL → DXC → SPIR-V（GL 再经 SPIRV-Cross 转 GLSL 文本）。
- 绑定：set0 uniform、set1 采样器、set2 SSBO，`globalBinding = set*16 + binding`；push constant 走 UBO binding 2（GL）。
- 后端用静态注册表分发（`detail::registerBackend`），`mc-rhi` 以 `WHOLE_ARCHIVE` 聚合。
- 数学用 **glm**（`GLM_FORCE_DEPTH_ZERO_TO_ONE` 由 `mc-core` PUBLIC 定义），引擎只保留 `mc::makePerspective`。
- `IDevice::captureFrame()`（GL/VK 都已实现；VK 为了同步读回会把当前帧提前提交，调用后只该接着调 `endFrame()`）与 `--screenshot` 是调试画面的主要手段。

## 游戏（R7 绞杀式移植，进度）

`mycraft`（`mycraft-game/src/app.cpp`）只链 `mc`，是新的客户端；旧的 `mycraft.exe` 仍跑旧引擎，等 R7-4 收尾时删。

已完成：主菜单/世界选择/设置四页签（`game/ui/Ui.{h,cpp}`）、地形网格化（`world/ChunkMesher`，面剔除 + 精灵 + 水体）、图集与地形着色器、AO、天光（列扫描定 15 段，BFS 用世界坐标跨区块）、方块光（`luminance` 种子 BFS + 暖色）、挖放方块（`world/Raycast`）、第一人称移动与流式加载、视距与流式半径解耦（设置里的 `render_distance` 只决定"画多远"，数据多留 `kStreamMargin = 2` 圈给网格化与走动）、玩家存档（`player.json` 存坐标/朝向/飞行/快捷栏/背包；世界选择页进入世界时读档，返回菜单与退出时写回；`--play` 不带 `--world` 的临时世界不读写档案，保证截图/自测出生点固定）、方块改动持久化（`saves/<id>/blocks.bin` 只存玩家改过的格子——12 字节头 + 每格 16 字节，先写 `.tmp` 再改名；进世界按种子重生成后按坐标写回再算光；返回菜单/切世界/退出与每 10 秒自动落盘，临时世界不落盘）、水面动画（`water.frag` 用 push constant 的 `time.x` 做 UV 正弦扰动 + 恒定漂移 + 高光微闪；时间由 `TerrainView::addPackets` 每帧传入，`--time` 可指定起始相位）、增量光照（`setBlock` 不再整块重算，改成 MC 式加/减 BFS：拆掉方块时被光线覆盖的邻居降 0 并继续挖、挖开方块时拉取邻居光再扩散；天光按列维护 15 段起点、方块光只写 `r` 通道；`propagateChunkBorders` 在新区块生成时只补四条边，网格重建按 touched 区块推进）、背包与暂停菜单（`E` 开关背包、`Esc` 暂停/关闭背包、滚轮与数字键切快捷栏、放置从 `state.inventory[hotbar_index]` 取方块；HUD 的坐标/朝向/命中方块/区块数由 `app.cpp` 每帧同步，`has_local_player` 置真）、掉落物与手持方块（`game/entity/EntityWorld`：挖掉方块生成、重力/落地/摩擦、0.25s 后按 `ItemStack` 规则叠进快捷栏或背包、300s 消失；`Q` 丢出 1 个、`Shift/Ctrl+Q` 丢整组，带视线方向初速；渲染走 `TerrainView::addItemBoxes` 的每帧动态缓冲，复用地形管线与图集——`ItemBox::transform` 是模型矩阵，掉落物为 `translate*scale(0.25)`，手持方块为 `projection*hand` 配单位 push constant，钉在相机右下角）；纯物品（猪排/木棍）没有方块贴图，改用 `world/ItemDropRenderer` 的白贴图小立方体 + tint 颜色绘制、昼夜天空（`world/Sky.{h,cpp}` 只算时间（一天 300s，起点 8:00）与太阳方向/昼夜系数，`world/SkyRenderer` 用全屏三角形 + 80 字节 push constant（`inv_view_projection` + 相机位置 + 时间）画天穹，颜色/辉光/日盘/星空公式与旧 `sky.frag` 一致；天空 pass 在 world pass 之前、由它清颜色，world pass 只清深度；HUD 的 Time 已接 `state.time_of_day`，`--tod H` 指定起始时刻）、glTF 2.0 模型加载器（`asset` 层 `gltf.hpp`/`gltf.cpp`：GLB 头/长度校验、JSON+BIN/外部 .bin/data URI、buffer/bufferView/accessor 越界与归一化、节点 TRS、材质与纹理解码；坏输入一律 `Expected` 错误不崩；`mc-test-gltf` 8 用例覆盖成功、动画采样与截断/越界路径）、区块生成线程化（`TerrainWorld::setAsyncGeneration`：`ensureAround` 只排队，工作线程用 const 生成器生成；主线程每帧 `pumpGeneration(max 2 块)` 套覆盖层、算光照、接边界光后交给 `TerrainView::sync` 建网格；工作线程只读生成器，区块表与光照仍只在主线程改，默认同步以便自测/截图）、模型渲染（`world/ModelRenderer`：节点世界矩阵、每 primitive 一对顶点/索引缓冲、复用 `TerrainVertex` 布局、`model` 管线 128 字节 push constant（`view_projection * model`），猪用 `textures/entity/pig_temperature.png`；Vulkan 描述符集曾写成 `space0` 导致驱动忙等挂死，必须与 terrain 一致用 `space1`）、模型动画（`gltf.hpp` 的 `GltfAnimation`/`sampleAnimation`/`mergeAnimations`：LINEAR 用 slerp/lerp、STEP 取前键、CUBICSPLINE 跳过；`ModelRenderer::addAnimatedInstances` 按父链合成每帧节点世界矩阵；猪的 4 条腿动画合并成 Walk 循环，`--anim S` 指定起始相位）、猪的行走 AI（`game/entity/PigWorld`：Idle/Walk 状态机、±10 格随机目标、重力/逐轴碰撞/1.05 格净空起跳，参数与旧 `PigAISystem`/`PhysicsSystem` 一致；出生点附近生成 3 只，`spawn_on_ground` 在同高度 ±2 格内找平地，走动时才推进动画（联机时客户端不跑 AI，只镜像 host 的猪）；战斗：左键优先打猪（AABB 拾取），3 血、受击闪红 0.35 秒并击退，死亡掉 1 个猪排（`data/items/porkchop.json`，`--hit-pig N` 调试））、联机（`game/net/Protocol.h`：1 字节类型 + 小端字段、协议版本 1、截断输入一律 `Expected` 拒绝；`NetServer`/`NetClient` 在主线程 0ms 轮询不建线程，host 权威——客户端只发 `BlockEditRequest`，收到 `BlockEdit` 回显才写世界，host 本地写完后广播；玩家状态 20Hz 广播，掉落物也是 host 权威——挖/丢产生的 ItemSpawn 由 host 广播、客户端只发拾取/丢出请求，确认后回 ItemTaken，晚加入者补发当前全部掉落物；猪也由 host 权威——host 分配 id 并广播 PigSpawn、每 0.1 秒发 PigState（位置/朝向）、被击杀广播 PigDespawn，客户端不跑本地猪 AI，只镜像位置并在本地推进走路相位；两边用同一种子各自生成世界，连上后落成 `saves/net_seed<seed>`；`world/PlayerRenderer` 用 `player.png` 盒子模型画远端玩家，模型管线 128B push、最近邻皮肤）、按键补齐（`F3` 调试 HUD、`F11` 全屏；挖/放时手持方块有 0.12 格的正弦挥动，按 4 段/秒收回去；设置→Controls 可改 10 个动作的键位，动作名与旧 `kGameActions` 对齐，存 `settings.json` 的 `bindings`，点按钮后按新键即时生效并落盘）、物品图标（`app.cpp` 的 `buildBlockIconSheet` 把每个方块顶面贴图拼成 16px 格子、16 列的图标表，按 `data.CollectTileTints()` 施加与图集相同的 tint，`Ui.cpp` 的快捷栏/背包/手持物品统一用 `DrawItemIcon` 画；图标表走 ImGui 1.93 动态纹理协议，引擎额外提供 `mc::imgui::registerUserTexture/unregisterUserTexture` 包装 `ImGui::RegisterUserTexture`——直接塞 `PlatformIO.Textures` 会在每帧被清空）。- LOD 远景（`game/world/LodMath.h` + `LodRenderer.{h,cpp}` + `lod.vert/frag.hlsl`）：按旧 `LODManager` 的环带规则把视距外切到 `lod_render_distance`，第 L 级按 `2^L` 采样、单元宽 `2^(L-1)` 区块，主线程每帧最多建 8 个单元（不建线程池）；单元用 9×9 高度采样、顶面必发 + 相邻更低/水面/边界才发侧面并下垂 20 格裙边，高度决定贴图（水/≥64 沙/草地/石/雪），共用图集与 80 字节 push constant（`--fly` 便于俯瞰调试）。设置里的 LOD 勾选与距离已解灰并真正生效。画质设置（设置页的 AO 强度、mipmap 级数、各向异性都真正生效：AO 走地形 96 字节 push constant 的 `params.x`，0 = 关闭、1 = 最强；mipmap 会重建图集纹理（16px 图集最多 5 级，0..4 存的是额外级数）；各向异性开启时 `SamplerDesc::anisotropy` 取 2/4/8/16×，关闭时 1×）。VSync 可运行时切换（`IDevice::setVsync`：GL 改交换间隔、Vulkan 重建交换链并优先用 MAILBOX/IMMEDIATE，失败回滚复选框；为避免帧中途换交换链/换图集，设置在下一帧 `beginFrame` 之前统一应用）；全屏勾选即调用 `SDL_SetWindowFullscreen` 并随设置落盘，F11 切换会同步设置页目标值。

调试开关：`--play --headless --vulkan --tp x y z --look yaw pitch --seed N --world ID --dig --place --drop-test --shaft --pool --spin --time S --anim S --tod H --verify-light --light-stress N --paused --inventory --player-list --hit-pig N --spawn-item NAME --fly --host [PORT] --connect HOST[:PORT] --name NAME --port N --frames N --screenshot/--screenshot-frame --log-frames`。
`--world ID` 按 `saves/ID/level.json` 打开世界并读 `player.json`；不带 `--world` 时 `--play` 是无档案的临时世界。
`--paused` / `--inventory` 让 `--play` 以暂停菜单/背包打开的状态启动（headless 按不了键，用它们给两个面板截图）。

## 已知问题 / 下一步

1. ~~视距与流式半径未解耦~~（已解耦：`--view`/`--radius` 分开，设置滑块实时生效；渲染仍是整圈全精度提交，视锥与距离靠 `ViewCull`）。
2. ~~玩家存档（坐标/朝向/背包）未做~~（已做：`saves/<id>/player.json`，菜单进世界读档、返回菜单/退出写回；背包目前只序列化 `type+count`，因为游戏还没有物品玩法，读档时用 `RefreshItemStackComponents` 重灌组件表）。
2.1 ~~方块改动不落盘（退出重进恢复原样）~~（已做：`saves/<id>/blocks.bin` 覆盖层，见 `game/world/TerrainWorld` 的 `edits()/setEdits()/revision()`；`mc-test-world` 覆盖挖一格→重载→还原、去重、trim 后重生成等契约。仍是"覆盖层 + 按 seed 重生成"，没有区块持久化）。
3. ~~水面是静态第 0 帧，未做动画~~（已做：仍取 `water_still.png` 的第 0 帧，动画靠 `water.frag` 里的 UV 扰动/漂移/高光，不换帧；时间经 push constant 传入，`--time` 可复现同一相位）。
4. ~~Vulkan 的 `captureFrame` 未实现~~（已做：交换链加 `TRANSFER_SRC_BIT`，抓取时 PRESENT→TRANSFER_SRC→拷贝到 CPU 可见缓冲→转回 PRESENT，提交后用围栏等 GPU 落盘；`endFrame()` 通过 `m_frame_submitted` 跳过重复提交，只做 present。交换链通常是 BGRA，读回时换序成 RGBA 并把行序翻转成 GL 的"从下往上"，两个后端的 PNG 截图现在一致）。Vulkan 后端已全部改用 Vulkan-Hpp（`vk::raii` + `std::expected`，创建失败不再走异常），volk 已移除（dispatcher 直接初始化），loader 在 Windows 上 `DELAYLOAD` + 运行期探测。
5. ~~光照用简化模型（无 section 分块、无增量增删）~~（已做：增量加/减 BFS，`setBlock` 只动受影响的光网；存储仍是区块整列数组、不是 MC 的 section 稀疏表，留到需要省内存时再拆；`--verify-light` 可把当前光照与"从方块数据全量重做"逐格对比，`--light-stress N` 随机挖放 N 次（每次还原）专压加/减两个方向，配合 `--verify-light` 逐次校验）。
6. 下一步（补齐后再评估 0.5.0，逐项对比与删除清单见 `docs/RELEASE_0.5.0.md`）：更多实体与生物行为（猪已能随机走动、受击掉血并被击杀掉落猪排；还没有寻路/繁殖/其它生物）、音频（旧客户端其实没有音频，不算差距）、合成与物品玩法、旧引擎与旧客户端清理（`mycraft-android` 也指向旧源码，需要一并处理）。文档方面 `README.md`/`CHANGELOG.md`/`scripts/package.ps1`/`.vscode/launch.json` 已按 `mycraft` 重写；`docs/DEVELOPMENT.md` 与 `docs/ENGINE_API.md` 里仍夹着旧引擎内容，等旧代码删掉时统一重写。

## 平台验证

- Windows：`windows-clang` + `x64-windows-static`（Release，静态 CRT）验证构建、`ctest` 14/14、smoke GL/VK。
- Linux（WSL2 Ubuntu 24.04）：`linux-clang`（Clang 23.1.8、静态三方库）构建 149 目标、`ctest -C Debug` 14/14、
  `mycraft --vulkan --frames 8` 产出 `/tmp/linux.png`（169 KB）。WSL 默认没有 NVIDIA ICD，实际是 llvmpipe 软渲染；
  要用 5060 需把 `/usr/lib/wsl/lib` 的驱动文件手动登记成 `/usr/share/vulkan/icd.d/nvidia_icd.json`。
  `scripts/wsl-verify.sh` 可一键复验（rsync → configure → build → ctest → 截图）。

## 规矩

- `docs/ENGINE_API.md` 抄引擎 API，`docs/DEVELOPMENT.md` 写"怎么按顺序用"（旧的 `docs/IMPLEMENTATION_STATUS.md` 已不存在，别按它找进度）。
- 命名：类型大驼峰、方法小驼峰、变量下划线；类成员 `m_`；常量 `k` 前缀。
- clang-tidy 已接入（`bugprone-*`/`performance-*` 是错误），**不要全量 `--fix`**，只对单检查单文件跑。