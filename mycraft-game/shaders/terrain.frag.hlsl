// 地形片元着色器。
//
// 现在只做两件事：按 layer 采样图集、按法线打一盏方向光。AO 与方块光已经
// 从顶点传进来了，但暂时按 1 处理——旧实现里那是一整套光照传播，先让画面出来。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;
    float4 params;  // .x = AO 强度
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
    [[vk::location(4)]] float sky : TEXCOORD3;
    [[vk::location(5)]] float block : TEXCOORD4;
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

    // 十字草/花/火把靠 alpha 裁出形状。整张图集都走这一条，不透明方块的 alpha
    // 恒为 1，多出来的比较对它们没有影响。
    if (albedo.a < 0.5F) {
        discard;
    }

    // 一盏固定的方向光：从上方偏前照下来。法线在顶点里已经是世界空间的。
    const float3 to_light = normalize(float3(0.35F, 0.90F, 0.25F));
    const float lambert = saturate(dot(normalize(input.normal), to_light));
    const float shade = 0.65F + (0.45F * lambert);

    // 顶点遮蔽：角落被挡住时压暗，但不压到全黑（0.55 的下限）。
    // AO 强度来自设置：0 = 完全关掉，1 = 满强度（0.55 下限）。
    const float ao_strength = saturate(push_constants.params.x);
    const float occlusion = lerp(1.0F - 0.45F * ao_strength, 1.0F, saturate(input.ao));
    // 天光：0 是洞里，1 是头顶直通天顶。留 0.15 的下限，否则洞里只剩剪影。
    const float sky = max(saturate(input.sky), 0.15F);
    const float block = saturate(input.block);
    // 方块光带暖色：火把照出来的是橙色，不是更亮的石头。
    const float3 block_tint = float3(1.0F, 0.72F, 0.45F);
    const float3 lit = max(float3(sky, sky, sky), block_tint * block);
    const float3 rgb = albedo.rgb * shade * occlusion * lit;
    return float4(rgb, 1.0F);
}
