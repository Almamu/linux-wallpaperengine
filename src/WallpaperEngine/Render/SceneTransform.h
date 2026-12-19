#pragma once

#include <glm/vec3.hpp>

namespace WallpaperEngine::Data::Model {
class Object;
}

namespace WallpaperEngine::Render {
namespace Wallpapers {
class CScene;
}

struct ResolvedTransform {
    glm::vec3 origin;
    glm::vec3 scale;
    float angle;
};

[[nodiscard]] ResolvedTransform resolveTransform (const Wallpapers::CScene& scene, const Data::Model::Object& object);
} // namespace WallpaperEngine::Render
