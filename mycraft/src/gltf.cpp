// =============================================================================
// glTF 2.0 / .glb 加载器实现（详见 gltf.hpp 的设计说明）。
//
// 解析边界：整段用 try/catch 包住——nlohmann 的类型错误在库边界统一转成
// Expected 的 Error，符合"引擎不抛异常"的约定，也让截断/损坏的文件只会得到
// 一条可读的错误而不是 terminate。
// =============================================================================
// glm::decompose 在 gtx 扩展里，GLM 要求显式打开实验特性才允许包含。
#define GLM_ENABLE_EXPERIMENTAL
#include "MyCraft/gltf.hpp"

#include <SDL3/SDL_pixels.h>
#include <SDL3/SDL_surface.h>
#include <SDL3_image/SDL_image.h>

#include <nlohmann/json.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "MyCraft/platform.hpp"

namespace mc {
namespace {

using Json = nlohmann::json;

constexpr std::uint32_t kGlbMagic = 0x46546C67U;      // "glTF"
constexpr std::uint32_t kChunkJson = 0x4E4F534AU;   // "JSON"
constexpr std::uint32_t kChunkBin = 0x004E4942U;    // "BIN\0"

struct BufferView {
    const std::byte* data = nullptr;
    std::uint64_t length = 0;
    std::uint64_t stride = 0;
};

std::uint32_t readU32Le(const std::byte* p) {
    return static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[0])) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[1])) << 8U) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[2])) << 16U) |
           (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(p[3])) << 24U);
}

int componentSize(int component_type) {
    switch (component_type) {
        case 5120:  // BYTE
        case 5121:  // UNSIGNED_BYTE
            return 1;
        case 5122:  // SHORT
        case 5123:  // UNSIGNED_SHORT
            return 2;
        case 5125:  // UNSIGNED_INT
        case 5126:  // FLOAT
            return 4;
        default:
            return 0;
    }
}

int typeComponents(std::string_view type) {
    if (type == "SCALAR") {
        return 1;
    }
    if (type == "VEC2") {
        return 2;
    }
    if (type == "VEC3") {
        return 3;
    }
    if (type == "VEC4") {
        return 4;
    }
    if (type == "MAT4") {
        return 16;
    }
    return 0;
}

/// 读一个标量并做 glTF 的 normalized 归一化。越界已在 accessor 层挡住。
float readComponent(const std::byte* p, int component_type, bool normalized) {
    switch (component_type) {
        case 5120: {  // signed byte
            const auto v = static_cast<std::int8_t>(std::to_integer<std::uint8_t>(*p));
            const float f = static_cast<float>(v);
            return normalized ? std::max(f / 127.0F, -1.0F) : f;
        }
        case 5121: {  // unsigned byte
            const float f = static_cast<float>(std::to_integer<std::uint8_t>(*p));
            return normalized ? f / 255.0F : f;
        }
        case 5122: {  // signed short
            const auto raw = static_cast<std::uint16_t>(
                std::to_integer<std::uint8_t>(p[0]) |
                (std::to_integer<std::uint8_t>(p[1]) << 8U));
            const float f = static_cast<float>(static_cast<std::int16_t>(raw));
            return normalized ? std::max(f / 32767.0F, -1.0F) : f;
        }
        case 5123: {  // unsigned short
            const auto raw = static_cast<std::uint16_t>(
                std::to_integer<std::uint8_t>(p[0]) |
                (std::to_integer<std::uint8_t>(p[1]) << 8U));
            const float f = static_cast<float>(raw);
            return normalized ? f / 65535.0F : f;
        }
        case 5125: {  // unsigned int
            const float f = static_cast<float>(readU32Le(p));
            return normalized ? f / 4294967295.0F : f;
        }
        case 5126: {  // float
            std::uint32_t bits = readU32Le(p);
            float value = 0.0F;
            std::memcpy(&value, &bits, sizeof(value));
            return value;
        }
        default:
            return 0.0F;
    }
}

std::optional<std::vector<std::byte>> decodeBase64(std::string_view text) {
    auto value_of = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') {
            return c - 'A';
        }
        if (c >= 'a' && c <= 'z') {
            return c - 'a' + 26;
        }
        if (c >= '0' && c <= '9') {
            return c - '0' + 52;
        }
        if (c == '+' || c == '-') {
            return 62;
        }
        if (c == '/' || c == '_') {
            return 63;
        }
        return -1;
    };

    std::vector<std::byte> out;
    out.reserve(text.size() * 3 / 4 + 3);
    int accumulator = 0;
    int bits = 0;
    for (const char c : text) {
        if (c == '=' ) {
            break;
        }
        const int value = value_of(c);
        if (value < 0) {
            if (c == '\n' || c == '\r' || c == ' ' || c == '\t') {
                continue;
            }
            return std::nullopt;
        }
        accumulator = (accumulator << 6) | value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::byte>((accumulator >> bits) & 0xFF));
        }
    }
    return out;
}

