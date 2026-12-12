# 平台支持

本文件说明 Mycraft 的构建目标、依赖与各平台状态。**只在 Windows 与 WSL Linux 上实际构建/测试过**；
macOS 的预设与代码分支已就位但未验证；下表如实标注。

## 链接策略（发布用的就是这套）

- **除 libc 外全部静态**：第三方库（SDL3、glm、nlohmann、VMA）用 vcpkg 静态三元组编成 `.lib`/`.a`；
  Windows 的 MSVC CRT 也静态（`x64-windows-static`），客户端/服务端不依赖 VC++ 运行库。Vulkan loader（`vulkan-1.dll` / `libvulkan.so.1`）是系统运行时组件，Windows 侧用 `/DELAYLOAD` + 运行期探测，缺失时优雅降级到 OpenGL。
- Linux 有两种发布物：
  - `x64-linux-static`：静态第三方库 + libstdc++/libgcc，**libc 仍是 glibc**（构建机与运行机 glibc 版本需兼容）。
  - `x64-linux-musl-static`：musl 工具链编译，**完全静态**（libc 一起静态），产物不依赖任何 glibc 符号，
    拷到任意发行版都能跑。发布 Linux 二进制首选这个。
- 脚本只打 **Release** 产物；`RelWithDebInfo` 只用于本地调试，不参与打包。

## 状态

| 平台 | 预设 | 客户端 | 服务端 | 测试 | 状态 |
|---|---|---|---|---|---|
| Windows x64 (clang-cl) | `windows-clang` | ✅ | ✅ | `ctest` 14/14 | 已验证（全静态 `x64-windows-static`） |
| Windows x64 (MSVC) | `windows-msvc` | ✅ | ✅ | 同上 | 预设保留 |
| Linux x64 (GCC 13+) | `linux-gcc` | ✅ | ✅ | 已接入 | WSL(Ubuntu 24.04) 验证构建 + `ctest` 14/14（glibc 静态三方库） |
| Linux x64 (Clang 17+) | `linux-clang` | ✅ | ✅ | 已接入 | WSL + Clang 23.1.8：构建 149 目标、`ctest` 14/14、Vulkan 客户端截图通过（`/tmp/linux.png`，169 KB）；WSL 默认无 NVIDIA ICD，实际跑的是 llvmpipe（可用 GPU 需手动安装 ICD，见下） |
| Linux x64 musl（完全静态） | `linux-musl` | 已接入 | 已接入 | 已接入 | 需 `musl-tools` 或 `MUSL_CROSS_ROOT`，未在本机验证 |
| macOS arm64 (AppleClang, 需 MoltenVK) | `macos-appleclang` | 仅 Vulkan | 已接入 | 已接入 | 未验证（无 CI） |
| Windows x64 (MinGW) | `windows-mingw` | ⚠️ | ⚠️ | — | 预设保留，未验证 |

## 共同前置

- **CMake ≥ 3.25**（`CMakePresets.json` 是 version 6）+ **Ninja**
- **vcpkg**（`VCPKG_ROOT` 指向它；依赖见 `vcpkg.json`，特性 image/graphics-gl/graphics-vk/net）
- **C++23 标准库**：代码用了 `std::expected`、`std::format` 等
  - Linux 需要 **GCC 13+** 或 **Clang 17+（配 libc++ 17+）**
  - macOS 需要 Xcode 15+ 的 AppleClang
- **Vulkan SDK（含 DXC 与 SPIRV-Cross）**：着色器源是 HLSL，构建时 `dxc` 出 SPIR-V、`spirv-cross` 转 GLSL。
  LunarG SDK 自带这两个工具；不在 PATH 上时设置 `VULKAN_SDK` 或传 `-DMC_DXC_EXECUTABLE=`/`-DMC_SPIRV_CROSS_EXECUTABLE=`。
- **musl（仅 Linux 全静态发布）**：`apt install musl-tools`，或设 `MUSL_CROSS_ROOT` 指向 musl-cross 安装目录。

## 命令

### Windows

```powershell
cmake --preset windows-clang
cmake --build build\clang --config Release --target mycraft mycraft-server --parallel 1
ctest --test-dir build\clang -C Release --output-on-failure
.\scripts\package.ps1            # dist\mycraft-v<版本>-win64.zip（Release）
```

### Linux（glibc，三方库静态）

```sh
export VCPKG_ROOT=$HOME/dev/vcpkg
cmake --preset linux-clang
cmake --build build/clang --config Release --target mycraft mycraft-server
ctest --test-dir build/clang -C Release --output-on-failure
./scripts/package.sh build/clang Release
```

### Linux（musl，完全静态）

```sh
sudo apt install musl-tools                  # 提供 musl-gcc/musl-g++
cmake --preset linux-musl
cmake --build build/musl --config Release --target mycraft mycraft-server
ctest --test-dir build/musl -C Release --output-on-failure
./scripts/package.sh build/musl Release
file build/musl/Release/mycraft              # 应为 "statically linked"
```

### macOS

```sh
export VCPKG_ROOT=$HOME/vcpkg
export VULKAN_SDK=$HOME/VulkanSDK/<版本>/macOS
cmake --preset macos-appleclang
cmake --build build/appleclang --config Release --target mycraft mycraft-server
ctest --test-dir build/appleclang -C Release --output-on-failure
./scripts/package.sh build/appleclang Release
```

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