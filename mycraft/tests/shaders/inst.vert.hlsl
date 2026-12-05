// 冒烟用例 3：实例化绘制。
//
// 顶点流（binding 0）只有位置和 UV；每个实例的位置、缩放与图集层号来自实例流
// （binding 1），由 PipelineDesc::instance_layout 描述、bindInstanceBuffer 绑定。
// 两条流的 location 编号是同一套（0/1 是顶点流，2/3/4 是实例流），不能重叠。

struct VSInput {
    [[vk::location(0)]] float2 position : POSITION;
    [[vk::location(1)]] float2 uv : TEXCOORD0;
    [[vk::location(2)]] float2 offset : OFFSET;
    [[vk::location(3)]] float scale : SCALE;
    [[vk::location(4)]] float layer : LAYER;
};

struct VSOutput {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] float layer : TEXCOORD1;
};

VSOutput main(VSInput input) {
    VSOutput output;
    output.position = float4((input.position * input.scale) + input.offset, 0.0F, 1.0F);
    output.uv = input.uv;
    output.layer = input.layer;
    return output;
}
