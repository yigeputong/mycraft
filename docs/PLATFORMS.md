# 平台支持

本文件说明 Mycraft 的构建目标、依赖与各平台状态。**本轮只在 Windows 上实际构建/测试过**；Linux 与 macOS 是可选平台，由使用者在本机自行选择发行版/工具链验证，仓库不要求 WSL 或某个特定发行版，也不把它们当作 Windows 验收门槛。macOS 的预设与代码分支已就位但未验证；下表如实标注。

## 链接策略（Windows 发布边界）

- **Windows 发布物是真正的共享引擎边界**：`MyCraft.dll` 把启用的全部引擎静态归档（core/data/net/window/imgui/rhi/ui/asset）以及静态编入的 SDL3、SDL3_net、imgui 合成一个 DLL；`MyCraftGame.exe` / `MyCraftGameServer.exe` 是薄壳，只导入 `MyCraft.dll`、系统 DLL 与 MSVC 运行库 DLL，不再把第二份引擎或 SDL/imgui 静态复制进 exe。
- **第三方库本身仍静态编入 DLL，但 MSVC CRT 动态链接**：Windows 预设使用 vcpkg 三元组 `x64-windows-static-md`，并设置 `CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>DLL`（`/MD`）。不使用 `/MT`：exe 与 DLL 各有 CRT 堆，跨边界传递或分配/释放 STL 对象不安全。代价是目标机需已安装对应的 MSVC x64 运行库（VCRUNTIME140 等），发布包**不**夹带运行库 DLL。Vulkan loader（`vulkan-1.dll`）仍是系统运行时组件，用 `/DELAYLOAD` + 运行期探测，缺失时降级到 OpenGL。
- **Linux/macOS 仍沿用静态引擎路径**（`mc-runtime` 等价于 `mc`），没有实现同等的引擎共享库边界；`scripts/package.sh` 在这两个平台只归档两个入口二进制与 `assets/`，Windows/MSYS 才期望 `MyCraft.dll`。Linux 静态产物有 glibc 与 musl 两档（musl 未实测）。
- 打包脚本默认取 **Release** 配置，也可显式传 `-Configuration`/第二参数（例如本地调试用 `RelWithDebInfo`）；正式发布推荐 Release。

## 状态

共享 `CMakePresets.json` 只有三个平台默认 configure（`windows` / `linux` / `macos`），由 CMake 探测该平台默认编译器，没有显式工具链或 buildPresets。原有 15 个显式工具链/变体 configure 与 21 个旧 buildPresets 原样迁入本地 `CMakeUserPresets.json`（被忽略，不随仓库分发）；保留该文件时旧名与旧目录仍可用。

| 平台 / 工具链 | 预设（所在文件） | 默认二进制目录 | 状态 |
|---|---|---|---|
| Windows x64 默认 | `windows`（共享） | `build/windows` | CMake 探测，通常是 MSVC/cl；普通 PowerShell 可能需先进入 Visual Studio 开发环境。本轮未实际配置这条默认路径 |
| Windows x64 (clang-cl) | `windows-clang`（本地显式） | `build/clang` | ✅ 本轮已验证：`x64-windows-static-md` + 动态 CRT、真 `MyCraft.dll`、clean 构建 0 warning、`ctest` 22/22、GL/VK smoke 与发布包回读通过（RelWithDebInfo）；默认 Release 运行时也已重建并从解压后的包独立启动 |
| Windows x64 (MSVC) | `windows-msvc`、`windows-msvc-asan`（本地显式） | `build/msvc`、`build/msvc-asan` | 预设仅迁移保留，本轮未验证 |
| Windows x64 headless | `windows-clang-headless`（本地显式） | `build/clang-headless` | 预设仅迁移保留，本轮未验证 |
| Windows x64 (MinGW) | `windows-mingw`（本地显式） | `build/mingw` | 预设仅迁移保留，未验证 |
| Linux x64 默认 | `linux`（共享） | `build/linux` | CMake 探测，通常 GCC；本轮未实测，由使用者在自己的发行版验证 |
| Linux x64 显式变体 | `linux-gcc`、`linux-gcc-asan`、`linux-gcc-tsan`、`linux-clang`、`linux-musl`（本地显式） | `build/gcc`、`build/gcc-asan`、`build/gcc-tsan`、`build/clang`、`build/musl` | 预设仅迁移保留，本轮未实测；musl 需 `musl-tools` 或 `MUSL_CROSS_ROOT` |
| macOS arm64 (AppleClang，需 MoltenVK) | `macos`（共享）；`macos-appleclang` 及 debug/relwithdebinfo/release 变体（本地显式） | `build/macos`、`build/appleclang*` | 未验证（无 CI）；OpenGL 不可用，仅 Vulkan 后端 |

## 共同前置

- **CMake ≥ 3.25**（`CMakePresets.json` 是 version 6）+ **Ninja**
- **vcpkg**（`VCPKG_ROOT` 指向它；依赖见 `vcpkg.json`，特性 image/graphics-gl/graphics-vk/net）
- **C++23 标准库**：代码用了 `std::expected`、`std::format` 等
  - Linux 需要 **GCC 13+** 或 **Clang 17+（配 libc++ 17+）**
  - macOS 需要 Xcode 15+ 的 AppleClang
- **Vulkan SDK（含 DXC 与 SPIRV-Cross）**：着色器源是 HLSL，构建时 `dxc` 出 SPIR-V、`spirv-cross` 转 GLSL。
  LunarG SDK 自带这两个工具；不在 PATH 上时设置 `VULKAN_SDK` 或传 `-DMC_DXC_EXECUTABLE=`/`-DMC_SPIRV_CROSS_EXECUTABLE=`。
