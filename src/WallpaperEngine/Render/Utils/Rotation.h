#pragma once

#include "WallpaperEngine/Maths.h"
#include <glm/mat4x4.hpp>

namespace WallpaperEngine::Render::Utils {

inline glm::mat4 objectRotation (const glm::vec3& angles) {
    const auto [sx, cx] = Maths::rotationSinCos (angles.x);
    const auto [sy, cy] = Maths::rotationSinCos (angles.y);
    const auto [sz, cz] = Maths::rotationSinCos (angles.z);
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
