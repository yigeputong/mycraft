#include "game/server/VanillaDensity.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "game/server/DensityFunction.h"
#include "game/server/VanillaNormalNoise.h"

#include "VanillaOverworldData.hpp"

namespace mg::server {
namespace {
using Fn = std::function<float(float, float, float)>;
std::string bare(std::string s) {
    const auto p = s.find(':');
    return p == std::string::npos ? s : s.substr(p + 1);
}
struct NoiseSpec {
    std::unique_ptr<vanilla::NormalNoise> noise;
};
class Evaluator {
public:
    nlohmann::json data;
    std::unordered_map<std::string, Fn> defs;
    std::unordered_map<std::string, NoiseSpec> noises;
    std::unordered_map<std::string, bool> building;
    mutable std::vector<std::string> errors;
    uint32_t worldSeed = 0;
    mutable std::uint64_t namedCalls = 0;
    void initNoises(uint32_t seed) {
        for (const auto& [name, j] : data["noises"].items()) {
            const int baseOct = j.value("base_octave", j.value("firstOctave", 0));
            const double baseAmp = j.value("base_amplitude", 1.0);
            int count = j.value("octave_count", 0);
            if (count <= 0)
                count = 1;
            const auto mods = j.value("amplitude_modifiers", std::vector<double>{});
            NoiseSpec s;
            s.noise = std::make_unique<vanilla::NormalNoise>(seed, name, baseOct, baseAmp, count, mods);
            noises[name] = std::move(s);
        }
    }
    explicit Evaluator(uint32_t seed) {
        worldSeed = seed;
        data = nlohmann::json::parse(vanilla_data::kOverworldSurfaceAndNoises);
        initNoises(worldSeed);
    }
    explicit Evaluator(uint32_t seed, const std::string& program) {
        worldSeed = seed;
        data = nlohmann::json::parse(program);
        if (!data.contains("defs"))
            data["defs"] = nlohmann::json::object();
        if (!data.contains("noises"))
            data["noises"] = nlohmann::json::object();
        initNoises(worldSeed);
    }
    float named(const std::string& raw, float x, float y, float z) const {
        const std::string name = bare(raw);
        const auto it = noises.find(name);
        ++namedCalls;
        if (it == noises.end()) {
            errors.push_back("missing named noise: " + name);
            return std::numeric_limits<float>::quiet_NaN();
        }
        return it->second.noise->Get(static_cast<double>(x), static_cast<double>(y), static_cast<double>(z));
    }
    Fn def(const std::string& raw) {
        if (bare(raw) == "overworld/final_density") {
            auto it = defs.find("overworld/final_density");
            if (it != defs.end())
                return it->second;
            auto f = build(data.at("final"));
            defs["overworld/final_density"] = f;
            return f;
        }
        if (bare(raw) == "overworld/preliminary_surface_level") {
            auto it = defs.find("overworld/preliminary_surface_level");
            if (it != defs.end())
                return it->second;
            auto f = build(data["preliminary"]);
            defs["overworld/preliminary_surface_level"] = f;
            return f;
        }
        const std::string key = bare(raw);
        auto found = defs.find(key);
        if (found != defs.end())
            return found->second;
        auto jt = data["defs"].find(raw);
        if (jt == data["defs"].end())
            jt = data["defs"].find("minecraft:" + key);
        if (jt == data["defs"].end()) {
            auto jt2 = data["defs"].find("minecraft:overworld/" + key);
            if (jt2 != data["defs"].end())
                jt = jt2;
        }
        if (jt == data["defs"].end()) {
            errors.push_back("missing density definition: " + key);
            return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
        }
        const auto json = *jt;
        auto f = build(json);
        defs[key] = f;
        return f;
    }
    Fn build(const nlohmann::json& j) {
        if (j.is_number()) {
            float v = j.get<float>();
            return [v](float, float, float) { return v; };
        }
        if (j.is_string())
            return def(j.get<std::string>());
        const std::string t = bare(j.value("type", ""));
        if (t == "constant") {
            float v = j.at("value").get<float>();
            return [v](float, float, float) { return v; };
        }
        auto bin = [&](const char* ka, const char* kb, int op) {
            Fn a = build(j.at(ka)), b = build(j.at(kb));
            return [a, b, op](float x, float y, float z) {
                float u = a(x, y, z), v = b(x, y, z);
                if (op == 0)
                    return u + v;
                if (op == 1)
                    return u * v;
                if (op == 2)
                    return u - v;
                if (op == 3)
                    return v == 0 ? 0 : u / v;
                if (op == 4)
                    return std::min(u, v);
                return std::max(u, v);
            };
        };
        if (t == "add")
            return bin("left", "right", 0);
        if (t == "mul")
            return bin("left", "right", 1);
        if (t == "sub")
            return bin("left", "right", 2);
        if (t == "div")
            return bin("left", "right", 3);
        if (t == "min")
            return bin("left", "right", 4);
        if (t == "max")
            return bin("left", "right", 5);
        if (t == "clamp") {
            Fn a = build(j.at("input"));
            float mn = j.at("min").get<float>(), mx = j.at("max").get<float>();
            return [a, mn, mx](float x, float y, float z) { return std::clamp(a(x, y, z), mn, mx); };
        }
        if (t == "quarter_negative" || t == "half_negative") {
            Fn a = build(j.at("input"));
            float q = t == "half_negative" ? 0.5F : 0.25F;
            return [a, q](float x, float y, float z) {
                float v = a(x, y, z);
                return v > 0 ? v : v * q;
            };
        }
        if (t == "abs" || t == "square" || t == "cube") {
            Fn a = build(j.at("input"));
            return [a, t](float x, float y, float z) {
                float v = a(x, y, z);
                return t == "abs" ? std::abs(v) : (t == "square" ? v * v : v * v * v);
            };
        }
        if (t == "gradient") {
            const std::string axis = j.value("axis", "y");
            float f = j.at("from_coordinate").get<float>(), to = j.at("to_coordinate").get<float>(),
                  fv = j.at("from_value").get<float>(), tv = j.at("to_value").get<float>();
            return [axis, f, to, fv, tv](float x, float y, float z) {
                float c = axis == "x" ? x : (axis == "z" ? z : y);
                if (c <= f)
                    return fv;
                if (c >= to)
                    return tv;
                return fv + (c - f) / (to - f) * (tv - fv);
            };
        }
        if (t == "lerp") {
            Fn a = build(j.at("alpha")), f = build(j.at("first")), s = build(j.at("second"));
            return [a, f, s](float x, float y, float z) {
                float u = f(x, y, z), v = s(x, y, z);
                return u + a(x, y, z) * (v - u);
            };
        }
        if (t == "beardifier") {  // Pure density evaluation has no structure-start context: Beardifier.CONTEXT_KEY
                                  // default is constant 0.
            return [](float, float, float) { return 0.0F; };
        }
        if (t ==
            "blend_density") {  // No Blender in standalone context: BlendDensityFunction returns its input unchanged.
            return build(j.at("input"));
        }
        if (t == "blend_alpha" ||
            t == "blend_offset") {  // MC26.4 context-bound defaults: Blender.ALPHA_KEY=1, Blender.OFFSET_KEY=0.
            const float v = t == "blend_alpha" ? 1.0F : 0.0F;
            return [v](float, float, float) { return v; };
        }
        if (t == "old_blended_noise") {
            auto noise = std::make_shared<vanilla::BlendedNoise>(
                worldSeed, j.value("xz_scale", 0.25), j.value("y_scale", 0.25), j.value("xz_factor", 80.0),
                j.value("y_factor", 160.0), j.value("smear_scale_multiplier", 8.0));
            return [noise](float x, float y, float z) { return noise->Get(x, y, z); };
        }
        if (t == "noise") {
            const std::string name = j.value("noise", "");
            Fn sx = nullptr, sz = nullptr;
            if (j.contains("shift_x"))
                sx = build(j.at("shift_x"));
            if (j.contains("shift_z"))
                sz = build(j.at("shift_z"));
            const float xz = j.value("xz_scale", 1.0F), ys = j.value("y_scale", 1.0F);
            if (name.empty()) {
                errors.push_back("missing noise name in wrapper");
                return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
            }
            if (!noises.contains(bare(name))) {
                errors.push_back("missing named noise: " + bare(name));
                return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
            }
            return [this, name, sx, sz, xz, ys](float x, float y, float z) {
                float dx = sx ? sx(x, y, z) : 0.0F, dz = sz ? sz(x, y, z) : 0.0F;
                return named(name, (x + dx) * xz, y * ys, (z + dz) * xz);
            };
        }
        if (t == "shift_a" || t == "shift_b") {
            const std::string name = bare(j.value("noise", "offset"));
            bool a = t == "shift_a";
            if (!noises.contains(name)) {
                errors.push_back("missing named noise: " + name);
                return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
            }
            return [this, name, a](float x, float, float z) {
                return named(name, (a ? x : z) * 0.25F, 0.0F, (a ? z : x) * 0.25F) * 4.0F;
            };
        }
        if (t == "cache") {
            Fn input = build(j.at("input"));
            struct Memo {
                bool valid = false;
                float x = 0, y = 0, z = 0, value = 0;
            };
            auto memo = std::make_shared<Memo>();
            return [input, memo](float x, float y, float z) {
                if (memo->valid && memo->x == x && memo->y == y && memo->z == z)
                    return memo->value;
                const float value =
                    input(x, y, z);  // MC 26.4 sampleValueCached keeps the last key/value and never caches NaN.
                if (!std::isnan(value)) {
                    memo->valid = true;
                    memo->x = x;
                    memo->y = y;
                    memo->z = z;
                    memo->value = value;
                }
                return value;
            };
        }
        if (t == "flat_cache" || t == "interpolated" || t == "weird_scaled_sampler") {
            errors.push_back("explicitly unsupported density node: " + t);
            return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
        }
        if (t == "negate") {
            Fn a = build(j.at("input"));
            return [a](float x, float y, float z) { return -a(x, y, z); };
        }
        if (t == "squeeze") {
            Fn a = build(j.at("input"));
            return [a](float x, float y, float z) {
                const float v = std::clamp(a(x, y, z), -1.0F, 1.0F);
                return v * 0.5F - v * v * v / 24.0F;
            };
        }
        if (t == "range_choice") {
            Fn input = build(j.at("input"));
            const float lo = j.at("min_inclusive").get<float>(), hi = j.at("max_exclusive").get<float>();
            Fn inside = build(j.at("when_in_range")), outside = build(j.at("when_out_of_range"));
            if (!(lo < hi)) {
                errors.push_back("invalid range_choice interval");
                return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
            }
            return [input, lo, hi, inside, outside](float x, float y, float z) {
                const float v = input(x, y, z);
                return v >= lo && v < hi ? inside(x, y, z) : outside(x, y, z);
            };
        }
        if (t == "interval_select") {
            Fn input = build(j.at("input"));
            std::vector<float> thresholds = j.at("thresholds").get<std::vector<float>>();
            std::vector<Fn> branches;
            for (const auto& item : j.at("functions"))
                branches.push_back(build(item));
            if (thresholds.size() + 1 != branches.size()) {
                errors.push_back("interval_select threshold count mismatch");
                return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
            }
            return [input, thresholds, branches](float x, float y, float z) {
                const float v = input(x, y, z);
                std::size_t i = 0;
                while (i < thresholds.size() && !(v < thresholds[i]))
                    ++i;
                return branches[i](x, y, z);
            };
        }
        if (t == "upscale") {
            Fn a = build(j.at("input"));
            struct Axis {
                std::string mode;
                int cell = 1;
            };
            Axis ax[3];
            const char* names[3] = {"x", "y", "z"};
            for (int k = 0; k < 3; ++k) {
                const auto& o = j.at(names[k]);
                ax[k].mode = bare(o.value("mode", "nearest_neighbor"));
                ax[k].cell = o.at("cell_size").get<int>();
                if (ax[k].cell < 1 || (ax[k].mode != "nearest_neighbor" && ax[k].mode != "interpolate_linear" &&
                                       ax[k].mode != "interpolate_cosine")) {
                    errors.push_back("unsupported upscale mode/cell: " + ax[k].mode +
                                     " cell=" + std::to_string(ax[k].cell));
                    return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
                }
            }
            return [a, ax](float x, float y, float z) {
                auto prep = [](float c, const Axis& A, int& low, float& t) {
                    const int cell = A.cell;
                    const long long q = static_cast<long long>(std::floor(static_cast<double>(c) / cell));
                    low = static_cast<int>(q * cell);
                    t = (c - static_cast<float>(low)) / static_cast<float>(cell);
                    if (A.mode == "interpolate_cosine") {
                        // Upscaler.interpolateCosine -> Ease.inOutSine(alpha) = -(cos(pi*alpha) - 1) / 2。
                        constexpr float kPi = 3.14159265358979323846F;
                        t = -(std::cos(kPi * t) - 1.0F) / 2.0F;
                    }
                };
                int lx, ly, lz;
                float tx, ty, tz;
                prep(x, ax[0], lx, tx);
                prep(y, ax[1], ly, ty);
                prep(z, ax[2], lz, tz);
                const bool nx = ax[0].mode != "nearest_neighbor", ny = ax[1].mode != "nearest_neighbor",
                           nz = ax[2].mode != "nearest_neighbor";
                const int hx = nx ? ax[0].cell : 0, hy = ny ? ax[1].cell : 0, hz = nz ? ax[2].cell : 0;
                const float c00 =
                    std::lerp(a(static_cast<float>(lx), static_cast<float>(ly), static_cast<float>(lz)),
                              a(static_cast<float>(lx + hx), static_cast<float>(ly), static_cast<float>(lz)), tx);
                const float c01 =
                    nz ? std::lerp(a(static_cast<float>(lx), static_cast<float>(ly), static_cast<float>(lz + hz)),
                                   a(static_cast<float>(lx + hx), static_cast<float>(ly), static_cast<float>(lz + hz)),
                                   tx)
                       : 0.0F;
                const float c10 =
                    ny ? std::lerp(a(static_cast<float>(lx), static_cast<float>(ly + hy), static_cast<float>(lz)),
                                   a(static_cast<float>(lx + hx), static_cast<float>(ly + hy), static_cast<float>(lz)),
                                   tx)
                       : 0.0F;
                const float c11 =
                    (ny && nz)
                        ? std::lerp(
                              a(static_cast<float>(lx), static_cast<float>(ly + hy), static_cast<float>(lz + hz)),
                              a(static_cast<float>(lx + hx), static_cast<float>(ly + hy), static_cast<float>(lz + hz)),
                              tx)
                        : 0.0F;
                const float c0 = nz ? std::lerp(c00, c01, tz) : c00;
                const float c1 = (ny && nz) ? std::lerp(c10, c11, tz) : c10;
                return ny ? std::lerp(c0, c1, ty) : c0;
            };
        }
        if (t == "spline") {
            return spline(j.at("spline"));
        }
        if (t.empty() && j.contains("coordinate") && j.contains("points")) {
            return spline(j);
        }
        if (t == "find_top_surface") {
            Fn d = build(j.at("density"));
            Fn upper = build(j.at("upper_bound"));
            const int lower = j.at("lower_bound").get<int>();
            const int cell = j.value("cell_height", 8);
            if (cell <= 0) {
                errors.push_back("invalid find_top_surface cell_height");
                return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
            }
            return [d, upper, lower, cell](float x, float y, float z) {
                const int topY = static_cast<int>(std::floor(upper(x, y, z) / static_cast<float>(cell))) * cell;
                if (topY <= lower)
                    return static_cast<float>(lower);
                for (int probeY = topY; probeY >= lower; probeY -= cell) {
                    if (d(x, static_cast<float>(probeY), z) > 0.0F)
                        return static_cast<float>(probeY);
                }
                return static_cast<float>(lower);
            };
        }
        errors.push_back("unsupported density node: " + t);
        return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
    }
    Fn spline(const nlohmann::json& s) {
        Fn coord = build(s.at("coordinate"));
        struct P {
            Fn value;
            float deriv;
            float loc;
        };
        std::vector<P> pts;
        for (const auto& q : s.at("points")) {
            P p;
            p.loc = q.at("location").get<float>();
            p.deriv = q.value("derivative", 0.0F);
            p.value = build(q.at("value"));
            pts.push_back(std::move(p));
        }
        if (pts.empty()) {
            errors.push_back("invalid spline: no points");
            return [](float, float, float) { return std::numeric_limits<float>::quiet_NaN(); };
        }
        return [coord, pts](float x, float y, float z) {
            const float u = coord(x, y, z);
            if (std::isnan(u))
                return std::numeric_limits<float>::quiet_NaN();
            const auto extend = [](float input, float location, float value, float derivative) {
                return derivative == 0.0F ? value : value + derivative * (input - location);
            };
            if (u <= pts.front().loc)
                return extend(u, pts.front().loc, pts.front().value(x, y, z), pts.front().deriv);
            if (u >= pts.back().loc)
                return extend(u, pts.back().loc, pts.back().value(x, y, z), pts.back().deriv);
            std::size_t i2 = 1;
            while (i2 + 1 < pts.size() && !(u < pts[i2].loc))
                ++i2;
            const P& a = pts[i2 - 1];
            const P& b = pts[i2];
            const float dx = b.loc - a.loc;
            const float y1 = a.value(x, y, z), y2 = b.value(x, y, z);
            const float dy = y2 - y1;
            const float t = (u - a.loc) / dx;
            const float ca = a.deriv * dx - dy;
            const float cb = -b.deriv * dx + dy;
            const float base = y1 + t * (y2 - y1);
            const float correction = ca + t * (cb - ca);
            return base + t * (1.0F - t) * correction;
        };
    }
    bool Validate() {
        errors.clear();
        defs.clear();
        if (!data.contains("final"))
            errors.push_back("missing density root: overworld/final_density");
        if (!data.contains("preliminary"))
            errors.push_back("missing density root: overworld/preliminary_surface_level");
        if (data.contains("final"))
            def("minecraft:overworld/final_density");
        if (data.contains("preliminary"))
            def("minecraft:overworld/preliminary_surface_level");
        for (const auto& [name, _] : data["defs"].items())
            def(name);
        return errors.empty();
    }
};
}  // namespace
struct VanillaOverworldDensity::Impl {
    Evaluator ev;
    Impl(uint32_t seed) : ev(seed) {}
    Impl(uint32_t seed, const std::string& program) : ev(seed, program) {}
};
VanillaOverworldDensity::VanillaOverworldDensity(uint32_t world_seed, const PerlinNoise&)
    : m_impl(std::make_unique<Impl>(world_seed)) {}
VanillaOverworldDensity::VanillaOverworldDensity(uint32_t world_seed, const std::string& program)
    : m_impl(std::make_unique<Impl>(world_seed, program)) {}
VanillaOverworldDensity::~VanillaOverworldDensity() = default;
bool VanillaOverworldDensity::Validate() {
    return m_impl->ev.Validate();
}
void VanillaOverworldDensity::ResetNamedNoiseCalls() const {
    m_impl->ev.namedCalls = 0;
}
std::uint64_t VanillaOverworldDensity::NamedNoiseCalls() const {
    return m_impl->ev.namedCalls;
}
float VanillaOverworldDensity::SurfaceHeight(int wx, int wz) const {
    return m_impl->ev.def("minecraft:overworld/preliminary_surface_level")(static_cast<float>(wx), 0.0F,
                                                                           static_cast<float>(wz));
}
float VanillaOverworldDensity::DensityAt(int wx, int wy, int wz) const {
    return m_impl->ev.def("minecraft:overworld/final_density")(static_cast<float>(wx), static_cast<float>(wy),
                                                               static_cast<float>(wz));
}
float VanillaOverworldDensity::PreliminaryDensityAt(int wx, int wy, int wz) const {
    auto f = m_impl->ev.build(m_impl->ev.data.at("preliminary").at("density"));
    return f(static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz));
}
float VanillaOverworldDensity::PreliminaryUpperBoundAt(int wx, int wy, int wz) const {
    auto f = m_impl->ev.build(m_impl->ev.data.at("preliminary").at("upper_bound"));
    return f(static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz));
}
float VanillaOverworldDensity::Probe(const char* node, int wx, int wz) const {
    return m_impl->ev.def(node)(static_cast<float>(wx), 0.0F, static_cast<float>(wz));
}
bool VanillaOverworldDensity::HasErrors() const {
    return !m_impl->ev.errors.empty();
}
const std::vector<std::string>& VanillaOverworldDensity::Errors() const {
    return m_impl->ev.errors;
}
float VanillaOverworldDensity::ClimateTemperature(int wx, int wz) const {
    return m_impl->ev.named("temperature", static_cast<float>(wx), 0.0F, static_cast<float>(wz));
}
float VanillaOverworldDensity::ClimateVegetation(int wx, int wz) const {
    return m_impl->ev.named("vegetation", static_cast<float>(wx), 0.0F, static_cast<float>(wz));
}
float VanillaOverworldDensity::ClimateContinentalness(int wx, int wz) const {
    return m_impl->ev.named("continentalness", static_cast<float>(wx), 0.0F, static_cast<float>(wz));
}
float VanillaOverworldDensity::ClimateErosion(int wx, int wz) const {
    return m_impl->ev.named("erosion", static_cast<float>(wx), 0.0F, static_cast<float>(wz));
}
float VanillaOverworldDensity::ClimateRidges(int wx, int wz) const {
    return m_impl->ev.def("minecraft:overworld/ridges_folded")(static_cast<float>(wx), 0.0F, static_cast<float>(wz));
}
}  // namespace mg::server