/// 解析 data:...;base64,xxxx。
std::optional<std::vector<std::byte>> decodeDataUri(std::string_view uri) {
    if (!uri.starts_with("data:")) {
        return std::nullopt;
    }
    const auto comma = uri.find(',');
    if (comma == std::string_view::npos) {
        return std::nullopt;
    }
    const auto meta = uri.substr(0, comma);
    if (meta.find(";base64") == std::string_view::npos) {
        return std::nullopt;
    }
    return decodeBase64(uri.substr(comma + 1));
}

Expected<std::vector<std::byte>> readWholeFile(const std::string& path) {
    auto bytes = readFileBytes(path);
    if (!bytes) {
        return failAs<std::vector<std::byte>>("读取失败: " + std::string(errorText(bytes.error())));
    }
    return std::move(*bytes);
}

struct ParsedGltf {
    Json root;
    std::vector<std::vector<std::byte>> buffers;
};

/// GLB：12 字节头 + chunk 序列；只认版本 2。
Expected<ParsedGltf> parseGlb(const std::vector<std::byte>& file, const std::string& path) {
    if (file.size() < 20) {
        return failAs<ParsedGltf>("GLB 太小（" + std::to_string(file.size()) + " 字节）: " + path);
    }
    if (readU32Le(file.data()) != kGlbMagic) {
        return failAs<ParsedGltf>("不是 GLB（魔数不符）: " + path);
    }
    const std::uint32_t version = readU32Le(file.data() + 4);
    if (version != 2) {
        return failAs<ParsedGltf>("不支持的 GLB 版本 " + std::to_string(version) + ": " + path);
    }
    const std::uint32_t total = readU32Le(file.data() + 8);
    if (total > file.size()) {
        return failAs<ParsedGltf>("GLB 头声明 " + std::to_string(total) + " 字节，文件只有 " +
                                  std::to_string(file.size()) + " 字节（截断）: " + path);
    }

    ParsedGltf parsed;
    bool have_json = false;
    std::size_t offset = 12;
    while (offset + 8 <= total) {
        const std::uint32_t chunk_length = readU32Le(file.data() + offset);
        const std::uint32_t chunk_type = readU32Le(file.data() + offset + 4);
        offset += 8;
        if (offset + chunk_length > total) {
            return failAs<ParsedGltf>("GLB chunk 越界（需要 " + std::to_string(chunk_length) +
                                      " 字节，剩 " + std::to_string(total - offset) + "）: " + path);
        }
        if (chunk_type == kChunkJson) {
            if (have_json) {
                return failAs<ParsedGltf>("GLB 含多个 JSON chunk: " + path);
            }
            const std::string_view text(reinterpret_cast<const char*>(file.data() + offset), chunk_length);
            parsed.root = Json::parse(text, nullptr, false);
            if (parsed.root.is_discarded()) {
                return failAs<ParsedGltf>("GLB 的 JSON chunk 不是合法 JSON（常由截断引起）: " + path);
            }
            have_json = true;
        } else if (chunk_type == kChunkBin) {
            parsed.buffers.emplace_back(file.begin() + static_cast<std::ptrdiff_t>(offset),
                                        file.begin() + static_cast<std::ptrdiff_t>(offset + chunk_length));
        }
        // chunk 按 4 字节对齐
        offset += chunk_length;
        offset = (offset + 3U) & ~static_cast<std::size_t>(3U);
    }
    if (!have_json) {
        return failAs<ParsedGltf>("GLB 缺少 JSON chunk: " + path);
    }
    return parsed;
}

Expected<ParsedGltf> parseGltfJson(const std::vector<std::byte>& file, const std::string& path) {
    ParsedGltf parsed;
    const std::string_view text(reinterpret_cast<const char*>(file.data()), file.size());
    parsed.root = Json::parse(text, nullptr, false);
    if (parsed.root.is_discarded()) {
        return failAs<ParsedGltf>("不是合法 JSON: " + path);
    }
    return parsed;
}

