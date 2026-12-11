// =============================================================================
// glTF 2.0 / .glb 模型加载：只解析"引擎画静态网格"用到的那部分（节点变换、
// 顶点/索引、PBR baseColor 贴图），不认识的扩展统统忽略而不是报错。
//
// 为什么自己写而不挂 assimp：assimp 只为这一个用途服务，却把整个项目拖进一次
// 20 分钟的依赖编译；glTF 2.0 的核心（JSON + 二进制 buffer）本身是几十行解析
// 逻辑能覆盖的，截断/损坏的输入也更容易给出可读的错误。
//
// 与 asset.hpp 的分工：这里只产出 CPU 侧数据，不碰 IDevice；上传到 GPU 由调用方
// 自己 createBuffer。纹理解码复用 SDL_image（与 asset.cpp 同一套内存解码路径）。
//
// 线程安全：纯函数，无全局状态，可并发调用。
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "MyCraft/core.hpp"

namespace mc {

/// 一张已解码成 RGBA8、自上而下的贴图（glTF images 里的条目）。
struct GltfImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::byte> rgba;

    [[nodiscard]] bool valid() const noexcept { return width > 0 && height > 0; }
};

/// textures[i] 指向 images[j] + 采样参数。
struct GltfTexture {
    int image = -1;
    bool nearest_filter = false;
    bool repeat_wrap = true;
};

/// materials[i]：只保留 baseColorFactor 与 baseColorTexture。
struct GltfMaterial {
    glm::vec4 base_color_factor{1.0F};
    int base_color_texture = -1;
    bool double_sided = false;
};

/// 一个 primitive 摊平后的顶点流。positions 永远是 vec3；normals/uvs 允许为空。
struct GltfPrimitive {
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    std::vector<glm::vec2> uvs;
    std::vector<std::uint32_t> indices;
    int material = -1;
    bool indexed() const noexcept { return !indices.empty(); }
};

struct GltfMesh {
    std::string name;
    std::vector<GltfPrimitive> primitives;
};

/// 节点：local 已把 matrix 或 TRS 合成为矩阵；mesh >= 0 表示要画 meshes[mesh]。
struct GltfNode {
    std::string name;
    glm::mat4 local{1.0F};
    int mesh = -1;
    std::vector<int> children;
    // rest 变换分量：写 matrix 的节点会被分解成这三项。动画采样只覆盖有通道
    // 的分量，没通道的分量保持 rest 值。
    glm::vec3 translation{0.0F};
    glm::quat rotation{1.0F, 0.0F, 0.0F, 0.0F};
    glm::vec3 scale{1.0F};
};

struct GltfScene {
    std::string name;
    std::vector<int> roots;
};

/// 动画通道作用的节点分量。
enum class GltfAnimationPath {
    Translation,
    Rotation,
    Scale,
};

/// 一条动画通道：times 单位为秒且严格递增；values 是平铺的关键帧值——
/// rotation 每帧 4 个 (x, y, z, w)，translation/scale 每帧 3 个。
struct GltfAnimationChannel {
    int node = -1;
    GltfAnimationPath path = GltfAnimationPath::Rotation;
    bool step = false;  // STEP 插值；LINEAR 时为 false
    std::vector<float> times;
    std::vector<float> values;
};

struct GltfAnimation {
    std::string name;
    std::vector<GltfAnimationChannel> channels;
    float duration = 0.0F;
};

struct GltfModel {
    std::vector<GltfMesh> meshes;
    std::vector<GltfNode> nodes;
    std::vector<GltfMaterial> materials;
    std::vector<GltfTexture> textures;
    std::vector<GltfImage> images;
    std::vector<GltfScene> scenes;
    std::vector<GltfAnimation> animations;
    int default_scene = -1;

    [[nodiscard]] bool valid() const noexcept { return !meshes.empty() && !nodes.empty(); }
    [[nodiscard]] const GltfScene* active_scene() const noexcept {
        if (scenes.empty()) {
            return nullptr;
        }
        const int index = default_scene >= 0 && default_scene < static_cast<int>(scenes.size())
                              ? default_scene
                              : 0;
        return &scenes[static_cast<std::size_t>(index)];
    }
};

/// 读取 .glb（首选）或 .gltf（同目录外部 .bin / data URI）。
/// 失败一律返回 failAs<GltfModel>：文件不存在、魔数不对、版本不是 2.x、JSON 坏、
/// buffer 截断、accessor 越界——都不抛异常、不崩。
[[nodiscard]] Expected<GltfModel> loadGltf(const std::string& path);

/// 采样一条动画，返回每个节点的局部矩阵（长度 == model.nodes.size()）。
/// time 会被夹到 [0, duration]；没有通道的节点用 rest TRS。rotation 用
/// slerp，translation/scale 用线性插值，STEP 通道取前一个关键帧。
[[nodiscard]] std::vector<glm::mat4> sampleAnimation(const GltfModel& model,
                                                     const GltfAnimation& animation,
                                                     float time);

/// 把所有动画合并成一条（旧客户端就是这么播的：4 条腿各一条动画同时放）。
/// 通道顺序保持文件里的顺序，duration 取最大值。
[[nodiscard]] GltfAnimation mergeAnimations(const GltfModel& model);

}  // namespace mc
