// 远景 LOD 顶点着色器。
//
// 输入与地形完全相同（TerrainVertex，location 0..5），这样 LOD 网格可以直接
// 塞进地形的顶点流布局；push constant 也是 80 字节的 {view_projection, time}，
// 与 TerrainView/water 共用同一套约定。
//
// 与地形不同的是片元：LOD 不查方块光，只按固定方向光 + 顶点 ao 上色。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;
};

#ifdef USE_OPENGL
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
    [[vk::location(1)]] float layer : TEXCOORD1;
    [[vk::location(2)]] float ao : TEXCOORD2;
    [[vk::location(3)]] float3 normal : NORMAL;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.position = mul(push_constants.view_projection, float4(input.position, 1.0F));
    output.uv = input.uv;
    output.layer = input.layer;
    output.ao = input.ao;
    output.normal = input.normal;
    return output;
}
