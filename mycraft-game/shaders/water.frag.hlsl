// 水面片元着色器。
//
// 与地形只差两处：输出恒定的 alpha，交给混合阶段；UV 随时间做正弦扰动与漂移，
// 让静帧的水面贴图看起来在流。
//
// 贴图本身只有第 0 帧（water_still.png 的动画竖条在 TerrainView 里被裁成一格），
// 所以动画只能靠采样坐标变化，不能靠换帧。振幅取 0.02 格 = 0.32 纹素：够看出
// 波动，又不会让相邻方块的接缝错开。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;    // .x = 秒；yzw 留空
    float4 params;  // .x = AO 强度，与地形共用布局
};

#ifdef USE_OPENGL
ConstantBuffer<PushConstantsData> push_constants : register(b2, space0);
#else
[[vk::push_constant]] ConstantBuffer<PushConstantsData> push_constants;
#endif

struct PSInput {
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float layer : TEXCOORD1;
    [[vk::location(2)]] float ao : TEXCOORD2;
    [[vk::location(3)]] float3 normal : NORMAL;
    [[vk::location(6)]] float3 world : TEXCOORD5;
};

#ifdef USE_OPENGL
[[vk::binding(0, 0)]] Texture2DArray<float4> texture0 : register(t0);
[[vk::binding(0, 0)]] SamplerState sampler0 : register(s0);
#else
[[vk::binding(0, 1)]] Texture2DArray<float4> texture0 : register(t0, space1);
[[vk::binding(0, 1)]] SamplerState sampler0 : register(s0, space1);
#endif

float4 main(PSInput input) : SV_Target {
    const float time = push_constants.time.x;

    // 两个方向的正弦叠加：相位用世界坐标，相邻方块的波纹就是连续的。
    const float2 wave = float2(sin(time * 1.5F + input.world.z * 0.5F),
                               cos(time * 1.2F + input.world.x * 0.5F)) * 0.02F;
    // 恒定漂移让水面持续"流"向一个方向，而不是原地抖动。
    const float2 drift = float2(time * 0.03F, time * 0.02F);
    const float2 uv = input.uv + wave + drift;

    const float4 albedo = texture0.Sample(sampler0, float3(uv, input.layer));

    // 高光跟着时间微闪：只动 UV 的话，颜色不变会像一张贴纸在平移。
    const float shimmer = 0.9F + 0.1F * sin(time * 2.0F + input.world.x * 0.3F + input.world.z * 0.3F);

    // 水没有朝向差异（顶面也是平的），但保留一点与陆地的明暗差别。
    const float3 rgb = albedo.rgb * 0.85F * input.ao * shimmer;

    // 太透会看不清水面在哪，太重又像玻璃。0.72 是照旧客户端水色调的。
    return float4(rgb, 0.72F);
}
