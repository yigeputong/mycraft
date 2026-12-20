#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <vector>

#include "game/core/BlockRegistry.h"
#include "game/core/World.h"
#include "game/server/DensityFunction.h"

namespace mg::server {

enum class Biome : uint8_t {
    Ocean,
    DeepOcean,
    Beach,
    Plains,
    SunflowerPlains,
    Forest,
    FlowerForest,
    Desert,
    Badlands,
    Snow,
    IceSpikes,
    Mountain,
    StonyPeaks,
    Jungle,
    BambooJungle,
    Swamp,
    MangroveSwamp
};

enum class GenPhase : uint8_t { Empty = 0, BiomeAndDensity, TerrainBlocks, Features, Lighting, Ready };

struct BiomeRule {
    Biome biome;
    float tempMin, tempMax;
    float humidMin, humidMax;
    float contMin, contMax;
    float erosionMin, erosionMax;
    float weirdnessMin, weirdnessMax;
    float depthMin, depthMax;
};

struct ChunkGenContext {
    int cx = 0, cz = 0;
    int baseX = 0, baseZ = 0;

    GenPhase currentPhase = GenPhase::Empty;
    std::unique_ptr<Chunk> chunk = nullptr;

    struct DensityParams {
        float temp = 0.0f;
        float humid = 0.0f;
        float cont = 0.0f;
        float erosion = 0.0f;
        float weirdness = 0.0f;
        float depth = 0.0f;
    };

    std::array<std::array<DensityParams, 16>, 16> params2D;
    std::array<std::array<int, 16>, 16> surfaceYs;
    std::array<std::array<Biome, 16>, 16> localBiomes;

    DFPtr finalDensity;
    DFPtr caveDensity;

    static constexpr int STEP_XZ = 4;
    static constexpr int STEP_Y = 8;

    static constexpr int GX = 20 / STEP_XZ + 1;
    static constexpr int GY = 256 / STEP_Y + 2;
    static constexpr int GZ = 20 / STEP_XZ + 1;

    std::array<std::array<std::array<float, GZ>, GY>, GX> grid;
    std::array<std::array<std::array<float, GZ>, GY>, GX> caveGrid;
};

struct WorldGenConfig {
    // ===== 宏观尺寸 =====
    float contFreq = 0.0004f;
    float oceanOffset = -0.35f;
    float verticalScale = 1.2f;
    float erosionScale = 0.0015f;

    // ===== 生物群系分布 =====
    float tempFreq = 0.0025f;
    float humidFreq = 0.0030f;

    // ===== 真实度调节 =====
    float ridgeWeight = 0.8f;
    float plainsNoise = 0.015f;

    // ===== 其他保留配置 =====
    float n1FreqXZ = 0.006f;
    float n1FreqY = 0.012f;
    float n2FreqXZ = 0.020f;
    float n2FreqY = 0.040f;
    float n3FreqXZ = 0.045f;
    float n3FreqY = 0.08f;
    float n1Weight = 0.15f;
    float n2Weight = 0.08f;
    float n3Weight = 0.04f;

    float caveFreq = 0.010f;
    float caveThreshold = 0.06f;

    int oceanFloor = 30;
    int coastBase = 60;
    int inlandBase = 70;
    int mtnPeak = 100;
    float contOceanMax = -0.3f;
};

class TerrainGenerator {
public:
    explicit TerrainGenerator(uint32_t seed, const BlockRegistry& reg);

    // ==========================================
    // 数据体检（静态，不依赖种子，也不需要构造实例）
    // ==========================================
    // 返回缺失的必需方块名单；为空表示数据齐全。
    // 调用方必须在创建 WorldSave、打开存档之前调用它。
    static std::vector<std::string> ValidateData(const BlockRegistry& reg);

    // 构造后的体检结果，正常情况下必然为空
    bool IsDataValid() const { return m_missingBlocks.empty(); }
    const std::vector<std::string>& MissingBlocks() const { return m_missingBlocks; }

