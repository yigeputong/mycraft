// 远景 LOD 顶点着色器：输入仍是 TerrainVertex（location 0..5）。
// push constant = {view_projection,time,camera} 共 96 字节；相机用于与近景一致的距离雾，
// .w 是日照强度，让 LOD 与地形、天空一起入夜。

struct PushConstantsData {
    float4x4 view_projection;
    float4 time;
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
    [[vk::location(4)]] float fog : TEXCOORD3;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.position = mul(push_constants.view_projection, float4(input.position, 1.0F));
    output.uv = input.uv;
    output.layer = input.layer;
    output.ao = input.ao;
    output.normal = input.normal;
    output.fog = smoothstep(72.0F, 190.0F, distance(input.position, push_constants.camera.xyz));
    return output;
}