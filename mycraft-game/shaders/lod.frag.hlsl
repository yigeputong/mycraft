// 远景 LOD 片元着色器：固定方向光 + 顶点 ao。
//
// 纹理绑定必须和 terrain.frag 一样落在描述符集 1（space1）：引擎只往 set=1
// 写纹理描述符，写成 space0 会采样到未初始化的描述符，NVIDIA 上直接挂死。
//
// 颜色系数照搬旧 lod.frag：顶面 1.0、底面 0.65、x 面 0.85、z 面 0.92，
// 叠加上方偏前的方向光；旧实现里 skyLight 恒 1.0，这里等价于环境光。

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
};

float4 main(PSInput input) : SV_Target {
    const float3 light_direction = normalize(float3(0.35F, 0.85F, 0.40F));
    const float lambert = max(dot(normalize(input.normal), light_direction), 0.0F);
    const float3 ambient = float3(0.35F, 0.35F, 0.36F);
    const float3 sun = float3(1.0F, 0.98F, 0.90F) * (0.65F * lambert);

    const float3 albedo = texture0.Sample(sampler0, float3(input.uv, input.layer)).rgb;
    const float3 lit = albedo * (ambient + sun) * input.ao;
    return float4(lit, 1.0F);
}
