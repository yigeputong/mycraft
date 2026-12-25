#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mg::server {
class PerlinNoise;

// Experimental evaluator for the extracted Minecraft 26.4 overworld density closure.
// Supports final_density and preliminary_surface_level with reference-derived nodes (including
// BlendedNoise, splines, upscale and single-slot cache). It is a standalone research harness:
// blend_density uses the no-Blender default, beardifier the empty-context 0, and flat_cache,
// interpolated and weird_scaled_sampler deliberately fail explicitly. Never used by default worldgen.
class VanillaOverworldDensity {
public:
    VanillaOverworldDensity(std::uint32_t world_seed, const PerlinNoise& unused_reference);
    // Test/preflight harness: supply a small program JSON with the same schema as the embedded data.
    VanillaOverworldDensity(std::uint32_t world_seed, const std::string& program_json);
    ~VanillaOverworldDensity();
    VanillaOverworldDensity(const VanillaOverworldDensity&) = delete;
    VanillaOverworldDensity& operator=(const VanillaOverworldDensity&) = delete;
    // Diagnostic only: preliminary_surface_level is NOT the final terrain surface height.
    float SurfaceHeight(int wx, int wz) const;
    float ClimateTemperature(int wx, int wz) const;
    float ClimateVegetation(int wx, int wz) const;
    float ClimateContinentalness(int wx, int wz) const;
    float ClimateErosion(int wx, int wz) const;
    float ClimateRidges(int wx, int wz) const;
    float DensityAt(int wx, int wy, int wz) const;
    // Independent probing hooks for the two children of preliminary_surface_level.
    float PreliminaryDensityAt(int wx, int wy, int wz) const;
    float PreliminaryUpperBoundAt(int wx, int wy, int wz) const;
    float Probe(const char* node, int wx, int wz) const;
    // Experimental diagnostics: errors are sticky. Unsupported leaves yield NaN, but min/max may fold it;
    // HasErrors()/Errors(), never the numeric value alone, decide whether a sample is valid.
    // Explicit preflight: rebuild both roots and every definition, then check all references.
    // Validation clears previous error messages before rebuilding; a failed tree makes it return false.
    bool Validate();
    bool HasErrors() const;
    const std::vector<std::string>& Errors() const;
    // Instrumentation for autonomous tests: counts calls that actually reach a named noise sampler.
    void ResetNamedNoiseCalls() const;
    std::uint64_t NamedNoiseCalls() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace mg::server