/// 把 buffers[] 解析成字节数组（GLB 内嵌 / 相对路径 / data URI）。
Expected<std::vector<std::vector<std::byte>>> resolveBuffers(const Json& root, const std::string& path,
                                                            std::vector<std::vector<std::byte>> bin_chunks) {
    std::vector<std::vector<std::byte>> buffers;
    const auto& list = root.at("buffers");
    if (!list.is_array()) {
        return failAs<std::vector<std::vector<std::byte>>>("buffers 不是数组: " + path);
    }
    buffers.reserve(list.size());
    const std::string dir = pathParent(path);
    std::size_t bin_index = 0;
    for (const auto& item : list) {
        const std::uint64_t declared = item.value("byteLength", std::uint64_t{0});
        const auto uri_it = item.find("uri");
        if (uri_it == item.end()) {
            // GLB 的 BIN chunk
            if (bin_index >= bin_chunks.size()) {
                return failAs<std::vector<std::vector<std::byte>>>("buffer 无 uri 但 GLB 没有 BIN chunk: " + path);
            }
            buffers.push_back(std::move(bin_chunks[bin_index++]));
        } else if (!uri_it->is_string()) {
            return failAs<std::vector<std::vector<std::byte>>>("buffer.uri 不是字符串: " + path);
        } else {
            const std::string uri = uri_it->get<std::string>();
            if (auto decoded = decodeDataUri(uri)) {
                buffers.push_back(std::move(*decoded));
            } else {
                auto bytes = readWholeFile(pathJoin(dir, uri));
                if (!bytes) {
                    return failAs<std::vector<std::vector<std::byte>>>("外部 buffer 读取失败: " +
                                                                      std::string(errorText(bytes.error())));
                }
                buffers.push_back(std::move(*bytes));
            }
        }
        if (buffers.back().size() < declared) {
            return failAs<std::vector<std::vector<std::byte>>>(
                "buffer 声明 " + std::to_string(declared) + " 字节，实际只有 " +
                std::to_string(buffers.back().size()) + " 字节（截断）: " + path);
        }
    }
    return buffers;
}

Expected<BufferView> resolveBufferView(const Json& root, const std::vector<std::vector<std::byte>>& buffers,
                                       int index, const std::string& path) {
    const auto& views = root.at("bufferViews");
    if (!views.is_array() || index < 0 || static_cast<std::size_t>(index) >= views.size()) {
        return failAs<BufferView>("bufferView 下标越界: " + std::to_string(index) + " @ " + path);
    }
    const auto& view = views[static_cast<std::size_t>(index)];
    const int buffer_index = view.value("buffer", -1);
    if (buffer_index < 0 || static_cast<std::size_t>(buffer_index) >= buffers.size()) {
        return failAs<BufferView>("bufferView 引用了不存在的 buffer: " + path);
    }
    const std::uint64_t offset = view.value("byteOffset", std::uint64_t{0});
    const std::uint64_t length = view.value("byteLength", std::uint64_t{0});
    const std::uint64_t stride = view.value("byteStride", std::uint64_t{0});
    const auto& buffer = buffers[static_cast<std::size_t>(buffer_index)];
    if (offset > buffer.size() || length > buffer.size() - offset) {
        return failAs<BufferView>("bufferView 越过 buffer 末尾（截断）: " + path);
    }
    BufferView out;
    out.data = buffer.data() + offset;
    out.length = length;
    out.stride = stride;
    return out;
}

struct AccessorMeta {
    int buffer_view = -1;
    std::uint64_t byte_offset = 0;
    int component_type = 0;
    bool normalized = false;
    std::uint64_t count = 0;
    int components = 0;
};

Expected<AccessorMeta> accessorMeta(const Json& root, int index, const std::string& path) {
    const auto& accessors = root.at("accessors");
    if (!accessors.is_array() || index < 0 || static_cast<std::size_t>(index) >= accessors.size()) {
        return failAs<AccessorMeta>("accessor 下标越界: " + std::to_string(index) + " @ " + path);
    }
    const auto& a = accessors[static_cast<std::size_t>(index)];
    AccessorMeta meta;
    meta.buffer_view = a.value("bufferView", -1);
    meta.byte_offset = a.value("byteOffset", std::uint64_t{0});
    meta.component_type = a.value("componentType", 0);
    meta.normalized = a.value("normalized", false);
    meta.count = a.value("count", std::uint64_t{0});
    meta.components = typeComponents(a.value("type", std::string{}));
    if (meta.components == 0) {
        return failAs<AccessorMeta>("accessor 的 type 非法: " + path);
    }
    if (componentSize(meta.component_type) == 0) {
        return failAs<AccessorMeta>("accessor 的 componentType 非法: " + std::to_string(meta.component_type));
    }
    return meta;
}

Expected<std::uint64_t> accessorByteStride(const Json& root, const std::vector<std::vector<std::byte>>& buffers,
                                           const AccessorMeta& meta, const std::string& path) {
    if (meta.buffer_view < 0) {
        return failAs<std::uint64_t>("accessor 没有 bufferView（稀疏 accessor 不支持）: " + path);
    }
    auto view = resolveBufferView(root, buffers, meta.buffer_view, path);
    if (!view) {
        return failAs<std::uint64_t>(errorText(view.error()));
    }
    const std::uint64_t element = static_cast<std::uint64_t>(componentSize(meta.component_type) * meta.components);
    const std::uint64_t stride = view->stride != 0 ? view->stride : element;
    if (meta.count > 0) {
        const std::uint64_t needed = meta.byte_offset + (meta.count - 1) * stride + element;
        if (needed > view->length || meta.byte_offset > view->length) {
            return failAs<std::uint64_t>("accessor 越过 bufferView 末尾（截断）: " + path);
        }
    }
    return stride;
}

