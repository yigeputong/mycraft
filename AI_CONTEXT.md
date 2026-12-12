# AI_CONTEXT — Mycraft 交接说明（2026-12-12）

> 新对话先读这份，再读 `AGENTS.md`。它取代之前的短版本，内容以仓库当前 HEAD 为准。

## 0. 一分钟上手

- 仓库：`C:\Dev\projects\mycraft`（Windows），WSL 副本 `~/dev/mycraft`（**不是 git 仓库**，靠 `scripts/wsl-verify.sh` 用 rsync 同步）。
- 分支 `dev`，HEAD `05e122c`（Vulkan-Hpp 收尾 + 文档 + wsl-verify 参数化），工作树应干净。
- 版本 `0.5.0`；没有打 tag（用户明确：先不打 tag，要打必须经用户确认，见 AGENTS）。
- 引擎 `mycraft/`（命名空间 `mc`，C++23，禁异常/RTTI），游戏 `mycraft-game/`；第三方全静态（Windows `x64-windows-static`，Linux `x64-linux-static`，musl `x64-linux-musl-static` 未实测）。

## 1. 构建 / 测试 / 运行

```powershell
# Windows（本机验证过的路径）
cmake --preset windows-clang            # Ninja Multi-Config，build\clang
cmake --build build\clang --config Release --parallel 1   # 不要并行 >1，clang-cl 会 OOM
ctest --test-dir build\clang -C Release --output-on-failure   # 14 项，必须带 -C
.\build\clang\Release\mycraft.exe --play --headless --frames 8 --screenshot shot.png
.\build\clang\Release\mc-smoke.exe --headless          # 另可 --vulkan
```

```bash
# WSL / Linux
wsl -d Ubuntu -- bash /mnt/c/Dev/projects/mycraft/scripts/wsl-verify.sh
# 脚本做的事：rsync → rm -rf build/clang → cmake --preset linux-clang → build --parallel 1 → ctest -C Debug → 跑客户端截图
```

- `--help` 里有全部调试开关（`--play --headless --vulkan --tp --look --seed --shaft --pool --dig --place --spin --screenshot/--screenshot-frame --log-frames --radius --view --walk --no-depth --find-water --assets --world --time --verify-light --light-stress --paused --inventory --hit-pig --spawn-item --frames --host --connect --name --port`）。
- 打包：`scripts/package.ps1` / `package.sh`，产物 `dist/mycraft-v<版本>-win64.zip`（只含 `mycraft.exe`、`mycraft-server.exe`、DLL、`assets/`、README/CHANGELOG）。
- 服务端：`mycraft-server.exe --world world_test --port 47811 --name Host`；客户端 `--play --connect 127.0.0.1`。主机模式 `--host` 仍保留（客户端兼任主机）。
- 没有 sccache 了（曾因 server 崩溃被移除）；需要 compiler launcher 时手动给 `-DMYCRAFT_COMPILER_LAUNCHER=...`。

## 2. 架构要点

- **引擎分层**：`mc-core`（log/file/platform/clock/init）、`mc-data`、`mc-net`、`mc-window`、`mc-imgui`、`mc-ui`、`mc-asset`、`mc-rhi` + `mc-rhi-impl`（池/句柄）、`mc-rhi-gl`、`mc-rhi-vk`；聚合目标 `mc`、`mc-headless`。
- **RHI**：`IDevice` 纯虚接口；Scene 层只依赖 `rhi.hpp` 的句柄（`BufferRef/TextureRef/PipelineRef/...` 带 generation）。Vulkan 已全量 Vulkan-Hpp RAII（instance/device/swapchain/VMA/命令池/描述符/同步对象/管线/采样器/视图/surface/submit/present），**volk 已删除**，Windows 用 `/DELAYLOAD:vulkan-1.dll` + 运行期探测；物理设备按独显优先，`MYCRAFT_VULKAN_GPU` 可覆盖。单次命令缓冲用栈式 owner（支持嵌套 begin）。
- **游戏**：`clientMain.cpp`（普通控制台 main）→ `GameApp`（`game/app/GameApp.hpp` + `GameRun.cpp` 实现：Create/initialize*/onEvent/update*/buildScene/submitRender/saveAndShutdown）；模块化文件有 `AppSettings/AppOptions/WorldStore/IconSheet/Pigs/WorldSession`。
- **渲染**：地形图集（16px、tint）、天空、LOD（8 区块单元、主线程每帧预算 8）、模型（glTF + 关键帧采样）、猪（盒模型+AI+受击/掉落）、玩家盒模型、手持方块、掉落物（方块走地形图集、纯物品用染色小方块）、物品图标（ImGui user texture）。
- **世界/存档**：地形按种子重生成；覆盖层 `saves/<id>/blocks.bin`（12B 头 + 每格 16B，`.tmp` 原子替换，10s 自动存）；玩家 `player.json`；旧 `changes.json` 首次打开自动导入。**没有区块级持久化**。
- **联机**：自研 v1 协议（1 字节类型 + 小端字段，`game/net/Protocol.h`）。host 权威：玩家状态 20Hz、方块编辑（距离校验、未加载区块客户端重试队列）、掉落物 spawn/despawn/拾取请求/回执、猪 spawn/state/despawn、加入时补发方块覆盖层+掉落物+猪；位置插值 + Tab 在线名单；无聊天、无世界快照以外的历史方块同步。
- **平台**：`mycraft/include/MyCraft/config.hpp` 是唯一允许平台/模块 `#if` 的地方（`kPlatformXxx`、`kEnableXxx` constexpr bool）；错误用 `std::expected<T, Error>`，不抛异常；公开接口用 `string_view/span`；`imgui.hpp`/`main.hpp` 是仅有的第三方暴露例外（`main.hpp` 已无 SDL）。

