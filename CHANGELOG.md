# Changelog

## 0.5.0

- 跨平台：补 Threads::Threads、去 #elifdef、新增 macOS 预设与 scripts/package.sh，
  详细支持矩阵见 docs/PLATFORMS.md（Windows 已验证，Linux/macOS 待 CI）。 — 新引擎客户端（2026-12-11）

这一版把游戏迁到重写后的引擎上（`mycraft/` 的 `mce-*` 模块），并在本版删除旧引擎客户端、`mc-client`/`game-server` 与 `mycraft-android`。

### 引擎

- 新的分层引擎：`mce-core`（日志/文件/平台/时钟）、`mce-data`（方块/物品/语言加载）、`mce-window`、`mce-imgui`、`mce-rhi`（RHI 抽象 + OpenGL / Vulkan 双后端）、`mce-asset`（PNG/贴图/着色器）、`mce-ui`、`mce-net`。
- RHI 统一的资源/管线/push constant/读回约定（GL 用 UBO binding 2 模拟 push constant，Vulkan 用原生 push constant）。
- 场景渲染图 `RenderPacket` 合批/剔除/排序，GL 与 Vulkan 行为一致。
- `IDevice::captureFrame` 两个后端都实现（Vulkan 会提前提交本帧），`--screenshot` 可用。
- `--headless` 不再创建可见窗口；窗口创建、hidden、按帧截图、自动退出都支持。
- ImGui 渲染器（GL/VK 共用顶点格式），UI 框架与本地化字符串表。
- 单元测试：doctest + CTest，按模块拆分 `mc-test-*`；冒烟测试 `mc-smoke` 增加像素回读校验。

### 游戏（mycraft-next）

- 地形：分块生成、按视距流式加载/卸载、与渲染半径解耦（`--radius`/`--view`）。
- 光照：MC 语义的增量加/减 BFS、跨区块传播、`--verify-light` 全量对拍、`--light-stress` 压测。
- 水面动画：时间驱动 UV 扰动与高光。
- 玩法：破坏/放置、快捷栏、背包（E）、暂停菜单（Esc）、HUD（坐标/命中方块/区块数）。
- 存档：`saves/<id>/level.json` + `player.json` + `blocks.bin`（方块改动覆盖层，返回菜单/切世界/退出时落盘，每 10 秒自动保存）。
- 掉落物：破坏方块生成、重力/碰撞、延迟拾取、同类先叠、超时消失；`Q` 丢出（`Shift/Ctrl+Q` 丢整组）。
- 手持方块：选中的方块画在视角右下角，随快捷栏切换。
- 联机：0.5.0 为单机版，连接弹窗标灰并写明原因。
- 调试：`--help` 列出全部开关，未知参数给出警告。

## 0.4.0 及更早

更早的旧引擎版本已删除，记录见 git 历史。