/// 读成 float 数组（每元素 components 个分量），normalized 已应用。
Expected<std::vector<float>> readAccessorFloats(const Json& root, const std::vector<std::vector<std::byte>>& buffers,
                                                int index, int expected_components, const std::string& path) {
    auto meta = accessorMeta(root, index, path);
    if (!meta) {
        return failAs<std::vector<float>>(errorText(meta.error()));
    }
    if (meta->components != expected_components) {
        return failAs<std::vector<float>>("accessor 分量数不符（期望 " + std::to_string(expected_components) +
                                          "，实际 " + std::to_string(meta->components) + "）: " + path);
    }
    auto stride = accessorByteStride(root, buffers, *meta, path);
    if (!stride) {
        return failAs<std::vector<float>>(errorText(stride.error()));
    }
    const auto& views = root.at("bufferViews");
    const int buffer_index = views[static_cast<std::size_t>(meta->buffer_view)].value("buffer", -1);
    const auto& buffer = buffers[static_cast<std::size_t>(buffer_index)];
    const std::uint64_t view_offset = views[static_cast<std::size_t>(meta->buffer_view)].value("byteOffset", std::uint64_t{0});
    const std::byte* base = buffer.data() + view_offset + meta->byte_offset;

    std::vector<float> out(static_cast<std::size_t>(meta->count) * static_cast<std::size_t>(expected_components));
    for (std::uint64_t i = 0; i < meta->count; ++i) {
        for (int c = 0; c < expected_components; ++c) {
            const std::byte* p = base + i * (*stride) + static_cast<std::uint64_t>(c * componentSize(meta->component_type));
            out[static_cast<std::size_t>(i) * static_cast<std::size_t>(expected_components) +
                static_cast<std::size_t>(c)] = readComponent(p, meta->component_type, meta->normalized);
        }
    }
    return out;
}

Expected<std::vector<std::uint32_t>> readAccessorIndices(const Json& root,
                                                        const std::vector<std::vector<std::byte>>& buffers,
                                                        int index, const std::string& path) {
    auto meta = accessorMeta(root, index, path);
    if (!meta) {
        return failAs<std::vector<std::uint32_t>>(errorText(meta.error()));
    }
    if (meta->components != 1) {
        return failAs<std::vector<std::uint32_t>>("indices accessor 不是 SCALAR: " + path);
    }
    auto floats = readAccessorFloats(root, buffers, index, 1, path);
    if (!floats) {
        return failAs<std::vector<std::uint32_t>>(errorText(floats.error()));
    }
    std::vector<std::uint32_t> out;
    out.reserve(floats->size());
    for (const float value : *floats) {
        if (value < 0.0F || value > 4294967040.0F) {
            return failAs<std::vector<std::uint32_t>>("indices 取值非法: " + path);
        }
        out.push_back(static_cast<std::uint32_t>(value));
    }
    return out;
}

glm::mat4 nodeTransform(const Json& node, const std::string& path) {
    if (const auto it = node.find("matrix"); it != node.end() && it->is_array() && it->size() == 16) {
        glm::mat4 m{1.0F};
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                m[c][r] = (*it)[static_cast<std::size_t>(c * 4 + r)].get<float>();
            }
        }
        return m;
    }
    const glm::vec3 translation = node.contains("translation")
                                      ? glm::vec3(node["translation"][0].get<float>(), node["translation"][1].get<float>(),
                                                  node["translation"][2].get<float>())
                                      : glm::vec3(0.0F);
    glm::quat rotation(1.0F, 0.0F, 0.0F, 0.0F);
    if (const auto it = node.find("rotation"); it != node.end() && it->is_array() && it->size() == 4) {
        // glTF 存的是 (x, y, z, w)，glm 构造是 (w, x, y, z)。
        rotation = glm::quat((*it)[3].get<float>(), (*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>());
    }
    const glm::vec3 scale = node.contains("scale")
                                ? glm::vec3(node["scale"][0].get<float>(), node["scale"][1].get<float>(),
                                            node["scale"][2].get<float>())
                                : glm::vec3(1.0F);
    (void)path;
    return glm::translate(glm::mat4(1.0F), translation) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0F), scale);
}

