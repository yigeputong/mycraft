// 地形片元着色器：图集 + 草侧面覆盖层、方向稳定的面光照、柔和 AO、天光/方块光与距离雾。
// 左右侧使用同一亮度系数，避免旧版按固定方向光时某一侧明显发黑。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;
    float4 params;  // .x = AO 强度，.y = 是否应用世界距离雾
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
    [[vk::location(4)]] float sky : TEXCOORD3;
    [[vk::location(5)]] float block : TEXCOORD4;
    [[vk::location(6)]] float3 world : TEXCOORD5;
    [[vk::location(7)]] float overlay : TEXCOORD6;
};

#ifdef USE_OPENGL
[[vk::binding(0, 0)]] Texture2DArray<float4> texture0 : register(t0);
[[vk::binding(0, 0)]] SamplerState sampler0 : register(s0);
#else
[[vk::binding(0, 1)]] Texture2DArray<float4> texture0 : register(t0, space1);
[[vk::binding(0, 1)]] SamplerState sampler0 : register(s0, space1);
#endif

float4 main(PSInput input) : SV_Target {
    float4 albedo = texture0.Sample(sampler0, float3(input.uv, input.layer));
    // 十字草/花/火把靠 alpha 裁形；整张图集走同一路径，不透明方块 alpha 恒为 1。
    if (albedo.a < 0.5F) {
        discard;
    }
    // 覆盖层是独立灰阶+alpha 层，在 CPU 侧已乘草色；按 alpha 覆盖底材的草沿。
    if (input.overlay > 0.5F) {
        const float4 fringe = texture0.Sample(sampler0, float3(input.uv, input.overlay - 1.0F));
        albedo.rgb = lerp(albedo.rgb, fringe.rgb, saturate(fringe.a));
    }

    // 朝上的面最亮，底面最暗；两个水平轴同亮，避免某一侧因朝向发黑。
    const float3 n = normalize(input.normal);
    const float shade = n.y > 0.5F ? 1.0F : (n.y < -0.5F ? 0.52F : (abs(n.x) > abs(n.z) ? 0.65F : 0.82F));
    const float ao_strength = saturate(push_constants.params.x);
    // 保留 0.64 下限的柔和接触阴影；AO=0 时完全关闭，不改几何与可见性。
    const float occlusion = lerp(1.0F - 0.36F * ao_strength, 1.0F, saturate(input.ao));
    const float day = saturate(push_constants.camera.w);
    // 天光仍决定洞穴/遮挡，白天让露天表面更接近原色；夜间只保留柔和环境光。
    const float sky = max(saturate(input.sky), 0.15F) * (0.42F + 0.58F * day);
    const float block = saturate(input.block);
    const float3 block_tint = float3(1.0F, 0.72F, 0.45F);
    const float3 sky_tint = float3(0.94F, 0.98F, 1.0F);
    const float3 lit = max(sky_tint * sky, block_tint * block);
    float3 rgb = albedo.rgb * shade * occlusion * lit;

    // 仅世界表面雾化；洞穴里天光为 0 时不把洞壁染成天空色。
    if (push_constants.params.y > 0.5F) {
        const float dist = distance(input.world, push_constants.camera.xyz);
        const float fog = smoothstep(72.0F, 190.0F, dist) * saturate(input.sky * 1.35F);
        const float3 fog_color = lerp(float3(0.04F, 0.06F, 0.12F), float3(0.70F, 0.82F, 0.94F), day);
        rgb = lerp(rgb, fog_color, fog);
    }
    return float4(rgb, 1.0F);
}