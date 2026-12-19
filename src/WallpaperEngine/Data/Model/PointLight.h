#pragma once

#include "Object.h"

namespace WallpaperEngine::Data::Model {
class PointLight final : public Object {
public:
    static constexpr int MaxPerPass = 32;

    PointLight (ObjectData data, UserSettingUniquePtr color, UserSettingUniquePtr intensity, UserSettingUniquePtr radius) :
        Object (std::move (data)), color (std::move (color)), intensity (std::move (intensity)),
        radius (std::move (radius)) { }

    UserSettingUniquePtr color;
    UserSettingUniquePtr intensity;
    UserSettingUniquePtr radius;
};
} // namespace WallpaperEngine::Data::Model