std::optional<GltfImage> decodeImageBytes(const std::vector<std::byte>& bytes) {
    if (bytes.empty()) {
        return std::nullopt;
    }
    SDL_IOStream* io = SDL_IOFromConstMem(bytes.data(), static_cast<int>(bytes.size()));
    if (io == nullptr) {
        return std::nullopt;
    }
    SDL_Surface* loaded = IMG_Load_IO(io, true);
    if (loaded == nullptr) {
        SDL_CloseIO(io);
        return std::nullopt;
    }
    SDL_Surface* converted = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_ABGR8888);
    SDL_DestroySurface(loaded);
    if (converted == nullptr) {
        SDL_CloseIO(io);
        return std::nullopt;
    }
    GltfImage image;
    image.width = static_cast<std::uint32_t>(converted->w);
    image.height = static_cast<std::uint32_t>(converted->h);
    image.rgba.resize(static_cast<std::size_t>(image.width) * image.height * 4U);
    const auto* pixels = static_cast<const std::byte*>(converted->pixels);
    const std::size_t row_bytes = static_cast<std::size_t>(image.width) * 4U;
    for (std::uint32_t y = 0; y < image.height; ++y) {
        std::memcpy(image.rgba.data() + static_cast<std::size_t>(y) * row_bytes,
                    pixels + static_cast<std::size_t>(converted->pitch) * y, row_bytes);
    }
    SDL_DestroySurface(converted);
    SDL_CloseIO(io);
    return image;
}

