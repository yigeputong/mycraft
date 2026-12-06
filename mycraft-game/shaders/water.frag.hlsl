// 水面片元着色器。
//
// 与地形只差一处：输出恒定的 alpha，交给混合阶段。水面是半透明的，但没有做
// 折射/反射——那些要先有场景颜色可用（离屏 + 采样），属于后面的事。

struct PSInput {
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float layer : TEXCOORD1;
    [[vk::location(2)]] float ao : TEXCOORD2;
    [[vk::location(3)]] float3 normal : NORMAL;
};

#ifdef USE_OPENGL
[[vk::binding(0, 0)]] Texture2DArray<float4> texture0 : register(t0);
[[vk::binding(0, 0)]] SamplerState sampler0 : register(s0);
#else
[[vk::binding(0, 1)]] Texture2DArray<float4> texture0 : register(t0, space1);
[[vk::binding(0, 1)]] SamplerState sampler0 : register(s0, space1);
#endif

float4 main(PSInput input) : SV_Target {
    const float4 albedo = texture0.Sample(sampler0, float3(input.uv, input.layer));

    // 水没有朝向差异（顶面也是平的），但保留一点与陆地的明暗差别。
    const float3 rgb = albedo.rgb * 0.85F * input.ao;

    // 太透会看不清水面在哪，太重又像玻璃。0.72 是照旧客户端水色调的。
    return float4(rgb, 0.72F);
}
