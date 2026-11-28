# 回归基线

执行环境：Windows / clang-cl 23.1.5 / RelWithDebInfo / 工作目录 `build/clang/RelWithDebInfo`

> 基线是"本机 + 本编译器 + 本优化等级"的基线。换编译器、换配置、换平台都要重新记录，
> 旧基线不能跨机器比对（地形生成走浮点噪声，阈值判定可能随优化差异翻转）。

## 2026-11-28 · v0.6.0 重构起点 · 提交 44f6bad

```text
> mycraft.exe --selftest --expect 0xaab6108e7bf29c8c
[selftest] data    blocks=16 items=15 hash=0xf64744a7bb1e11b3
[selftest] terrain chunks=81 nonAir=2089558 hash=0x77f65c372e3060f5
[selftest] physics rest=(8.500, 114.000, 8.500) onGround=1 surfaceY=113
[selftest] save    changes=3 inventory=[13 x7, 15 x3] spawn=(0.500, 114.000, 0.500) roundtrip=ok
[selftest] DIGEST  0xaab6108e7bf29c8c