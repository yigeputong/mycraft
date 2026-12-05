// 用例 9：计算着色器写存储缓冲（SSBO）。
//
// 规则：values[i] = values[i] * 2 + 7，输入是 i，所以期望值 = i * 2 + 7。
// 两端唯一差异是 SSBO 的绑定点：Vulkan 用 (set 2, binding 0)，
// OpenGL 直接把 set*16+binding 当 binding 号（2*16+0 = 32）。

#ifdef USE_OPENGL
[[vk::binding(32, 0)]] RWStructuredBuffer<uint> values : register(u0);
#else
[[vk::binding(0, 2)]] RWStructuredBuffer<uint> values : register(u0);
#endif

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint count = 0;
    uint stride = 0;
    values.GetDimensions(count, stride);

    const uint index = dispatchThreadId.x;
    if (index >= count) {
        return;
    }
    values[index] = (values[index] * 2U) + 7U;
}
