// 水面片元着色器：保留图集纹素，两层细波纹/缓漂移、视角相关的半透明与统一距离雾。
// water_still.png 仍只裁第一帧；动画由采样坐标和细微高光驱动，时间相位可重放。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;    // .x = 秒
    float4 params;  // .x = AO 强度
    float4 camera;  // .xyz = 相机世界坐标，.w = 日照强度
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
    // 两层方向不同、频率略异的细波，加一个比旧版更缓的漂移；振幅仍小于一格。
    const float2 wave = float2(sin(time * 1.25F + input.world.x * 0.7F + input.world.z * 0.35F),
                               cos(time * 1.05F + input.world.z * 0.65F - input.world.x * 0.25F)) * 0.012F +
                        float2(sin(time * 2.10F + input.world.x * 1.3F - input.world.z * 0.4F),
                               sin(time * 1.80F + input.world.z * 1.1F + input.world.x * 0.45F)) * 0.006F;
    const float2 drift = float2(time * 0.018F, time * 0.013F);
    const float4 albedo = texture0.Sample(sampler0, float3(input.uv + wave + drift, input.layer));

    const float shimmer = 0.9F + 0.1F * sin(time * 2.0F + input.world.x * 0.3F + input.world.z * 0.3F);
    const float day = saturate(push_constants.camera.w);
    float3 rgb = albedo.rgb * 0.92F * input.ao * shimmer * (0.35F + 0.65F * day);

    // 掠射角反光更强更不透明，俯视清澈见底；alpha 范围 0.38..0.80。
    const float3 to_camera = normalize(push_constants.camera.xyz - input.world);
    const float ndotv = saturate(dot(normalize(input.normal), to_camera));
    const float alpha = lerp(0.80F, 0.38F, ndotv);
    rgb += float3(0.10F, 0.14F, 0.12F) * pow(1.0F - ndotv, 3.0F) * day;

    const float fog = smoothstep(72.0F, 190.0F, distance(input.world, push_constants.camera.xyz));
    const float3 fog_color = lerp(float3(0.04F, 0.06F, 0.12F), float3(0.70F, 0.82F, 0.94F), day);
    rgb = lerp(rgb, fog_color, fog);
    return float4(rgb, alpha);
}