#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
namespace mg::server::vanilla {
// Experimental, reference-derived noise primitives. Default world generation does not link these.
struct Random128 { std::uint64_t lo = 0; std::uint64_t hi = 0; };
class Xoroshiro128pp {
public:
    Xoroshiro128pp(std::uint64_t lo, std::uint64_t hi);
    std::uint64_t nextLong() noexcept;
    std::int32_t nextInt() noexcept;
    std::int32_t nextIntBounded(std::int32_t bound) noexcept;
    double nextDouble() noexcept;
private:
    std::uint64_t m_lo;
    std::uint64_t m_hi;
};
Random128 SeedFromString(const std::string& text);
Random128 UpgradeSeed(std::uint64_t seed);
class PerlinNoise {
public:
    explicit PerlinNoise(Xoroshiro128pp& random);
    float Get(double x, double y) const noexcept;
    float Get(double x, double y, double z) const noexcept;
    // SmearedPerlinNoise.get: same lattice gradients, with the Y coordinate snapped to fudge strata.
    float GetSmeared(double x, double y, double z, double fudgeYScale) const noexcept;
private:
    float SampleAndLerp(int x, int y, int z, float rx, float ry, float rz, float originalRy) const noexcept;
    std::array<std::uint8_t, 256> m_perm{};
    double m_offsetX = 0.0;
    double m_offsetY = 0.0;
    double m_offsetZ = 0.0;
};
class NormalNoise {
public:
    // Parameters are the exact fields of a named overworld noise definition.
    NormalNoise(std::uint64_t world_seed, const std::string& name, int base_octave, double base_amplitude,
                int octave_count, const std::vector<double>& amplitude_modifiers);
    ~NormalNoise();
    NormalNoise(const NormalNoise&) = delete;
    NormalNoise& operator=(const NormalNoise&) = delete;
    NormalNoise(NormalNoise&&) noexcept;
    NormalNoise& operator=(NormalNoise&&) noexcept;
    float Get(double x, double y) const noexcept;
    float Get(double x, double y, double z) const noexcept;
    double NormalizationFactor() const noexcept;
    std::size_t OctaveCount() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
// Reference port of BlendedNoise/FbmSet (old_blended_noise), used only by the standalone experiment.
class BlendedNoise {
public:
    BlendedNoise(std::uint64_t world_seed, double xzScale, double yScale, double xzFactor, double yFactor, double smearScaleMultiplier);
    ~BlendedNoise();
    BlendedNoise(const BlendedNoise&) = delete;
    BlendedNoise& operator=(const BlendedNoise&) = delete;
    BlendedNoise(BlendedNoise&&) noexcept;
    BlendedNoise& operator=(BlendedNoise&&) noexcept;
    float Get(double blockX, double blockY, double blockZ) const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace mg::server::vanilla
