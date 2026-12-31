#include "Maths.h"

#include <algorithm>
#include <cmath>
#include <numbers>

using namespace WallpaperEngine::Maths;

// The Windows float sin/cos pair reduces to the nearest quadrant and evaluates
// short Taylor polynomials in double. A one-bit difference can move a silhouette.
std::pair<float, float> WallpaperEngine::Maths::rotationSinCos (float radians) {
    if (radians == 0.0f) return { 0.0f, 1.0f };
    // For small rotations the native float functions stop at the cubic
    // and quadratic terms. Extra terms can shift a bone key by one ULP.
    if (std::abs (radians) < 0x1p-13f) return { radians, 1.0f };
    if (std::abs (radians) < 0x1p-7f) {
        const double angle = radians;
        const double square = angle * angle;
        return { angle - angle * square / 6, 1 - square / 2 };
    }
    // Avoid loss of range-reduction precision on unbounded scripted spins.
    if (std::abs (radians) > 0x1p20f) return { std::sin (radians), std::cos (radians) };
    int quadrant = 0;
    const double x = std::remquo (static_cast<double> (radians), std::numbers::pi / 2, &quadrant);
    const double u = x * x;
    const float s = x + x * u * (((u / 362880 - 1.0 / 5040) * u + 1.0 / 120) * u - 1.0 / 6);
    const float c = (1 - u / 2) + u * u * (((1.0 / 40320 - u / 3628800) * u - 1.0 / 720) * u + 1.0 / 24);
    switch (quadrant & 3) {
	case 1: return { c, -s };
	case 2: return { -s, -c };
	case 3: return { -c, s };
	default: return { s, c };
    }
}

float WallpaperEngine::Maths::randomFloat (std::mt19937& rng, float min, float max) {
    // Each range consumes one word, even when the two endpoints are equal.
    const float fraction = static_cast<float> (rng () >> 8) * 0x1p-24f;
    return min + fraction * (max - min);
}

glm::vec3 WallpaperEngine::Maths::randomVec3 (std::mt19937& rng, const glm::vec3& min, const glm::vec3& max) {
    // Velocity samples consume Z first. Function argument evaluation order varies by compiler.
    const float z = randomFloat (rng, min.z, max.z);
    const float y = randomFloat (rng, min.y, max.y);
    const float x = randomFloat (rng, min.x, max.x);
    return { x, y, z };
}

glm::vec3 WallpaperEngine::Maths::particleRgbToHsv (const glm::vec3& color) {
    // Native 1401b8b90 uses hue in turns and treats near-gray ranges as gray.
    const float value = std::max ({ color.r, color.g, color.b });
    const float delta = value - std::min ({ color.r, color.g, color.b });
    if (delta < 1e-5f || value <= 0.0f) return { 0.0f, 0.0f, value };
    float hue = color.r == value ? (color.g - color.b) / delta
	: color.g == value ? (color.b - color.r) / delta + 2.0f
	: (color.r - color.g) / delta + 4.0f;
    hue /= 6.0f;
    if (hue < 0.0f) hue += 1.0f;
    return { hue, delta / value, value };
}

glm::vec3 WallpaperEngine::Maths::particleHsvToRgb (const glm::vec3& color) {
    // Reference construction and override adjustment bound HSV before this call.
    const float chroma = color.z * color.y;
    const float sector = std::fmod (color.x * 6.0f, 6.0f);
    const float other = chroma * (1.0f - std::abs (std::fmod (sector, 2.0f) - 1.0f));
    const float minimum = color.z - chroma;
    const glm::vec3 rgb = sector < 1.0f ? glm::vec3 (chroma, other, 0.0f)
	: sector < 2.0f ? glm::vec3 (other, chroma, 0.0f)
	: sector < 3.0f ? glm::vec3 (0.0f, chroma, other)
	: sector < 4.0f ? glm::vec3 (0.0f, other, chroma)
	: sector < 5.0f ? glm::vec3 (other, 0.0f, chroma)
	: glm::vec3 (chroma, 0.0f, other);
    return rgb + minimum;
}
