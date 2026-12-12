// 用例 6：3D 立方体。顶点带 UV 与法线，push constant 只有一个 mat4。

struct PushConstantsData {
    float4x4 mvp;
};

#ifdef USE_OPENGL
ConstantBuffer<PushConstantsData> pushConstants : register(b2, space0);
#else
[[vk::push_constant]] ConstantBuffer<PushConstantsData> pushConstants;
#endif

struct VSInput {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
    [[vk::location(2)]] float3 normal : NORMAL;
};

struct VSOutput {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float3 normal : TEXCOORD1;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.position = mul(pushConstants.mvp, float4(input.position, 1.0F));
    output.uv = input.uv;
    output.normal = input.normal;
    return output;
}
