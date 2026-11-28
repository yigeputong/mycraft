#version 460 core

layout(location = 0) in vec2 vUV;
layout(location = 1) in vec3 vNormal;

#ifdef USE_OPENGL
layout(binding = 0) uniform sampler2DArray uAtlas;
#else
layout(set = 1, binding = 0) uniform sampler2DArray uAtlas;
#endif

layout(location = 0) out vec4 oColor;

void main() {
    // 简单方向光：让"哪一面朝向光"一眼可辨，不然纯棋盘纹理看不出立体关系。
    const vec3 lightDir = normalize(vec3(0.45, 0.8, 0.55));
    const float lambert = max(dot(normalize(vNormal), lightDir), 0.0);
    const float shade = 0.25 + 0.75 * lambert;

    vec4 albedo = texture(uAtlas, vec3(vUV, 0.0));
    oColor = vec4(albedo.rgb * shade, 1.0);
}
