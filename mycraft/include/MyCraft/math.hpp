/*
  MyCraft
  Copyright (C) 2026 yigeputong

  This software is provided 'as-is', without any express or implied warranty.
  In no event will the authors be held liable for any damages arising from
  the use of this software. Permission is granted to anyone to use this
  software for any purpose, including commercial applications, and to alter
  it and redistribute it freely, provided this notice is not removed.
*/

/**
 * # CategoryMath
 *
 * 引擎自带的最小线性代数：向量、矩阵、投影、观察矩阵。
 *
 * 存在的理由只有一个——**不给业务层强塞第三方数学库**。引擎的公开头里没有
 * glm，也不需要；但做游戏的人 90% 的时间在跟矩阵和向量打交道，让他自己去
 * 抄一份 `multiply` 是荒谬的。
 *
 * ## 约定
 *
 * - 矩阵一律**列主序**，与 OpenGL/GLSL、Vulkan、以及上传给 GPU 的那 64 字节
 *   完全一致：`v[column * 4 + row]`。`Mat4` 里没有别的东西，`sizeof(Mat4) == 64`，
 *   可以直接当 push constant 或 uniform 上传。
 * - 世界空间是右手坐标系、Y 向上、相机看向 -Z。
 * - **裁剪空间是 Y 向下、深度 [0, 1]**（D3D/Vulkan 约定）。`perspective()` 出来的
 *   矩阵直接就是这一套；GL 后端用 `glClipControl` 把自己摆成同样的形态，所以投影
 *   矩阵三个后端共用一份。
 * - 不做 SIMD、不做表达式模板：这些函数的调用点都是每帧几次到几百次，
 *   真正的热点在顶点缓冲里，不在这里。
 *
 * ## 线程安全
 *
 * 全部是值类型与纯函数，本身没有共享状态；只要不并发写同一个对象就安全。
 */

#pragma once

#include <array>
#include <cmath>
#include <cstddef>