Expected<GltfModel> build(const Json& root, std::vector<std::vector<std::byte>> bin_chunks, const std::string& path) {
    GltfModel model;
    if (!root.contains("asset") || !root["asset"].contains("version") ||
        !root["asset"]["version"].is_string() || !root["asset"]["version"].get<std::string>().starts_with("2.")) {
        return failAs<GltfModel>("不是 glTF 2.x: " + path);
    }
    if (!root.contains("buffers") || !root.contains("accessors")) {
        return failAs<GltfModel>("缺少 buffers/accessors: " + path);
    }
    auto buffers = resolveBuffers(root, path, std::move(bin_chunks));
    if (!buffers) {
        return failAs<GltfModel>(errorText(buffers.error()));
    }

    // ---- meshes ----
    if (root.contains("meshes") && root["meshes"].is_array()) {
        for (const auto& mesh : root["meshes"]) {
            GltfMesh out_mesh;
            out_mesh.name = mesh.value("name", std::string{});
            if (mesh.contains("primitives") && mesh["primitives"].is_array()) {
                for (const auto& primitive : mesh["primitives"]) {
                    const int mode = primitive.value("mode", 4);
                    if (mode != 4) {
                        return failAs<GltfModel>("primitive.mode " + std::to_string(mode) +
                                                 " 不是三角形（暂只支持 TRIANGLES）: " + path);
                    }
                    if (!primitive.contains("attributes") || !primitive["attributes"].contains("POSITION")) {
                        return failAs<GltfModel>("primitive 缺少 POSITION: " + path);
                    }
                    GltfPrimitive out_primitive;
                    const auto& attributes = primitive["attributes"];
                    auto positions = readAccessorFloats(root, *buffers, attributes["POSITION"].get<int>(), 3, path);
                    if (!positions) {
                        return failAs<GltfModel>(errorText(positions.error()));
                    }
                    out_primitive.positions.reserve(positions->size() / 3U);
                    for (std::size_t i = 0; i + 2 < positions->size(); i += 3) {
                        out_primitive.positions.emplace_back((*positions)[i], (*positions)[i + 1], (*positions)[i + 2]);
                    }
                    if (const auto it = attributes.find("NORMAL"); it != attributes.end()) {
                        auto normals = readAccessorFloats(root, *buffers, it->get<int>(), 3, path);
                        if (!normals) {
                            return failAs<GltfModel>(errorText(normals.error()));
                        }
                        out_primitive.normals.reserve(normals->size() / 3U);
                        for (std::size_t i = 0; i + 2 < normals->size(); i += 3) {
                            out_primitive.normals.emplace_back((*normals)[i], (*normals)[i + 1], (*normals)[i + 2]);
                        }
                    }
                    if (const auto it = attributes.find("TEXCOORD_0"); it != attributes.end()) {
                        auto uvs = readAccessorFloats(root, *buffers, it->get<int>(), 2, path);
                        if (!uvs) {
                            return failAs<GltfModel>(errorText(uvs.error()));
                        }
                        out_primitive.uvs.reserve(uvs->size() / 2U);
                        for (std::size_t i = 0; i + 1 < uvs->size(); i += 2) {
                            out_primitive.uvs.emplace_back((*uvs)[i], (*uvs)[i + 1]);
                        }
                    }
                    if (const auto it = primitive.find("indices"); it != primitive.end() && !it->is_null()) {
                        auto indices = readAccessorIndices(root, *buffers, it->get<int>(), path);
                        if (!indices) {
                            return failAs<GltfModel>(errorText(indices.error()));
                        }
                        out_primitive.indices = std::move(*indices);
                    }
                    out_primitive.material = primitive.value("material", -1);
                    out_mesh.primitives.push_back(std::move(out_primitive));
                }
            }
            model.meshes.push_back(std::move(out_mesh));
        }
    }

    // ---- materials ----
    if (root.contains("materials") && root["materials"].is_array()) {
        for (const auto& material : root["materials"]) {
            GltfMaterial out_material;
            out_material.double_sided = material.value("doubleSided", false);
            if (material.contains("pbrMetallicRoughness")) {
                const auto& pbr = material["pbrMetallicRoughness"];
                if (pbr.contains("baseColorFactor") && pbr["baseColorFactor"].is_array() && pbr["baseColorFactor"].size() == 4) {
                    out_material.base_color_factor = glm::vec4(pbr["baseColorFactor"][0].get<float>(),
                                                              pbr["baseColorFactor"][1].get<float>(),
                                                              pbr["baseColorFactor"][2].get<float>(),
                                                              pbr["baseColorFactor"][3].get<float>());
                }
                if (pbr.contains("baseColorTexture") && pbr["baseColorTexture"].contains("index")) {
                    out_material.base_color_texture = pbr["baseColorTexture"]["index"].get<int>();
                }
            }
            model.materials.push_back(std::move(out_material));
        }
    }

    // ---- images / textures ----
    const std::vector<std::vector<std::byte>> buffer_snapshot = *buffers;
    if (root.contains("images") && root["images"].is_array()) {
        for (const auto& image : root["images"]) {
            std::vector<std::byte> bytes;
            if (image.contains("bufferView") && static_cast<std::size_t>(image["bufferView"].get<int>()) < root["bufferViews"].size()) {
                auto view = resolveBufferView(root, buffer_snapshot, image["bufferView"].get<int>(), path);
                if (!view) {
                    return failAs<GltfModel>(errorText(view.error()));
                }
                bytes.assign(view->data, view->data + view->length);
            } else if (image.contains("uri") && image["uri"].is_string()) {
                const std::string uri = image["uri"].get<std::string>();
                if (auto decoded = decodeDataUri(uri)) {
                    bytes = std::move(*decoded);
                } else {
                    auto loaded = readWholeFile(pathJoin(pathParent(path), uri));
                    if (!loaded) {
                        return failAs<GltfModel>(errorText(loaded.error()));
                    }
                    bytes = std::move(*loaded);
                }
            }
            if (auto decoded = decodeImageBytes(bytes)) {
                model.images.push_back(std::move(*decoded));
            } else {
                // 图片坏了不阻塞几何：留空占位，调用方按"无贴图"处理。
                model.images.emplace_back();
            }
        }
    }
    if (root.contains("textures") && root["textures"].is_array()) {
        for (const auto& texture : root["textures"]) {
            GltfTexture out_texture;
            out_texture.image = texture.value("source", -1);
            if (texture.contains("sampler") && texture["sampler"].is_number_integer() &&
                root.contains("samplers") && static_cast<std::size_t>(texture["sampler"].get<int>()) < root["samplers"].size()) {
                const auto& sampler = root["samplers"][static_cast<std::size_t>(texture["sampler"].get<int>())];
                const int mag = sampler.value("magFilter", 0);
                out_texture.nearest_filter = (mag == 9728);
                const int wrap = sampler.value("wrapS", 10497);
                out_texture.repeat_wrap = (wrap == 10497);
            }
            model.textures.push_back(out_texture);
        }
    }

    // ---- nodes / scenes ----
    if (root.contains("nodes") && root["nodes"].is_array()) {
        for (const auto& node : root["nodes"]) {
            GltfNode out_node;
            out_node.name = node.value("name", std::string{});
            out_node.local = nodeTransform(node, path);
            out_node.mesh = node.value("mesh", -1);
            if (node.contains("children") && node["children"].is_array()) {
                for (const auto& child : node["children"]) {
                    out_node.children.push_back(child.get<int>());
                }
            }
            // rest TRS：写 matrix 的节点靠分解拿回分量，动画采样时未覆盖的分量
            // 就沿用这里的值。
            if (node.contains("matrix") && node["matrix"].is_array() && node["matrix"].size() == 16) {
                glm::vec3 skew{0.0F};
                glm::vec4 perspective{0.0F};
                if (!glm::decompose(out_node.local, out_node.scale, out_node.rotation,
                                    out_node.translation, skew, perspective)) {
                    out_node.scale = glm::vec3(1.0F);
                    out_node.rotation = glm::quat(1.0F, 0.0F, 0.0F, 0.0F);
                    out_node.translation = glm::vec3(0.0F);
                }
            } else {
                if (node.contains("translation") && node["translation"].is_array() && node["translation"].size() == 3) {
                    out_node.translation = glm::vec3(node["translation"][0].get<float>(),
                                                     node["translation"][1].get<float>(),
                                                     node["translation"][2].get<float>());
                }
                if (node.contains("rotation") && node["rotation"].is_array() && node["rotation"].size() == 4) {
                    out_node.rotation = glm::quat(node["rotation"][3].get<float>(),  // w
                                                  node["rotation"][0].get<float>(),  // x
                                                  node["rotation"][1].get<float>(),  // y
                                                  node["rotation"][2].get<float>()); // z
                }
                if (node.contains("scale") && node["scale"].is_array() && node["scale"].size() == 3) {
                    out_node.scale = glm::vec3(node["scale"][0].get<float>(),
                                               node["scale"][1].get<float>(),
                                               node["scale"][2].get<float>());
                }
            }
            model.nodes.push_back(std::move(out_node));
        }
    }
    if (root.contains("scenes") && root["scenes"].is_array()) {
        for (const auto& scene : root["scenes"]) {
            GltfScene out_scene;
            out_scene.name = scene.value("name", std::string{});
            if (scene.contains("nodes") && scene["nodes"].is_array()) {
                for (const auto& root_node : scene["nodes"]) {
                    out_scene.roots.push_back(root_node.get<int>());
                }
            }
            model.scenes.push_back(std::move(out_scene));
        }
    }
    model.default_scene = root.value("scene", -1);

    // ---- animations ----
    if (root.contains("animations") && root["animations"].is_array()) {
        for (const auto& animation : root["animations"]) {
            GltfAnimation out_animation;
            out_animation.name = animation.value("name", std::string{});
            if (animation.contains("channels") && animation["channels"].is_array()) {
                for (const auto& channel : animation["channels"]) {
                    if (!channel.contains("sampler") || !channel.contains("target")) {
                        continue;
                    }
                    const std::size_t sampler_index = channel["sampler"].get<std::size_t>();
                    if (!animation.contains("samplers") || sampler_index >= animation["samplers"].size()) {
                        continue;
                    }
                    const auto& target = channel["target"];
                    if (!target.contains("node") || !target.contains("path")) {
                        continue;
                    }
                    const std::string target_path = target["path"].get<std::string>();
                    GltfAnimationPath animation_path = GltfAnimationPath::Rotation;
                    int components = 4;
                    if (target_path == "translation") {
                        animation_path = GltfAnimationPath::Translation;
                        components = 3;
                    } else if (target_path == "scale") {
                        animation_path = GltfAnimationPath::Scale;
                        components = 3;
                    } else if (target_path != "rotation") {
                        continue;  // weights 等暂不支持
                    }

                    const auto& sampler = animation["samplers"][sampler_index];
                    const std::string interpolation = sampler.value("interpolation", std::string{"LINEAR"});
                    if (interpolation == "CUBICSPLINE") {
                        // 三次样条的关键帧值混着切向量，直接当线性采样会画错。
                        continue;
                    }
                    if (!sampler.contains("input") || !sampler.contains("output")) {
                        continue;
                    }
                    auto times = readAccessorFloats(root, *buffers, sampler["input"].get<int>(), 1, path);
                    if (!times) {
                        return failAs<GltfModel>(errorText(times.error()));
                    }
                    auto values = readAccessorFloats(root, *buffers, sampler["output"].get<int>(), components, path);
                    if (!values) {
                        return failAs<GltfModel>(errorText(values.error()));
                    }
                    if (times->empty() || values->size() != times->size() * static_cast<std::size_t>(components)) {
                        continue;  // 时间/关键帧数量对不上，跳过通道而不是整套失败
                    }
                    GltfAnimationChannel out_channel;
                    out_channel.node = target["node"].get<int>();
                    out_channel.path = animation_path;
                    out_channel.step = interpolation == "STEP";
                    out_channel.times = std::move(*times);
                    out_channel.values = std::move(*values);
                    out_animation.duration = std::max(out_animation.duration, out_channel.times.back());
                    out_animation.channels.push_back(std::move(out_channel));
                }
            }
            model.animations.push_back(std::move(out_animation));
        }
    }
    return model;
}

}  // namespace

