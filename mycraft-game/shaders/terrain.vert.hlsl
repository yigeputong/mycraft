// 地形顶点着色器。
//
// 56 字节的 TerrainVertex 走 location 0..5；light.z 携带草侧面覆盖层号+1，
// 其余方块为 0。与 water.frag 共用 push constant：矩阵、动画时间、AO、相机/日照。
//
// 所有字段都是 float4，确保 GL 的 std140 与 VK 的 std430 下 C++/shader 偏移一致。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;    // .x = 秒，水面片元拿它做波纹
    float4 params;  // .x = AO 强度，.y = 世界表面距离雾开关
    float4 camera;  // .xyz = 相机世界坐标，.w = 日照强度 0..1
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
    // 水面相位与距离雾都需要顶点位置。
    [[vk::location(6)]] float3 world : TEXCOORD5;
    [[vk::location(7)]] float overlay : TEXCOORD6;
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
    output.overlay = input.light.z;
    return output;
}