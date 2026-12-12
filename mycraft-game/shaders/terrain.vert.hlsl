// 地形顶点着色器。
//
// 输入来自 game::world::TerrainVertex（56 字节，location 0..5），输出送到片元
// 着色器的是 uv / layer / 法线 / AO / 世界坐标。
//
// push constant 比地形需要的多一个 float4：地形本身不需要时间（顶点全在世界空间，
// 世界动画靠 UV 做），但 water.frag 复用这个顶点着色器，两个阶段必须用同一个
// ConstantBuffer 布局，所以时间项要在这里一起声明。
//
// 用 float4 而不是 float + 填充，是为了让 HLSL 的 cbuffer 规则和 C++ 的
// TerrainView::PushConstants 在两套后端（std140 / std430）下都是 80 字节。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;    // .x = 秒，水面片元拿它做波纹
    float4 params;  // .x = AO 强度（片元用），其余留给后续画质项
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
    // 水面拿世界坐标算波纹相位；片元里没有顶点位置，只能原样传过去。
    [[vk::location(6)]] float3 world : TEXCOORD5;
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
    output.world = input.position;
    return output;
}
