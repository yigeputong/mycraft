// 自然地形生成器的契约：气候多样性、水面、层序、确定性。
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <MyCraft/data.hpp>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <doctest/doctest.h>
#include <iostream>
#include <map>
#include <string>

#include "game/server/WorldGenerator.h"

namespace {
mc::GameData loadData() {
    mc::GameData data;
    const auto diagnostics = mc::DataLoader::Load(MC_GAME_ASSETS_DIR, data);
    for (const auto& diagnostic : diagnostics) {
        if (diagnostic.severity == mc::Severity::Error) FAIL("data load failed: " << diagnostic.message);
    }
    REQUIRE(data.IsLoaded());
    return data;
}
const char* biomeName(mg::server::Biome b) {
    switch (b) {
        case mg::server::Biome::Ocean: return "Ocean"; case mg::server::Biome::DeepOcean: return "DeepOcean";
        case mg::server::Biome::Beach: return "Beach"; case mg::server::Biome::Plains: return "Plains";
        case mg::server::Biome::Forest: return "Forest"; case mg::server::Biome::FlowerForest: return "FlowerForest";
        case mg::server::Biome::Desert: return "Desert"; case mg::server::Biome::Badlands: return "Badlands";
        case mg::server::Biome::Snow: return "Snow"; case mg::server::Biome::IceSpikes: return "IceSpikes";
        case mg::server::Biome::Mountain: return "Mountain"; case mg::server::Biome::StonyPeaks: return "StonyPeaks";
        case mg::server::Biome::Jungle: return "Jungle"; case mg::server::Biome::Swamp: return "Swamp";
        case mg::server::Biome::MangroveSwamp: return "MangroveSwamp";
        default: return "Other";
    }
}
uint64_t chunkHash(const mg::Chunk& c) {
    uint64_t h = 1469598103934665603ULL;
    for (const auto b : c.blocks) { h ^= static_cast<uint64_t>(b) + 0x9e3779b97f4a7c15ULL; h *= 1099511628211ULL; h ^= h >> 29; }
    return h;
}
struct Survey { int count=0, low=0, shallowWater=0, inlandWater=0, coastPlain=0, hills=0, peaks=0, maxH=-1, minH=999; std::pair<int,int> inlandAt{}; int inlandDist=1<<30; std::pair<int,int> warmInlandAt{}; int warmInlandDist=1<<30; int warmInland=0; std::map<std::string,int> biomes; std::map<std::string,std::pair<int,int>> samples; std::map<std::string,int> sampleY; std::map<std::string,int> sampleDist; std::vector<int> heights; std::pair<int,int> highAt{}; };
Survey survey(const mc::GameData& data, uint32_t seed, int step, int range) {
    mg::server::TerrainGenerator generator(seed, data); Survey s;
    for (int z=-range; z<=range; z+=step) for (int x=-range; x<=range; x+=step) {
        int h=generator.GetSurfaceY(x,z); ++s.count; s.heights.push_back(h); s.minH=std::min(s.minH,h); s.maxH=std::max(s.maxH,h);
        if (generator.IsInlandWater(x, z)) { ++s.inlandWater; const int id2 = x * x + z * z; if (id2 < s.inlandDist) { s.inlandDist = id2; s.inlandAt = {x, z}; } if (generator.GetTemperature(x, z) > 0.0F && id2 < s.warmInlandDist) { s.warmInlandDist = id2; s.warmInlandAt = {x, z}; ++s.warmInland; } }
        if (h<48) ++s.low; else if (h<64) ++s.shallowWater; else if (h<=80) ++s.coastPlain; else if (h<=110) ++s.hills; else ++s.peaks;
        const std::string biome = biomeName(generator.GetBiome(x,z));
        ++s.biomes[biome];
        const int d2 = x * x + z * z;
        if (!s.samples.count(biome) || d2 < s.sampleDist[biome]) { s.samples[biome] = {x, z}; s.sampleY[biome] = h; s.sampleDist[biome] = d2; }
        if (h == s.maxH) s.highAt = {x, z};
    }
    std::sort(s.heights.begin(), s.heights.end()); return s;
}
} // namespace

