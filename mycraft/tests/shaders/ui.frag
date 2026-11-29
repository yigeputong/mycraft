#version 460 core

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;

// 字体图集是数组贴图的第 0 层。两个后端的差别只有绑定号的写法：
// Vulkan 显式 set = 1（对应 bindTexture 的 set1），GL 走纹理单元。
#ifdef USE_OPENGL
layout(binding = 0) uniform sampler2DArray uAtlas;
#else
layout(set = 1, binding = 0) uniform sampler2DArray uAtlas;
#endif

layout(location = 0) out vec4 outColor;

void main() {
    outColor = vColor * texture(uAtlas, vec3(vUV, 0.0));
}
