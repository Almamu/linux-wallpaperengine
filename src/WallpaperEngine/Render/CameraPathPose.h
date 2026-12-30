#pragma once

#include "WallpaperEngine/Data/Model/CameraPath.h"

#include <glm/gtc/matrix_transform.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/euler_angles.hpp>
#undef GLM_ENABLE_EXPERIMENTAL

namespace WallpaperEngine::Render {
inline Data::Model::CameraTransform cameraPathPose (
    const Data::Model::CameraPath& path, float elapsed, const Data::Model::CameraTransform& fallback
) {
    auto pose = path.evaluate (elapsed, fallback);
    if (path.legacy) return pose;

    // Modern paths rotate a camera layer. Recover its Euler angles first,
    // then use the layer's local -Z and +Y axes for the rendered view.
    const auto view = glm::lookAt (pose.eye, pose.center, pose.up);
    glm::vec3 angles;
    glm::extractEulerAngleZYX (glm::transpose (view), angles.z, angles.y, angles.x);
    // Round the trigonometric values to float before composing the ZYX
    // axes. A float-only sine can move a projected edge by a subpixel.
    const glm::vec3 c (glm::cos (glm::dvec3 (angles)));
    const glm::vec3 s (glm::sin (glm::dvec3 (angles)));
    const glm::vec3 back {
        s.z * s.x + c.z * c.x * s.y,
        c.x * s.z * s.y - c.z * s.x,
        c.y * c.x
    };
    pose.center = pose.eye - back;
    pose.up = { c.z * s.y * s.x - c.x * s.z, c.z * c.x + s.z * s.y * s.x, c.y * s.x };
    return pose;
}
}