    // ==========================================
    // JSON 数据驱动入口（可选；不调用则用默认硬编码算法）
    // ==========================================
    // 一站式加载：{ "config": {...}, "biomes": [...], "density": {...}, "caveDensity": {...} }
    void LoadFromJson(const nlohmann::json& j);
    void LoadConfigFromJson(const nlohmann::json& j);
    void LoadBiomeRulesFromJson(const nlohmann::json& arr);

    // ==========================================
    // 查询接口
    // ==========================================
    Biome GetBiome(int wx, int wz) const;
    int GetHeight(int wx, int wz) const;
    bool IsSolidAt(int wx, int wy, int wz) const;
    int GetSurfaceY(int wx, int wz) const;
    // 陆地气候盆地（cont >= -0.10）被湖/河切到海平面以下：内陆淡水，不属于海洋群落。
    bool IsInlandWater(int wx, int wz) const;
    // 地表温度气候值（仅诊断/选择群落参考，不参与渲染色调）。
    float GetTemperature(int wx, int wz) const;

    void LoadBiomeRules(const std::vector<BiomeRule>& rules);

    Chunk GenerateChunk(int cx, int cz) const;

    void GeneratePhase_BiomeAndDensity(ChunkGenContext& ctx) const;
    void GeneratePhase_TerrainBlocks(ChunkGenContext& ctx) const;
    void GeneratePhase_Features(ChunkGenContext& ctx) const;

private:
    PerlinNoise m_noise;
    const BlockRegistry& m_registry;
    WorldGenConfig m_config;

    // 构造时体检：缺失的必需方块名字（ResourceLocation 全名），只收集不抛异常
    std::vector<std::string> m_missingBlocks;

    std::vector<BiomeRule> m_biomeRules;

    BlockId ID_STONE, ID_DIRT, ID_GRASS, ID_SAND, ID_WATER;
    BlockId ID_SNOW, ID_WOOD, ID_LEAVES, ID_TALLGRASS, ID_POPPY, ID_DANDELION;
    BlockId ID_BEDROCK;
    BlockId ID_DEEPSLATE;
    BlockId ID_GRAVEL;
    BlockId ID_RED_SAND;
    BlockId ID_TERRACOTTA;
    BlockId ID_SANDSTONE;

    DFPtr m_finalDensity;
    DFPtr m_caveDensity;
    // 默认地表由三维密度网格改为气候参数驱动的解析高度场；
    // 显式加载旧 density JSON 时才回到 m_finalDensity 路径。
    bool m_naturalTerrain = true;

    // 默认硬编码密度（构造时调用；JSON 加载会覆盖）
    void BuildDefaultDensity();
    // 气候 → 连续高度场（海洋盆地 / 海岸 / 平原 / 丘陵 / 山脊）。
    float ComputeNaturalHeight(int wx, int wz) const;

    Biome DetermineBiome(const ChunkGenContext::DensityParams& p, int surfaceY) const;
    BlockId ApplySurfaceRule(Biome biome, int surfaceY, bool nearWater) const;
    BlockId ApplySubSurfaceRule(Biome biome, int surfaceY, int currentY, bool nearWater) const;
    bool IsCarvedByCave(int wx, int wy, int wz, int surfaceY) const;
    float SampleCaveDiff(int wx, int wy, int wz) const;
    bool IsCaveAt(float diff, int ly, int surfaceY) const;
    BlockId OreForPosition(int wx, int wy, int wz, BlockId base) const;

    ChunkGenContext::DensityParams ComputeParams(int wx, int wz) const;
    float ComputeDensity(int wx, int wy, int wz, const ChunkGenContext::DensityParams& p) const;

    void GenerateTreesForChunk(Chunk& chunk, const std::array<std::array<int, 16>, 16>& surfaceYs,
                               const std::array<std::array<Biome, 16>, 16>& biomes) const;
    bool CanPlaceTree(int wx, int wz, int surfaceY, Biome biome) const;
    void PlaceTree(Chunk& chunk, int wx, int wy, int wz, int height) const;
    uint32_t TreeHash(int cx, int cz, int idx) const;
};

}  // namespace mg::server
