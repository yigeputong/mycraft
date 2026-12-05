// 用例 6 的片元着色器：图集贴图 + 一个方向光。
// 光照是为了让"哪一面朝向光"一眼可辨，否则纯棋盘纹理看不出立体关系。

#ifdef USE_OPENGL
[[vk::binding(0, 0)]] Texture2DArray<float4> atlas : register(t0);
[[vk::binding(0, 0)]] SamplerState atlasSampler : register(s0);
#else
[[vk::binding(0, 1)]] Texture2DArray<float4> atlas : register(t0, space1);
[[vk::binding(0, 1)]] SamplerState atlasSampler : register(s0, space1);
#endif

struct PSInput {
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float3 normal : TEXCOORD1;
};

float4 main(PSInput input) : SV_Target {
    const float3 lightDirection = normalize(float3(0.45F, 0.8F, 0.55F));
    const float lambert = max(dot(normalize(input.normal), lightDirection), 0.0F);
    const float shade = 0.25F + (0.75F * lambert);

    const float4 albedo = atlas.Sample(atlasSampler, float3(input.uv, 0.0F));
    return float4(albedo.rgb * shade, 1.0F);
}
