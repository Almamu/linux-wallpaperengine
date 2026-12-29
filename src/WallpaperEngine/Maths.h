#pragma once

#include <glm/vec3.hpp>
#include <random>
#include <utility>

namespace WallpaperEngine::Maths {
std::pair<float, float> rotationSinCos (float radians);
float randomFloat (std::mt19937& rng, float min, float max);
glm::vec3 randomVec3 (std::mt19937& rng, const glm::vec3& min, const glm::vec3& max);
glm::vec3 particleRgbToHsv (const glm::vec3& color);
glm::vec3 particleHsvToRgb (const glm::vec3& color);
}