TEST_CASE("terrain 默认生成器具有多气候地貌与海平面以下水柱") {
    const mc::GameData data = loadData();
#ifdef _WIN32
    char* survey_env = nullptr;
    std::size_t survey_env_len = 0;
    _dupenv_s(&survey_env, &survey_env_len, "MC_TERRAIN_SURVEY");
    const bool verbose = survey_env != nullptr;
    std::free(survey_env);
#else
    const bool verbose = std::getenv("MC_TERRAIN_SURVEY") != nullptr;
#endif
    for (uint32_t seed : {114514u, 7u, 42u}) {
        const Survey s = survey(data, seed, 32, 2048);
        if (verbose) {
            std::cout << "SURVEY seed=" << seed << " range=" << 2048 << " step=" << 32 << " samples=" << s.count
                      << " min=" << s.minH << " p10=" << s.heights[s.heights.size()/10] << " p50=" << s.heights[s.heights.size()/2]
                      << " p90=" << s.heights[s.heights.size()*9/10] << " max=" << s.maxH << " deep<48=" << s.low
                      << " shallow48_63=" << s.shallowWater << " plain64_80=" << s.coastPlain << " hill81_110=" << s.hills << " peak>110=" << s.peaks << " inlandWater=" << s.inlandWater << " inlandAt=" << s.inlandAt.first << "," << s.inlandAt.second << " warmInland=" << s.warmInland << " warmInlandAt=" << s.warmInlandAt.first << "," << s.warmInlandAt.second;
            for (const auto& [name,n] : s.biomes) std::cout << " " << name << "=" << n; std::cout << "\n";
            if (seed == 114514u) for (const auto& [name,xy] : s.samples) std::cout << "SAMPLE " << name << " at " << xy.first << "," << xy.second << " surfaceY=" << s.sampleY.at(name) << "\n";
            if (seed == 114514u) std::cout << "SAMPLE high at " << s.highAt.first << "," << s.highAt.second << "\n";
        }
        CHECK(s.minH < mg::SEA_LEVEL); CHECK(s.shallowWater + s.low > 0); CHECK(s.peaks > 0); CHECK(s.hills > 0); CHECK(s.coastPlain > 0);
        const auto count = [&](const char* name) { const auto it = s.biomes.find(name); return it == s.biomes.end() ? 0 : it->second; };
        CHECK(count("Ocean") + count("DeepOcean") > 0); CHECK(count("Beach") > 0);
        CHECK(count("Plains") + count("Forest") > 0); CHECK(count("Desert") > 0); CHECK(count("Snow") > 0);
        CHECK(count("Mountain") + count("StonyPeaks") > 0);
        CHECK(s.inlandWater > 0);
    }
}

TEST_CASE("terrain 自然水柱在海底表层之上且不淹没陆地") {
    const mc::GameData data = loadData(); mg::server::TerrainGenerator g(114514u, data);
    const auto water = data.Get("mycraft:water").id; const auto sand = data.Get("mycraft:sand").id;
    int checked=0;
    for (int cz=-20; cz<=20 && checked<8; cz+=5) for (int cx=-20; cx<=20 && checked<8; cx+=5) {
        const int h=g.GetSurfaceY(cx*16+8,cz*16+8); if (h>=mg::SEA_LEVEL) continue;
        const mg::Chunk c=g.GenerateChunk(cx,cz);
        CHECK(c.blocks[mg::ChunkIndex(8,h,8)]==sand);
        for (int y=h+1; y<=64; ++y) CHECK(c.blocks[mg::ChunkIndex(8,y,8)]==water);
        CHECK(c.blocks[mg::ChunkIndex(8,65,8)]!=water); ++checked;
    }
    CHECK(checked>0);
}

