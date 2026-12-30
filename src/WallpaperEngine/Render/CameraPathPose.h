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
    const auto rotation = glm::eulerAngleZYX (angles.z, angles.y, angles.x);
    pose.center = pose.eye - glm::vec3 (rotation[2]);
    pose.up = glm::vec3 (rotation[1]);
    return pose;
}
}