namespace mc {

/** 圆周率，用 float 是为了避免每处都写 `static_cast<float>(M_PI)`。 */
inline constexpr float kPi = 3.14159265358979323846F;

/**
 * 角度转弧度。
 *
 * \param degrees 角度。
 * \returns 弧度。
 */
[[nodiscard]] constexpr float radians(float degrees) noexcept {
    return degrees * (kPi / 180.0F);
}

/**
 * 弧度转角度。
 *
 * \param radians_value 弧度。
 * \returns 角度。
 */
[[nodiscard]] constexpr float degrees(float radians_value) noexcept {
    return radians_value * (180.0F / kPi);
}

// =============================================================================
// 向量
// =============================================================================

/** 二维向量。 */
struct Vec2 {
    float x = 0.0F; /**< X 分量。 */
    float y = 0.0F; /**< Y 分量。 */
};

/** 三维向量。 */
struct Vec3 {
    float x = 0.0F; /**< X 分量。 */
    float y = 0.0F; /**< Y 分量。 */
    float z = 0.0F; /**< Z 分量。 */
};

/** 四维向量，也用来传颜色（引擎里颜色一律 RGBA，分量 0..1）。 */
struct Vec4 {
    float x = 0.0F; /**< X 分量。 */
    float y = 0.0F; /**< Y 分量。 */
    float z = 0.0F; /**< Z 分量。 */
    float w = 0.0F; /**< W 分量（颜色里是 alpha）。 */
};

static_assert(sizeof(Vec3) == 12, "Vec3 必须是 12 字节，才能直接塞进顶点缓冲");
static_assert(sizeof(Vec4) == 16, "Vec4 必须是 16 字节，才能直接塞进顶点缓冲");

[[nodiscard]] constexpr Vec2 operator+(Vec2 a, Vec2 b) noexcept { return {a.x + b.x, a.y + b.y}; }
[[nodiscard]] constexpr Vec2 operator-(Vec2 a, Vec2 b) noexcept { return {a.x - b.x, a.y - b.y}; }
[[nodiscard]] constexpr Vec2 operator*(Vec2 v, float s) noexcept { return {v.x * s, v.y * s}; }
[[nodiscard]] constexpr Vec2 operator/(Vec2 v, float s) noexcept { return {v.x / s, v.y / s}; }

[[nodiscard]] constexpr Vec3 operator+(Vec3 a, Vec3 b) noexcept {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
[[nodiscard]] constexpr Vec3 operator-(Vec3 a, Vec3 b) noexcept {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
[[nodiscard]] constexpr Vec3 operator-(Vec3 v) noexcept { return {-v.x, -v.y, -v.z}; }
[[nodiscard]] constexpr Vec3 operator*(Vec3 v, float s) noexcept {
    return {v.x * s, v.y * s, v.z * s};
}
[[nodiscard]] constexpr Vec3 operator*(float s, Vec3 v) noexcept { return v * s; }
[[nodiscard]] constexpr Vec3 operator/(Vec3 v, float s) noexcept {
    return {v.x / s, v.y / s, v.z / s};
}
constexpr Vec3& operator+=(Vec3& a, Vec3 b) noexcept {
    a = a + b;
    return a;
}
constexpr Vec3& operator-=(Vec3& a, Vec3 b) noexcept {
    a = a - b;
    return a;
}
constexpr Vec3& operator*=(Vec3& v, float s) noexcept {
    v = v * s;
    return v;
}

[[nodiscard]] constexpr Vec4 operator+(Vec4 a, Vec4 b) noexcept {
    return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w};
}
[[nodiscard]] constexpr Vec4 operator*(Vec4 v, float s) noexcept {
    return {v.x * s, v.y * s, v.z * s, v.w * s};
}

/**
 * 点积。
 *
 * \param a 向量。
 * \param b 向量。
 * \returns a·b。
 */
[[nodiscard]] constexpr float dot(Vec3 a, Vec3 b) noexcept {
    return (a.x * b.x) + (a.y * b.y) + (a.z * b.z);
}

/**
 * 叉积（右手系）。
 *
 * \param a 向量。
 * \param b 向量。
 * \returns a×b。
 */
[[nodiscard]] constexpr Vec3 cross(Vec3 a, Vec3 b) noexcept {
    return {(a.y * b.z) - (a.z * b.y), (a.z * b.x) - (a.x * b.z), (a.x * b.y) - (a.y * b.x)};
}

/**
 * 长度。
 *
 * \param v 向量。
 * \returns 模长。
 */
[[nodiscard]] inline float length(Vec3 v) noexcept {
    return std::sqrt(dot(v, v));
}

/**
 * 归一化。
 *
 * 零长度向量返回零向量而不是 NaN——调用方拿到 (0,0,0) 还能画，拿到 NaN 会
 * 把整帧的变换矩阵污染成一片空白，且很难查。
 *
 * \param v 向量。
 * \returns 单位向量或零向量。
 */
[[nodiscard]] inline Vec3 normalize(Vec3 v) noexcept {
    const float len = length(v);
    return len > 0.0F ? v / len : Vec3{};
}

/**
 * 线性插值。
 *
 * \param a 起点（t = 0）。
 * \param b 终点（t = 1）。
 * \param t 插值参数，不裁到 [0, 1]——外插是调用方的事。
 * \returns a + (b - a) * t。
 */
[[nodiscard]] constexpr Vec3 lerp(Vec3 a, Vec3 b, float t) noexcept {
    return a + ((b - a) * t);
}

// =============================================================================
// 矩阵
// =============================================================================

/**
 * 4x4 矩阵，列主序。
 *
 * 布局细节全部藏在 `v` 里，本类型不提供 `operator[]`：想按列/行访问的代码
 * 几乎都是错的（多半想用行主序），提供它只会让人写出看起来对、画出来歪的代码。
 */
struct Mat4 {
    std::array<float, 16> v{}; /**< 列主序：v[column * 4 + row]。 */

    /** \returns 指向 16 个 float 的指针，可以直接上传到 uniform 或 push constant。 */
    [[nodiscard]] const float* data() const noexcept { return v.data(); }
    /** \returns 指向 16 个 float 的可写指针。 */
    [[nodiscard]] float* data() noexcept { return v.data(); }

    /** \returns 单位矩阵。 */
    [[nodiscard]] static Mat4 identity() noexcept {
        Mat4 m;
        m.v[0] = 1.0F;
        m.v[5] = 1.0F;
        m.v[10] = 1.0F;
        m.v[15] = 1.0F;
        return m;
    }
};

static_assert(sizeof(Mat4) == 64, "Mat4 必须正好 64 字节，才能直接当 push constant 用");

/**
 * 矩阵乘法：返回 `a * b`。
 *
 * 顺序是有语义的：`translation * rotation` 表示"先旋转、再平移"，
 * 作用到向量上时读作 `(T * R) * p`。
 *
 * \param a 左矩阵。
 * \param b 右矩阵。
 * \returns a × b。
 */
[[nodiscard]] inline Mat4 operator*(const Mat4& a, const Mat4& b) noexcept {
    Mat4 result;
    for (std::size_t column = 0; column < 4; ++column) {
        for (std::size_t row = 0; row < 4; ++row) {
            float sum = 0.0F;
            for (std::size_t k = 0; k < 4; ++k) {
                sum += a.v[(k * 4) + row] * b.v[(column * 4) + k];
            }
            result.v[(column * 4) + row] = sum;
        }
    }
    return result;
}

/**
 * 平移矩阵。
 *
 * \param offset 平移量。
 * \returns 4x4 平移矩阵。
 */
[[nodiscard]] inline Mat4 translation(Vec3 offset) noexcept {
    Mat4 m = Mat4::identity();
    m.v[12] = offset.x;
    m.v[13] = offset.y;
    m.v[14] = offset.z;
    return m;
}

/**
 * 缩放矩阵。
 *
 * \param factor 三个轴的缩放系数。
 * \returns 4x4 缩放矩阵。
 */
[[nodiscard]] inline Mat4 scaling(Vec3 factor) noexcept {
    Mat4 m = Mat4::identity();
    m.v[0] = factor.x;
    m.v[5] = factor.y;
    m.v[10] = factor.z;
    return m;
}

/**
 * 绕 X 轴旋转。
 *
 * \param angle 弧度，右手定则（从 +X 看向原点时逆时针为正）。
 * \returns 4x4 旋转矩阵。
 */
[[nodiscard]] inline Mat4 rotationX(float angle) noexcept {
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    Mat4 m = Mat4::identity();
    m.v[5] = c;
    m.v[6] = s;
    m.v[9] = -s;
    m.v[10] = c;
    return m;
}

/**
 * 绕 Y 轴旋转。
 *
 * \param angle 弧度。
 * \returns 4x4 旋转矩阵。
 */
[[nodiscard]] inline Mat4 rotationY(float angle) noexcept {
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    Mat4 m = Mat4::identity();
    m.v[0] = c;
    m.v[2] = -s;
    m.v[8] = s;
    m.v[10] = c;
    return m;
}

/**
 * 绕 Z 轴旋转。
 *
 * \param angle 弧度。
 * \returns 4x4 旋转矩阵。
 */
[[nodiscard]] inline Mat4 rotationZ(float angle) noexcept {
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    Mat4 m = Mat4::identity();
    m.v[0] = c;
    m.v[1] = s;
    m.v[4] = -s;
    m.v[5] = c;
    return m;
}

/**
 * 把点当作位置变换（w = 1，平移参与）。
 *
 * \param m 变换矩阵。
 * \param point 点。
 * \returns 变换后的点，已除以 w。
 */
[[nodiscard]] inline Vec3 transformPoint(const Mat4& m, Vec3 point) noexcept {
    const float x = (m.v[0] * point.x) + (m.v[4] * point.y) + (m.v[8] * point.z) + m.v[12];
    const float y = (m.v[1] * point.x) + (m.v[5] * point.y) + (m.v[9] * point.z) + m.v[13];
    const float z = (m.v[2] * point.x) + (m.v[6] * point.y) + (m.v[10] * point.z) + m.v[14];
    const float w = (m.v[3] * point.x) + (m.v[7] * point.y) + (m.v[11] * point.z) + m.v[15];
    if (w != 0.0F && w != 1.0F) {
        return {x / w, y / w, z / w};
    }
    return {x, y, z};
}

/**
 * 把向量当作方向变换（w = 0，平移不参与）。
 *
 * \param m 变换矩阵。
 * \param direction 方向。
 * \returns 变换后的方向。
 */
[[nodiscard]] inline Vec3 transformDirection(const Mat4& m, Vec3 direction) noexcept {
    return {(m.v[0] * direction.x) + (m.v[4] * direction.y) + (m.v[8] * direction.z),
            (m.v[1] * direction.x) + (m.v[5] * direction.y) + (m.v[9] * direction.z),
            (m.v[2] * direction.x) + (m.v[6] * direction.y) + (m.v[10] * direction.z)};
}

/**
 * 4x4 矩阵求逆。
 *
 * 用余子式展开直接算，没有特判奇异矩阵：行列式接近 0 时结果会变成一堆
 * 大数或 inf，而调用方（相机、法线矩阵）几乎不可能拿到奇异矩阵。要特判
 * 的话，正确的位置是调用点，不是这里。
 *
 * \param m 可逆矩阵。
 * \returns 逆矩阵。
 */
[[nodiscard]] inline Mat4 inverse(const Mat4& m) noexcept {
    const float* a = m.v.data();
    Mat4 result;
    float* out = result.v.data();

    out[0] = (a[5] * a[10] * a[15]) - (a[5] * a[11] * a[14]) - (a[9] * a[6] * a[15]) +
             (a[9] * a[7] * a[14]) + (a[13] * a[6] * a[11]) - (a[13] * a[7] * a[10]);
    out[4] = -(a[4] * a[10] * a[15]) + (a[4] * a[11] * a[14]) + (a[8] * a[6] * a[15]) -
             (a[8] * a[7] * a[14]) - (a[12] * a[6] * a[11]) + (a[12] * a[7] * a[10]);
    out[8] = (a[4] * a[9] * a[15]) - (a[4] * a[11] * a[13]) - (a[8] * a[5] * a[15]) +
             (a[8] * a[7] * a[13]) + (a[12] * a[5] * a[11]) - (a[12] * a[7] * a[9]);
    out[12] = -(a[4] * a[9] * a[14]) + (a[4] * a[10] * a[13]) + (a[8] * a[5] * a[14]) -
              (a[8] * a[6] * a[13]) - (a[12] * a[5] * a[10]) + (a[12] * a[6] * a[9]);

    out[1] = -(a[1] * a[10] * a[15]) + (a[1] * a[11] * a[14]) + (a[9] * a[2] * a[15]) -
             (a[9] * a[3] * a[14]) - (a[13] * a[2] * a[11]) + (a[13] * a[3] * a[10]);
    out[5] = (a[0] * a[10] * a[15]) - (a[0] * a[11] * a[14]) - (a[8] * a[2] * a[15]) +
             (a[8] * a[3] * a[14]) + (a[12] * a[2] * a[11]) - (a[12] * a[3] * a[10]);
    out[9] = -(a[0] * a[9] * a[15]) + (a[0] * a[11] * a[13]) + (a[8] * a[1] * a[15]) -
             (a[8] * a[3] * a[13]) - (a[12] * a[1] * a[11]) + (a[12] * a[3] * a[9]);
    out[13] = (a[0] * a[9] * a[14]) - (a[0] * a[10] * a[13]) - (a[8] * a[1] * a[14]) +
              (a[8] * a[2] * a[13]) + (a[12] * a[1] * a[10]) - (a[12] * a[2] * a[9]);

    out[2] = (a[1] * a[6] * a[15]) - (a[1] * a[7] * a[14]) - (a[5] * a[2] * a[15]) +
             (a[5] * a[3] * a[14]) + (a[13] * a[2] * a[7]) - (a[13] * a[3] * a[6]);
    out[6] = -(a[0] * a[6] * a[15]) + (a[0] * a[7] * a[14]) + (a[4] * a[2] * a[15]) -
             (a[4] * a[3] * a[14]) - (a[12] * a[2] * a[7]) + (a[12] * a[3] * a[6]);
    out[10] = (a[0] * a[5] * a[15]) - (a[0] * a[7] * a[13]) - (a[4] * a[1] * a[15]) +
              (a[4] * a[3] * a[13]) + (a[12] * a[1] * a[7]) - (a[12] * a[3] * a[5]);
    out[14] = -(a[0] * a[5] * a[14]) + (a[0] * a[6] * a[13]) + (a[4] * a[1] * a[14]) -
              (a[4] * a[2] * a[13]) - (a[12] * a[1] * a[6]) + (a[12] * a[2] * a[5]);

    out[3] = -(a[1] * a[6] * a[11]) + (a[1] * a[7] * a[10]) + (a[5] * a[2] * a[11]) -
             (a[5] * a[3] * a[10]) - (a[9] * a[2] * a[7]) + (a[9] * a[3] * a[6]);
    out[7] = (a[0] * a[6] * a[11]) - (a[0] * a[7] * a[10]) - (a[4] * a[2] * a[11]) +
             (a[4] * a[3] * a[10]) + (a[8] * a[2] * a[7]) - (a[8] * a[3] * a[6]);
    out[11] = -(a[0] * a[5] * a[11]) + (a[0] * a[7] * a[9]) + (a[4] * a[1] * a[11]) -
              (a[4] * a[3] * a[9]) - (a[8] * a[1] * a[7]) + (a[8] * a[3] * a[5]);
    out[15] = (a[0] * a[5] * a[10]) - (a[0] * a[6] * a[9]) - (a[4] * a[1] * a[10]) +
              (a[4] * a[2] * a[9]) + (a[8] * a[1] * a[6]) - (a[8] * a[2] * a[5]);

    const float determinant =
        (a[0] * out[0]) + (a[1] * out[4]) + (a[2] * out[8]) + (a[3] * out[12]);
    if (determinant == 0.0F) {
        return Mat4::identity();
    }

    const float inv_det = 1.0F / determinant;
    for (float& value : result.v) {
        value *= inv_det;
    }
    return result;
}

// =============================================================================
// 相机
// =============================================================================

/**
 * 观察矩阵（右手系，相机看向 -Z）。
 *
 * \param eye 相机位置。
 * \param center 看向的点。
 * \param up 世界上方向，通常 `{0, 1, 0}`；与视线平行时会退化。
 * \returns 世界空间 → 观察空间的矩阵。
 */
[[nodiscard]] inline Mat4 lookAt(Vec3 eye, Vec3 center, Vec3 up) noexcept {
    const Vec3 forward = normalize(center - eye);
    const Vec3 right = normalize(cross(forward, up));
    const Vec3 real_up = cross(right, forward);

    Mat4 m = Mat4::identity();
    m.v[0] = right.x;
    m.v[4] = right.y;
    m.v[8] = right.z;
    m.v[1] = real_up.x;
    m.v[5] = real_up.y;
    m.v[9] = real_up.z;
    m.v[2] = -forward.x;
    m.v[6] = -forward.y;
    m.v[10] = -forward.z;
    m.v[12] = -dot(right, eye);
    m.v[13] = -dot(real_up, eye);
    m.v[14] = dot(forward, eye);
    return m;
}

/**
 * 裁剪空间的深度约定。
 *
 * 引擎正常运行在 `ZeroToOne` 上（三个后端都如此）。`NegativeOneToOne` 只留给
 * 需要沿用 GL 老约定的一次性工具或外部矩阵，正常渲染路径不该出现。
 */
enum class ClipDepth : std::uint8_t {
    NegativeOneToOne, /**< 老 GL 约定（[-1, 1]），引擎本身不用。 */
    ZeroToOne,        /**< 引擎约定（[0, 1]），三个后端统一。 */
};

/**
 * 透视投影矩阵。
 *
 * \param fov_y_radians 垂直视角（弧度）。
 * \param aspect 宽高比（宽 / 高）。
 * \param near_plane 近裁剪面，必须 > 0。
 * \param far_plane 远裁剪面，必须 > near_plane。
 * \param clip 后端的深度约定；用 `mc::createDevice` 拿到后端后转成 `ClipDepth`，
 *             或者直接用 `makePerspective(..., backend)` 那层重载。
 * \returns 列主序的投影矩阵。
 */
[[nodiscard]] inline Mat4 perspective(float fov_y_radians, float aspect, float near_plane,
                                      float far_plane, ClipDepth clip) noexcept {
    Mat4 m;
    const float focal = 1.0F / std::tan(fov_y_radians * 0.5F);

    m.v[0] = focal / aspect;
    m.v[5] = focal;
    m.v[11] = -1.0F;

    if (clip == ClipDepth::ZeroToOne) {
        // z' = 0.5 * z + 0.5，等价于把 GL 的 [-1, 1] 压进 [0, 1]。
        m.v[10] = far_plane / (near_plane - far_plane);
        m.v[14] = far_plane * near_plane / (near_plane - far_plane);
    } else {
        m.v[10] = (far_plane + near_plane) / (near_plane - far_plane);
        m.v[14] = 2.0F * far_plane * near_plane / (near_plane - far_plane);
    }
    return m;
}

}  // namespace mc
