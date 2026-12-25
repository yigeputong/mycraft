#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <cmath>
#include <doctest/doctest.h>

#include "game/server/DensityFunction.h"
#include "game/server/VanillaDensity.h"
#include "game/server/VanillaNormalNoise.h"

using namespace mg::server;
using mg::server::vanilla::NormalNoise;
using mg::server::vanilla::SeedFromString;
using mg::server::vanilla::UpgradeSeed;
using mg::server::vanilla::Xoroshiro128pp;
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
using nlohmann::json;
static json C(float v) {
    return json{{"type", "constant"}, {"value", v}};
}
static json G(const char* axis, float from, float fv, float to, float tv) {
    return json{{"type", "gradient"},  {"axis", axis},     {"from_coordinate", from},
                {"to_coordinate", to}, {"from_value", fv}, {"to_value", tv}};
}
static std::string Program(json finalNode, json defs = json::object(), json noises = json::object()) {
    json d;
    d["final"] = std::move(finalNode);
    d["preliminary"] = C(0.0F);
    d["defs"] = std::move(defs);
    d["noises"] = std::move(noises);
    return d.dump();
}
TEST_CASE("experimental NormalNoise seeding follows MD5 name hash and Xoroshiro++") {
    const auto h = SeedFromString("minecraft:temperature");
    CHECK(h.lo == 0x7f0d5f73296b7e5cULL);
    CHECK(h.hi == 0x884973bc1b6fd8f7ULL);
    const auto up = UpgradeSeed(114514ULL);
    CHECK(up.lo == 0xa18253087c470706ULL);
    CHECK(up.hi == 0x273d279209f31197ULL);
    Xoroshiro128pp world(up.lo, up.hi);
    CHECK(world.nextLong() == 0x96b75f7cad829884ULL);
    CHECK(world.nextLong() == 0xa106b4fdcc5674ceULL);
    Xoroshiro128pp named(h.lo ^ 0x96b75f7cad829884ULL, h.hi ^ 0xa106b4fdcc5674ceULL);
    Xoroshiro128pp named2(h.lo ^ 0x96b75f7cad829884ULL, h.hi ^ 0xa106b4fdcc5674ceULL);
    for (std::uint64_t expected :
         {0x785cb856ab0c0cebULL, 0xca50c6304f3cd6c8ULL, 0x9761ee4495c94bfdULL, 0xabec3ad58bc1d70fULL}) {
        CHECK(named.nextLong() == expected);
    }
    CHECK(named2.nextLong() == 0x785cb856ab0c0cebULL);
}
TEST_CASE("experimental NormalNoise normalizes active octave pairs and samples deterministically") {
    const NormalNoise a(114514ULL, "temperature", -10, 1.2453007926713473, 6, {1.5, 0.0, 1.0, 0.0, 0.0, 0.0});
    const NormalNoise b(114514ULL, "temperature", -10, 1.2453007926713473, 6, {1.5, 0.0, 1.0, 0.0, 0.0, 0.0});
    const NormalNoise other(114514ULL, "vegetation", -8, 1.0, 4, {1.5, 0.0, 1.0, 0.0});
    CHECK(a.OctaveCount() == 2);
    CHECK(a.NormalizationFactor() == doctest::Approx(1.003773552025589));
    for (double z : {-8.5, 0.0, 13.25})
        for (double x : {-4.0, 1.0, 9.0}) {
            const float v = a.Get(x, 0.0, z);
            CHECK(std::isfinite(v));
            CHECK(v == b.Get(x, 0.0, z));
        }
    CHECK(a.Get(0.125, 0.0, 0.375) != other.Get(0.125, 0.0, 0.375));
    CHECK(a.Get(0.125, 0.5, 0.375) != a.Get(0.125, 0.0, 0.375));
}
TEST_CASE("experimental evaluator deterministic and finite") {
    PerlinNoise noise(114514u);
    VanillaOverworldDensity a(114514u, noise), b(114514u, noise), other(7u, noise);
    bool differs = false;
    for (int z : {0, 96, -1056})
        for (int x : {0, 32, 128}) {
            const float h = a.ClimateTemperature(x, z);
            CHECK(std::isfinite(h));
            CHECK(h == b.ClimateTemperature(x, z));
            differs |= h != other.ClimateTemperature(x, z);
        }
    CHECK(differs);
    // Preliminary now evaluates with context-default blend constants; cache memoizes its wrapped noise.
    bool heightDiffers = false;
    for (int z : {0, 96, -1056})
        for (int x : {0, 32, 128}) {
            const float h = a.SurfaceHeight(x, z);
            CHECK(std::isfinite(h));
            CHECK(h == b.SurfaceHeight(x, z));
            heightDiffers |= h != other.SurfaceHeight(x, z);
        }
    CHECK(heightDiffers);
    CHECK_FALSE(a.HasErrors());
    CHECK(a.Errors().empty());
    CHECK(std::isfinite(b.ClimateTemperature(32, 0)));
    CHECK_FALSE(b.HasErrors());
    CHECK(b.Errors().empty());
    VanillaOverworldDensity cached(114514u, noise);
    const float c0 = cached.ClimateContinentalness(32, 0), c1 = cached.ClimateContinentalness(32, 0);
    CHECK(std::isfinite(c0));
    CHECK(c0 == c1);
    CHECK_FALSE(cached.HasErrors());
    CHECK(cached.ClimateContinentalness(33, 0) != c0);
    CHECK_FALSE(cached.HasErrors());
}
TEST_CASE("experimental evaluator reports missing aliases and poisons result") {
    PerlinNoise noise(114514u);
    VanillaOverworldDensity d(114514u, noise);
    const float missing = d.Probe("minecraft:no_such_density_alias", 0, 0);
    CHECK(std::isnan(missing));
    CHECK(d.HasErrors());
    REQUIRE_FALSE(d.Errors().empty());
    CHECK(d.Errors().front().find("missing density definition") != std::string::npos);
}
TEST_CASE("extracted final_density evaluates finite deterministically in standalone context") {
    PerlinNoise noise(114514u);
    VanillaOverworldDensity a(114514u, noise), b(114514u, noise), other(7u, noise);
    bool differs = false, nonZero = false;
    for (int z : {-17, 0, 7, 96})
        for (int x : {-9, 3, 32})
            for (int y : {-60, 0, 64, 180}) {
                const float v = a.DensityAt(x, y, z);
                CHECK(std::isfinite(v));
                CHECK(v == b.DensityAt(x, y, z));
                differs |= v != other.DensityAt(x, y, z);
                nonZero |= v != 0.0F;
            }
    CHECK(differs);
    CHECK(nonZero);
    CHECK_FALSE(a.HasErrors());
    CHECK(a.Errors().empty());
}
TEST_CASE("cache evaluates wrapped noise and old_blended_noise is finite deterministic and distinct") {
    PerlinNoise noise(114514u);
    VanillaOverworldDensity d(114514u, noise), old(114514u, noise), oldOther(7u, noise);
    const float v = d.Probe("minecraft:overworld/continents", 3, 7);
    CHECK(std::isfinite(v));
    CHECK_FALSE(d.HasErrors());
    CHECK(d.Errors().empty());
    CHECK(d.Probe("minecraft:overworld/continents", 3, 7) == v);
    const float blended = old.Probe("minecraft:overworld/base_3d_noise", 3, 7);
    CHECK(std::isfinite(blended));
    CHECK(blended == old.Probe("minecraft:overworld/base_3d_noise", 3, 7));
    CHECK(blended != v);
    CHECK(blended != old.Probe("minecraft:overworld/base_3d_noise", 4, 8));
    CHECK(blended != oldOther.Probe("minecraft:overworld/base_3d_noise", 3, 7));
    CHECK_FALSE(old.HasErrors());
    CHECK(old.Errors().empty());
}
TEST_CASE("full overworld SurfaceHeight is quantized and matches independent stepwise probing") {
    PerlinNoise noise(114514u);
    const int coords[][2] = {{-129, -33}, {-17, 7}, {0, 0}, {32, 96}, {128, -1056}};
    for (std::uint32_t seed : {114514u, 7u, 42u}) {
        VanillaOverworldDensity d(seed, noise);
        CHECK(d.Validate());
        CHECK_FALSE(d.HasErrors());
        for (const auto& xz : coords) {
            const int x = xz[0], z = xz[1];
            const float h = d.SurfaceHeight(x, z);
            CHECK(std::fmod(h, 8.0F) == 0.0F);  // includes lower_bound -64
            const float upper = d.PreliminaryUpperBoundAt(x, 0, z);
            const int top = static_cast<int>(std::floor(upper / 8.0F)) * 8;
            int expected = -64;
            if (top > -64)
                for (int y = top; y >= -64; y -= 8) {
                    if (d.PreliminaryDensityAt(x, y, z) > 0.0F) {
                        expected = y;
                        break;
                    }
                }
            CHECK(h == static_cast<float>(expected));
        }
        CHECK_FALSE(d.HasErrors());
    }
}
TEST_CASE("fixed coordinate samples for report (opt-in MC_VANILLA_SAMPLE_DUMP)") {
    bool dump_samples = false;
#ifdef _WIN32
    char* dump_value = nullptr;
    size_t dump_value_size = 0;
    if (_dupenv_s(&dump_value, &dump_value_size, "MC_VANILLA_SAMPLE_DUMP") == 0 && dump_value != nullptr) {
        dump_samples = true;
        std::free(dump_value);
    }
#else
    dump_samples = std::getenv("MC_VANILLA_SAMPLE_DUMP") != nullptr;
#endif
    if (!dump_samples)
        return;
    PerlinNoise noise(114514u);
    const int coords[][2] = {{0, 0}, {32, 96}, {-17, 7}, {128, -1056}};
    const int points[][3] = {{0, 0, 0}, {32, 64, 96}, {-17, -60, 7}, {128, 180, -1056}, {3, -16, -9}};
    for (std::uint32_t seed : {114514u, 7u, 42u}) {
        VanillaOverworldDensity d(seed, noise);
        const bool ok = d.Validate();
        std::printf("SAMPLE seed=%u validated=%d\n", seed, ok ? 1 : 0);
        for (const auto& xz : coords) {
            const int x = xz[0], z = xz[1];
            std::printf(
                "CLIMATE seed=%u x=%d z=%d temperature=%.9g vegetation=%.9g continentalness=%.9g erosion=%.9g "
                "ridges_folded=%.9g surface_height=%.9g\n",
                seed, x, z, d.ClimateTemperature(x, z), d.ClimateVegetation(x, z), d.ClimateContinentalness(x, z),
                d.ClimateErosion(x, z), d.ClimateRidges(x, z), d.SurfaceHeight(x, z));
        }
        for (const auto& p : points) {
            const int x = p[0], y = p[1], z = p[2];
            std::printf("DENSITY seed=%u x=%d y=%d z=%d value=%.9g\n", seed, x, y, z, d.DensityAt(x, y, z));
        }
        CHECK_FALSE(d.HasErrors());
    }
}
TEST_CASE("full embedded closure validates both roots and all definitions without errors") {
    PerlinNoise noise(114514u);
    for (std::uint32_t seed : {114514u, 7u, 42u}) {
        VanillaOverworldDensity d(seed, noise);
        CHECK(d.Validate());
        for (const auto& e : d.Errors())
            WARN(e.c_str());
        CHECK_FALSE(d.HasErrors());
        CHECK(d.Errors().empty());
        for (int z : {-17, 0, 7, 96})
            for (int x : {-9, 3, 32})
                for (int y : {-60, 0, 64, 180}) {
                    const float v = d.DensityAt(x, y, z);
                    CHECK(std::isfinite(v));
                }
    }
}
TEST_CASE("find_top_surface quantizes to cell height, passes actual y to upper bound, and probes downward") {
    auto top = [](json upper, json density, int lower = -64, int cell = 8) {
        json n{{"type", "find_top_surface"},
               {"upper_bound", std::move(upper)},
               {"density", std::move(density)},
               {"lower_bound", lower},
               {"cell_height", cell}};
        return n;
    };
    {
        VanillaOverworldDensity d(1, Program(top(C(21.9F), C(1.0F))));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, 100, 0) == 16.0F);
    }
    {
        VanillaOverworldDensity d(1, Program(top(G("x", -128.0F, -128.0F, 128.0F, 128.0F), C(1.0F))));
        CHECK(d.Validate());
        CHECK(d.DensityAt(50, 0, 0) == 48.0F);
    }
    {
        VanillaOverworldDensity d(1, Program(top(G("y", -64.0F, -64.0F, 64.0F, 64.0F), C(1.0F))));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, 44, 0) == 40.0F);
        CHECK(d.DensityAt(0, 37, 0) == 32.0F);
        CHECK(d.DensityAt(0, -65, 0) == -64.0F);
    }
    {
        VanillaOverworldDensity d(1, Program(top(C(-100.0F), C(1.0F))));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, 0, 0) == -64.0F);
    }
    {
        VanillaOverworldDensity d(1, Program(top(C(-1.0F), C(1.0F), -128)));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, 0, 0) == -8.0F);
    }
    {
        VanillaOverworldDensity d(1, Program(top(C(32.0F), G("y", 0.0F, -1.0F, 64.0F, 1.0F))));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, 0, 0) == -64.0F);
    }
    {
        VanillaOverworldDensity d(1, Program(top(C(35.0F), C(1.0F), -64, 8)));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, 0, 0) == 32.0F);
    }
}
TEST_CASE("CubicSpline matches endpoint linear extension, right-owned internal knots and NaN") {
    auto spline = [](json pts) {
        return json{
            {"type", "spline"},
            {"spline", json{{"coordinate", G("y", -100.0F, -100.0F, 100.0F, 100.0F)}, {"points", std::move(pts)}}}};
    };
    auto pt = [](float loc, float deriv, float value) {
        return json{{"location", loc}, {"derivative", deriv}, {"value", C(value)}};
    };
    {
        VanillaOverworldDensity d(1, Program(spline(json::array({pt(0.0F, 2.0F, 10.0F), pt(10.0F, -4.0F, 30.0F)}))));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, -5, 0) == doctest::Approx(0.0F));
        CHECK(d.DensityAt(0, 0, 0) == doctest::Approx(10.0F));
        CHECK(d.DensityAt(0, 10, 0) == doctest::Approx(30.0F));
        CHECK(d.DensityAt(0, 15, 0) == doctest::Approx(10.0F));
    }
    {
        VanillaOverworldDensity d(1, Program(spline(json::array({pt(0.0F, 0.0F, 10.0F), pt(10.0F, 0.0F, 30.0F)}))));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, -5, 0) == doctest::Approx(10.0F));
        CHECK(d.DensityAt(0, 15, 0) == doctest::Approx(30.0F));
    }
    {
        VanillaOverworldDensity d(
            1, Program(spline(json::array({pt(0.0F, 1.0F, 0.0F), pt(10.0F, 2.0F, 40.0F), pt(20.0F, 3.0F, 100.0F)}))));
        CHECK(d.Validate());
        CHECK(d.DensityAt(0, 10, 0) == doctest::Approx(40.0F));
        CHECK(d.DensityAt(0, 11, 0) == doctest::Approx(43.03F));
        CHECK(d.DensityAt(0, 9, 0) == doctest::Approx(37.35F));
    }
    {
        json coordinate{{"type", "noise"}, {"noise", "absent_for_nan"}};
        json s{{"type", "spline"},
               {"spline", json{{"coordinate", coordinate},
                               {"points", json::array({pt(0.0F, 1.0F, 10.0F), pt(10.0F, 1.0F, 30.0F)})}}}};
        VanillaOverworldDensity d(1, Program(s));
        CHECK_FALSE(d.Validate());
        CHECK(std::isnan(d.DensityAt(0, 5, 0)));
    }
}
TEST_CASE("cache is observable: same point reuses memo, a different point calls wrapped noise again") {
    json noises{{"temperature", json{{"base_octave", -10},
                                     {"base_amplitude", 1.2453007926713473},
                                     {"octave_count", 6},
                                     {"amplitude_modifiers", json::array({1.5, 0.0, 1.0, 0.0, 0.0, 0.0})}}}};
    json cached{{"type", "cache"}, {"input", json{{"type", "noise"}, {"noise", "temperature"}}}};
    VanillaOverworldDensity d(114514u, Program(cached, json::object(), noises));
    CHECK(d.Validate());
    CHECK_FALSE(d.HasErrors());
    d.ResetNamedNoiseCalls();
    const float first = d.DensityAt(3, 7, 5);
    CHECK(d.NamedNoiseCalls() == 1);
    CHECK(std::isfinite(first));
    CHECK(d.DensityAt(3, 7, 5) == first);
    CHECK(d.NamedNoiseCalls() == 1);
    const float moved = d.DensityAt(4, 7, 5);
    CHECK(d.NamedNoiseCalls() == 2);
    CHECK(std::isfinite(moved));
    CHECK(moved != first);
    CHECK_FALSE(d.HasErrors());
}
TEST_CASE("unsupported or malformed nodes fail Validate and every evaluating path yields NaN") {
    auto expectFail = [&](json final, const char* fragment, json noises = json::object()) {
        VanillaOverworldDensity d(1, Program(final, json::object(), noises));
        CHECK_FALSE(d.Validate());
        CHECK(d.HasErrors());
        REQUIRE_FALSE(d.Errors().empty());
        bool found = false;
        for (const auto& e : d.Errors())
            found |= e.find(fragment) != std::string::npos;
        CHECK(found);
        CHECK(std::isnan(d.DensityAt(0, 0, 0)));
    };
    for (const char* type : {"flat_cache", "interpolated", "weird_scaled_sampler"}) {
        json n{{"type", type}, {"input", C(1.0F)}};
        expectFail(n, type);
    }
    expectFail(json{{"type", "mystery_node"}}, "unsupported density node: mystery_node");
    expectFail(json("minecraft:no_such_definition"), "missing density definition");
    expectFail(json{{"type", "noise"}, {"noise", "ghost_noise"}}, "missing named noise: ghost_noise");
    expectFail(json{{"type", "shift_a"}, {"noise", "ghost_shift"}}, "missing named noise: ghost_shift");
    expectFail(json{{"type", "range_choice"},
                    {"input", C(0.0F)},
                    {"min_inclusive", 1.0F},
                    {"max_exclusive", 1.0F},
                    {"when_in_range", C(1.0F)},
                    {"when_out_of_range", C(2.0F)}},
               "invalid range_choice interval");
    expectFail(json{{"type", "interval_select"},
                    {"input", C(0.0F)},
                    {"thresholds", json::array({1.0F, 2.0F})},
                    {"functions", json::array({C(1.0F)})}},
               "interval_select threshold count mismatch");
    auto axis = [](const char* mode, int cell) { return json{{"mode", mode}, {"cell_size", cell}}; };
    expectFail(json{{"type", "upscale"},
                    {"input", C(1.0F)},
                    {"x", axis("interpolate_cubic", 4)},
                    {"y", axis("nearest_neighbor", 1)},
                    {"z", axis("nearest_neighbor", 1)}},
               "unsupported upscale mode/cell: interpolate_cubic");
    expectFail(json{{"type", "upscale"},
                    {"input", C(1.0F)},
                    {"x", axis("interpolate_linear", 0)},
                    {"y", axis("nearest_neighbor", 1)},
                    {"z", axis("nearest_neighbor", 1)}},
               "unsupported upscale mode/cell: interpolate_linear cell=0");
    expectFail(json{{"type", "find_top_surface"},
                    {"density", C(1.0F)},
                    {"upper_bound", C(32.0F)},
                    {"lower_bound", -64},
                    {"cell_height", 0}},
               "invalid find_top_surface cell_height");
    expectFail(json{{"type", "spline"}, {"spline", json{{"coordinate", C(0.0F)}, {"points", json::array()}}}},
               "invalid spline: no points");
}
TEST_CASE("arithmetic, shapes, gradient, lerp, clamp, range and interval select have hand-computed expectations") {
    auto eval = [&](json final, float x = 0.0F, float y = 0.0F, float z = 0.0F, json noises = json::object()) {
        VanillaOverworldDensity d(1, Program(std::move(final), json::object(), std::move(noises)));
        CHECK(d.Validate());
        return d.DensityAt(static_cast<int>(x), static_cast<int>(y), static_cast<int>(z));
    };
    auto bin = [](const char* t, float a, float b) { return json{{"type", t}, {"left", C(a)}, {"right", C(b)}}; };
    CHECK(eval(bin("add", 2.5F, -0.5F)) == doctest::Approx(2.0F));
    CHECK(eval(bin("sub", 2.5F, -0.5F)) == doctest::Approx(3.0F));
    CHECK(eval(bin("mul", 2.5F, -0.5F)) == doctest::Approx(-1.25F));
    CHECK(eval(bin("div", 7.0F, 2.0F)) == doctest::Approx(3.5F));
    CHECK(eval(bin("div", 7.0F, 0.0F)) == doctest::Approx(0.0F));
    CHECK(eval(bin("min", 2.5F, -0.5F)) == doctest::Approx(-0.5F));
    CHECK(eval(bin("max", 2.5F, -0.5F)) == doctest::Approx(2.5F));
    auto unary = [&](const char* t, float a) { return eval(json{{"type", t}, {"input", C(a)}}); };
    CHECK(unary("quarter_negative", 4.0F) == 4.0F);
    CHECK(unary("quarter_negative", -4.0F) == -1.0F);
    CHECK(unary("half_negative", -4.0F) == -2.0F);
    CHECK(unary("abs", -3.0F) == 3.0F);
    CHECK(unary("square", -3.0F) == 9.0F);
    CHECK(unary("cube", -3.0F) == -27.0F);
    CHECK(unary("negate", 3.5F) == -3.5F);
    CHECK(unary("squeeze", 0.6F) == doctest::Approx(0.291F));
    CHECK(unary("squeeze", -0.6F) == doctest::Approx(-0.291F));
    CHECK(unary("squeeze", 2.0F) == doctest::Approx(0.45833334F));
    CHECK(eval(json{{"type", "clamp"}, {"input", C(5.0F)}, {"min", -1.0F}, {"max", 3.0F}}) == 3.0F);
    CHECK(eval(json{{"type", "clamp"}, {"input", C(-5.0F)}, {"min", -1.0F}, {"max", 3.0F}}) == -1.0F);
    CHECK(eval(json{{"type", "clamp"}, {"input", C(1.5F)}, {"min", -1.0F}, {"max", 3.0F}}) == 1.5F);
    json grad{{"type", "gradient"},     {"axis", "y"},          {"from_coordinate", -10.0F},
              {"to_coordinate", 10.0F}, {"from_value", 100.0F}, {"to_value", 0.0F}};
    CHECK(eval(grad, 0, -20, 0) == 100.0F);
    CHECK(eval(grad, 0, -10, 0) == 100.0F);
    CHECK(eval(grad, 0, 0, 0) == 50.0F);
    CHECK(eval(grad, 0, 10, 0) == 0.0F);
    CHECK(eval(grad, 0, 20, 0) == 0.0F);
    CHECK(eval(json{{"type", "lerp"}, {"alpha", C(0.25F)}, {"first", C(2.0F)}, {"second", C(6.0F)}}) == 3.0F);
    auto range = [&](float v) {
        return eval(json{{"type", "range_choice"},
                         {"input", C(v)},
                         {"min_inclusive", 1.0F},
                         {"max_exclusive", 3.0F},
                         {"when_in_range", C(11.0F)},
                         {"when_out_of_range", C(22.0F)}});
    };
    CHECK(range(0.99F) == 22.0F);
    CHECK(range(1.0F) == 11.0F);
    CHECK(range(2.99F) == 11.0F);
    CHECK(range(3.0F) == 22.0F);
    auto interval = [&](float v) {
        return eval(json{{"type", "interval_select"},
                         {"input", C(v)},
                         {"thresholds", json::array({1.0F, 3.0F})},
                         {"functions", json::array({C(10.0F), C(20.0F), C(30.0F)})}});
    };
    CHECK(interval(0.0F) == 10.0F);
    CHECK(interval(1.0F) == 20.0F);
    CHECK(interval(2.0F) == 20.0F);
    CHECK(interval(3.0F) == 30.0F);
    CHECK(eval(json{{"type", "beardifier"}}) == 0.0F);
    CHECK(eval(json{{"type", "blend_alpha"}}) == 1.0F);
    CHECK(eval(json{{"type", "blend_offset"}}) == 0.0F);
    CHECK(eval(json{{"type", "blend_density"}, {"input", C(7.0F)}}) == 7.0F);
}
TEST_CASE("upscale nearest, linear, cosine and negative grid alignment match closed-form weights") {
    json input = G("x", -8.0F, -8.0F, 8.0F, 8.0F);
    auto axis = [](const char* mode, int cell) { return json{{"mode", mode}, {"cell_size", cell}}; };
    auto ups = [&](const char* mode) {
        json n{{"type", "upscale"},
               {"input", input},
               {"x", axis(mode, 4)},
               {"y", axis("nearest_neighbor", 1)},
               {"z", axis("nearest_neighbor", 1)}};
        auto d = std::make_unique<VanillaOverworldDensity>(1, Program(n));
        CHECK(d->Validate());
        return d;
    };
    auto nearest = ups("nearest_neighbor");
    CHECK(nearest->DensityAt(-1, 0, 0) == -4.0F);
    CHECK(nearest->DensityAt(3, 0, 0) == 0.0F);
    CHECK(nearest->DensityAt(4, 0, 0) == 4.0F);
    auto linear = ups("interpolate_linear");
    CHECK(linear->DensityAt(-1, 0, 0) == doctest::Approx(-1.0F));
    CHECK(linear->DensityAt(2, 0, 0) == doctest::Approx(2.0F));
    CHECK(linear->DensityAt(-5, 0, 0) == doctest::Approx(-5.0F));
    CHECK(linear->DensityAt(3, 0, 0) == doctest::Approx(3.0F));
    auto cosine = ups("interpolate_cosine");
    // alpha=.75 => Ease.inOutSine=(1-cos(.75*pi))/2=.85355339；旧 smoothstep 算出 .84375 的错值已被替换。
    CHECK(cosine->DensityAt(-1, 0, 0) == doctest::Approx(-0.58578644F));
    CHECK(cosine->DensityAt(2, 0, 0) == doctest::Approx(2.0F));
    CHECK(cosine->DensityAt(-5, 0, 0) == doctest::Approx(-4.58578644F));
    // 精确网格点：alpha=0，权重为 0，必须直接返回低格点值。
    CHECK(cosine->DensityAt(-8, 0, 0) == -8.0F);
    CHECK(cosine->DensityAt(-4, 0, 0) == -4.0F);
    CHECK(cosine->DensityAt(0, 0, 0) == 0.0F);
    CHECK(cosine->DensityAt(4, 0, 0) == 4.0F);
    CHECK(cosine->DensityAt(8, 0, 0) == 8.0F);

    // 非恒等输入：两端值不同，端点插值不可能靠输入自身对称性掩盖错误权重。
    // x=-4 值 4，x=0 值 6；alpha=.75 时 4*(1-s)+6*s=4+2s=5.70710678。
    auto shifted = [&](const char* mode, const char* axis_name, float a, float b) {
        json n{{"type", "upscale"}, {"input", G(axis_name, -8.0F, a, 8.0F, b)}};
        for (const char* name : {"x", "y", "z"})
            n[name] = axis(name == axis_name ? mode : "nearest_neighbor", 4);
        auto d = std::make_unique<VanillaOverworldDensity>(1, Program(n));
        CHECK(d->Validate());
        return d;
    };
    auto shifted_x = shifted("interpolate_cosine", "x", 2.0F, 10.0F);
    CHECK(shifted_x->DensityAt(-1, 0, 0) == doctest::Approx(5.70710678F));  // -4..0: 4 -> 6
    CHECK(shifted_x->DensityAt(-5, 0, 0) == doctest::Approx(3.70710678F));  // -8..-4: 2 -> 4（负坐标对齐）
    CHECK(shifted_x->DensityAt(1, 0, 0) == doctest::Approx(6.29289322F));   // 0..4: 6 -> 8, alpha=.25
    CHECK(shifted_x->DensityAt(3, 0, 0) == doctest::Approx(7.70710678F));   // alpha=.75
    CHECK(shifted_x->DensityAt(2, 0, 0) == doctest::Approx(7.0F));          // alpha=.5, s=.5
    CHECK(shifted_x->DensityAt(-4, 0, 0) == 4.0F);                          // 精确网格点
    CHECK(shifted_x->DensityAt(0, 0, 0) == 6.0F);
    CHECK(shifted_x->DensityAt(4, 0, 0) == 8.0F);
    CHECK(shifted_x->DensityAt(-8, 0, 0) == 2.0F);
    CHECK(shifted_x->DensityAt(8, 0, 0) == 10.0F);

    // 余弦权重独立用于 y 或 z，不只是 x；期望仍由同一 inOutSine(.75)=.85355339 手算。
    auto shifted_y = shifted("interpolate_cosine", "y", 2.0F, 10.0F);
    CHECK(shifted_y->DensityAt(0, -1, 0) == doctest::Approx(5.70710678F));
    CHECK(shifted_y->DensityAt(0, -5, 0) == doctest::Approx(3.70710678F));
    CHECK(shifted_y->DensityAt(0, 2, 0) == doctest::Approx(7.0F));
    CHECK(shifted_y->DensityAt(0, 4, 0) == 8.0F);
    auto shifted_z = shifted("interpolate_cosine", "z", 2.0F, 10.0F);
    CHECK(shifted_z->DensityAt(0, 0, -1) == doctest::Approx(5.70710678F));
    CHECK(shifted_z->DensityAt(0, 0, -5) == doctest::Approx(3.70710678F));
    CHECK(shifted_z->DensityAt(0, 0, 2) == doctest::Approx(7.0F));
    CHECK(shifted_z->DensityAt(0, 0, 4) == 8.0F);
}
TEST_CASE("noise wrapper scale/shift and shift_a/b agree with direct NormalNoise coordinates") {
    json noiseConfig{{"base_octave", -10},
                     {"base_amplitude", 1.2453007926713473},
                     {"octave_count", 6},
                     {"amplitude_modifiers", json::array({1.5, 0.0, 1.0, 0.0, 0.0, 0.0})}};
    json noises{{"temperature", noiseConfig}};
    const NormalNoise reference(114514u, "temperature", -10, 1.2453007926713473, 6, {1.5, 0.0, 1.0, 0.0, 0.0, 0.0});
    json wrapper{{"type", "noise"}, {"noise", "temperature"}, {"xz_scale", 2.0F},
                 {"y_scale", 0.5F}, {"shift_x", C(4.0F)},     {"shift_z", C(-2.0F)}};
    {
        VanillaOverworldDensity d(114514u, Program(wrapper, json::object(), noises));
        CHECK(d.Validate());
        CHECK(d.DensityAt(1, 3, -1) == reference.Get(10.0, 1.5, -6.0));
    }
    json offsetConfig{
        {"base_octave", 0}, {"base_amplitude", 1.0}, {"octave_count", 1}, {"amplitude_modifiers", json::array({1.0})}};
    json offsetNoises{{"offset", offsetConfig}};
    const NormalNoise offset(114514u, "offset", 0, 1.0, 1, {1.0});
    {
        VanillaOverworldDensity d(
            114514u, Program(json{{"type", "shift_a"}, {"noise", "offset"}}, json::object(), offsetNoises));
        CHECK(d.Validate());
        CHECK(d.DensityAt(8, 0, -4) == offset.Get(2.0, 0.0, -1.0) * 4.0F);
    }
    {
        VanillaOverworldDensity d(
            114514u, Program(json{{"type", "shift_b"}, {"noise", "offset"}}, json::object(), offsetNoises));
        CHECK(d.Validate());
        CHECK(d.DensityAt(8, 0, -4) == offset.Get(-1.0, 0.0, 2.0) * 4.0F);
    }
}