namespace {

// 关键帧查找：返回插值所在区间的前一个下标，以及 [0,1] 的混合系数。
std::pair<std::size_t, float> locateKey(const std::vector<float>& times, float time, bool step) {
    std::size_t index = 0;
    if (time >= times.back()) {
        index = times.size() - 1;
    } else {
        while (index + 1 < times.size() && times[index + 1] <= time) {
            ++index;
        }
    }
    float blend = 0.0F;
    if (!step && index + 1 < times.size() && times[index + 1] > times[index]) {
        blend = (time - times[index]) / (times[index + 1] - times[index]);
        blend = std::clamp(blend, 0.0F, 1.0F);
    }
    return {index, blend};
}

glm::quat readRotationKey(const GltfAnimationChannel& channel, std::size_t key) {
    const std::size_t base = key * 4;
    return glm::quat(channel.values[base + 3], channel.values[base + 0],
                     channel.values[base + 1], channel.values[base + 2]);
}

glm::vec3 readVectorKey(const GltfAnimationChannel& channel, std::size_t key) {
    const std::size_t base = key * 3;
    return glm::vec3(channel.values[base + 0], channel.values[base + 1], channel.values[base + 2]);
}

}  // namespace

std::vector<glm::mat4> sampleAnimation(const GltfModel& model, const GltfAnimation& animation, float time) {
    std::vector<glm::vec3> translations;
    std::vector<glm::quat> rotations;
    std::vector<glm::vec3> scales;
    translations.reserve(model.nodes.size());
    rotations.reserve(model.nodes.size());
    scales.reserve(model.nodes.size());
    for (const GltfNode& node : model.nodes) {
        translations.push_back(node.translation);
        rotations.push_back(node.rotation);
        scales.push_back(node.scale);
    }

    const float clamped_time = std::clamp(time, 0.0F, animation.duration);
    for (const GltfAnimationChannel& channel : animation.channels) {
        if (channel.node < 0 || channel.node >= static_cast<int>(model.nodes.size())) {
            continue;
        }
        if (channel.times.empty() || channel.values.empty()) {
            continue;
        }
        const auto node_index = static_cast<std::size_t>(channel.node);
        const auto [index, blend] = locateKey(channel.times, clamped_time, channel.step);
        if (channel.path == GltfAnimationPath::Rotation) {
            if (channel.values.size() < channel.times.size() * 4) {
                continue;
            }
            glm::quat rotation = readRotationKey(channel, index);
            if (blend > 0.0F) {
                rotation = glm::slerp(rotation, readRotationKey(channel, index + 1), blend);
            }
            rotations[node_index] = glm::normalize(rotation);
        } else if (channel.path == GltfAnimationPath::Translation) {
            if (channel.values.size() < channel.times.size() * 3) {
                continue;
            }
            glm::vec3 value = readVectorKey(channel, index);
            if (blend > 0.0F) {
                value = glm::mix(value, readVectorKey(channel, index + 1), blend);
            }
            translations[node_index] = value;
        } else {
            if (channel.values.size() < channel.times.size() * 3) {
                continue;
            }
            glm::vec3 value = readVectorKey(channel, index);
            if (blend > 0.0F) {
                value = glm::mix(value, readVectorKey(channel, index + 1), blend);
            }
            scales[node_index] = value;
        }
    }

    std::vector<glm::mat4> locals;
    locals.reserve(model.nodes.size());
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        locals.push_back(glm::translate(glm::mat4(1.0F), translations[i]) *
                         glm::mat4_cast(rotations[i]) *
                         glm::scale(glm::mat4(1.0F), scales[i]));
    }
    return locals;
}

