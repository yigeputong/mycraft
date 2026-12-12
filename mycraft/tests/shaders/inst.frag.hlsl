// 冒烟用例 3 的片元着色器：贴图 × push constant 里的颜色。
//
// push constant 是两端差异最大的一处：Vulkan 是真 push constant，OpenGL 落成
// binding 2 的 UBO（引擎约定 globalBinding(0, 2) = 2）。尺寸都是 16 字节。

struct PushConstantsData {
    float4 tint;
};

#ifdef USE_OPENGL
ConstantBuffer<PushConstantsData> pushConstants : register(b2, space0);
[[vk::binding(0, 0)]] Texture2DArray<float4> texture0 : register(t0);
[[vk::binding(0, 0)]] SamplerState sampler0 : register(s0);
#else
[[vk::push_constant]] ConstantBuffer<PushConstantsData> pushConstants;
[[vk::binding(0, 1)]] Texture2DArray<float4> texture0 : register(t0, space1);
[[vk::binding(0, 1)]] SamplerState sampler0 : register(s0, space1);
#endif

struct PSInput {
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float layer : TEXCOORD1;
};

float4 main(PSInput input) : SV_Target {
    return texture0.Sample(sampler0, float3(input.uv, input.layer)) * pushConstants.tint;
}
