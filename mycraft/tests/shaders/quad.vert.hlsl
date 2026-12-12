// 冒烟用例 2 的顶点着色器（HLSL 源，DXC 编到 SPIR-V）。
//
// 顶点直接给在裁剪空间里，不读任何 uniform——这一条只验证
// 顶点布局 / 管线 / 纹理 / 采样器这四件事。
//
// uLayer 是为了"动画贴图按帧采样"加的：静态图集时恒为 0，
// 动画图集时每帧推进到下一层。它同时验证 push constant 在两端的语义。

struct PushConstantsData {
    float uLayer;
};

#ifdef USE_OPENGL
// OpenGL 没有 push constant，引擎用一个 UBO 顶替，落在 binding 2。
ConstantBuffer<PushConstantsData> pushConstants : register(b2, space0);
#else
[[vk::push_constant]] ConstantBuffer<PushConstantsData> pushConstants;
#endif

struct VSInput {
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
};

struct VSOutput {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float layer : TEXCOORD1;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.position = float4(input.position, 0.0F, 1.0F);
    output.uv = input.uv;
    output.layer = pushConstants.uLayer;
    return output;
}
