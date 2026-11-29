#version 450

// 冒烟用例 3：实例化绘制。
//
// 顶点流（binding 0）只有位置和 UV；每个实例的位置、缩放与图集层号来自实例流（binding 1），
// 由 PipelineDesc::instance_layout 描述、bindInstanceBuffer 绑定。
// 两条流的 location 编号是同一套（0/1 是顶点流，2/3/4 是实例流），不能重叠。
//
// aLayer 是"每个实例采样图集里哪一层"——它演示的是实例数据不只是变换，
// 也能带语义参数（方块 id 落到 layer 就是这么来的）。

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec2 aOffset;
layout(location = 3) in float aScale;
layout(location = 4) in float aLayer;

layout(location = 0) out vec2 vUV;
layout(location = 1) out float vLayer;

void main() {
    vUV = aUV;
    vLayer = aLayer;
    gl_Position = vec4(aPos * aScale + aOffset, 0.0, 1.0);
}
