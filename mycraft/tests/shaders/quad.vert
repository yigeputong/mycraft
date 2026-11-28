#version 450

// 冒烟用例 2：带纹理的四边形。
// 顶点直接给在裁剪空间里，不读任何 uniform——这一条只验证
// 顶点布局 / 管线 / 纹理 / 采样器这四件事。

layout(location = 0) in vec2 aPosition;
layout(location = 1) in vec2 aUV;

layout(location = 0) out vec2 vUV;

void main() {
    vUV = aUV;
    gl_Position = vec4(aPosition, 0.0, 1.0);
}
