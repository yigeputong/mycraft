#pragma once
#include <memory>

namespace mg::server {
class PerlinNoise;

// Evaluates the Minecraft 26.4 overworld/preliminary_surface_level density tree
// and its named climate noise inputs from exact reference JSON parameters.
class VanillaOverworldDensity {
public:
    VanillaOverworldDensity(std::uint32_t world_seed, const PerlinNoise& unused_reference);
    ~VanillaOverworldDensity();
    VanillaOverworldDensity(const VanillaOverworldDensity&) = delete;
    VanillaOverworldDensity& operator=(const VanillaOverworldDensity&) = delete;
    float SurfaceHeight(int wx, int wz) const;
    float ClimateTemperature(int wx, int wz) const;
    float ClimateVegetation(int wx, int wz) const;
    float ClimateContinentalness(int wx, int wz) const;
    float ClimateErosion(int wx, int wz) const;
    float ClimateRidges(int wx, int wz) const;
    float DensityAt(int wx, int wy, int wz) const;
    float Probe(const char* node, int wx, int wz) const;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace mg::server
