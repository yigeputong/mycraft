// 引擎共享库的显式导出锚点：Windows 上其余符号由 CMake 的自动导出清单覆盖。
extern "C" __declspec(dllexport) unsigned int mcEngineAbiVersion() noexcept
{
    return 1U;
}
