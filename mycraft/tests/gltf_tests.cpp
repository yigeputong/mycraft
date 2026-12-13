// glTF 加载器的单元测试：重点不是"能读 pig.glb"，而是坏输入要有可读错误、不崩。
// 成功路径用一个运行时拼出来的最小 GLB（单三角形），不依赖仓库里的模型文件。
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <doctest/doctest.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "MyCraft/gltf.hpp"

namespace {

using Bytes = std::vector<std::byte>;

void appendU32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::byte>(value & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
}

void appendFloat(Bytes& out, float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    appendU32(out, bits);
}

Bytes makeGlb(const std::string& json_text, const Bytes& bin) {
    Bytes out;
    appendU32(out, 0x46546C67U);  // "glTF"
    appendU32(out, 2);            // version
    appendU32(out, 0);            // total length, patched below

    Bytes json;
    for (const char c : json_text) {
        json.push_back(std::byte{static_cast<unsigned char>(c)});
    }
    while (json.size() % 4 != 0) {
        json.push_back(std::byte{' '});
    }
    appendU32(out, static_cast<std::uint32_t>(json.size()));
    appendU32(out, 0x4E4F534AU);  // "JSON"
    out.insert(out.end(), json.begin(), json.end());

    if (!bin.empty()) {
        Bytes padded = bin;
        while (padded.size() % 4 != 0) {
            padded.push_back(std::byte{0});
        }
        appendU32(out, static_cast<std::uint32_t>(padded.size()));
        appendU32(out, 0x004E4942U);  // "BIN\0"
        out.insert(out.end(), padded.begin(), padded.end());
    }

    const std::uint32_t total = static_cast<std::uint32_t>(out.size());
    out[8] = static_cast<std::byte>(total & 0xFFU);
    out[9] = static_cast<std::byte>((total >> 8U) & 0xFFU);
    out[10] = static_cast<std::byte>((total >> 16U) & 0xFFU);
    out[11] = static_cast<std::byte>((total >> 24U) & 0xFFU);
    return out;
}

/// 临时文件守卫：测试结束时删掉，失败也不留垃圾。
class TempFile {
public:
    explicit TempFile(Bytes bytes) {
        path_ = std::filesystem::temp_directory_path() / ("mycraft-gltf-test-" + std::to_string(counter_++) + ".glb");
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    ~TempFile() {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;

    [[nodiscard]] std::string path() const { return path_.string(); }

private:
    static inline int counter_ = 0;
    std::filesystem::path path_;
};

Bytes triangleBinFixed() {
    Bytes bin;
    const float positions[9] = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    for (const float v : positions) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        appendU32(bin, bits);
    }
    const std::uint16_t indices[3] = {0, 1, 2};
    for (const std::uint16_t index : indices) {
        bin.push_back(static_cast<std::byte>(index & 0xFFU));
        bin.push_back(static_cast<std::byte>((index >> 8U) & 0xFFU));
    }
    return bin;
}

std::string triangleJson(std::uint64_t buffer_length) {
    return R"({"asset":{"version":"2.0"},)"
           R"("buffers":[{"byteLength":)" +
           std::to_string(buffer_length) +
           R"(}],)"
           R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
           R"({"buffer":0,"byteOffset":36,"byteLength":6}],)"
           R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
           R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}],)"
           R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],)"
           R"("nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
}

}  // namespace

TEST_CASE("loadGltf：不存在的文件返回 Error") {
    const auto model = mc::loadGltf("definitely-not-here.glb");
    CHECK_FALSE(model.has_value());
    CHECK_FALSE(std::string_view(mc::errorText(model.error())).empty());
}

TEST_CASE("loadGltf：魔数不对的文件返回 Error") {
    TempFile file(Bytes{std::byte{'n'}, std::byte{'o'}, std::byte{'p'}, std::byte{'e'}, std::byte{0}, std::byte{0},
                        std::byte{0}, std::byte{0}});
    const auto model = mc::loadGltf(file.path());
    CHECK_FALSE(model.has_value());
}

TEST_CASE("loadGltf：只有 12 字节头的截断 GLB 返回 Error") {
    Bytes bytes;
    appendU32(bytes, 0x46546C67U);
    appendU32(bytes, 2);
    appendU32(bytes, 12);
    TempFile file(bytes);
    const auto model = mc::loadGltf(file.path());
    CHECK_FALSE(model.has_value());
    CHECK(std::string_view(mc::errorText(model.error())).find("太小") != std::string_view::npos);
}

TEST_CASE("loadGltf：声明长度大于实际文件（截断）返回 Error") {
    Bytes bytes;
    appendU32(bytes, 0x46546C67U);
    appendU32(bytes, 2);
    appendU32(bytes, 100000U);  // 明显超过实际长度
    appendU32(bytes, 4);
    appendU32(bytes, 0x4E4F534AU);
    appendU32(bytes, 0x20202020U);
    TempFile file(bytes);
    const auto model = mc::loadGltf(file.path());
    CHECK_FALSE(model.has_value());
}

