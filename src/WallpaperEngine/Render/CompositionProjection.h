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
 * Use the projected center and half axes directly. Reconstructing them from
 * rounded corners can change the texture sample on a large composition.
 * Keep depth unchanged when projecting children into the group.
 */
inline std::optional<CompositionProjection> compositionProjection (
    const glm::mat4& clipFromLayer, glm::vec2 size
) {
    const glm::vec2 x = glm::vec2 (clipFromLayer[0]) * (0.5f * size.x);
    const glm::vec2 y = glm::vec2 (clipFromLayer[1]) * (-0.5f * size.y);
    const glm::vec2 center = clipFromLayer[3];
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
