// 冒烟用例 2 的片元着色器：直接采样一张贴图。
//
// 两条约定（引擎级别，不是本用例特有的）：
//   1. 引擎里的贴图永远是 2D 数组（体素图集就是这么用的），所以采样时补一个层号。
//   2. 绑定位置由引擎的槽位约定决定：
//      Vulkan：贴图与采样器都在描述符 set 1、binding 0
//      OpenGL：都在 binding 0（引擎的 bindTexture(binding) 就是纹理单元号）

struct PSInput {
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float layer : TEXCOORD1;
};

#ifdef USE_OPENGL
[[vk::binding(0, 0)]] Texture2DArray<float4> texture0 : register(t0);
[[vk::binding(0, 0)]] SamplerState sampler0 : register(s0);
#else
[[vk::binding(0, 1)]] Texture2DArray<float4> texture0 : register(t0, space1);
[[vk::binding(0, 1)]] SamplerState sampler0 : register(s0, space1);
#endif

float4 main(PSInput input) : SV_Target {
    return texture0.Sample(sampler0, float3(input.uv, input.layer));
}
