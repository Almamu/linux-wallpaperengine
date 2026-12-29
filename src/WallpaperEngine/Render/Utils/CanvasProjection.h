#pragma once

#include <glm/glm.hpp>

namespace WallpaperEngine::Render::Utils {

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
