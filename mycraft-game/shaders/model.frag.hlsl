// 模型片元着色器：贴图数组采样 + 一个固定的方向光 + 整体着色（受击闪红）。
// 与地形一致，纹理与采样器共用同一个 binding（DXC 会合成 combined image sampler）；
// Vulkan 的纹理描述符集固定是 space1，绑错描述符集是 UB，会直接把 GPU 挂死。
struct PushConstantsData {
    float4x4 view_projection;
    float4x4 model;
    float4 tint;
};

#ifdef USE_OPENGL
ConstantBuffer<PushConstantsData> push_constants : register(b2, space0);
#else
[[vk::push_constant]] ConstantBuffer<PushConstantsData> push_constants;
#endif

struct PSInput {
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float layer : TEXCOORD1;
};

#ifdef USE_OPENGL
[[vk::binding(0, 0)]] Texture2DArray<float4> texture0 : register(t0);
[[vk::binding(0, 0)]] SamplerState sampler0 : register(s0);
#else
[[vk::binding(0, 1)]] Texture2DArray<float4> texture0 : register(t0, space1);
[[vk::binding(0, 1)]] SamplerState sampler0 : register(s0, space1);
#endif

float4 main(PSInput input) : SV_Target0 {
    const float4 albedo = texture0.Sample(sampler0, float3(input.uv, input.layer));
    if (albedo.a < 0.5F) {
        discard;
    }

    const float3 n = normalize(input.normal);
    // 固定西北上空的太阳方向：模型只在白天出现在地面，不跟昼夜天空走。
    const float3 sun = normalize(float3(0.35F, 0.85F, 0.40F));
    const float lit = saturate(dot(n, sun));
    const float3 rgb = albedo.rgb * (0.55F + 0.45F * lit) * saturate(push_constants.tint.rgb);
    return float4(rgb, 1.0F);
}
