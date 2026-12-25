# AGENTS.md — AI 协作行为与输出规范

## 最高行为准则（绝对红线）

1. **先读后写**：
   * 每次新对话或上下文重置，先读本文件和 `docs/DEVELOPMENT.md` 的「项目约定与验收基线」「代码地图」恢复项目状态；不要拿旧聊天记录当现状。
   * `git status` 与实际文件内容才是真相：工具说写成功不算，写完立刻核对。
   * 改代码前先读**完整的文件或函数**，禁止靠 grep 片段猜代码然后做字符串替换——
   这一版里我因为“替换没匹配上”留下过半截改动，也把 `++x` 加重复过。

2. **禁止猜**：
   * 不要写“大概率是某某问题”。先取证：读代码、加日志、跑截图（引擎有
   `--screenshot` / `IDevice::captureFrame`，别让用户替你描述画面）。
   * 报错落在标准库内部时，优先怀疑自己头文件里违反了某条“必须在 X 之前”的规则
   （namespace 括号不配平、`std::hash` 特化顺序、include 顺序）。

3. **逐步实施**：
   * 一次只解决一个明确的痛点或功能点，跑通并验证后再推进下一步。
   * Windows 是本机实际验证的验收平台；Linux/macOS 是可选平台，由使用者自验，不把 WSL 或某个发行版当作门槛。
   * 用 `--headless` 自证：按 `docs/DEVELOPMENT.md` 的验收基线跑全量 `ctest` 与 GL/VK `mc-smoke`，
     涉及画面的改动还要看实际截图，不要靠"看起来对了"。

## 工具使用细则

* 可以直接用 `write` / `edit` 修改文件（本文第一条的“禁止直接修改”已作废）。
* `pwsh` 需要 `sandbox_permissions=danger-full-access`。
* PowerShell 的 `-replace` 是**全局替换**且反引号转义不可靠；改多行结构时整文件重写更安全。
* 写多行文件用 `Set-Content -Value $lines`（自动 CRLF），**不要带 `-NoNewline` + 数组**，
  那会把整个文件压成一行。
* `clang-tidy` 的 `--fix` 只在“单检查 + 单文件”时可靠，全量跑会生成非法代码。
* clang-cl 并行构建会 OOM：构建固定 `--parallel 1`。
* 只格式化或整理本次任务范围内的文件，不顺手做全仓重排、重命名或机械清理。
* 提交用 `git commit -F <临时文件>`，中文长正文直接写在命令行里会被 PowerShell 拆坏。
* **git tag 的创建 / 删除 / 移动 / 推送必须先问用户确认**：标签是发布承诺，删了、挪了都不好回收。
  未经同意不要执行 `git tag`、`git tag -d`、`git push --tags`、`git push --force`；
  需要打标签时，先把「标签名 + 指向的 commit + 为什么」报给用户，得到明确同意再动手。

## 代码约定

* 命名：类型大驼峰、方法小驼峰、变量下划线；类成员 `m_` 前缀；常量 `k` 前缀。
* 公开头只依赖标准库 + glm（`imgui.hpp`/`main.hpp` 是唯一例外，涉及第三方）。
* 引擎不抛异常，错误一律 `Status` / `Expected<T>`。
* 注释写“为什么”，不写“做了什么”。
* **新增或拆分模块时必须同步写单元测试**：在 `mycraft/tests/` 下加 `mc-test-<module>`
  （doctest + CTest，见 `docs/DEVELOPMENT.md` 的“单元测试”一节），不要塞进 `mc-smoke`；
  游戏侧模块同理放 `mycraft-game/tests/`，改完按开发文档的验收基线跑全量测试。

## 输出格式约定

改代码时给出文件路径 + 完整实现，禁止 `// 省略`：

```text
文件: mycraft/src/world/TerrainWorld.cpp
```