- **musl（仅 Linux 全静态发布）**：安装 `musl-tools`，或设 `MUSL_CROSS_ROOT` 指向 musl-cross 安装目录。

## 命令

### Windows（共享默认，CMake 探测编译器）

Windows 默认通常是 MSVC/cl；普通 PowerShell 可能找不到 `cl`，先进入 Visual Studio 的 Developer PowerShell 或对应开发环境。

```powershell
cmake --preset windows
cmake --build build\windows --config Release --target mycraft mycraft-server --parallel 1
ctest --test-dir build\windows -C Release --output-on-failure
.\scripts\package.ps1 -BuildDir build\windows   # dist\mycraft-v<版本>-win64.zip（Release）
```

### Windows（本地显式工具链）

需要仓库根的本地 `CMakeUserPresets.json`；它不随仓库分发，旧预设名与原目录照常解析。本机验收用下面这条 clang-cl 路径（测试在 RelWithDebInfo 下跑，最终打包验证用默认的 Release）：

```powershell
cmake --preset windows-clang
cmake --build build\clang --config RelWithDebInfo --clean-first --parallel 1
ctest --test-dir build\clang -C RelWithDebInfo --output-on-failure
cmake --build build\clang --config Release --target mycraft mycraft-server --parallel 1
.\scripts\package.ps1   # 脚本默认 BuildDir = build\clang（Release）
```

ASan、headless、MSVC、MinGW 等变体仍用本地文件里的原名（如 `windows-clang-asan`、`windows-clang-headless`、`windows-msvc`、`windows-mingw`），旧 buildPresets 也全部保留（如 `cmake --build --preset windows-clang-release`）。

Windows 构建产物在 `<BuildDir>/<Config>/`：`MyCraftGame.exe`、`MyCraftGameServer.exe`、`MyCraft.dll` 与 `assets/`。`scripts/package.ps1` 只把 `assets/` 和三个二进制复制到 staging（不碰旧名 exe、`.lib`、`.pdb`、文档或额外 DLL），校验顶层严格相等后压缩；zip 根就是这四项，没有外层版本目录。

### Linux（共享默认，CMake 探测编译器，通常 GCC）

```sh
export VCPKG_ROOT=$HOME/dev/vcpkg
cmake --preset linux
cmake --build build/linux --config Release --target mycraft mycraft-server
ctest --test-dir build/linux -C Release --output-on-failure
./scripts/package.sh build/linux Release
```

### Linux（本地显式变体）

显式工具链/ASan/TSan 等预设只在本机 `CMakeUserPresets.json`，例如 `linux-clang` → `build/clang`、`linux-gcc` → `build/gcc`、`linux-musl` → `build/musl`。

```sh
cmake --preset linux-clang
cmake --build build/clang --config Release --target mycraft mycraft-server
ctest --test-dir build/clang -C Release --output-on-failure
./scripts/package.sh build/clang Release
```

Linux 全静态发布（musl）需先准备 `musl-tools` 或 `MUSL_CROSS_ROOT`，再用本地 `linux-musl` 预设（目录 `build/musl`）：

```sh
cmake --preset linux-musl
cmake --build build/musl --config Release --target mycraft mycraft-server
ctest --test-dir build/musl -C Release --output-on-failure
./scripts/package.sh build/musl Release
file build/musl/Release/MyCraftGame         # 应为 "statically linked"
```

### macOS

```sh
export VCPKG_ROOT=$HOME/vcpkg
export VULKAN_SDK=$HOME/VulkanSDK/<版本>/macOS
cmake --preset macos
cmake --build build/macos --config Release --target mycraft mycraft-server
ctest --test-dir build/macos -C Release --output-on-failure
./scripts/package.sh build/macos Release
```

`macos` 由 CMake 探测 AppleClang；本机若保留本地预设文件，旧的 `macos-appleclang` 及 `-debug`/`-relwithdebinfo`/`-release` 变体仍可用，目录为 `build/appleclang*`。

以上 Linux/macOS 命令是使用说明，**本轮没有在这些平台实测**。两平台不生成 `MyCraft.dll`/`libMyCraft.so` 之类的引擎库：入口改名沿用 `OUTPUT_NAME`（`MyCraftGame`/`MyCraftGameServer`），但引擎仍静态链接，`package.sh` 只校验并打包两个入口与 `assets/`。

## 代码层面的可移植性约定

- 引擎只通过 SDL3 访问窗口/事件/文件系统/网络（`mc::executableDirectory()` 三平台都走 `SDL_GetBasePath`，
  并把 `\` 统一成 `/`）；Win32 头只在 `init.cpp` 里用 `_WIN32` 包住（DPI 感知）。
- 路径一律 `/` 拼接（`mc::pathJoin`），不写死盘符；帮助文本与资源名不带 `.exe`。
- 线程用 `std::thread`，CMake 的 `project_options` 传播 `Threads::Threads`（Linux 需要 `-pthread`）。
- 平台相关入口差异交给 `MyCraft/main.hpp`，业务侧只写普通 `int main`。

## macOS 的渲染限制

macOS 系统 OpenGL 最高 4.1，而引擎 GL 后端按 4.6 写，**所以 macOS 要用 Vulkan 后端**（SDL3 + MoltenVK）。
把 MoltenVK 的 `MoltenVK_icd.json` 放进 Vulkan loader 能找到的位置，然后 `--vulkan` 启动（或设置里 API=Vulkan）。

## 已知未覆盖

- **Android / iOS**：旧 Android 工程已删除；`mc-*` 目标可编成库，但没有移动端入口/触摸 UI/移动交换链适配。
- **CI**：没有流水线；"未验证"是字面意思。要真正保证，需要每个平台跑一次全量构建 + `ctest` + `mc-smoke --headless`。
