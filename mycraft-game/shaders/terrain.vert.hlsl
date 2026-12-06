// 地形顶点着色器。
//
// 输入来自 game::world::TerrainVertex（56 字节，location 0..5），输出送到片元
// 着色器的是 uv / layer / 法线 / AO。
//
// push constant 只有一个 mat4：视图投影矩阵。地形的世界坐标直接写在顶点里，
// 所以不需要模型矩阵——一块区块本来就是世界空间的一部分。

struct PushConstantsData {
    float4x4 view_projection;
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
    [[vk::location(4)]] float sky : TEXCOORD3;
    [[vk::location(5)]] float block : TEXCOORD4;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.position = mul(push_constants.view_projection, float4(input.position, 1.0F));
    output.uv = input.uv;
    output.layer = input.layer;
    output.ao = input.ao;
    output.normal = input.normal;
    output.sky = input.light.x;
    output.block = input.light.y;
    return output;
}
