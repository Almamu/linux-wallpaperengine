#pragma once

#include <cmath>
#include <optional>

#include <glm/glm.hpp>

namespace WallpaperEngine::Render {

struct CompositionProjection {
    glm::mat4 sceneFromGroup;
    glm::mat4 groupFromScene;
};

/**
 * Project one authored 2D quad into the scene, then invert its screen-space
 * basis. Child draws retain their scene depth and their subpixel coordinates.
 */
inline std::optional<CompositionProjection> compositionProjection (
    glm::vec2 lowerLeft, glm::vec2 lowerRight, glm::vec2 upperLeft
) {
    const glm::vec2 x = (lowerRight - lowerLeft) * 0.5f;
    const glm::vec2 y = (upperLeft - lowerLeft) * 0.5f;
    const glm::vec2 center = lowerLeft + x + y;
    const float determinant = x.x * y.y - y.x * x.y;
    if (!std::isfinite (determinant) || !std::isfinite (center.x) || !std::isfinite (center.y)
        || std::abs (determinant) < 1e-10f) {
        return std::nullopt;
    }

    glm::mat4 sceneFromGroup (1.0f);
    sceneFromGroup[0] = glm::vec4 (x, 0.0f, 0.0f);
    sceneFromGroup[1] = glm::vec4 (y, 0.0f, 0.0f);
    sceneFromGroup[3] = glm::vec4 (center, 0.0f, 1.0f);
    return CompositionProjection { sceneFromGroup, glm::inverse (sceneFromGroup) };
}

}
