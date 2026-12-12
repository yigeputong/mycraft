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
 * 程序入口约定。
 *
 * 引擎现在**不再包装平台入口**：Windows 上就是普通控制台子系统 + 标准
 * `int main(int, char*[])`，其它平台同理。包含本头只是给业务一个明确的
 * "入口在这一层"的约定位置，不引入任何第三方头（包括 SDL3）。
 *
 * 使用方式：
 *
 * \code
 * #include <MyCraft/main.hpp>
 * #include <MyCraft/core.hpp>
 *
 * int main(int argc, char* argv[]) {
 *     // ...
 * }
 * \endcode
 *
 * SDL 的入口初始化由引擎在 `mc::init()` 里完成（调用 `SDL_SetMainReady()`），
 * 调用方不需要、也不应该手动处理。
 *
 * 需要自己接管入口时直接不包含本头即可；`MYCRAFT_MAIN_HANDLED` 宏仅为兼容
 * 旧代码保留，定义与否行为一致（本头已不含任何平台代码）。
 *
 * \since This header is available since MyCraft 0.5.0.
 */

#pragma once

// 有意为空：入口就是标准 main。保留这个头让业务侧不必关心平台差异。
