#pragma once

#include <GL/glew.h>
#include <glm/mat4x4.hpp>
#include <cmath>

namespace WallpaperEngine::Render {
/** Native finite reverse-Z perspective: near maps to 1, far to 0. */
inline glm::mat4 reversePerspective (float fov, float aspect, float nearZ, float farZ) {
    const float focal = 1.0f / std::tan (fov * 0.5f);
    glm::mat4 result (0.0f);
    result[0][0] = focal / aspect;
    result[1][1] = focal;
    result[2][2] = nearZ / (farZ - nearZ);
    result[2][3] = -1.0f;
    result[3][2] = nearZ * farZ / (farZ - nearZ);
    return result;
}

// The scene camera uses a single-precision sine/cosine ratio for its focal
// length. Its half-angle is already in (0, pi/2). Using 1/tan instead can
// change the projected coverage of a triangle by a subpixel.
inline float cameraFocalLength (float fov) {
    const float angle = fov * 0.5f;
    const float u = angle * angle;
    const float sine = angle * (((((-2.3889859e-8f * u + 2.7525562e-6f) * u - 0.00019840874f)
	* u + 0.008333331f) * u - 0.16666667f) * u + 1.0f);
    const float cosine = ((((-2.6051615e-7f * u + 2.4760495e-5f) * u - 0.0013888378f)
	* u + 0.041666638f) * u - 0.5f) * u + 1.0f;
    return cosine / sine;
}

inline glm::mat4 reverseCameraPerspective (float fov, float aspect, float nearZ, float farZ) {
    glm::mat4 result (0.0f);
    result[1][1] = cameraFocalLength (fov);
    result[0][0] = result[1][1] / aspect;
    result[2][2] = nearZ / (farZ - nearZ);
    result[2][3] = -1.0f;
    result[3][2] = result[2][2] * farZ;
    return result;
}

/** Clip control is context state; every draw restores the caller's convention. */
class ClipDepthScope {
public:
    static bool supported () { return (GLEW_VERSION_4_5 || GLEW_ARB_clip_control) && glClipControl; }
    explicit ClipDepthScope (bool reverse) : m_supported (supported ()) {
        if (!m_supported) return;
        glGetIntegerv (GL_CLIP_ORIGIN, &m_origin);
        glGetIntegerv (GL_CLIP_DEPTH_MODE, &m_depth);
        glClipControl (GL_LOWER_LEFT, reverse ? GL_ZERO_TO_ONE : GL_NEGATIVE_ONE_TO_ONE);
    }
    ~ClipDepthScope () { if (m_supported) glClipControl (m_origin, m_depth); }
    ClipDepthScope (const ClipDepthScope&) = delete;
    ClipDepthScope& operator= (const ClipDepthScope&) = delete;

private:
    bool m_supported;
    GLint m_origin = GL_LOWER_LEFT;
    GLint m_depth = GL_NEGATIVE_ONE_TO_ONE;
};
}