TEST_CASE("terrain 同种子同区块完全确定且层序符合群落") {
    const mc::GameData data = loadData(); mg::server::TerrainGenerator a(114514u, data), b(114514u, data), c(114515u, data);
    const auto ca=a.GenerateChunk(0,0); CHECK(chunkHash(ca)==chunkHash(b.GenerateChunk(0,0))); CHECK(chunkHash(ca)==chunkHash(a.GenerateChunk(0,0)));
    CHECK(chunkHash(ca)!=chunkHash(c.GenerateChunk(0,0)));
    const auto stone=data.Get("mycraft:stone").id, dirt=data.Get("mycraft:dirt").id, grass=data.Get("mycraft:grass_block").id;
    int grassCols=0,sandCols=0,deepCols=0;
    for (int cz=-8; cz<=8; ++cz) for (int cx=-8; cx<=8; ++cx) {
        const auto chunk=a.GenerateChunk(cx,cz);
        for (int lx=0; lx<16; lx+=3) for (int lz=0; lz<16; lz+=3) {
            int y=a.GetSurfaceY(cx*16+lx,cz*16+lz); if (y<mg::SEA_LEVEL || chunk.blocks[mg::ChunkIndex(lx,y,lz)]!=grass) continue;
            ++grassCols; CHECK(chunk.blocks[mg::ChunkIndex(lx,y-1,lz)]==dirt); CHECK(chunk.blocks[mg::ChunkIndex(lx,5,lz)]==stone);
        }
    }
    CHECK(grassCols>0);
    for (int z=-1024; z<=1024; z+=16) for (int x=-1024; x<=1024; x+=16) {
        const int h=a.GetSurfaceY(x,z); if (h<mg::SEA_LEVEL) ++deepCols; if (a.GetBiome(x,z)==mg::server::Biome::Beach) ++sandCols;
    }
    CHECK(sandCols>0); CHECK(deepCols>0);
}

TEST_CASE("terrain 橡树树干有根且整冠不越出区块边界") {
    const mc::GameData data = loadData(); mg::server::TerrainGenerator g(114514u, data);
    const auto log=data.Get("mycraft:oak_log").id, leaves=data.Get("mycraft:oak_leaves").id, grass=data.Get("mycraft:grass_block").id;
    int trees=0, crowns=0;
    for (int cz=-3; cz<=3; ++cz) for (int cx=-3; cx<=3; ++cx) {
        const mg::Chunk chunk=g.GenerateChunk(cx,cz);
        for (int lz=0; lz<16; ++lz) for (int lx=0; lx<16; ++lx) {
            bool base=false; for (int y=1; y<mg::CHUNK_SIZE_Y; ++y) if (chunk.blocks[mg::ChunkIndex(lx,y,lz)]==log && chunk.blocks[mg::ChunkIndex(lx,y-1,lz)]==grass) { base=true; CHECK(lx>=2); CHECK(lx<=13); CHECK(lz>=2); CHECK(lz<=13); }
            if (!base) continue; ++trees;
            int leaf=0; for (int dz=-2; dz<=2; ++dz) for (int dx=-2; dx<=2; ++dx) for (int y=60; y<130; ++y) {
                const int x=lx+dx,z=lz+dz; if (x>=0&&x<16&&z>=0&&z<16&&chunk.blocks[mg::ChunkIndex(x,y,z)]==leaves) ++leaf;
            }
            CHECK(leaf>0); if (leaf>0) ++crowns;
        }
    }
    CHECK(trees>0); CHECK(crowns==trees);
}

TEST_CASE("terrain 单区块生成基准") {
    const mc::GameData data = loadData(); mg::server::TerrainGenerator g(114514u, data);
    (void)g.GenerateChunk(0,0);
    const auto begin=std::chrono::steady_clock::now(); uint64_t hash=0; int n=0;
    for (int cz=-2; cz<=2; ++cz) for (int cx=-2; cx<=2; ++cx) { hash^=chunkHash(g.GenerateChunk(cx,cz)); ++n; }
    const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
#ifdef _WIN32
    char* bench_env=nullptr; std::size_t bench_len=0; _dupenv_s(&bench_env,&bench_len,"MC_TERRAIN_BENCH"); const bool verbose=bench_env!=nullptr; std::free(bench_env);
#else
    const bool verbose=std::getenv("MC_TERRAIN_BENCH")!=nullptr;
#endif
    if (verbose) std::cout << "BENCH seed=114514 chunks=" << n << " total_ms=" << ms << " avg_ms=" << ms/n << " digest=" << hash << "\n";
    CHECK(n==25); CHECK(ms/n>0.0); CHECK(hash!=0);
}