GltfAnimation mergeAnimations(const GltfModel& model) {
    GltfAnimation merged;
    if (!model.animations.empty()) {
        // 名字只是给调试看的；旧客户端把合并后的动画固定叫 Walk。
        merged.name = "Walk";
    }
    for (const GltfAnimation& animation : model.animations) {
        merged.duration = std::max(merged.duration, animation.duration);
        merged.channels.insert(merged.channels.end(), animation.channels.begin(), animation.channels.end());
    }
    return merged;
}

Expected<GltfModel> loadGltf(const std::string& path) {
    try {
        auto bytes = readWholeFile(path);
        if (!bytes) {
            return failAs<GltfModel>(errorText(bytes.error()));
        }
        if (bytes->size() >= 4 && readU32Le(bytes->data()) == kGlbMagic) {
            auto parsed = parseGlb(*bytes, path);
            if (!parsed) {
                return failAs<GltfModel>(errorText(parsed.error()));
            }
            return build(parsed->root, std::move(parsed->buffers), path);
        }
        auto parsed = parseGltfJson(*bytes, path);
        if (!parsed) {
            return failAs<GltfModel>(errorText(parsed.error()));
        }
        std::vector<std::vector<std::byte>> no_bin;
        return build(parsed->root, std::move(no_bin), path);
    } catch (const std::exception& e) {
        return failAs<GltfModel>(std::string("glTF 解析异常: ") + e.what() + " @ " + path);
    }
}

}  // namespace mc

