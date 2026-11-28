#version 460 core

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec3 aNormal;

#ifdef USE_OPENGL
layout(std140, binding = 2) uniform PushConstant {
    mat4 uMvp;
};
#else
layout(push_constant, std430) uniform PushConstant {
    mat4 uMvp;
};
#endif

layout(location = 0) out vec2 vUV;
layout(location = 1) out vec3 vNormal;

void main() {
    vUV = aUV;
    vNormal = aNormal;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
