// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <cmath>

namespace Spooner {
struct Vec3 {
    float x, y, z;

    Vec3 operator+(const Vec3& other) const { return {x + other.x, y + other.y, z + other.z}; }
    Vec3 operator*(float scale) const { return {x * scale, y * scale, z * scale}; }
};

struct alignas(16) Matrix {
    float row[4][4];

    Vec3 Axis(int index) const { return {row[index][0], row[index][1], row[index][2]}; }
    void SetAxis(int index, Vec3 axis) {
        row[index][0] = axis.x;
        row[index][1] = axis.y;
        row[index][2] = axis.z;
    }

    bool Valid() const {
        for (const auto& values : row) {
            for (float value : values) {
                if (!std::isfinite(value))
                    return false;
            }
        }
        return std::abs(row[3][3] - 1.f) < 0.001f;
    }
};

inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline Vec3 Unit(Vec3 a) {
    const float length = std::sqrt(Dot(a, a));
    return length > 0.00001f ? a * (1.f / length) : Vec3{};
}

inline Matrix View(const Matrix& camera) {
    Matrix view{};
    const auto position = camera.Axis(3);
    for (int axis = 0; axis < 3; ++axis) {
        for (int coord = 0; coord < 3; ++coord)
            view.row[coord][axis] = camera.row[axis][coord];
        view.row[3][axis] = -Dot(position, camera.Axis(axis));
    }
    view.row[3][3] = 1.f;
    return view;
}

inline void Fly(Matrix& camera, float yawDelta, float pitchDelta, Vec3 movement, float speedStep) {
    const auto look = camera.Axis(2) * -1.f;
    const float yaw = std::atan2(look.y, look.x) + yawDelta;
    const float pitch = std::clamp(std::asin(std::clamp(look.z, -1.f, 1.f)) + pitchDelta, -1.54f, 1.54f);
    const Vec3 forward{std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
    const auto right = Unit(Cross(forward, {0, 0, 1}));
    camera.SetAxis(0, right);
    camera.SetAxis(1, Cross(right, forward));
    camera.SetAxis(2, forward * -1.f);
    const auto travel = right * movement.x + forward * movement.y + Vec3{0, 0, movement.z};
    camera.SetAxis(3, camera.Axis(3) + Unit(travel) * speedStep);
}

inline Vec3 CursorRay(const Matrix& camera, const Matrix& projection, float x, float y) {
    return Unit(camera.Axis(0) * (x / projection.row[0][0])
        + camera.Axis(1) * (y / projection.row[1][1]) + camera.Axis(2) * -1.f);
}
}
