# 平台支持

本文件说明 Mycraft 0.5.0 的构建目标、依赖与各平台状态。**只有 Windows 在本仓库里被实际构建/测试过**，
Linux 与 macOS 的 CMake 预设、代码分支已就位，但尚未在 CI 上验证；下表如实标注。

## 状态

| 平台 | 预设 | 客户端 | 服务端 | 测试 | 状态 |
|---|---|---|---|---|---|
| Windows x64 (clang-cl) | `windows-clang` | ✅ | ✅ | `ctest` 14/14 | 已验证（日常开发用） |
| Windows x64 (MSVC) | `windows-msvc` | ✅ | ✅ | 同上 | 预设保留，未每次跑 |
| Windows x64 (MinGW) | `windows-mingw` | ⚠️ | ⚠️ | — | 预设保留，未验证 |
| Linux x64 (GCC 13+) | `linux-gcc` | 已接入 | 已接入 | 已接入 | 未验证（无 CI） |
| Linux x64 (Clang 17+) | `linux-clang` | 已接入 | 已接入 | 已接入 | 未验证（无 CI） |
| macOS arm64 (AppleClang, 需 MoltenVK) | `macos-appleclang` | 仅 Vulkan | 已接入 | 已接入 | 未验证（无 CI） |

## 共同前置

- **CMake ≥ 3.25**（`CMakePresets.json` 是 version 6）+ **Ninja**
- **vcpkg**（`VCPKG_ROOT` 指向它；依赖见 `vcpkg.json`，特性 image/graphics-gl/graphics-vk/net）
- **C++23 标准库**：代码用了 `std::expected`、`std::format`、`#elif defined` 等
  - Linux 需要 **GCC 13+** 或 **Clang 17+（配 libc++ 17+）**
  - macOS 需要 Xcode 15+ 的 AppleClang（`std::expected`/`<format>` 已可用）
- **Vulkan SDK（含 DXC 与 SPIRV-Cross）**：着色器源是 HLSL，构建时用 `dxc` 出 SPIR-V、
  再用 `spirv-cross` 转 GLSL。LunarG SDK 三个平台都自带这两个工具；不在 PATH 上时设置
  `VULKAN_SDK`，或直接传 `-DMC_DXC_EXECUTABLE=... -DMC_SPIRV_CROSS_EXECUTABLE=...`。
  只构建引擎（`-DMYCRAFT_BUILD_GAME=OFF`）时不需要它们。

## 命令

### Windows

```powershell
cmake --preset windows-clang
cmake --build build\clang --config RelWithDebInfo --target mycraft-next mycraft-server --parallel 1
ctest --test-dir build\clang -C RelWithDebInfo --output-on-failure
.\scripts\package.ps1            # dist\mycraft-v<版本>-win64.zip
```

### Linux

```sh
export VCPKG_ROOT=$HOME/vcpkg
cmake --preset linux-gcc                       # 或 linux-clang
cmake --build build/linux-gcc --config RelWithDebInfo --target mycraft-next mycraft-server
ctest --test-dir build/linux-gcc -C RelWithDebInfo --output-on-failure
./scripts/package.sh build/linux-gcc            # dist/mycraft-v<版本>-linux-<arch>.tar.gz
```

### macOS

```sh
export VCPKG_ROOT=$HOME/vcpkg
export VULKAN_SDK=$HOME/VulkanSDK/<版本>/macOS   # 提供 dxc / spirv-cross
cmake --preset macos-appleclang
cmake --build build/appleclang --config RelWithDebInfo --target mycraft-next mycraft-server
ctest --test-dir build/appleclang -C RelWithDebInfo --output-on-failure
./scripts/package.sh build/appleclang           # dist/mycraft-v<版本>-macos-<arch>.tar.gz
```

## 代码层面的可移植性约定

- 引擎只通过 SDL3 访问窗口/事件/文件系统/网络（`mc::executableDirectory()` 在三个平台都经
  `SDL_GetBasePath`，并把 `\` 统一成 `/`）；Win32 头文件只在 `init.cpp` 里、用 `_WIN32` 包住
  （DPI 感知）；`file.cpp`/`log.cpp` 的 `_WIN32` 分支分别处理控制台编码与 UTF-8。
- 路径一律用 `/` 拼接（`mc::pathJoin`），不写死盘符；帮助文本、资源名都不带 `.exe`。
- 线程用 `std::thread`，CMake 已经 `find_package(Threads)` 并由 `project_options` 传播
  `Threads::Threads`（Linux 需要 `-pthread`）。
- 引擎/游戏不抛异常、不依赖 `#pragma comment`、不调用 Win32 Shell API。
- 平台相关入口差异交给 `MyCraft/main.hpp`（SDL 的入口包装），业务侧只写
  `int main(int argc, char* argv[])`。

'
## macOS 的渲染限制

macOS 的系统 OpenGL 最高只有 4.1，而引擎的 OpenGL 后端按 4.6 写（glad 4.6 函数集、glClipControl 等），
**所以在 macOS 上要用 Vulkan 后端**（SDL3 + MoltenVK 提供 `VK_KHR_portability_subset` 支持）。
具体做法：把 MoltenVK 的 `libMoltenVK.dylib`/`MoltenVK_icd.json` 放进 Vulkan loader 能找到的位置，
然后用 `--vulkan`（或设置里 API=Vulkan）启动。客户端默认 API 是 OpenGL，macOS 上首次启动可能失败，
需要在设置里切到 Vulkan，或直接用 `--vulkan`。

## 已知未覆盖'

- **Android / iOS**：旧引擎的 Android 工程已随 0.5.0 删除，新引擎的 `mce-*` 目标可以编成库，
  但没有移动端入口、触摸 UI 与 Vulkan 交换链的移动端适配。
- **CI**：目前没有 Linux/macOS 流水线，上表"未验证"即字面意思；要真正"保证"，需要各平台
  跑一次 `linux-gcc`/`macos-appleclang` 全量构建 + `ctest` + `mc-smoke --headless`。
