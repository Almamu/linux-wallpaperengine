#pragma once

#include <cmath>
#include <glm/mat4x4.hpp>
#include <numbers>
#include <utility>

namespace WallpaperEngine::Render::Utils {

// The Windows float sin/cos pair reduces to the nearest quadrant and evaluates
// short Taylor polynomials in double. A one-bit difference can move a silhouette.
inline std::pair<float, float> rotationSinCos (float radians) {
    if (radians == 0.0f) return { 0.0f, 1.0f };
    // Avoid loss of range-reduction precision on unbounded scripted spins.
    if (std::abs (radians) > 0x1p20f) return { std::sin (radians), std::cos (radians) };
    int quadrant = 0;
    const double x = std::remquo (static_cast<double> (radians), std::numbers::pi / 2, &quadrant);
    const double u = x * x;
    const float s = x + x * u * (((u / 362880 - 1.0 / 5040) * u + 1.0 / 120) * u - 1.0 / 6);
    const float c = (1 - u / 2) + u * u * (((1.0 / 40320 - u / 3628800) * u - 1.0 / 720) * u + 1.0 / 24);
    switch (quadrant & 3) {
	case 1: return { c, -s };
	case 2: return { -s, -c };
	case 3: return { -c, s };
	default: return { s, c };
    }
}

inline glm::mat4 objectRotation (const glm::vec3& angles) {
    const auto [sx, cx] = rotationSinCos (angles.x);
    const auto [sy, cy] = rotationSinCos (angles.y);
    const auto [sz, cz] = rotationSinCos (angles.z);
    // Compose Z, Y and X directly. Rotating about a coordinate axis must
    // preserve that axis exactly, including when the cosine is negative.
    return glm::mat4 (
	cy * cz, cy * sz, -sy, 0.0f,
	sy * cz * sx - cx * sz, sy * sz * sx + cx * cz, sx * cy, 0.0f,
	cx * cz * sy + sx * sz, cx * sz * sy - sx * cz, cx * cy, 0.0f,
	0.0f, 0.0f, 0.0f, 1.0f
    );
}

} // namespace WallpaperEngine::Render::Utils
