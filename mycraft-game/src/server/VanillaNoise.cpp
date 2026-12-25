// Experimental standalone copy of the existing gradient-noise primitive; not used by default world generation.
#include "game/server/DensityFunction.h"
#include <algorithm>
#include <array>
#include <numeric>
namespace mg::server {
PerlinNoise::PerlinNoise(uint32_t seed) {
    std::array<int, 256> p;
    std::iota(p.begin(), p.end(), 0);

    XorShift32 rng(seed);
    for (int i = 255; i > 0; --i) {
        int j = static_cast<int>(rng.NextBounded(static_cast<uint32_t>(i + 1)));
        std::swap(p[i], p[j]);
    }

    for (int i = 0; i < 256; ++i) {
        m_perm[i] = p[i];
        m_perm[i + 256] = p[i];
    }

    for (int i = 0; i < 1024; ++i) {
        float t = static_cast<float>(i) / 1023.0f;
        m_fadeLUT[i] = t * t * t * (t * (t * 6 - 15) + 10);
    }
}

float PerlinNoise::Fade(float t) const {
    int idx = static_cast<int>(t * 1023.0f);
    return m_fadeLUT[std::clamp(idx, 0, 1023)];
}

float PerlinNoise::Lerp(float a, float b, float t) {
    return a + t * (b - a);
}

float PerlinNoise::Grad(int hash, float x, float y) {
    static constexpr float lut[8][2] = {{1, 1}, {-1, 1}, {1, -1}, {-1, -1}, {1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    const int h = static_cast<int>(static_cast<std::uint32_t>(hash) & 7U);
    return lut[h][0] * x + lut[h][1] * y;
}

float PerlinNoise::Grad(int hash, float x, float y, float z) {
    static constexpr float lut[16][3] = {{1, 1, 0},  {-1, 1, 0},  {1, -1, 0}, {-1, -1, 0}, {1, 0, 1},  {-1, 0, 1},
                                         {1, 0, -1}, {-1, 0, -1}, {0, 1, 1},  {0, -1, 1},  {0, 1, -1}, {0, -1, -1},
                                         {1, 1, 0},  {-1, 1, 0},  {1, -1, 0}, {-1, -1, 0}};
    const int h = static_cast<int>(static_cast<std::uint32_t>(hash) & 15U);
    return lut[h][0] * x + lut[h][1] * y + lut[h][2] * z;
}

float PerlinNoise::Noise2D(float x, float y) const {
    const int xf = FastFloor(x);
    const int yf = FastFloor(y);
    const int X = static_cast<int>(static_cast<std::uint32_t>(xf) & 255U);
    const int Y = static_cast<int>(static_cast<std::uint32_t>(yf) & 255U);
    x -= static_cast<float>(xf);
    y -= static_cast<float>(yf);

    const float u = Fade(x), v = Fade(y);
    int aa = m_perm[m_perm[X] + Y], ab = m_perm[m_perm[X] + Y + 1];
    int ba = m_perm[m_perm[X + 1] + Y], bb = m_perm[m_perm[X + 1] + Y + 1];
    return Lerp(Lerp(Grad(aa, x, y), Grad(ba, x - 1, y), u), Lerp(Grad(ab, x, y - 1), Grad(bb, x - 1, y - 1), u), v);
}

float PerlinNoise::Noise3D(float x, float y, float z) const {
    const int xf = FastFloor(x);
    const int yf = FastFloor(y);
    const int zf = FastFloor(z);
    const int X = static_cast<int>(static_cast<std::uint32_t>(xf) & 255U);
    const int Y = static_cast<int>(static_cast<std::uint32_t>(yf) & 255U);
    const int Z = static_cast<int>(static_cast<std::uint32_t>(zf) & 255U);
    x -= static_cast<float>(xf);
    y -= static_cast<float>(yf);
    z -= static_cast<float>(zf);

    const float u = Fade(x), v = Fade(y), w = Fade(z);
    int A = m_perm[X] + Y, AA = m_perm[A] + Z, AB = m_perm[A + 1] + Z;
    int B = m_perm[X + 1] + Y, BA = m_perm[B] + Z, BB = m_perm[B + 1] + Z;
    return Lerp(Lerp(Lerp(Grad(m_perm[AA], x, y, z), Grad(m_perm[BA], x - 1, y, z), u),
                     Lerp(Grad(m_perm[AB], x, y - 1, z), Grad(m_perm[BB], x - 1, y - 1, z), u), v),
                Lerp(Lerp(Grad(m_perm[AA + 1], x, y, z - 1), Grad(m_perm[BA + 1], x - 1, y, z - 1), u),
                     Lerp(Grad(m_perm[AB + 1], x, y - 1, z - 1), Grad(m_perm[BB + 1], x - 1, y - 1, z - 1), u), v),
                w);
}

float PerlinNoise::Fractal2D(float x, float y, int octaves, float persistence, float lacunarity) const {
    float total = 0, freq = 1, amp = 1, maxV = 0;
    for (int i = 0; i < octaves; ++i) {
        total += Noise2D(x * freq, y * freq) * amp;
        maxV += amp;
        amp *= persistence;
        freq *= lacunarity;
    }
    return total / maxV;
}

float PerlinNoise::Fractal3D(float x, float y, float z, int octaves, float persistence, float lacunarity) const {
    float total = 0, freq = 1, amp = 1, maxV = 0;
    for (int i = 0; i < octaves; ++i) {
        total += Noise3D(x * freq, y * freq, z * freq) * amp;
        maxV += amp;
        amp *= persistence;
        freq *= lacunarity;
    }
    return total / maxV;
}
} // namespace mg::server
