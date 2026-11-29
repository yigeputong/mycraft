#version 450

// 冒烟用例 3 的片元着色器：贴图 × push constant 里的颜色。
//
// push constant 是两侧差异最大的一处：
//   Vulkan：真正的 push constant 块（layout(push_constant)）
//   OpenGL：落成 uniform block，索引由引擎约定为 globalBinding(0,2) = 2
// 尺寸都是 16 字节（vec4），由 PipelineDesc::push_constant_size 声明。

layout(location = 0) in vec2 vUV;
layout(location = 1) in float vLayer;
layout(location = 0) out vec4 fragColor;

#ifdef USE_OPENGL
layout(binding = 0) uniform sampler2DArray uTexture;
layout(std140, binding = 2) uniform PushConstants { vec4 tint; } pc;
#else
layout(set = 1, binding = 0) uniform sampler2DArray uTexture;
layout(push_constant, std430) uniform PushConstants { vec4 tint; } pc;
#endif

void main() {
    fragColor = texture(uTexture, vec3(vUV, vLayer)) * pc.tint;
}