## 3. 已完成（按时间）

地形流式/视距解耦 → 增量光照（MC 式增减 BFS）→ 水面动画 → Vulkan captureFrame → 背包/暂停/HUD → 掉落物 → 水面/猪动画 → 猪 AI/受击掉落 → 联机（玩家/方块/掉落物/猪）→ F3/F11/挥手 → 物品图标 → LOD → AO/Mipmap/各向异性 → VSync/全屏热切换 → 按键绑定 → 昼夜天空 → 区块生成线程化 → GameApp 拆分 → 静态发布/UTF-8/异常关闭/宏收敛 → vk_raii 全量迁移 → Linux(WSL) 构建+测试+软渲染验证。

## 4. 已知问题 / 下一步（按优先级）

1. **性能**：GPU 剔除 + indirect（`indirect_buffer` 已就绪）；LOD 单元生成可移到后台；区块网格化仍在主线程。
2. **联机**：无聊天；远端玩家/猪无位置插值曲线（线性 mix）；`--host` 与 `mycraft-server` 逻辑重复，可抽公共 `ServerHost`。
3. **依赖**：`sdl3-image` 计划换 `stb_image`（丢 WebP/AVIF），减少需要编译的依赖。
4. **WSL GPU**：默认无 NVIDIA ICD，验证的是 llvmpipe；要 GPU 需手动登记 `/usr/lib/wsl/lib` 的 ICD。
5. 玩法/内容：更多生物、物品栏拖拽、合成；区块级持久化；音频。

## 5. 踩坑记录（都会再遇到）

- **clang 并行构建会 OOM 把宿主搞崩**：一律 `--parallel 1`。
- **PowerShell 多行替换不可靠**（CRLF、反引号）：改多行结构用 `edit`/整文件写；脚本里 `.Replace()` 失败是静默的。
- **`git status` 是唯一真相**：本会话多次出现"工具报成功但改动未落盘"，每次写文件后立刻查 `git status`。
- **ctest 必须 `-C <Config>`**（Ninja Multi-Config）；`mc-smoke` 单独跑。
- **headless 也要处理窗口**：`--screenshot` 用 `--frames` 让进程活够帧数；Vulkan 截图会提前提交本帧。
- **Edit 工具跨注释边界**会切掉 `/**`，改完读回确认。
- **AGENTS 新增**：git tag 创建/删除/移动/推送必须先问用户确认。
- 行尾：`.gitattributes` 强制 LF（`.ps1` 除外），CRLF 警告可忽略。

## 6. 关键决策（为什么）

- 自己写 glTF 解析而不是 assimp（体积/构建；只支持核心 2.0）。
- 禁异常/RTTI：`std::expected` + `nlohmann::JSON_NOEXCEPTION` + `accept()` 预校验；`std::format` 失败 terminate（可接受）。
- 全静态：用户要求"除 libc 外全静态"；Windows static CRT，Linux glibc/musl 两档。
- vk_raii 全量迁移并删 volk：句柄所有权清晰、少一层函数指针表；保留函数内即用即弃的裸 vk 调用（staging/barrier 宏）避免噪音。
- 服务端独立 `mycraft-server`（无窗口、`--host` 保留兼容）：方便线下专用服。
- 存档用 `blocks.bin` 覆盖层而非区块持久化：改动少、回放简单；旧 `changes.json` 自动迁移。

## 7. 常用检查命令

```powershell
git -C C:\Dev\projects\mycraft status --short
git -C C:\Dev\projects\mycraft log --oneline -5
ctest --test-dir C:\Dev\projects\mycraft\build\clang -C Release --parallel 1
& C:\Dev\projects\mycraft\build\clang\Release\mc-smoke.exe --headless
& C:\Dev\projects\mycraft\build\clang\Release\mc-smoke.exe --vulkan --headless
```
