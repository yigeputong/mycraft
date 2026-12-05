// UI 片元：字体图集是数组贴图的第 0 层，颜色由顶点携带。

#ifdef USE_OPENGL
[[vk::binding(0, 0)]] Texture2DArray<float4> atlas : register(t0);
[[vk::binding(0, 0)]] SamplerState atlasSampler : register(s0);
#else
[[vk::binding(0, 1)]] Texture2DArray<float4> atlas : register(t0, space1);
[[vk::binding(0, 1)]] SamplerState atlasSampler : register(s0, space1);
#endif

struct PSInput {
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float4 color : COLOR0;
};

float4 main(PSInput input) : SV_Target {
    return input.color * atlas.Sample(atlasSampler, float3(input.uv, 0.0F));
}
