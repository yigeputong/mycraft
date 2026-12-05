/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryMain
 *
 * 程序入口点的平台适配。
 *
 * 引擎的其它公开头都不碰第三方库，只有这一个例外：它必须让编译器和平台看到
 * "真正的入口函数"。所以把它单独放一个头，并且**只在一个 .cpp 里包含它**——
 * 就是写着 main() 的那个文件。
 *
 * 包含它之后，照常写 `int main(int argc, char** argv)` 就行：
 *
 * \code
 * #include <MyCraft/main.hpp>
 * #include <MyCraft/core.hpp>
 *
 * int main(int argc, char** argv) {
 *     // ...
 * }
 * \endcode
 *
 * 两个必须遵守的细节：
 *
 * - **签名要写成 `int main(int argc, char* argv[])`**（或等价的 `char**`）。
 *   写 `char* const*` 这类"更 const"的形式时，改名后的函数类型与 SDL 声明的
 *   `SDL_main` 不匹配，会得到 `undefined symbol: SDL_main` 这种与真因无关的错误。
 * - **只在一个翻译单元里包含**。它把 `main` 重定义成 `SDL_main`，多个 TU 同时包含
 *   会互相打架。

 * 各平台被它自动处理掉的部分：
 *
 * - **Windows**：提供 `WinMain` / `wWinMain`，把控制台与窗口子系统都接上，
 *   并从命令行重建 argv（引号由平台层处理）；
 * - **Android**：不提供 `main`，入口在 Java 侧，经 JNI 调进来，这里提供对接层；
 * - **其它平台**：提供标准的 `main` 包装。
 *
 * 平台差异全部由 SDL 的入口层吸收，所以引擎与游戏只认 `main(int, char**)` 这一种写法。
 *
 * ## 退出码
 *
 * 入口包装把 `main` 的返回值原样交还给平台，所以 `return app.run();` 这类写法
 * 和原生程序语义一致。
 *
 * ## 想自己管入口
 *
 * 定义 `MYCRAFT_MAIN_HANDLED` 后再包含本头（或干脆不包含），一切入口适配都不生成，
 * 由调用方自己提供平台入口并调用 `SDL_SetMainReady()`。
 *
 * \since This header is available since MyCraft 0.5.0.
 */

#pragma once

#if !defined(MYCRAFT_MAIN_HANDLED)
#include <SDL3/SDL_main.h>
#endif
