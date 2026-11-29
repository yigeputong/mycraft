#version 450

// 冒烟用例 2：带纹理的四边形。
// 顶点直接给在裁剪空间里，不读任何 uniform——这一条只验证
// 顶点布局 / 管线 / 纹理 / 采样器这四件事。
//
// uLayer 是为了"动画贴图按帧采样"加的一个 float：静态图集时恒为 0，
// 动画图集时每帧推进到下一层。它同时验证 push constant 在两端的语义。

layout(location = 0) in vec2 aPosition;
layout(location = 1) in vec2 aUV;

layout(location = 0) out vec2 vUV;
layout(location = 1) out float vLayer;

#ifdef USE_OPENGL
layout(std140, binding = 2) uniform PushConstants {
    float uLayer;
} pc;
#else
layout(push_constant) uniform PushConstants {
    float uLayer;
} pc;
#endif

void main() {
    vUV = aUV;
    vLayer = pc.uLayer;
    gl_Position = vec4(aPosition, 0.0, 1.0);
}
