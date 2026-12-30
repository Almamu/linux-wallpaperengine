#pragma once

#include <glm/glm.hpp>

namespace WallpaperEngine::Render::Utils {

// A prelit image quad projects reflection normals in the local copy pass.
// Its Y axis points down in texture space and the 2000-unit depth span
// maps to [0, 1]. The alternate matrix still projects the world position.
inline glm::mat4 imagePrelightingProjection (glm::mat4 copy) {
    copy[1].y = -copy[1].y;
    copy[3].y = -copy[3].y;
    copy[2].z = 1.0f / 2000.0f;
    copy[3].z = 0.5f;
    return copy;
}

// Stock crops the authored canvas before building the orthographic matrix.
// Dividing the basis and corner independently matters at subpixel boundaries.
// Keep the existing depth mapping and the renderer's reflected Y coordinates.
inline glm::mat4 fillCanvasProjection (glm::mat4 projection, glm::vec2 size, glm::vec2 output) {
    glm::vec2 inset (0.0f);
    if (size.x / size.y > output.x / output.y) {
        inset.x = (size.x - (size.y / output.y) * output.x) * 0.5f;
    } else {
        inset.y = (size.y - (size.x / output.x) * output.y) * 0.5f;
    }
    const auto upper = size - inset;
    const auto span = upper - inset;
    const auto offset = (upper + inset) / span;
    projection[0].x = 2.0f / span.x;
    projection[1].y = 2.0f / span.y;
    projection[3].x = -offset.x;
    projection[3].y = offset.y;
    return projection;
}

} // namespace WallpaperEngine::Render::Utils
