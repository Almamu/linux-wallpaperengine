#pragma once

#include "WallpaperEngine/Data/Model/CameraPath.h"
#include "WallpaperEngine/Render/Utils/Rotation.h"

#include <glm/gtc/matrix_transform.hpp>
#include <cmath>

namespace WallpaperEngine::Render {
inline Data::Model::CameraTransform cameraPathPose (
    const Data::Model::CameraPath& path, float elapsed, const Data::Model::CameraTransform& fallback
) {
    auto pose = path.evaluate (elapsed, fallback);
    if (path.legacy) return pose;

    // Modern paths rotate a camera layer. Recover its Euler angles first,
    // then use the layer's local -Z and +Y axes for the rendered view.
    const auto view = glm::lookAt (pose.eye, pose.center, pose.up);
    const float z = std::atan2 (view[1][0], view[0][0]);
    const float y = std::atan2 (-view[2][0], std::sqrt (view[2][1] * view[2][1] + view[2][2] * view[2][2]));
    // The camera layer uses the same rounded Z rotation for Euler extraction and axis composition.
    const auto [sinZ, cosZ] = Maths::rotationSinCos (z);
    const float x = std::atan2 (sinZ * view[0][2] - cosZ * view[1][2], cosZ * view[1][1] - sinZ * view[0][1]);
    const auto rotation = Utils::objectRotation ({ x, y, z });
    pose.center = pose.eye - glm::vec3 (rotation[2]);
    pose.up = glm::vec3 (rotation[1]);
    return pose;
}
}
