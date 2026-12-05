// UI 顶点：位置已经在裁剪空间（CPU 侧换算），这里没有任何矩阵，
// 也没有 uniform / push constant——所以没有"两后端绑定号怎么对齐"的问题。

struct VSInput {
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
    [[vk::location(2)]] float4 color : COLOR0;
};

struct VSOutput {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float4 color : COLOR0;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.position = float4(input.position, 0.0F, 1.0F);
    output.uv = input.uv;
    output.color = input.color;
    return output;
}
