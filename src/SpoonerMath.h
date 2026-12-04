// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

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
inline std::optional<float> RayNpc(Vec3 origin, Vec3 direction, Vec3 feet, bool prone) {
    constexpr float heights[]{0.30f, 0.58f, 0.86f, 1.14f, 1.42f, 1.64f};
    const float radius = prone ? 0.50f : 0.31f;
    const auto offset = feet + origin * -1.f;
    float nearest = 250.f;
    for (const float height : heights) {
        const auto center = offset + Vec3{0.f, 0.f, prone ? 0.23f : height};
        const auto along = Dot(center, direction);
        const auto missSquared = Dot(center, center) - along * along;
        if (along > 0.f && missSquared < radius * radius)
            nearest = (std::min)(nearest, (std::max)(0.f, along - std::sqrt(radius * radius - missSquared)));
        if (prone)
            break;
    }
    return nearest < 250.f ? std::optional{nearest} : std::nullopt;
}

inline std::optional<Vec3> Project(const Matrix& camera, const Matrix& projection, Vec3 world) {
    const auto relative = world + camera.Axis(3) * -1.f;
    const float local[]{Dot(relative, camera.Axis(0)), Dot(relative, camera.Axis(1)),
        Dot(relative, camera.Axis(2)), 1.f};
    Vec3 clip{};
    float w = 0.f;
    for (int i = 0; i < 4; ++i) {
        clip.x += local[i] * projection.row[i][0];
        clip.y += local[i] * projection.row[i][1];
        w += local[i] * projection.row[i][3];
    }
    if (!std::isfinite(w) || w <= 0.01f || !std::isfinite(clip.x) || !std::isfinite(clip.y))
        return std::nullopt;
    return Vec3{clip.x / w, clip.y / w, 0.f};
}

}
