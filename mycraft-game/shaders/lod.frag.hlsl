// 远景 LOD 片元着色器：与近景一致的面亮度、柔和 AO、日照与距离雾，纹理仍只读 terrain 图集。
// 纹理必须位于描述符集 1（Vulkan），GL 变体沿用 space0 的绑定规则。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;
    float4 camera;  // .w = 日照强度
};

#ifdef USE_OPENGL
ConstantBuffer<PushConstantsData> push_constants : register(b2, space0);
#else
[[vk::push_constant]] ConstantBuffer<PushConstantsData> push_constants;
#endif

#ifdef USE_OPENGL
[[vk::binding(0, 0)]] Texture2DArray<float4> texture0 : register(t0);
[[vk::binding(1, 0)]] SamplerState sampler0 : register(s0);
#else
[[vk::binding(0, 1)]] Texture2DArray<float4> texture0 : register(t0, space1);
[[vk::binding(1, 1)]] SamplerState sampler0 : register(s0, space1);
#endif

struct PSInput {
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float layer : TEXCOORD1;
    [[vk::location(2)]] float ao : TEXCOORD2;
    [[vk::location(3)]] float3 normal : NORMAL;
    [[vk::location(4)]] float fog : TEXCOORD3;
};

float4 main(PSInput input) : SV_Target {
    const float3 albedo = texture0.Sample(sampler0, float3(input.uv, input.layer)).rgb;
    const float3 n = normalize(input.normal);
    const float shade = n.y > 0.5F ? 1.0F : (n.y < -0.5F ? 0.52F : (abs(n.x) > abs(n.z) ? 0.65F : 0.82F));
    const float ao = lerp(0.68F, 1.0F, saturate(input.ao));
    const float day = saturate(push_constants.camera.w);
    const float3 light = float3(0.98F, 0.99F, 0.96F) * (0.42F + 0.58F * day) * shade;
    const float3 rgb = albedo * light * ao;
    const float3 fog_color = lerp(float3(0.04F, 0.06F, 0.12F), float3(0.70F, 0.82F, 0.94F), day);
    return float4(lerp(rgb, fog_color, saturate(input.fog)), 1.0F);
}