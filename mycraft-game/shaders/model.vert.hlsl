// 模型顶点着色器：复用 TerrainVertex 的 56 字节布局（只用到位置/法线/uv），
// 按节点世界矩阵摆放。push constant 144 字节 = view_projection + model + tint，
// tint 用来做受击闪红等整体着色（上限见 scene.hpp 的 kMaxPushConstantBytes）。
struct PushConstantsData {
    float4x4 view_projection;
    float4x4 model;
    float4 tint;
};

#if defined(USE_OPENGL)
ConstantBuffer<PushConstantsData> push_constants : register(b2, space0);
#else
[[vk::push_constant]] ConstantBuffer<PushConstantsData> push_constants;
#endif

struct VSInput {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float2 uv : TEXCOORD0;
    [[vk::location(3)]] float layer : TEXCOORD1;
    [[vk::location(4)]] float ao : TEXCOORD2;
    [[vk::location(5)]] float4 light : TEXCOORD3;
};

struct VSOutput {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float layer : TEXCOORD1;
};

VSOutput main(VSInput input) {
    VSOutput output;
    const float4 world = mul(push_constants.model, float4(input.position, 1.0F));
    output.position = mul(push_constants.view_projection, world);
    output.uv = input.uv;
    output.normal = mul((float3x3)push_constants.model, input.normal);
    output.layer = input.layer;
    return output;
}
