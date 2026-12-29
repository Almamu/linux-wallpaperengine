#pragma once

#include <glm/glm.hpp>

namespace WallpaperEngine::Render::Utils {

inline glm::mat4 modelClipTransform (const glm::mat4& vp, const glm::mat4& model, bool orthographic) {
    if (orthographic) return vp * model;

    // Stock perspective shader constants use affine model columns. Add Z, Y, X
    // in that order and include the VP translation only for the origin.
    glm::mat4 clip;
    for (int column = 0; column < 3; ++column) {
	const auto& v = model[column];
	clip[column] = (vp[2] * v.z + vp[1] * v.y) + vp[0] * v.x;
    }
    const auto& origin = model[3];
    clip[3] = ((vp[2] * origin.z + vp[3]) + vp[1] * origin.y) + vp[0] * origin.x;
    return clip;
}

} // namespace WallpaperEngine::Render::Utils
