// 天空顶点着色器。
//
// 天空是"最远的一张背景画"，不需要任何世界几何：三个顶点拼成覆盖整屏的三角形，
// 把裁剪空间坐标直接交给光栅化。片元拿插值出来的 NDC 反投影视线方向。
//
// 这里不声明 push constant：常量只在片元里用，顶点阶段声明了也会被编译器丢掉，
// 反而让两个阶段对 binding 的判断不一致。

struct VSInput {
    [[vk::location(0)]] float2 position : POSITION;
};

struct VSOutput {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 ndc : TEXCOORD0;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.position = float4(input.position, 0.0F, 1.0F);
    output.ndc = input.position;
    return output;
}
