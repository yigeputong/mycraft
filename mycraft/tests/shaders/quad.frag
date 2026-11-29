#version 450

// 冒烟用例 2 的片元着色器：直接采样一张贴图。
//
// 两条约定（引擎级别，不是本用例特有的）：
//   1. 引擎里的贴图**永远是 2D 数组**（体素图集就是这么用的），
//      所以着色器里必须声明 sampler2DArray，采样时补一个层号。
//      用 sampler2D 去采 2D 数组纹理在两边都是未定义行为——GL 给黑，Vulkan 直接报描述符不匹配。
//   2. 绑定位置由引擎的槽位约定决定，不是可选项：
//      Vulkan：贴图在描述符 set 1、binding 0
//      OpenGL：贴图在纹理单元 0（引擎的 bindTexture(binding) 就是纹理单元号）
// 其余代码一字不差。

layout(location = 0) in vec2 vUV;
layout(location = 1) in float vLayer;
layout(location = 0) out vec4 fragColor;

#ifdef USE_OPENGL
layout(binding = 0) uniform sampler2DArray uTexture;
#else
layout(set = 1, binding = 0) uniform sampler2DArray uTexture;
#endif

void main() {
    fragColor = texture(uTexture, vec3(vUV, vLayer));
}