TEST_CASE("loadGltf：JSON 缺少 accessors 返回 Error") {
    Bytes bin = triangleBinFixed();
    const std::string json = R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":42}]})";
    TempFile file(makeGlb(json, bin));
    const auto model = mc::loadGltf(file.path());
    CHECK_FALSE(model.has_value());
}

TEST_CASE("loadGltf：最小三角形 GLB 的顶点、索引与节点都能读出来") {
    Bytes bin = triangleBinFixed();
    TempFile file(makeGlb(triangleJson(bin.size()), bin));
    const auto model = mc::loadGltf(file.path());
    REQUIRE(model.has_value());
    CHECK(model->valid());
    REQUIRE(model->meshes.size() == 1);
    REQUIRE(model->meshes[0].primitives.size() == 1);
    const auto& primitive = model->meshes[0].primitives[0];
    REQUIRE(primitive.positions.size() == 3);
    CHECK(primitive.positions[1].x == doctest::Approx(1.0F));
    CHECK(primitive.positions[2].y == doctest::Approx(1.0F));
    REQUIRE(primitive.indices.size() == 3);
    CHECK(primitive.indices[0] == 0U);
    CHECK(primitive.indices[1] == 1U);
    CHECK(primitive.indices[2] == 2U);
    REQUIRE(model->nodes.size() == 1);
    CHECK(model->nodes[0].mesh == 0);
    REQUIRE(model->active_scene() != nullptr);
    CHECK(model->active_scene()->roots.size() == 1);
}

TEST_CASE("loadGltf：accessor 越过 bufferView 末尾（截断数据）返回 Error") {
    Bytes bin = triangleBinFixed();
    std::string json = triangleJson(bin.size());
    // 把索引 bufferView 的 byteLength 改小，让越界检查触发
    const std::string from = R"({"buffer":0,"byteOffset":36,"byteLength":6})";
    const std::string to = R"({"buffer":0,"byteOffset":36,"byteLength":2})";
    const auto position = json.find(from);
    REQUIRE(position != std::string::npos);
    json.replace(position, from.size(), to);
    TempFile file(makeGlb(json, bin));
    const auto model = mc::loadGltf(file.path());
    CHECK_FALSE(model.has_value());
}

std::string animationJson(std::uint64_t buffer_length) {
    return R"({"asset":{"version":"2.0"},)"
           R"("buffers":[{"byteLength":)" +
           std::to_string(buffer_length) +
           R"(}],)"
           R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
           R"({"buffer":0,"byteOffset":36,"byteLength":6},)"
           R"({"buffer":0,"byteOffset":42,"byteLength":8},)"
           R"({"buffer":0,"byteOffset":50,"byteLength":32}],)"
           R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},)"
           R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},)"
           R"({"bufferView":2,"componentType":5126,"count":2,"type":"SCALAR"},)"
           R"({"bufferView":3,"componentType":5126,"count":2,"type":"VEC4"}],)"
           R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],)"
           R"("nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0,)"
           R"("animations":[{"name":"Leg","samplers":[{"input":2,"output":3,"interpolation":"LINEAR"}],)"
           R"("channels":[{"sampler":0,"target":{"node":0,"path":"rotation"}}]}]})";
}

TEST_CASE("loadGltf：动画通道被解析，sampleAnimation 在关键帧之间插值") {
    Bytes bin = triangleBinFixed();
    appendFloat(bin, 0.0F);
    appendFloat(bin, 1.0F);
    // 90° 绕 Y 轴的四元数 (x, y, z, w) = (0, sin45°, 0, cos45°)。
    appendFloat(bin, 0.0F);
    appendFloat(bin, 0.0F);
    appendFloat(bin, 0.0F);
    appendFloat(bin, 1.0F);
    appendFloat(bin, 0.0F);
    appendFloat(bin, 0.70710678F);
    appendFloat(bin, 0.0F);
    appendFloat(bin, 0.70710678F);

    TempFile file(makeGlb(animationJson(bin.size()), bin));
    const auto model = mc::loadGltf(file.path());
    REQUIRE(model.has_value());
    REQUIRE(model->animations.size() == 1);
    const mc::GltfAnimation& animation = model->animations[0];
    CHECK(animation.name == "Leg");
    REQUIRE(animation.channels.size() == 1);
    CHECK(animation.channels[0].path == mc::GltfAnimationPath::Rotation);
    CHECK(animation.duration == doctest::Approx(1.0F));

    const auto at_start = mc::sampleAnimation(*model, animation, 0.0F);
    REQUIRE(at_start.size() == model->nodes.size());
    CHECK(glm::degrees(glm::angle(glm::quat_cast(at_start[0]))) == doctest::Approx(0.0F).epsilon(0.01));

    const auto at_mid = mc::sampleAnimation(*model, animation, 0.5F);
    CHECK(glm::degrees(glm::angle(glm::quat_cast(at_mid[0]))) == doctest::Approx(45.0F).epsilon(0.01));

    const auto merged = mc::mergeAnimations(*model);
    CHECK(merged.name == "Walk");
    CHECK(merged.duration == doctest::Approx(1.0F));
    CHECK(merged.channels.size() == 1);
}
