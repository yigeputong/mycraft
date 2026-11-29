#version 460 core

// UI 顶点：位置已经是裁剪空间（CPU 侧换算），所以这里没有任何矩阵。
// 没有 uniform / push constant，也就没有"两后端的绑定号怎么对齐"这回事。
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec4 aColor;

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;

void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vUV = aUV;
    vColor = aColor;
}
