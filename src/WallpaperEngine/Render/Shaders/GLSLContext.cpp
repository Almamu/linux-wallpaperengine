#include "GLSLContext.h"
#include "ShaderDiskCache.h"
#include "WallpaperEngine/Debug/RenderHealth.h"
#include "WallpaperEngine/Logging/Log.h"

#include <cassert>
#include <cstdint>
#include <memory>
#include <string_view>
#include <unordered_map>

#include "SPIRV/GlslangToSpv.h"
#include "glslang/Include/ResourceLimits.h"
#include "glslang/Public/ShaderLang.h"
#include "spirv_glsl.hpp"

using namespace WallpaperEngine::Render::Shaders;

namespace {
constexpr size_t GLSL_CACHE_BUDGET_BYTES = 64ULL * 1024 * 1024;

// Only the radius uses aspect-corrected coordinates. The blue channel
// fuses the quadratic subtraction while red adds two rounded products.
void preserveLensDistortion (std::string& source) {
    constexpr std::string_view blend = "return mix(A, B, vec3(opacity));";
    const auto at = source.find (blend);
    const auto begin = source.find ("vec2 coord = ", source.find ("void main()", at));
    const auto end = source.find ("vec4 albedo = texture(g_Texture0, uv);", begin);
    if (end == std::string::npos || source.find ("computeUV(", begin) >= end
        || source.find ("ApplyBlending(0,", end) == std::string::npos) return;

    source.replace (begin, end - begin, R"(
#ifdef GL_ARB_gpu_shader5
    precise vec2 position = v_TexCoord.xy + v_Transforms.xy;
    precise vec2 coord = position / v_TexCoord.zw;
    precise float r2 = fma(coord.y, coord.y, coord.x * coord.x);
    precise float base = fma(v_Distorsion.x, r2, 1.0);
    precise float amount = v_Distorsion.y * r2;
    precise float shift = v_Distorsion.w * r2;
    precise float blue = fma(fma(v_Distorsion.y, r2, -shift), r2, fma(-v_Distorsion.z, r2, base));
    precise float green = fma(amount, r2, base);
    // Add the red lens coefficients before scaling by the squared radius.
    precise float redAmount = (v_Distorsion.y + v_Distorsion.w) * r2;
    precise float red = fma(redAmount, r2, fma(v_Distorsion.z, r2, base));
    precise vec2 uv = fma(position, vec2(green), -v_Transforms.xy);
    precise vec2 uv1 = fma(position, vec2(red), -v_Transforms.xy);
    precise vec2 uv2 = fma(position, vec2(blue), -v_Transforms.xy);
#else
    )" + source.substr (begin, end - begin) + "\n#endif\n    ");
    source.replace (at, blend.size (), R"(
#ifdef GL_ARB_gpu_shader5
    precise vec3 result = fma(vec3(opacity), B - A, A);
    return result;
#else
    )" + std::string (blend) + "\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// The first two taps form the initial sum in the stock 22-tap kernel.
// Its nonnegative mean rounds before the final luminance dot product.
void preserveBokehAverage (std::string& source) {
    constexpr std::string_view loop = "for (int i = 0; float(i) < 22.0; i++)";
    constexpr std::string_view mean = "vec3 param_2 = color / vec3(22.0);";
    const auto start = source.find (loop, source.find ("vec3 bokeh("));
    const auto end = source.find (mean, start);
    if (end == std::string::npos) return;
    const auto body = source.substr (start + loop.size (), end - start - loop.size ());
    source.replace (start, end + mean.size () - start,
        "for (int i = 0; i < 2; i++)" + body + "for (int i = 2; float(i) < 22.0; i++)" + body
        + "vec3 param_2 = max(color / vec3(22.0), vec3(0.0));");
}

// The full-resolution mask blur rounds the unscaled pixel step before
// applying each tap's spacing. The center contributes twice to the sum.
void preservePreciseGaussian (std::string& source) {
    constexpr std::string_view blend = "return mix(A, B, vec3(opacity));";
    constexpr std::string_view closing = "    }\n";
    const auto start = source.find ("float depth = ", source.find ("void main()"));
    const auto loop = source.find ("for (int i = -3; float(i) <= 3.0; i++)", start);
    const auto end = source.find (closing, source.find (".xyz / vec3(8.0);", loop));
    if (end == std::string::npos) return;
    const bool vertical = source.find ("offset.y = float(i) * pixelStep.y;", loop) < end;
    const auto at = source.find (blend);
    if (vertical && (at >= start || source.find ("ApplyBlending(0,", end) == std::string::npos)) return;
    if (!vertical && source.find ("offset.x = float(i) * pixelStep.x;", loop) >= end) return;

    const std::string axis = vertical ? "vec2(0.0, v_PixelSize.y)" : "vec2(v_PixelSize.x, 0.0)";
    source.replace (start, end + closing.size () - start, R"(
#ifdef GL_ARB_gpu_shader5
    precise float depth = max(depthTex.y, depthTex.x) * u_aperture;
    if (depth < 0.6 && depth > (0.01 / 1.2) && u_aperture > 0.01)
    {
        precise vec2 delta = depth * )" + axis + R"(;
        precise vec3 total = albedo.xyz;
        total += texture(g_Texture0, fma(delta, vec2(-3.6000001430511475), v_TexCoord)).xyz;
        total += texture(g_Texture0, fma(delta, vec2(-2.4), v_TexCoord)).xyz;
        total += texture(g_Texture0, fma(delta, vec2(-1.2), v_TexCoord)).xyz;
        total += albedo.xyz;
        total += texture(g_Texture0, fma(delta, vec2(1.2), v_TexCoord)).xyz;
        total += texture(g_Texture0, fma(delta, vec2(2.4), v_TexCoord)).xyz;
        total += texture(g_Texture0, fma(delta, vec2(3.6000001430511475), v_TexCoord)).xyz;
        albedo.xyz = total * 0.125;
    }
#else
    )" + source.substr (start, end + closing.size () - start) + "#endif\n");
    if (vertical) source.replace (at, blend.size (), R"(
#ifdef GL_ARB_gpu_shader5
    precise vec3 result = fma(vec3(opacity), B - A, A);
    return result;
#else
    )" + std::string (blend) + "\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Keep the native tap order and the single MAD used in the final vertical blend.
void preserveGaussianArithmetic (std::string& source) {
    constexpr std::string_view blend = "return mix(A, B, vec3(opacity));";
    const auto at = source.find (blend);
    if (at == std::string::npos || source.find ("offset.y = float(i) * pixelStep.y;") == std::string::npos
        || source.find ("for (int i = -2; float(i) <= 2.0; i++)") == std::string::npos
        || source.find ("ApplyBlending(0, param, param_1, param_2)") == std::string::npos) return;
    const auto start = source.find ("        vec4 startAlbedo = albedo;", at);
    const auto end = source.find ("    }\n    vec4 baseAlbedo = texture(g_Texture1, v_TexCoord);", start);
    if (end == std::string::npos || source.find (".xyz / vec3(6.0);", start) >= end) return;
    source.replace (start, end - start, R"(#ifdef GL_ARB_gpu_shader5
        precise float dy = v_PixelSize.y * depth;
        precise vec3 total = albedo.xyz;
        total += texture(g_Texture0, vec2(v_TexCoord.x, fma(-2.0, dy, v_TexCoord.y))).xyz;
        total += texture(g_Texture0, vec2(v_TexCoord.x, v_TexCoord.y - dy)).xyz;
        total += albedo.xyz;
        total += texture(g_Texture0, vec2(v_TexCoord.x, v_TexCoord.y + dy)).xyz;
        total += texture(g_Texture0, vec2(v_TexCoord.x, fma(2.0, dy, v_TexCoord.y))).xyz;
        precise vec3 blurred = total * (1.0 / 6.0);
        albedo.xyz = blurred;
#else
)" + source.substr (start, end - start) + "#endif\n");
    source.replace (at, blend.size (), R"(
#ifdef GL_ARB_gpu_shader5
    precise vec3 difference = B - A;
    precise vec3 result = fma(vec3(opacity), difference, A);
    return result;
#else
    )" + std::string (blend) + "\n#endif");
    // Match the rounding of the stock depth scale and final opacity.
    constexpr std::string_view scale = "depth *= (0.20000000298023223876953125 * qualityNormalizer);";
    constexpr std::string_view mask = "(depth * 9.0) * u_aperture";
    if (const auto pos = source.find (scale); pos != std::string::npos)
        source.replace (pos, scale.size (), "depth = (depth * qualityNormalizer) * 0.2;");
    if (const auto pos = source.find (mask); pos != std::string::npos)
        source.replace (pos, mask.size (), "(depth * u_aperture) * 9.0");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Stock soft-light uses MAD in both branches. Keep precise off the bright
// branch so it does not change the rounding of the square root.
void preserveFilmGrain (std::string& source) {
    constexpr std::string_view blend = "vec3 ApplyBlending(int blendMode, vec3 A, vec3 B, float opacity)\n{";
    const auto begin = source.find (blend);
    if (begin == std::string::npos || source.find ("ApplyBlending(12,") == std::string::npos) return;
    source.insert (begin + blend.size (), R"(
#ifdef GL_ARB_gpu_shader5
    precise vec3 low = fma(A + A, B, (1.0 - 2.0 * B) * (A * A));
    vec3 high = fma(sqrt(A), 2.0 * B - 1.0, (A + A) * (1.0 - B));
    return mix(A, mix(high, low, lessThan(B, vec3(0.5))), vec3(opacity));
#endif
)");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Legacy images and models share point lighting, but only images apply the screen UV corrections.
// Keep the point light's squared distance and the stock fused operations.
void preservePointLighting (std::string& source, bool model) {
    constexpr std::string_view distance = "float _distance = length(L);";
    constexpr std::string_view radiance = "lightColor / vec3(_distance * _distance)";
    if (source.find ("vec3 ComputePBRLight(") == std::string::npos || source.find (distance) == std::string::npos
        || source.find (radiance) == std::string::npos) return;
    const auto replace = [&source] (std::string_view old, std::string_view replacement) {
        if (const auto pos = source.find (old); pos != std::string::npos)
            source.replace (pos, old.size (), replacement);
    };
    replace (distance, "float dist2 = dot(L, L);\n    float _distance = sqrt(dist2);");
    replace (radiance, "lightColor / vec3(dist2)");
    // The denominator is nonnegative. abs keeps the driver from folding pi
    // into the reciprocal and changing the last bit of the highlight.
    replace ("(3.1415927410125732421875 * denominator) * denominator",
             "abs((denominator * denominator) * 3.1415927410125732421875)");
    replace ("(1.0 - (compressedNormal.x * compressedNormal.x)) - (compressedNormal.y * compressedNormal.y)",
             "fma(-compressedNormal.y, compressedNormal.y, fma(-compressedNormal.x, compressedNormal.x, 1.0))");
    replace ("((NH * NH) * (rSqr2 - 1.0)) + 1.0", "fma(NH * NH, fma(rSqr, rSqr, -1.0), 1.0)");
    replace ("(NV * (1.0 - roughnessScaled)) + roughnessScaled", "fma(NV, 1.0 - roughnessScaled, roughnessScaled)");
    if (model && source.find ("vec3 DecompressNormal(") != std::string::npos) {
        // Bound the rounded complements without propagating precise back
        // through the lighting inputs and changing the normal's square root.
        replace ("vec3 diffuse = (vec3(1.0) - F) * (1.0 - metallic);",
                 "vec3 diffuse = min(vec3(1.0) - F, vec3(1.0) + abs(F)) * min(1.0 - metallic, 1.0 + abs(metallic));");
    } else {
        // Keep the image path's diffuse subtraction separate from the product.
        replace ("vec3 ComputePBRLight(",
                 "vec3 lwe_Diffuse(vec3 F, float metallic) {\n"
                 "#ifdef GL_ARB_gpu_shader5\n    precise\n#endif\n"
                 "    vec3 value = (vec3(1.0) - F) * (1.0 - metallic);\n    return value;\n}\nvec3 ComputePBRLight(");
        replace ("vec3 diffuse = (vec3(1.0) - F) * (1.0 - metallic);",
                 "vec3 diffuse = lwe_Diffuse(F, metallic);");
    }
    replace ("return baseReflectance + ((vec3(1.0) - baseReflectance) * pow(max(1.0 - lightTheta, 0.001000000047497451305389404296875), 5.0));",
             "float x = max(1.0 - lightTheta, 0.001);\n    float x2 = x * x;\n"
             "    return fma(vec3(1.0) - baseReflectance, vec3(x * (x2 * x2)), baseReflectance);");
    replace ("f0 = mix(f0, color.xyz, vec3(metallic));", "f0 = fma(vec3(metallic), color.xyz - f0, f0);");
    if (!model) {
        replace (" * vec2(0.1500000059604644775390625, 0.1500000059604644775390625 * g_Screen.z);",
                 " * vec2(1.0, g_Screen.z) * 0.15;");
        replace ("((v_ScreenPos.xy / vec2(v_ScreenPos.z)) * 0.5) + vec2(0.5)",
                 "fma(v_ScreenPos.xy / vec2(v_ScreenPos.z), vec2(0.5), vec2(0.5))");
        replace ("screenUV += (((tangent * normal.x) + (bitangent * normal.y)) * fresnelTerm);",
                 "screenUV = fma(fma(tangent, vec2(normal.x), bitangent * normal.y), vec2(fresnelTerm), screenUV);");
    }
    replace ("((diffuse * albedo) / vec3(3.1415927410125732421875)) + specular",
             "fma(diffuse * albedo, vec3(0.31830987334251404), specular)");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n"
                                         "#else\n#define fma(a,b,c) ((a)*(b)+(c))\n#endif\n");
}

// The stock lighting shader uses MAD for both GGX denominators, then squares
// the distribution denominator before multiplying by pi. SPIRV-Cross lowers
// fma to two operations for GLSL 330, so restore it in the driver source.
void preserveGgxArithmetic (std::string& source, bool model, bool perspectiveLighting = false) {
    constexpr std::string_view distribution =
	"float denominator = ((NH * NH) * (rSqr2 - 1.0)) + 1.0;\n"
	"    return rSqr2 / ((3.1415927410125732421875 * denominator) * denominator);";
    constexpr std::string_view geometry = "return NV / ((NV * (1.0 - roughnessScaled)) + roughnessScaled);";
    const auto d = source.find (distribution);
    if (d == std::string::npos || source.find ("float Distribution_GGX(") == std::string::npos) return;
    const auto g = source.find (geometry, d + distribution.size ());
    if (g == std::string::npos || source.find ("float Schlick_GGX(") == std::string::npos) return;

    const std::string precision = perspectiveLighting ? "" : "precise ";
    // The directional light combines the diffuse and specular terms with
    // one MAD using the rounded reciprocal of pi.
    constexpr std::string_view direct =
        "return ((((diffuse * albedo) / vec3(3.1415927410125732421875)) + (specular * specularTint)) * lightColor) * NL;";
    if (const auto at = source.find (direct, g); model && at != std::string::npos) {
        source.replace (at, direct.size (),
            "\n#ifdef GL_ARB_gpu_shader5\n"
            "    " + precision + "vec3 direct = fma(diffuse * albedo, vec3(0.31830987334251404), specular * specularTint);\n"
            "    return (direct * lightColor) * NL;\n"
            "#else\n    " + std::string (direct) + "\n#endif");
    }

    // Perspective lighting rounds the squared denominator before multiplying by pi.
    // As in legacy point lighting, abs keeps this positive product grouped.
    // Avoid propagating precise into the view vector and half-vector calculations.
    source.replace (g, geometry.size (),
        "\n#ifdef GL_ARB_gpu_shader5\n    " + precision +
        "float divisor = fma(NV, 1.0 - roughnessScaled, roughnessScaled);\n"
        "    return NV / divisor;\n"
        "#else\n    " + std::string (geometry) + "\n#endif");
    const std::string result = perspectiveLighting
        ? "    return rSqr2 / abs((denominator * denominator) * 3.1415927410125732421875);\n"
        : "    precise float squared = denominator * denominator;\n"
          "    return rSqr2 / (3.1415927410125732421875 * squared);\n";
    source.replace (d, distribution.size (),
        "\n#ifdef GL_ARB_gpu_shader5\n    " + precision +
        "float denominator = fma(NH * NH, fma(rSqr, rSqr, -1.0), 1.0);\n" + result +
        "#else\n    " + std::string (distribution) + "\n#endif");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Stock shake squares amplitude before scaling and uses MAD for phase,
// wave remapping and the final texture offset. Keep GLSL 330 as the fallback.
void preserveShakeArithmetic (std::string& source) {
    constexpr std::string_view direct = "vec2 texCoord = (flowMask * ((offset * g_Amp) * g_Amp)) + v_TexCoord.xy;";
    constexpr std::string_view viaOffset = "vec2 texCoordOffset = flowMask * ((offset * g_Amp) * g_Amp);";
    const bool legacy = source.find (direct) != std::string::npos;
    const auto displacement = legacy ? direct : viaOffset;
    const std::string_view sample = legacy
        ? "texture(g_Texture0, texCoord)"
        : "texture(g_Texture0, texCoordOffset + v_TexCoord.xy)";
    const auto at = source.find (displacement);
    if (at == std::string::npos) return;
    // For direct coordinates, leave any custom operation before the fetch intact.
    if (legacy && !std::string_view (source).substr (at + direct.size ()).starts_with (
        "\n    out_FragColor = texture(g_Texture0, texCoord);\n}")) return;
    const auto read = source.find (sample, at);
    const auto entry = source.rfind ("void main()", at);
    if (read == std::string::npos || entry == std::string::npos) return;
    source.replace (read, sample.size (), "texture(g_Texture0, lwe_ShakeUV)");
    source.replace (at, displacement.size (),
        "\n#ifdef GL_ARB_gpu_shader5\n"
        "    float lwe_ShakeScale = offset * (g_Amp * g_Amp);\n"
        "    vec2 texCoordOffset = flowMask * lwe_ShakeScale;\n"
        "    vec2 lwe_ShakeUV = lwe_ShakeAdd(flowMask, lwe_ShakeScale, v_TexCoord.xy);\n"
        "#else\n    " + std::string (displacement) + "\n"
        "    vec2 lwe_ShakeUV = " + (legacy ? "texCoord" : "texCoordOffset + v_TexCoord.xy") + ";\n"
        "#endif");
    constexpr std::string_view wave = "offset = (offset * 0.4979999959468841552734375) + 0.5;";
    if (const auto pos = source.find (wave); pos != std::string::npos)
        source.replace (pos, wave.size (),
            "\n#ifdef GL_ARB_gpu_shader5\n"
            "    offset = fma(offset, 0.4979999959468841552734375, 0.5);\n"
            "#else\n    " + std::string (wave) + "\n#endif\n");
    constexpr std::string_view phase = "float time = (g_Speed * g_Time) + flowPhase;";
    if (const auto pos = source.find (phase); pos != std::string::npos)
        source.replace (pos, phase.size (),
            "\n#ifdef GL_ARB_gpu_shader5\n"
            "    float time = fma(g_Speed, g_Time, flowPhase);\n"
            "#else\n    " + std::string (phase) + "\n#endif\n");
    // Keep precise local. Applying it in main also changes upstream rounding.
    source.insert (entry,
        "#ifdef GL_ARB_gpu_shader5\n"
        "vec2 lwe_ShakeAdd(vec2 flow, float factor, vec2 uv) {\n"
        "    precise vec2 result = fma(flow, vec2(factor), uv);\n"
        "    return result;\n"
        "}\n"
        "#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// A one-bit seed change can move an entire droplet. Round the X product
// first, then add it to the Y product in one MAD.
void preserveDropSeed (std::string& source) {
    if (source.find ("vec3 n13(") == std::string::npos) return;
    const auto replace = [&] (std::string_view name, std::string_view seed, const char* fused) {
        const auto start = source.find (name);
        const auto at = source.find (seed, start);
        if (at == std::string::npos || at > source.find ("\n}", start)) return false;
        source.replace (at, seed.size (),
            std::string ("\n#ifdef GL_ARB_gpu_shader5\n    ") + fused
            + "\n#else\n    " + std::string (seed) + "\n#endif\n");
        return true;
    };
    const bool stationary = replace (" staticDrops(",
        "(id.x * 107.4499969482421875) + (id.y * 3543.654052734375)",
        "fma(id.y, 3543.654052734375, id.x * 107.4499969482421875)");
    const bool moving = replace (" dropLayer2(",
        "(id.x * 35.200000762939453125) + (id.y * 2376.10009765625)",
        "fma(id.y, 2376.10009765625, id.x * 35.200000762939453125)");
    if (stationary || moving) {
        source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
    }
}

// The glass shader differentiates three nearby samples. One rounded
// intermediate can change which background texel the gradient selects.
void preserveRainGradients (std::string& source) {
    // Change the call sites and the helper together, only on the known layout.
    // Keep the original program intact for drivers without fused arithmetic.
    if (source.find ("vec2 param_4 = uv * 1.85000002384185791015625;") == std::string::npos
        || source.find ("vec2 p = (_noise.xy - vec2(0.5)) * 0.699999988079071044921875;") == std::string::npos
        || source.find ("float param_2 = 0.85000002384185791015625;") == std::string::npos
        || source.find ("float param_10 = 0.23000000417232513427734375 * r;") == std::string::npos
        || source.find ("float param_11 = (0.1500000059604644775390625 * r) * r;") == std::string::npos
        || source.find ("float param = -0.5;\n    float param_1 = 1.0;\n    float param_2 = rain_amount;") == std::string::npos
        || source.find ("float t = g_Time * u_rainSpeed;") == std::string::npos) return;
    auto adjusted = source;
    const auto replace = [&] (std::string_view from, std::string_view to) {
        const auto start = adjusted.find (from);
        if (start == std::string::npos) return false;
        adjusted.replace (start, from.size (), to);
        return true;
    };

    // Fuse the distance ramps and the clock. Static density is calculated
    // directly from rain amount, before the three spatial samples.
    if (!replace ("return smoothstep(a, b, t);",
                  "float inv = 1.0 / (b - a);\n    float u = clamp(fma(t, inv, -a * inv), 0.0, 1.0);\n"
                  "    return u * u * fma(-2.0, u, 3.0);")
        || !replace ("s(param, param_1, param_2) * 2.0;", "smoothstep(-0.5, 1.0, rain_amount) * 2.0;")
        || !replace ("float d = length(uv - p);",
                     "float d = length(fma(vec2(-0.7), _noise.xy - vec2(0.5), uv));")
        || !replace ("fract(t + _noise.z)", "fract(fma(g_Time, u_rainSpeed, _noise.z))")
        || !replace ("fract(t + _noise.z)", "fract(fma(g_Time, u_rainSpeed, _noise.z))")) return;

    // Preserve the unscaled Y for the second layer. The shader folds its
    // scale into each frequency before multiplication.
    if (!replace ("vec2 dropLayer2(vec2 uv_in, float t)", "vec2 dropLayer2(vec2 uv_in, float t, float baseY, float scale)")
        || !replace ("dropLayer2(param_2, param_3)", "dropLayer2(param_2, param_3, uv.y, 1.0)")
        || !replace ("dropLayer2(param_4, param_5)", "dropLayer2(param_4, param_5, uv.y, 1.85)")
        || !replace ("uv.y += (t * 0.75);", "uv.y = scale == 1.0 ? fma(t, 0.75, baseY) : fma(baseY, scale, t * 0.75);")
        || !replace ("float y = uv_base.y * 20.0;", "float y = baseY * (20.0 * scale);")
        || !replace ("sin(y + sin(y))", "sin(fma(baseY, 20.0 * scale, sin(y)))")
        || !replace ("fract(y * 10.0)", "fract(baseY * (10.0 * scale))")) return;

    // Compute the two sides of the falloff from the same phase. Subtracting
    // one from the rounded height loses the lower bits at the tip. Keep
    // st.y as the addend so the subtraction precedes the reciprocal scale.
    if (!replace ("y = ((saw(param_2, param_3) - 0.5) * 0.89999997615814208984375) + 0.5;",
                  "float phase = fma(smoothstep(0.0, 0.85, ti), smoothstep(1.0, 0.85, ti), -0.5);\n"
                  "    y = fma(phase, 0.9, 0.5);")
        || !replace ("float r = sqrt(s(param_7, param_8, param_9));",
                     "float back = fma(-1.0, 1.0, st.y) * (1.0 / fma(phase, 0.9, -0.5));\n"
                     "    float width2 = smoothstep(0.0, 1.0, back);\n    float r = sqrt(width2);")
        || !replace ("float trail = s(param_10, param_11, param_12);",
                     "float across = fma(-r, 0.23, cd) / fma(width2, 0.15, -(r * 0.23));\n"
                     "    float trail = smoothstep(0.0, 1.0, across);")
        || !replace ("trail *= ((trail_front * r) * r);", "trail *= trail_front * width2;")
        || !replace ("vec2 vignette_uv = flipped_uv - vec2(0.5);",
                     "vec2 vignette_uv = vec2(uv.x - 0.5, 0.5 - uv.y);")
        || !replace ("1.0 - (dot(vignette_uv, vignette_uv) * u_vignetteStrength)",
                     "fma(-dot(vignette_uv, vignette_uv), u_vignetteStrength, 1.0)")) return;

    // Keep the two factors of the drop coverage. The native focus ramp
    // subtracts its threshold in the same instruction as their product.
    if (!replace ("vec2 drops(vec2 uv, float t, float l0, float l1, float l2)",
                  "vec4 drops(vec2 uv, float t, float l0, float l1, float l2)")
        || !replace ("c = s(param_6, param_7, param_8);\n    return vec2(c, max(m1.y * l0, m2.y * l1));",
                     "float inv = 1.0 / (param_7 - param_6);\n"
                     "    float u = clamp(fma(param_8, inv, -param_6 * inv), 0.0, 1.0);\n"
                     "    float square = u * u;\n    float slope = fma(-2.0, u, 3.0);\n"
                     "    return vec4(square * slope, max(m1.y * l0, m2.y * l1), square, slope);")
        || !replace ("vec2 c = drops(param_9, param_10, param_11, param_12, param_13);",
                     "vec4 c = drops(param_9, param_10, param_11, param_12, param_13);")
        || !replace ("s(param_24, param_25, param_26)",
                     "smoothstep(0.0, 1.0, fma(c.z, c.w, -param_24) * (1.0 / (param_25 - param_24)))")) return;

    constexpr std::string_view start = "float s(float a, float b, float t)";
    const auto begin = source.find (start);
    if (begin == std::string::npos || adjusted.find (start) != begin) return;
    source.insert (begin, "#ifdef GL_ARB_gpu_shader5\n" + adjusted.substr (begin) + "\n#else\n");
    source.append ("\n#endif\n");
}

// The glitter pass rounds the noise product before the phase multiply-add.
// A one-ULP change in the phase can cross an R8 threshold on the narrow ramps.
void preserveGlitterPhase (std::string& source) {
    const auto begin = source.find ("noise0.x *= ");
    const auto timer = source.find ("float timer0 = ", begin);
    const auto end = source.find (';', timer);
    if (end == std::string::npos) return;
    source.replace (begin, end + 1 - begin, R"(
#ifdef GL_ARB_gpu_shader5
    precise float noiseValue = (1.0 - noise0.y) * noise0.x;
    precise float timer0 = fract(fma(noiseValue, 100.0, time));
#else
    )" + source.substr (begin, end + 1 - begin) + "\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Keep the subtract and multiply-add order used before ray opacity is
// quantized. An alpha rounding difference reaches many later ray samples.
void preserveRayNoise (std::string& source) {
    constexpr std::string_view blend = "noiseSample = mix(_sample.w, _sample.w * noiseSample, g_NoiseAmount);";
    constexpr std::string_view curve = "out_FragColor.w *= smoothstep(0.5 - g_NoiseSmoothness, 0.5 + g_NoiseSmoothness, noiseSample);";
    const auto at = source.find (blend);
    const auto end = source.find (curve, at);
    if (end == std::string::npos) return;
    source.replace (end, curve.size (), R"(
#ifdef GL_ARB_gpu_shader5
    precise float negativeLow = g_NoiseSmoothness - 0.5;
    precise float invRange = 1.0 / (negativeLow + (g_NoiseSmoothness + 0.5));
    precise float u = clamp(invRange * (negativeLow + noiseSample), 0.0, 1.0);
    precise float curve = (u * u) * fma(u, -2.0, 3.0);
    out_FragColor.w *= curve;
#else
    )" + std::string (curve) + "\n#endif\n");
    source.replace (at, blend.size (), R"(
#ifdef GL_ARB_gpu_shader5
    precise float noiseDiff = fma(_sample.w, noiseSample, -_sample.w);
    noiseSample = fma(g_NoiseAmount, noiseDiff, _sample.w);
#else
    )" + std::string (blend) + "\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

void replaceShader5Block (std::string& source, size_t start, size_t size, const std::string& block) {
    source.replace (start, size, "\n#ifdef GL_ARB_gpu_shader5\n" + block + "#else\n    "
        + source.substr (start, size) + "\n#endif\n    ");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Match complete statements in SPIRV-Cross's canonical GLSL. $names bind
// identifiers and @names bind decimal literals. A repeated operand must
// refer to the same value. Keep every authored operand in the lowering.
bool rewriteArithmetic (std::string& source, std::string_view pattern, std::string_view replacement,
                        std::string_view entry = "void main()") {
    constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_";
    constexpr std::string_view identifiers = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789";
    std::unordered_map<std::string_view, std::string_view> operands;
    const auto next = [] (std::string_view& text) {
        auto key = text.substr (0, text.find_first_not_of ("abcdefghijklmnopqrstuvwxyz", 1));
        text.remove_prefix (key.size ());
        return key;
    };
    const auto match = [&] (std::string_view input) -> size_t {
        const auto size = input.size ();
        auto rule = pattern;
        operands.clear ();
        while (!rule.empty ()) {
            if (input.empty ()) return 0;
            if (rule.front () != '$' && rule.front () != '@') {
                if (rule.front () != input.front ()) return 0;
                input.remove_prefix (1);
                rule.remove_prefix (1);
                continue;
            }
            const auto key = next (rule);
            const bool name = key.front () == '$';
            auto value = input.substr (0, input.find_first_not_of (name ? identifiers : "0123456789."));
            if (value.empty ()) return 0;
            if (name && letters.find (value.front ()) == std::string_view::npos) return 0;
            if (!name && value.find ('.') == std::string_view::npos) return 0;
            const auto [it, added] = operands.emplace (key, value);
            if (!added && it->second != value) return 0;
            input.remove_prefix (value.size ());
        }
        if (!input.starts_with ('\n')) return 0;
        // Only a matrix-vector product has four clip columns. An authored
        // scalar or component-wise multiply can have the same spelling.
        if (operands.contains ("$matrix")
            && source.find ("mat4 " + std::string (operands.at ("$matrix")) + ";") == std::string::npos) return 0;
        if (operands.contains ("@hi") && operands.at ("@lo") == operands.at ("@hi")) return 0;
        if (operands.contains ("@inner") && operands.at ("@inner") == "0.0") return 0;
        if (operands.contains ("@outer") && operands.at ("@outer") == "0.0") return 0;
        return size - input.size ();
    };

    const auto start = pattern.starts_with ("    ") ? source.find (entry) : 0;
    for (size_t pos = source.find ('\n', start); pos != std::string::npos; pos = source.find ('\n', pos + 1)) {
        const size_t size = match (std::string_view (source).substr (pos + 1));
        if (!size) continue;

        // Do not shadow an authored helper or a local declared by a previous rule.
        std::string block;
        while (!replacement.empty ()) {
            if (replacement.front () == '$' || replacement.front () == '@')
                block += operands.at (next (replacement));
            else {
                if (replacement.starts_with ("lwe")
                    && source.find (replacement.substr (0, replacement.find_first_not_of (identifiers))) != std::string::npos)
                    return false;
                block += replacement.front ();
                replacement.remove_prefix (1);
            }
        }
        replaceShader5Block (source, pos + 1, size, block + "\n");
        return true;
    }
    return false;
}

void preserveSchlickFresnel (std::string& source) {
    rewriteArithmetic (source,
R"(    return $base + ((vec3(1.0) - $base) * pow(max(1.0 - $theta, @floor), 5.0));)",
R"(    float lweFalloff = max(1.0 - $theta, @floor);
    float lweSquared = lweFalloff * lweFalloff;
    return fma(vec3(1.0) - $base, vec3((lweSquared * lweSquared) * lweFalloff), $base);)", "vec3 FresnelSchlick(");
}

// Fold the octave frequency into the dependent UV scale, applying
// aspect correction before frequency on the unscaled coordinates.
bool preserveNoiseOctaves (std::string& vertex) {
    // The VHS variant has a separate multiplier for both artifact UVs.
    if (vertex.find (".zw * vec2(") != std::string::npos && rewriteArithmetic (vertex,
R"(    vec2 $tmp = (($uv - vec2($t * @speed)) * $scale) * @freq;
    $noise.z = $tmp.x;
    $noise.w = $tmp.y;
    $noise *= vec4($ratio, 1.0, $ratio, 1.0);
    vec2 $first = ($noise.xy * vec2(@x, @y)) * $gain;
    $other.x = $first.x;
    $other.y = $first.y;
    vec2 $second = ($noise.zw * vec2(@z, @w)) * $gain;)",
R"(    vec2 $tmp = ($uv - vec2($t * @speed)) * $scale;
    $noise.zw = $tmp;
    $noise *= vec4($ratio, 1.0, $ratio, 1.0);
    vec2 $first = ($noise.xy * $gain) * vec2(@x, @y);
    $other.x = $first.x;
    $other.y = $first.y;
    vec2 $second = ($noise.zw * $gain) * (vec2(@z, @w) * @freq);
    $noise.zw *= @freq;
    $tmp *= @freq;)")) return true;
    return vertex.find (".zw * vec2(") != std::string::npos && rewriteArithmetic (vertex,
R"(    vec2 $tmp = (($uv - vec2($t * @speed)) * $scale) * @freq;
    $noise.z = $tmp.x;
    $noise.w = $tmp.y;
    $noise *= vec4($ratio, 1.0, $ratio, 1.0);
    vec2 $first = $noise.xy * vec2(@x, @y);
    $other.x = $first.x;
    $other.y = $first.y;
    vec2 $second = $noise.zw * vec2(@z, @w);)",
R"(    vec2 $tmp = ($uv - vec2($t * @speed)) * $scale;
    $noise.zw = $tmp;
    $noise *= vec4($ratio, 1.0, $ratio, 1.0);
    vec2 $first = $noise.xy * vec2(@x, @y);
    $other.x = $first.x;
    $other.y = $first.y;
    vec2 $second = $noise.zw * (vec2(@z, @w) * @freq);
    $noise.zw *= @freq;
    $tmp *= @freq;)");
}

// Fuse only the two soft-light polynomials, leaving custom blend modes alone.
void preserveSoftLight (std::string& fragment) {
    rewriteArithmetic (fragment,
R"(vec3 $fn(int $mode, vec3 $a, vec3 $b, float $opacity)
{
    float $x;
    if ($b.x < 0.5)
    {
        $x = ((2.0 * $a.x) * $b.x) + (($a.x * $a.x) * (1.0 - (2.0 * $b.x)));
    }
    else
    {
        $x = (sqrt($a.x) * ((2.0 * $b.x) - 1.0)) + ((2.0 * $a.x) * (1.0 - $b.x));
    }
    float $y;
    if ($b.y < 0.5)
    {
        $y = ((2.0 * $a.y) * $b.y) + (($a.y * $a.y) * (1.0 - (2.0 * $b.y)));
    }
    else
    {
        $y = (sqrt($a.y) * ((2.0 * $b.y) - 1.0)) + ((2.0 * $a.y) * (1.0 - $b.y));
    }
    float $z;
    if ($b.z < 0.5)
    {
        $z = ((2.0 * $a.z) * $b.z) + (($a.z * $a.z) * (1.0 - (2.0 * $b.z)));
    }
    else
    {
        $z = (sqrt($a.z) * ((2.0 * $b.z) - 1.0)) + ((2.0 * $a.z) * (1.0 - $b.z));
    }
    return mix($a, vec3($x, $y, $z), vec3($opacity));
})",
R"(vec3 $fn(int $mode, vec3 $a, vec3 $b, float $opacity)
{
    precise vec3 lweLow = fma($a + $a, $b, (1.0 - 2.0 * $b) * ($a * $a));
    vec3 lweHigh = fma(sqrt($a), 2.0 * $b - 1.0, ($a + $a) * (1.0 - $b));
    return mix($a, mix(lweHigh, lweLow, lessThan($b, vec3(0.5))), vec3($opacity));
})");
}

// The native luminosity blend rounds the color delta before the final MAD.
// GLSL precise also reaches the texture lookup, so preserve the fused scroll
// feeding each octave instead of rounding time * speed separately.
void preserveLuminosity (std::string& fragment) {
    if (fragment.find ("BlendLuminosity(") == std::string::npos || !rewriteArithmetic (fragment,
R"(    return mix($base, BlendLuminosity($a, $b), vec3($opacity));)",
R"(    precise vec3 lweDelta = BlendLuminosity($a, $b) - $base;
    return fma(lweDelta, vec3($opacity), $base);)", "vec3 ApplyBlending(")) return;

    rewriteArithmetic (fragment,
R"(        float $r = ((($max - $color.x) / 6.0) + ($delta / 2.0)) / $delta;
        float $g = ((($max - $color.y) / 6.0) + ($delta / 2.0)) / $delta;
        float $b = ((($max - $color.z) / 6.0) + ($delta / 2.0)) / $delta;)",
R"(        precise float $r = fma($max - $color.x, 1.0/6.0, $delta * 0.5) / $delta;
        precise float $g = fma($max - $color.y, 1.0/6.0, $delta * 0.5) / $delta;
        precise float $b = fma($max - $color.z, 1.0/6.0, $delta * 0.5) / $delta;)", "vec3 RGBToHSL(");

    rewriteArithmetic (fragment,
R"(    vec4 $a = $uv;
    vec2 $p = ($a.xy + ($speed.xy * $time)) * $scale.xy;
    $uv.x = $p.x;
    $uv.y = $p.y;
    vec4 $b = $uv;
    vec2 $q = ($b.zw + ($speed.zw * $time)) * $scale.zw;)",
R"(    vec4 $a = $uv;
    vec2 $p = fma($speed.xy, vec2($time), $a.xy) * $scale.xy;
    $uv.x = $p.x;
    $uv.y = $p.y;
    vec4 $b = $uv;
    vec2 $q = fma($speed.zw, vec2($time), $b.zw) * $scale.zw;)");
}

// SPIRV-Cross passes the same position and matrix through temporaries
// when model projection has already been lowered to row dots.
void rewriteProjectedArithmetic (std::string& vertex, std::string_view pattern, std::string_view replacement) {
    if (rewriteArithmetic (vertex, pattern, replacement) || vertex.find ("lwe_ModelRows(") == std::string::npos) return;

    constexpr std::string_view projection = "gl_Position = $matrix * vec4($pos, 1.0);";
    std::string rows (pattern);
    rows.replace (rows.find (projection), projection.size (), R"(vec4 $point = vec4($pos, 1.0);
    mat4 $transform = $matrix;
    gl_Position = lwe_ModelRows($point, $transform);)");
    rewriteArithmetic (vertex, rows, replacement);
}

void preserveScrollingCoordinates (std::string& vertex) {
    if (vertex.find (" + vec2(") != std::string::npos)
        rewriteArithmetic (vertex,
R"(    $out = vec4($uv + vec2($time * @speed), ($uv * @scale) - vec2($time * @reverse));)",
R"(    precise vec4 lweScroll = fma(vec4($time), vec4(@speed, @speed, -@reverse, -@reverse),
                                 vec4($uv, $uv * @scale));
    $out = lweScroll;)");

    // The second octave can have a different horizontal scale. Use
    // the incoming four coordinates so preceding assignments survive.
    if (vertex.find (".w += (") != std::string::npos)
        rewriteProjectedArithmetic (vertex,
R"(    $uv *= vec4(@scale);
    $uv.x += ($time * @x);
    $uv.x *= @zoom;
    $uv.z = ($uv.z * @stretch) + ($time * (-@z));
    $uv.y += ($time * @y);
    $uv.w += ($time * @w);
    gl_Position = $matrix * vec4($pos, 1.0);)",
R"(    precise vec4 lweOffset = vec4($time) * vec4(@x, @y, -@z, @w);
    precise vec4 lweUV = fma($uv, vec4(@scale, @scale, @scale * @stretch, @scale), lweOffset);
    $uv = vec4(lweUV.x * @zoom, lweUV.yzw);
    precise vec4 lweClip = $matrix[0] * $pos.x;
    lweClip = fma($matrix[1], vec4($pos.y), lweClip);
    lweClip = fma($matrix[2], vec4($pos.z), lweClip);
    gl_Position = lweClip + $matrix[3];)");
}

void preservePowers (std::string& vertex, std::string& fragment) {
    // The moving VHS band squares the clamped sine twice. A generic power
    // can round the offset to the neighboring filtered texel.
    if (fragment.find (" * pow(abs(max(") != std::string::npos)
        rewriteArithmetic (fragment,
R"(    float $v = sin($time);
    $v = sign($v) * pow(abs(max($v, 9.9999997473787516355514526367188e-06)), 4.0);)",
R"(    float $v = sin($time);
    float lweBand = max($v, 0.00001);
    precise float lweBand2 = lweBand * lweBand;
    $v = sign($v) * (lweBand2 * lweBand2);)");

    // X-first projection and lighting dots, followed by two rounded squares.
    if (vertex.find (", 4.0);") != std::string::npos)
        rewriteProjectedArithmetic (vertex,
R"(    gl_Position = $matrix * vec4($pos, 1.0);
    vec3 $dir = normalize($eye - $pos);
    float $dot = dot($dir, $normal);
    float $d = ($dot * @gain) + @bias;
    $d = pow($d, 4.0);)",
R"(    precise vec4 lweClip = $matrix[0] * $pos.x;
    lweClip = fma($matrix[1], vec4($pos.y), lweClip);
    lweClip = fma($matrix[2], vec4($pos.z), lweClip);
    gl_Position = lweClip + $matrix[3];
    precise vec3 $dir = $eye - $pos;
    precise float lweNorm = fma($dir.z, $dir.z, fma($dir.y, $dir.y, $dir.x * $dir.x));
    $dir *= inversesqrt(lweNorm);
    precise float $dot = fma($dir.z, $normal.z, fma($dir.y, $normal.y, $dir.x * $normal.x));
    precise float $d = fma($dot, @gain, @bias);
    $d *= $d;
    $d *= $d;)");

    // A fifth power used as the mix weight also fuses into the color delta.
    if (fragment.find (", 5.0);") != std::string::npos)
        rewriteArithmetic (fragment,
R"(    $v = pow($v, 5.0);
    vec3 $mix = mix($color * $v, vec3($v), vec3($v));)",
R"(    precise float lweSquare = $v * $v;
    precise float lweFourth = lweSquare * lweSquare;
    precise float lweFifth = lweFourth * $v;
    precise vec3 lweTint = $color * lweFifth;
    precise vec3 lweDelta = fma(vec3($v), vec3(lweFourth), -lweTint);
    $v = lweFifth;
    precise vec3 $mix = fma(vec3(lweFifth), lweDelta, lweTint);)");
}

// Fold both constant edges into an affine ramp before applying the cubic.
// Keep the lower edge of descending ramps in the same expression as the scale.
void preserveRamps (std::string& fragment) {
    if (fragment.find ("smoothstep(") == std::string::npos) return;
    // Linear dodge folds the mask edges into one multiply-add. Rounding the
    // subtraction first can move the blended result across an RGBA8 threshold.
    if (fragment.find (" + smoothstep(vec3(") != std::string::npos)
        rewriteArithmetic (fragment,
R"(    vec3 $out = mix($base.xyz, min($src.xyz + smoothstep(vec3(@lo), vec3(@hi), $noise), vec3(1.0)), vec3($blend));)",
R"(    const float lweDodgeScale = 1.0 / (@hi - @lo);
    vec3 lweDodgeRamp = fma($noise, vec3(lweDodgeScale), vec3(-@lo * lweDodgeScale));
    vec3 $out = mix($base.xyz, min($src.xyz + smoothstep(vec3(0.0), vec3(1.0), lweDodgeRamp), vec3(1.0)), vec3($blend));)");

    // Paired stripe and halo masks share a sine. Keep the fused moving edges
    // and multiply the rounded cubics before taking their complements.
    if (fragment.find (" = 1.0 - clamp(smoothstep(0.0, ") != std::string::npos
        && rewriteArithmetic (fragment,
R"(    float $cut = 1.0 - clamp(smoothstep(0.0, @inner, $bar) * smoothstep(1.0 - ($bar * @lo), 1.0 - ($bar * @hi), sin(($bar * @rate) + $clock)), 0.0, 1.0);
    float $smooth = 1.0 - clamp(smoothstep(0.0, @outer, $bar) * smoothstep((-1.0) - ($bar * @hi), 1.0 - ($bar * @hi), sin(($bar * @rate) + $clock)), 0.0, 1.0);)",
R"(    float lweStripeWave = sin(fma($bar, @rate, $clock));
    precise float lweStripeStart = fma(-$bar, @lo, 1.0);
    precise float lweStripeEnd = fma(-$bar, @hi, 1.0);
    precise float lweHaloStart = fma(-$bar, @hi, -1.0);
    precise float lweStripeInv = 1.0 / (lweStripeEnd - lweStripeStart);
    precise float lweStripe = clamp(lweStripeInv * (lweStripeWave - lweStripeStart), 0.0, 1.0);
    precise float lweHalo = clamp((lweStripeWave - lweHaloStart) * 0.5, 0.0, 1.0);
    precise float lweStripeGate = clamp($bar * (1.0 / @inner), 0.0, 1.0);
    precise float lweHaloGate = clamp($bar * (1.0 / @outer), 0.0, 1.0);
    precise float lweStripeCubic = (lweStripe * lweStripe) * fma(lweStripe, -2.0, 3.0);
    precise float lweHaloCubic = (lweHalo * lweHalo) * fma(lweHalo, -2.0, 3.0);
    precise float lweStripeGateCubic = (lweStripeGate * lweStripeGate) * fma(lweStripeGate, -2.0, 3.0);
    precise float lweHaloGateCubic = (lweHaloGate * lweHaloGate) * fma(lweHaloGate, -2.0, 3.0);
    precise float $cut = 1.0 - min(lweStripeCubic * lweStripeGateCubic, 1.0);
    precise float $smooth = 1.0 - min(lweHaloCubic * lweHaloGateCubic, 1.0);)")) {
        // Round halo opacity before selecting the greater of disc and halo alpha.
        rewriteArithmetic (fragment,
R"(    out_FragColor.w = max($glow * $halo, $color.w * $stripe);)",
R"(    precise float lweHaloAlpha = $glow * $halo;
    out_FragColor.w = max(lweHaloAlpha, $color.w * $stripe);)");
    }

    if (fragment.find ("pow(smoothstep(") != std::string::npos)
        rewriteArithmetic (fragment,
R"(    float $alpha = pow(smoothstep(@lo, @hi, $radius), 2.0);)",
R"(    const float lweScale = 1.0 / (@hi - @lo);
    precise float lweRamp = fma($radius, lweScale, -@lo * lweScale);
    float $alpha = pow(smoothstep(0.0, 1.0, lweRamp), 2.0);)");

    if (fragment.find (" = smoothstep(") != std::string::npos)
        rewriteArithmetic (fragment,
R"(    $flash = smoothstep(@lo, @hi, $flash) * $color.x;)",
R"(    {
        const float lweScale = 1.0 / (@hi - @lo);
        precise float lweRamp = clamp(fma($flash, lweScale, -@lo * lweScale), 0.0, 1.0);
        $flash = ((lweRamp * lweRamp) * fma(lweRamp, -2.0, 3.0)) * $color.x;
    })");

    // A precise multiply-add with zero rounds the scaled sample before
    // the mask without clipping values outside the UNORM range.
    if (fragment.find ("pow((texture(") != std::string::npos)
        rewriteArithmetic (fragment,
R"(    float $layer = pow((texture($tex, $uv.xy).w * texture($tex, $uv.zw).w) * @gain, 2.0);
    float $mask = smoothstep(@outer, 0.0, length($pos - vec2(@center))) * @strength;
    float $detail = texture($grain, $coord).w * @noise;
    $detail *= smoothstep(@lo, @hi, length($pos - vec2(@center)));
    vec3 $color = (mix($a, $b, vec3($pos.y * $pos.y)) * ($layer + $detail)) * $mask;)",
R"(    float lweBase = (texture($tex, $uv.xy).w * texture($tex, $uv.zw).w) * @gain;
    float $layer = lweBase * lweBase;
    precise vec2 lweRel = $pos - vec2(@center);
    precise float lweRadius = sqrt(fma(lweRel.y, lweRel.y, lweRel.x * lweRel.x));
    float lweFalloff = max(fma(lweRadius, -1.0 / @outer, 1.0), 0.0);
    float $mask = (lweFalloff * lweFalloff) * fma(lweFalloff, -2.0, 3.0) * @strength;
    precise float lweSample = fma(texture($grain, $coord).w, @noise, 0.0);
    float $detail = lweSample;
    const float lweWeight = 1.0 / (@hi - @lo);
    float lweAmount = clamp(fma(lweRadius, lweWeight, -@lo * lweWeight), 0.0, 1.0);
    $detail *= (lweAmount * lweAmount) * fma(lweAmount, -2.0, 3.0);
    vec3 lweTint = fma(vec3($pos.y * $pos.y), $b - $a, $a);
    vec3 $color = (lweTint * fma(lweBase, lweBase, $detail)) * $mask;)");
}

// The scalar caustics pass rounds the time terms before adding the UV
// products, and applies distortion before the small noise scale.
void preserveScalarCaustics (std::string& fragment) {
    if (fragment.find (" = smoothstep(") == std::string::npos || fragment.find ("(32, ") == std::string::npos
        || !rewriteArithmetic (fragment,
R"(    vec2 $first = $uv;
    vec2 $second = $uv;
    vec2 $blend = $uv;
    vec2 $shift = $uv;
    $first *= vec2(@a);
    $second *= vec2(@b);
    $blend *= vec2(@c);
    $shift *= vec2(@d);
    float $time = ($clock * $speed) + $offset;
    $first.x += ($time * @x);
    $second.y += ($time * @y);
    $blend += vec2($time * @z);
    $shift += vec2($time * @w);
    vec4 $flow = (texture($map, $shift) * 2.0) - vec4(1.0);
    vec4 $one = (texture($noise, $first) * 2.0) - vec4(1.0);
    vec4 $two = (texture($noise, $second) * 2.0) - vec4(1.0);
    $uv += (($one.xy * @scale) * $distortion);
    $uv += (($two.xy * @scale) * $distortion);
    $uv += ($flow.xy * $distortion);
    vec2 $left = $uv;
    vec2 $right = $uv;
    $left.x -= (@step * $chroma);
    $right.x += (@step * $chroma);
    float $r = texture($tex, $left).x;
    float $g = texture($tex, $uv).x;
    float $b = texture($tex, $right).x;)",
R"(    precise float $time = fma($clock, $speed, $offset);
    precise vec2 $first = vec2(fma($uv.x, @a, $time * @x), $uv.y * @a);
    precise vec2 $second = vec2($uv.x * @b, fma($uv.y, @b, $time * @y));
    precise vec2 $blend = fma($uv, vec2(@c), vec2($time * @z));
    precise vec2 $shift = fma($uv, vec2(@d), vec2($time * @w));
    vec4 $flow = fma(texture($map, $shift), vec4(2.0), vec4(-1.0));
    vec4 $one = fma(texture($noise, $first), vec4(2.0), vec4(-1.0));
    vec4 $two = fma(texture($noise, $second), vec4(2.0), vec4(-1.0));
    precise vec2 lweWarp = fma($one.xy * $distortion, vec2(@scale), $uv);
    lweWarp = fma($two.xy * $distortion, vec2(@scale), lweWarp);
    lweWarp = fma($flow.xy, vec2($distortion), lweWarp);
    $uv = lweWarp;
    precise vec2 $left = vec2(fma(-$chroma, @step, $uv.x), $uv.y);
    precise vec2 $right = vec2(fma($chroma, @step, $uv.x), $uv.y);
    float $r = texture($tex, $left).x;
    float $g = texture($tex, $uv).x;
    float $b = texture($tex, $right).x;)")) return;

    rewriteArithmetic (fragment,
R"(    float $sample = (($r + $g) + $b) * @weight;
    $sample = smoothstep($blend.x * @lower, 1.0 - ($blend.y * @upper), $sample + ($glow * $gain));
    vec3 $color = mix($a, $bcolor, vec3($blend.x)) * $brightness;)",
R"(    precise float lweLight = fma(($r + $g) + $b, @weight, $glow * $gain);
    precise float lweWidth = fma(-$blend.x, @lower, fma(-$blend.y, @upper, 1.0));
    precise float lweRamp = clamp(fma(-$blend.x, @lower, lweLight) * (1.0 / lweWidth), 0.0, 1.0);
    precise float $sample = (lweRamp * lweRamp) * fma(lweRamp, -2.0, 3.0);
    precise vec3 $color = fma(vec3($blend.x), $bcolor - $a, $a) * $brightness;)");

    rewriteArithmetic (fragment,
R"(vec3 $fn(int $mode, vec3 $a, vec3 $b, float $opacity)
{
    return mix($a, $a + ($a * $b), vec3($opacity));
})",
R"(vec3 $fn(int $mode, vec3 $a, vec3 $b, float $opacity)
{
    precise vec3 lweResult = fma($a * $b, vec3($opacity), $a);
    return lweResult;
})");
}

void preserveModelArithmetic (std::string& vertex, std::string& fragment) {
    // The pigment sine scales its phase by view distance. Match the native
    // X-first DP3s and the single MAD that reflects each noise component.
    // Keep sqrt independent of the inverse length. A precise phase can turn
    // sqrt into a reciprocal of the inverse root. abs keeps the scale grouped
    // without changing the magnitude of the final sine.
    if (fragment.find ("g_TintPigmentation") != std::string::npos
        && rewriteArithmetic (fragment,
R"(    float $factor = abs(sin((@rate * $dist) * dot(reflect(($noise * vec3(2.0)) - vec3(1.0), $view), $normal)));)",
R"(    precise vec3 lweInk = fma($noise, vec3(2.0), vec3(-1.0));
    precise float lweProjection = fma(lweInk.z, $view.z, fma(lweInk.y, $view.y, lweInk.x * $view.x));
    precise vec3 lweReflected = fma($view, vec3(-(lweProjection + lweProjection)), lweInk);
    precise float lweFacing = fma(lweReflected.z, $normal.z, fma(lweReflected.y, $normal.y, lweReflected.x * $normal.x));
    float lwePhase = abs(@rate * $dist) * lweFacing;
    float $factor = abs(sin(lwePhase));)")) {
        rewriteArithmetic (fragment,
R"(    float $dist = length(v_ViewDir.xyz);
    vec3 $view = v_ViewDir.xyz / vec3($dist);
    vec3 $normal = normalize(v_WorldNormal);)",
R"(    precise float lweView2 = fma(v_ViewDir.z, v_ViewDir.z, fma(v_ViewDir.y, v_ViewDir.y, v_ViewDir.x * v_ViewDir.x));
    float $dist = sqrt(lweView2);
    precise vec3 $view = v_ViewDir.xyz * inversesqrt(lweView2);
    precise float lweNorm2 = fma(v_WorldNormal.z, v_WorldNormal.z, fma(v_WorldNormal.y, v_WorldNormal.y, v_WorldNormal.x * v_WorldNormal.x));
    precise vec3 $normal = v_WorldNormal * inversesqrt(lweNorm2);)");

        // The pigment curve feeds a fused cube-minus-bias into the
        // luminance tint. Preserve the unshifted cube for any other use.
        constexpr std::string_view cube = "    pigmentFactor *= (pigmentFactor * pigmentFactor);";
        if (vertex.find ("lwe_ModelRows(") != std::string::npos
            && fragment.find (cube, fragment.find ("void main()")) != std::string::npos
            && rewriteArithmetic (fragment,
R"(    $light += ((vec3(pigmentFactor - 0.25) * g_TintPigmentation) * dot($light, vec3(@r, @g, @b)));)",
R"(    $light = fma(vec3(lwePigment * g_TintPigmentation), vec3(dot($light, vec3(@r, @g, @b))), $light);)", cube)) {
            fragment.insert (fragment.find (cube, fragment.find ("void main()")), R"(#ifdef GL_ARB_gpu_shader5
    float lwePigment = fma(pigmentFactor, pigmentFactor * pigmentFactor, -0.25);
#endif
)");
        }
    }
    // A rotating model multiplies both sine terms first and fuses the cosines.
    if (vertex.find ("vec2(cos(") != std::string::npos && vertex.find ("lwe_ModelRows(") != std::string::npos)
        rewriteArithmetic (vertex,
R"(    float $x = $p.x;
    float $z = $p.z;
    float $u = $p.x;
    float $w = $p.z;
    vec2 $r = vec2(($x * $cs.x) - ($z * $cs.y), ($u * $cs.y) + ($w * $cs.x));
    $p.x = $r.x;
    $p.z = $r.y;)",
R"(    precise vec2 $r = fma($p.xz, $cs.xx, $p.zx * vec2(-$cs.y, $cs.y));
    $p.x = $r.x;
    $p.z = $r.y;)");
    // The scaled V coordinates share the rounded clock products, while
    // the U coordinate uses an independent multiply-add.
    if (vertex.find ("v_TexCoord.y *= 4.0;") != std::string::npos)
        rewriteArithmetic (vertex,
R"(    v_TexCoord.y *= 4.0;
    v_TexCoord.y += (g_Time * @speed);
    v_TexCoord.w *= 4.0;
    v_TexCoord.w -= (g_Time * @rate);
    v_TexCoord.z -= (g_Time * @rate);)",
R"(    precise vec2 lweTime = vec2(g_Time) * vec2(@speed, -@rate);
    v_TexCoord.yw = fma(v_TexCoord.yw, vec2(4.0), lweTime);
    v_TexCoord.z = fma(-g_Time, @rate, v_TexCoord.z);)");
    // Scale UV before the fused time scroll, as in the vertex MAD.
    if (vertex.find ("+= (g_Time * ") != std::string::npos)
        rewriteArithmetic (vertex,
R"(    $uv.w *= @scale;
    $uv.w += (g_Time * @rate);)",
R"(    precise float lweScaledW = $uv.w * @scale;
    $uv.w = fma(g_Time, @rate, lweScaledW);)");
    // Model reflections project the normal in X,Y,Z order and scale the
    // vertical offset by aspect before applying the common strength. Some
    // shaders leave this in ApplyReflection instead of inlining it in main.
    if (fragment.find ("v_ScreenPos") != std::string::npos) {
        // Round the aspect-scaled offset before Fresnel so the driver cannot
        // fold both reflection gains together. On the older
        // normal path, precise would also change how the driver computes Z.
        const bool legacyNormal = fragment.find ("sqrt(lweZ2)") != std::string::npos;
        const std::string precision = legacyNormal ? "" : "precise ";
        const auto offset = legacyNormal ? "min($scaled, abs($scaled))" : "$scaled";
        constexpr std::string_view reflection = "vec3 ApplyReflection(";
        const auto entry = fragment.find (reflection) != std::string::npos ? reflection : "void main()";
        if (vertex.find ("lwe_ModelRows(") != std::string::npos && rewriteArithmetic (fragment,
R"(    $n = normalize(mat3($matrix[0].xyz, $matrix[1].xyz, $matrix[2].xyz) * $n);
    $n.y = -$n.y;
    vec3 $tmp = $n;
    vec2 $scaled = $tmp.xy * vec2(@gain, @gain * $screen.z);
    $n.x = $scaled.x;
    $n.y = $scaled.y;
    $uv += (($n.xy * pow($fresnel, 4.0)) * @amount);)",
R"(    vec3 lweProjected = $matrix[0].xyz * $n.x;
    lweProjected = fma($matrix[1].xyz, vec3($n.y), lweProjected);
    lweProjected = fma($matrix[2].xyz, vec3($n.z), lweProjected);
    $n = normalize(lweProjected);
    $n.y = -$n.y;
    vec3 $tmp = $n;
    )" + precision + R"(vec2 $scaled = ($tmp.xy * vec2(1.0, $screen.z)) * @gain;
    $n.xy = )" + offset + R"(;
    )" + precision + R"(vec2 lweDisplaced = fma($n.xy * (($fresnel * $fresnel) * ($fresnel * $fresnel)), vec2(@amount), $uv);
    $uv = lweDisplaced;)", entry)) {
            // The edge fade uses a MAD with the precomputed scale and bias.
            // Keep the Fresnel subtraction rounded before multiplying the sample.
            rewriteArithmetic (fragment,
R"(    float $clip = ((smoothstep(@upper, 1.0, $uv.x) * smoothstep(-@lower, 0.0, $uv.x)) * smoothstep(@upper, 1.0, $uv.y)) * smoothstep(-@lower, 0.0, $uv.y);)",
R"(    const vec4 lweEdge = vec4(@upper, -@lower, @upper, -@lower);
    const vec4 lweScale = 1.0 / (vec4(1.0, 0.0, 1.0, 0.0) - lweEdge);
    vec4 lweFade = clamp(fma($uv.xxyy, lweScale, -lweEdge * lweScale), 0.0, 1.0);
    lweFade = (lweFade * lweFade) * fma(vec4(-2.0), lweFade, vec4(3.0));
    float $clip = lweFade.x * lweFade.y * lweFade.z * lweFade.w;)", entry);
            rewriteArithmetic (fragment,
R"(    $color = ($color * (1.0 - $fresnel)) * $reflectivity;)",
R"(    $color = ($color * min(1.0 - $fresnel, 1.0)) * $reflectivity;)", entry);
        } else {
            rewriteArithmetic (fragment,
R"(    $uv += (($normal.xy * pow($fresnel, 4.0)) * @amount);)",
R"(    $uv = fma($normal.xy * (($fresnel * $fresnel) * ($fresnel * $fresnel)), vec2(@amount), $uv);)");
        }
    }
    // Projected planar lookups apply the bump offset after remapping the
    // projected coordinates, with a separate MAD at each step.
    if (fragment.find ("v_ScreenPos") != std::string::npos && fragment.find ("v_HalfDir") != std::string::npos) {
        rewriteArithmetic (fragment,
R"(    vec2 $uv = ((v_ScreenPos.xy / vec2(v_ScreenPos.z)) * 0.5) + vec2(0.5);
    vec3 $rgb = texture($tex, $uv + ($bump.yz * @amount)).xyz;)",
R"(    precise vec2 $uv = fma(v_ScreenPos.xy / vec2(v_ScreenPos.z), vec2(0.5), vec2(0.5));
    precise vec2 lweBump = fma($bump.yz, vec2(@amount), $uv);
    vec3 $rgb = texture($tex, lweBump).xyz;)");
        rewriteArithmetic (fragment,
R"(    float $alpha = 1.0 - (length(v_WorldPosition) / 3.0);)",
R"(    float $alpha = fma(-length(v_WorldPosition), 1.0 / 3.0, 1.0);)");
        // The two normalizations and the highlight use ordered DP3s. A
        // reassociated dot product can move the powered term by a UNORM step.
        rewriteArithmetic (fragment,
R"(    float $spec = max(dot(normalize($half), normalize(vec3(-$bump.y, 1.0, $bump.z))), 0.0);)",
R"(    precise vec3 lweDir = $half * inversesqrt(fma($half.z, $half.z, fma($half.y, $half.y, $half.x * $half.x)));
    precise vec3 lweN = vec3(-$bump.y, 1.0, $bump.z);
    lweN *= inversesqrt(fma(lweN.z, lweN.z, fma(lweN.y, lweN.y, lweN.x * lweN.x)));
    precise float $spec = max(fma(lweDir.z, lweN.z, fma(lweDir.y, lweN.y, lweDir.x * lweN.x)), 0.0);)");
        rewriteArithmetic (fragment,
R"(    out_FragColor = vec4(($rgb * $bump.x) + vec3($specular), $alpha);)",
R"(    out_FragColor = vec4(fma($rgb, vec3($bump.x), vec3($specular)), $alpha);)");
    }
    // Native applies the reciprocal view length while adding the light
    // direction. Rounding the normalized eye first moves narrow highlights.
    if (vertex.find ("vec3 lwe_MulBasis(") != std::string::npos
        && fragment.find ("vec3 viewDir = normalize(v_ViewDir);") != std::string::npos
        && fragment.find ("vec3 ComputeLightSpecular(") != std::string::npos) {
        constexpr std::string_view cross = "vec3 bitangent = cross(normal, tangent) * signedTangent.w;";
        if (const auto at = vertex.find (cross); at != std::string::npos && vertex.find ("lweTerm") == std::string::npos)
            replaceShader5Block (vertex, at, cross.size (), R"(
    precise vec3 lweTerm = normal.zxy * tangent.yzx;
    vec3 bitangent = fma(normal.yzx, tangent.zxy, -lweTerm) * signedTangent.w;
)");
        constexpr std::string_view recon = "normal.z = sqrt(clamp((1.0 - (normal.x * normal.x)) - (normal.y * normal.y), 0.0, 1.0));";
        if (const auto at = fragment.find (recon); at != std::string::npos && fragment.find ("lweZ") == std::string::npos)
            replaceShader5Block (fragment, at, recon.size (), R"(
    float lweZ = fma(-normal.x, normal.x, 1.0);
    normal.z = sqrt(clamp(fma(-normal.y, normal.y, lweZ), 0.0, 1.0));
)");
        // Only use the varying when every call passes its unmodified unit vector.
        const auto main = fragment.find ("void main()");
        if (main == std::string::npos || fragment.find ("lweHalf") != std::string::npos) return;
        std::string_view body (fragment.data () + main, fragment.size () - main);
        constexpr std::string_view view = "vec3 viewDir = normalize(v_ViewDir);";
        if (body.find (view) == std::string_view::npos) return;
        body.remove_prefix (body.find (view) + view.size ());
        if (body.find ("ComputeLightSpecular(") == std::string_view::npos) return;
        while (!body.empty ()) {
            const auto end = body.find (';');
            if (end == std::string_view::npos) break;
            const auto statement = body.substr (0, end);
            const auto call = statement.find ("ComputeLightSpecular(");
            if (call != std::string_view::npos) {
                if (statement.find (", viewDir, specularPower,", call) == std::string_view::npos) return;
            } else if (statement.find ("viewDir") != std::string_view::npos) {
                return;
            }
            body.remove_prefix (end + 1);
        }
        // Saturate the inverse facing term before weighting the rim. Otherwise
        // the driver can contract (1 - facing) * weight into a single MAD.
        if (vertex.find ("uniform vec3 lwe_CanvasParallax;") != std::string::npos)
            rewriteArithmetic (fragment,
                "    rim = pow((1.0 - clamp(dot(normal, viewDir), 0.0, 1.0)) * pow(halfLambertLight, 0.25), 6.0 - rim) * rim;",
                "    rim = pow(clamp(1.0 - dot(normal, viewDir), 0.0, 1.0) * pow(halfLambertLight, 0.25), 6.0 - rim) * rim;",
                "vec3 ComputeLightSpecular(");
        constexpr std::string_view spec = "float specular = max(dot(normalize(viewDir + lightDir), normal), 0.0);";
        if (const auto at = fragment.find (spec); at != std::string::npos)
            replaceShader5Block (fragment, at, spec.size (), R"(
    vec3 lweHalf = fma(v_ViewDir, vec3(inversesqrt(dot(v_ViewDir, v_ViewDir))), lightDir);
    float specular = max(dot(normalize(lweHalf), normal), 0.0);
)");
    }
}

// Projected refraction uses the same normal for rim lighting, displacement
// and the highlight. Keep the unnormalized input for the highlight MAD.
// A precise color propagates through the texture lookup into sqrt, changing
// the sampled texel. min(x, x) rounds the two products locally on the GL
// driver without clamping signed HDR values or changing the refraction.
void preserveProjectedRefraction (std::string& fragment) {
    if (fragment.find (" = refract(") == std::string::npos) return;
    if (!rewriteArithmetic (fragment,
R"(    vec3 $normal = normalize($input);
    vec2 $screen = (($clip.xy / vec2($clip.z)) * 0.5) + vec2(0.5);
    vec3 $eye = normalize($view);
    float $rim = 1.0 - max(dot($eye, $normal), 0.0);
    float $glow = smoothstep($height * @scale, ($height * @scale) + @outer, @level * $light) * @amount;
    $glow += $rim;
    $glow += $bias;
    vec3 $ambient = $color;
    vec4 $base = $diffuse;
    vec3 $lit = $base.xyz * $ambient;
    $diffuse.x = $lit.x;
    $diffuse.y = $lit.y;
    $diffuse.z = $lit.z;
    vec2 $delta = refract($eye, $normal, @eta).xy / vec2($clip.z);
    vec3 $rgb = texture($map, vec2($screen.x, 1.0 - $screen.y) + $delta).xyz;
    $rgb = ($rgb * @gain) * (@floor + ($glow * @power));
    float $reflection = texture($detail, $normal.xy + vec2($height * @offset)).x;
    $reflection *= $reflection;
    $reflection *= $reflection;
    $reflection *= ($reflection * @shine);
    vec3 $result = mix($rgb, $diffuse.xyz, vec3($diffuse.x * @weight));)",
R"(    vec3 $normal = normalize($input);
    vec2 $screen = (($clip.xy / vec2($clip.z)) * 0.5) + vec2(0.5);
    vec3 $eye = normalize($view);
    float lweCos = dot($eye, $normal);
    float $rim = 1.0 - max(lweCos, 0.0);
    float lweT = clamp(fma($light, @level, -($height * @scale)) * (1.0 / @outer), 0.0, 1.0);
    float $glow = fma((lweT * lweT) * fma(lweT, -2.0, 3.0), @amount, $rim);
    $glow += $bias;
    vec3 $ambient = $color;
    vec4 $base = $diffuse;
    vec3 $lit = $base.xyz * $ambient;
    $diffuse.xyz = $lit;
    float lweK = fma(-fma(-lweCos, lweCos, 1.0), @eta * @eta, 1.0);
    vec2 lweScaled = $normal.xy * fma(lweCos, @eta, sqrt(max(lweK, 0.0)));
    vec2 $delta = (lweK >= 0.0 ? fma($eye.xy, vec2(@eta), -lweScaled) : vec2(0.0)) / vec2($clip.z);
    vec3 $rgb = texture($map, vec2($screen.x + $delta.x, ($delta.y - $screen.y) + 1.0)).xyz;
    vec3 lweScaledColor = $rgb * @gain;
    $rgb = min(lweScaledColor, lweScaledColor) * fma($glow, @power, @floor);
    vec2 lweHighlight = fma($input.xy, vec2(inversesqrt(dot($input, $input))), vec2($height * @offset));
    float $reflection = texture($detail, lweHighlight).x;
    $reflection *= $reflection;
    $reflection *= $reflection;
    $reflection *= ($reflection * @shine);
    float lweWeight = $diffuse.x * @weight;
    vec3 $result = fma(vec3(min(lweWeight, lweWeight)), fma($base.xyz, $ambient, -$rgb), $rgb);)")) return;

    // The triangular tint uses the signed fractional part of the rounded
    // phase. Subtracting the cycle count can fuse with the time scale.
    rewriteArithmetic (fragment,
R"(    float $t = abs(((($time / @outer) - (1.0 * trunc(($time / @outer) / 1.0))) * @scale) - @shift);
    $rgb *= mix($a, $b, vec3($t));
    $rgb += vec3($shine);)",
R"(    float lwePhase = $time * (1.0 / @outer);
    float $t = abs(fma(sign(lwePhase) * fract(abs(lwePhase)), @scale, -@shift));
    $rgb = fma($rgb, fma(vec3($t), $b - $a, $a), vec3($shine));)");
}

void preserveArithmetic (std::string& vertex, std::string& fragment) {
    preserveProjectedRefraction (fragment);
    preserveScalarCaustics (fragment);
    if (preserveNoiseOctaves (vertex)) preserveSoftLight (fragment);
    preserveLuminosity (fragment);
    preserveScrollingCoordinates (vertex);
    // Only the direct speed × time rotation rounds the sine products
    // first. Phase-offset spins use the compiler's original contraction.
    if (vertex.find ("g_SpinCenter") != std::string::npos && vertex.find (" = g_Speed * g_Time;") != std::string::npos)
        rewriteArithmetic (vertex,
R"(vec2 $fn(vec2 $v, float $r)
{
    vec2 $cs = vec2(cos($r), sin($r));
    return vec2(($v.x * $cs.x) - ($v.y * $cs.y), ($v.x * $cs.y) + ($v.y * $cs.x));
})",
R"(vec2 $fn(vec2 $v, float $r)
{
    vec2 $cs = vec2(cos($r), sin($r));
    precise vec2 lweSpin = fma($v, $cs.xx, vec2(-$v.y, $v.x) * $cs.yy);
    return lweSpin;
})");
    preserveModelArithmetic (vertex, fragment);
    preservePowers (vertex, fragment);
    preserveRamps (fragment);
    // Fuse the vertical scale of an anisotropic distance calculation.
    if (fragment.find (" - vec2(") != std::string::npos) {
        for (const std::string uv : { "$uv", "$uv.xy" }) {
            const auto delta = "    vec2 $delta = (" + uv + " - vec2(@x, @y)) * vec2(@width, ";
            if (rewriteArithmetic (fragment, delta + "@base - ($bend * @scale));",
                                   delta + "dot(vec2(@base, -$bend), vec2(1.0, @scale)));")) break;
        }
    }
}

// This model already flips clip Y. A second flip in the world-space
// derivatives reverses its lighting normal. D3D uses coarse derivatives.
void preserveGridLighting (std::string& source) {
    constexpr std::string_view derivatives = "vec3 dx = dFdx(v_Position);\n    vec3 dy = dFdy(-v_Position);";
    const auto at = source.find (derivatives);
    if (at == std::string::npos) return;
    source.replace (at, derivatives.size (), R"(
#ifdef GL_ARB_derivative_control
    vec3 dx = dFdxCoarse(v_Position);
    vec3 dy = dFdyCoarse(v_Position);
#else
    vec3 dx = dFdx(v_Position);
    vec3 dy = dFdy(v_Position);
#endif
)");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_derivative_control\n#extension GL_ARB_derivative_control : enable\n#endif\n");
    // D3D reduces the dot products in component order, including the
    // ZXY swizzle for the far light. Prevent reassociation across terms.
    const auto light = source.find ("vec3 n = normalize(cross(dy, dx));");
    const auto grid = source.find ("vec2 grid = ", light);
    const auto weights = source.find ("vec2 gridBlend = smoothstep(", grid);
    const auto fade = source.find ("float alphaDistanceFade", weights);
    const auto far = source.find ("float shadingFar = dot(lightDir, n);", fade);
    const auto output = source.find ("out_FragColor = ", far);
    if (output == std::string::npos) return;
    replaceShader5Block (source, light, output - light, R"(
    precise vec3 c = fma(dy.yzx, dx.zxy, -dx.yzx * dy.zxy);
    precise vec3 l = vec3(0.0, -0.15, -2.0) - v_Position;
    precise vec3 n = c * inversesqrt(fma(c.z, c.z, fma(c.y, c.y, c.x * c.x)));
    precise vec3 lightDir = l * inversesqrt(fma(l.z, l.z, fma(l.y, l.y, l.x * l.x)));
    )" + source.substr (grid, weights - grid) + R"(
    precise vec2 u = clamp((grid - v_Vars.yz) * (vec2(1.0) / (vec2(0.5) - v_Vars.yz)), 0.0, 1.0);
    precise vec2 edge = 3.0 - 2.0 * u;
    precise vec2 inner = 3.0 - 2.0 * grid;
    precise float outerSum = fma(u.y * u.y, edge.y, (u.x * u.x) * edge.x);
    precise float innerSum = fma(grid.y * grid.y, inner.y, (grid.x * grid.x) * inner.x);
    precise float gridAlpha = fma(innerSum, clamp(0.3 - v_TexCoord.y, 0.0, 1.0), outerSum);
    )" + source.substr (fade, far - fade) + R"(
    precise float shadingFar = fma(n.y, lightDir.y, fma(n.x, lightDir.x, n.z * lightDir.z));
    precise vec3 shadingColor = fma(colorNear * clamp(shadingNear, 0.0, 1.0),
        vec3(1.0 - colorDistanceBlend), colorFar * clamp(shadingFar, 0.0, 1.0));
    precise vec3 colorGrid = fma(shadingColor, vec3(g_ShadingAmount), g_ColorGridBackground);
    precise vec3 line = fma(colorFar - colorNear, vec3(colorDistanceBlend), colorNear);
    precise vec3 resultColor = fma(line - colorGrid, vec3(gridAlpha * alphaDistanceFade), colorGrid);
)");
}

// Keep the pulse envelope rounded before color blending, and accumulate
// the time and sampled phase with the two fused operations in the effect.
void preservePulsePhase (std::string& source) {
    constexpr std::string_view phase = "((g_Time * g_PulseSpeed) + g_PulsePhase) + flowPhase";
    const auto start = source.find ("float pulse = 0.0;", source.find ("void main()"));
    const auto at = source.find (phase, start);
    const auto end = source.find ("float _noise = ", at);
    if (end == std::string::npos) return;
    auto block = source.substr (start, end - start);
    block.replace (at - start, phase.size (),
        "fma(texture(g_Texture3, v_TexCoord.zw).x, 6.283185482025146, fma(g_Time, g_PulseSpeed, g_PulsePhase))");
    replaceShader5Block (source, start, end - start, "    precise " + block + "\n");
}

// The helix twists positions and normals with the same two fused operations.
// Accumulate projection in X,Y,Z,W order so edges snap to the same subpixel.
void preserveHelixProjection (std::string& source) {
    const auto start = source.find ("localPos.y += ", source.find ("void main()"));
    const auto end = source.find ("vec3 normal = normalize(", start);
    if (end == std::string::npos) return;
    if (source.find ("gl_Position = g_ViewProjectionMatrix * worldPos;", start) >= end
        && (source.find ("vec4 worldPos = lwe_ModelRows(", start) >= end
            || source.find ("= g_ViewProjectionMatrix;", start) >= end
            || source.find ("gl_Position = lwe_ModelRows(", start) >= end)) return;
    replaceShader5Block (source, start, end - start, R"(
    precise float angle = timeOffset * 3.1416;
    precise float c = cos(angle);
    precise float s = sin(angle);
    localPos.y = fma(timeOffset, 0.5, localPos.y);
    precise vec2 pos = fma(localPos.xz, vec2(c), localPos.zx * vec2(-s, s));
    precise vec2 norm = fma(localNormal.xz, vec2(c), localNormal.zx * vec2(-s, s));
    localPos.xz = pos;
    localNormal.xz = norm;
    vec4 worldPos = g_ModelMatrix * vec4(localPos, 1.0);
    precise vec4 clip = g_ViewProjectionMatrix[0] * worldPos.x;
    clip = fma(g_ViewProjectionMatrix[1], vec4(worldPos.y), clip);
    clip = fma(g_ViewProjectionMatrix[2], vec4(worldPos.z), clip);
    gl_Position = fma(g_ViewProjectionMatrix[3], vec4(worldPos.w), clip);
)");
}

// Round the scroll rate product before adding it to the scaled V coordinate.
void preserveCurveScroll (std::string& source) {
    const auto start = source.find ("v_TexCoord = ", source.find ("void main()"));
    const auto end = source.find (';', start);
    if (end == std::string::npos || source.find ("g_CurveSpeed", start) >= end) return;
    replaceShader5Block (source, start, end - start + 1, R"(
    precise float coord = fma(g_Time * g_CurveSpeed, 0.1, a_TexCoord.y * g_CurveFreq);
    v_TexCoord = vec2(a_TexCoord.x, coord);
)");
}

// This layered variant supplies three pairs of cycles from the vertex shader.
// Fuse each displacement into the base UV before filtering the two samples.
void preserveLayeredFlow (std::string& source) {
    const auto start = source.find ("vec2 flowMask = ", source.find ("void main()"));
    const auto end = source.find ("vec4 _", source.find ("albedo = param_3;", start));
    if (end == std::string::npos || source.find ("vec4 flowUVOffset2 = ", start) >= end) return;
    source.replace (start, end - start, R"(
#ifdef GL_ARB_gpu_shader5
    precise vec2 delta = (flowColors.xy - vec2(0.5)) * g_FlowAmp * 0.2;
    precise vec4 uv0 = fma(delta.xyxy, v_Cycles01.xxyy, v_TexCoord.xyxy);
    precise vec4 uv1 = fma(delta.xyxy, v_Cycles01.zzww, v_TexCoord.xyxy);
    precise vec4 uv2 = fma(delta.xyxy, v_Cycles23.xxyy, v_TexCoord.xyxy);
    vec4 albedo = mix(texture(g_Texture1, uv0.xy), texture(g_Texture1, uv0.zw), vec4(v_Blend0123.x));
    blendLayers(mix(texture(g_Texture2, uv1.xy), texture(g_Texture2, uv1.zw), vec4(v_Blend0123.y)), albedo);
    blendLayers(mix(texture(g_Texture3, uv2.xy), texture(g_Texture3, uv2.zw), vec4(v_Blend0123.z)), albedo);
#else
    )" + source.substr (start, end - start) + "\n#endif\n    ");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Keep both pairs of centered flow taps fused with the base UV.
// Use the measured fused interpolation in the centered flow passes.
void preserveFourTapFlow (std::string& source) {
    if (source.find (".zzww;") == std::string::npos) return;
    rewriteArithmetic (source,
R"(    float $phase = texture($noise, $uv.xy * $frequency).x;
    vec2 $colors = texture($map, $uv.zw).xy;
    vec2 $mask = ($colors - vec2(@center)) * 2.0;
    float $amount = length($mask);
    vec4 $cycles = vec4(fract($time * $speed), fract(($time * $speed) + 0.5), fract(0.25 + ($time * $speed)), fract((0.25 + ($time * $speed)) + 0.5));
    float $blend = 2.0 * abs($cycles.x - 0.5);
    float $other = 2.0 * abs($cycles.z - 0.5);
    $cycles -= vec4(0.5);
    vec4 $offset = (($mask.xyxy * $amplitude) * @scale) * $cycles.xxyy;
    vec4 $reverse = (($mask.xyxy * $amplitude) * @scale) * $cycles.zzww;
    vec4 $base = texture($tex, $uv.xy);
    vec4 $a = mix(texture($tex, $uv.xy + $offset.xy), texture($tex, $uv.xy + $offset.zw), vec4($blend));
    vec4 $b = mix(texture($tex, $uv.xy + $reverse.xy), texture($tex, $uv.xy + $reverse.zw), vec4($other));
    $a = mix($a, $b, vec4(smoothstep(@lo, @hi, $phase)));
    $out = mix($base, $a, vec4($amount));)",
R"(    float $phase = texture($noise, $uv.xy * $frequency).x;
    vec2 $colors = texture($map, $uv.zw).xy;
    vec2 $mask = ($colors - vec2(@center)) * 2.0;
    float $amount = length($mask);
    precise vec4 $cycles = fract(fma(vec4($time), vec4($speed), vec4(0.0, 0.5, 0.25, 0.75)));
    float $blend = 2.0 * abs($cycles.x - 0.5);
    float $other = 2.0 * abs($cycles.z - 0.5);
    $cycles -= vec4(0.5);
    precise vec4 lweScale = ($mask.xyxy * $amplitude) * @scale;
    vec4 $offset = lweScale * $cycles.xxyy;
    vec4 $reverse = lweScale * $cycles.zzww;
    precise vec4 lweFirst = fma(lweScale, $cycles.xxyy, $uv.xyxy);
    precise vec4 lweSecond = fma(lweScale, $cycles.zzww, $uv.xyxy);
    vec4 $base = texture($tex, $uv.xy);
    vec4 lweA = texture($tex, lweFirst.xy);
    vec4 lweB = texture($tex, lweSecond.xy);
    precise vec4 $a = fma(vec4($blend), texture($tex, lweFirst.zw) - lweA, lweA);
    precise vec4 $b = fma(vec4($other), texture($tex, lweSecond.zw) - lweB, lweB);
    precise float lweRamp = clamp(fma($phase, 1.0 / (@hi - @lo), -@lo * (1.0 / (@hi - @lo))), 0.0, 1.0);
    precise float lweWeight = (lweRamp * lweRamp) * fma(lweRamp, -2.0, 3.0);
    $a = fma(vec4(lweWeight), $b - $a, $a);
    $out = mix($base, $a, vec4($amount));)");
}

// Keep each flow sample's UV addition fused. Rounding the displacement
// separately can put the sample on the next filtering step.
void preserveWaterFlow (std::string& source) {
    constexpr std::string_view last = "out_FragColor = mix(albedo, flowAlbedo, vec4(flowAmount));";
    // The older two-tap shader uses uncentered cycles and a phase-dependent blend.
    const auto pair = source.find ("vec2 cycles = vec2(fract(g_Time * g_FlowSpeed)");
    if (pair != std::string::npos) {
        const auto end = source.find (last, pair);
        if (end == std::string::npos || source.find ("vec2 flowUVOffset2 = ", pair) >= end
            || source.find ("float flowPhase = texture(g_Texture2, v_TexCoord.xy * g_FlowPhaseScale).x - 0.5;") >= pair) return;
        source.replace (pair, end - pair, R"(
#ifdef GL_ARB_gpu_shader5
    precise vec2 cycles = fract(fma(vec2(g_Time), vec2(g_FlowSpeed), vec2(0.0, 0.5)));
    float blend = 2.0 * abs(cycles.x - 0.5);
    blend = smoothstep(max(flowPhase, 0.0), min(1.0, 1.0 + flowPhase), blend);
    precise vec2 scale = (flowMask * g_FlowAmp) * 0.1;
    precise vec4 uv = fma(scale.xyxy, cycles.xxyy, v_TexCoord.xyxy);
    vec4 albedo = texture(g_Texture0, v_TexCoord.xy);
    vec4 flowAlbedo = mix(texture(g_Texture0, uv.xy), texture(g_Texture0, uv.zw), vec4(blend));
#else
    )" + source.substr (pair, end - pair) + "\n#endif\n    ");
        source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
        return;
    }
    const auto start = source.find ("vec4 cycles = vec4(fract(g_Time * g_FlowSpeed)");
    const auto end = source.find (last, start);
    if (end == std::string::npos || source.find ("vec4 flowUVOffset2 = ", start) >= end
        || source.find ("float flowPhase = texture(g_Texture2, v_TexCoord.xy * g_FlowPhaseScale).x;") >= start
        || source.find ("float flowAmount = length(flowMask);") >= start) return;
    const auto size = end + last.size () - start;
    source.replace (start, size, R"(
#ifdef GL_ARB_gpu_shader5
    precise vec4 cycles = fract(fma(vec4(g_Time), vec4(g_FlowSpeed), vec4(0.0, 0.5, 0.25, 0.75))) - 0.5;
    precise vec2 scale = (flowMask * g_FlowAmp) * 0.1;
    precise vec4 uvA = fma(scale.xyxy, cycles.xxyy, v_TexCoord.xyxy);
    precise vec4 uvB = fma(scale.xyxy, cycles.zzww, v_TexCoord.xyxy);
    vec4 a = texture(g_Texture0, uvA.xy);
    vec4 b = texture(g_Texture0, uvB.xy);
    precise vec4 first = fma(vec4(2.0 * abs(cycles.x)), texture(g_Texture0, uvA.zw) - a, a);
    precise vec4 second = fma(vec4(2.0 * abs(cycles.z)), texture(g_Texture0, uvB.zw) - b, b);
    precise float phase = clamp(fma(flowPhase, 1.0 / 0.6, -0.2 * (1.0 / 0.6)), 0.0, 1.0);
    precise float t = (phase * phase) * fma(-2.0, phase, 3.0);
    precise vec4 albedo = fma(vec4(t), second - first, first);
    vec4 original = texture(g_Texture0, v_TexCoord.xy);
    out_FragColor = mix(original, albedo, vec4(flowAmount));
#else
    )" + source.substr (start, size) + "\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// The stock background copy accumulates X before Y in each projected row.
// Rounding both products first can move a rotated quad across a texel boundary.
void preserveCompositionProjection (std::string& vertex) {
    const auto start = vertex.find ("v_ScreenCoord = ");
    const auto end = vertex.find (';', start);
    if (end == std::string::npos) return;
    const auto size = end - start + 1;
    vertex.replace (start, size, R"(
#ifdef GL_ARB_gpu_shader5
    precise vec3 screen = g_ModelViewProjectionMatrix[0].xyw * a_Position.x;
    screen = fma(g_ModelViewProjectionMatrix[1].xyw, vec3(a_Position.y), screen);
    screen = fma(g_ModelViewProjectionMatrix[2].xyw, vec3(a_Position.z), screen);
    v_ScreenCoord = screen + g_ModelViewProjectionMatrix[3].xyw;
#else
    )" + vertex.substr (start, size) + "\n#endif\n");
    vertex.insert (vertex.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Match the cofactor calculation and shared reciprocal of the stock
// perspective noise shader. GLSL inverse() rounds the corner UVs differently.
void preserveWorleyProjection (std::string& vertex) {
    const auto entry = vertex.find ("void main()");
    const auto start = vertex.find ("v_PerspCoord = ", entry);
    const auto end = vertex.find (';', start);
    if (end == std::string::npos) return;
    const auto size = end - start + 1;
    vertex.replace (start, size, R"(
#ifdef GL_ARB_gpu_shader5
    v_PerspCoord = lweWorleyProject(a_TexCoord, g_Point0, g_Point1, g_Point2, g_Point3) * vec3(v_Scale, 1.0);
#else
    )" + vertex.substr (start, size) + "\n#endif\n");
    vertex.insert (entry, R"(
#ifdef GL_ARB_gpu_shader5
float lweWorleyDot3(vec3 a, vec3 b) {
    precise float result = fma(a.z, b.z, fma(a.y, b.y, a.x * b.x));
    return result;
}

vec3 lweWorleyProject(vec2 uv, vec2 p0, vec2 p1, vec2 p2, vec2 p3) {
    precise vec2 sum = ((p0 - p1) + p2) - p3;
    precise vec2 d1 = p1 - p2;
    precise vec2 d2 = p3 - p2;
    precise float det = fma(d1.x, d2.y, -(d2.x * d1.y));
    bool affine = det == 0.0 || all(equal(sum, vec2(0.0)));

    precise float g = 0.0;
    precise float h = 0.0;
    precise vec2 a = p1 - p0;
    precise vec2 b = p2 - p1;
    if (!affine) {
        precise float reciprocal = 1.0 / det;
        g = reciprocal * fma(sum.x, d2.y, -(sum.y * d2.x));
        h = fma(d1.x, sum.y, -(sum.x * d1.y)) * reciprocal;
        a = fma(vec2(g), p1, a);
        b = fma(vec2(h), p3, p3 - p0);
    }

    precise vec3 rowX = vec3(fma(-h, p0.y, b.y),
                             fma(p0.x, h, -b.x),
                             fma(p0.y, b.x, -(b.y * p0.x)));
    precise vec3 rowY = vec3(fma(p0.y, g, -a.y),
                             fma(-p0.x, g, a.x),
                             fma(-p0.y, a.x, a.y * p0.x));
    precise vec3 rowZ = vec3(fma(a.y, h, -(b.y * g)),
                             fma(-h, a.x, b.x * g),
                             fma(b.y, a.x, -(b.x * a.y)));
    precise float cofactor = lweWorleyDot3(vec3(a, g), rowX);
    precise float reciprocal = 1.0 / cofactor;
    vec3 p = vec3(uv, 1.0);
    return vec3(lweWorleyDot3(p, rowX * reciprocal),
                lweWorleyDot3(p, rowY * reciprocal),
                lweWorleyDot3(p, rowZ * reciprocal));
}
#endif
)");
    vertex.insert (vertex.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Stock folds the grayscale Worley offset into the gain. Rounding the
// distance plus 0.25 before the multiply can change a filtered puppet texel.
void preserveWorleyGain (std::string& source) {
    constexpr std::string_view tail = ") + vec3(0.25)) * 0.75;";
    const auto distance = source.find ("values.w = minimum_dist;");
    const auto start = source.find ("(vec3(", distance);
    const auto end = source.find (tail, start);
    if (end == std::string::npos || end > source.find (';', start)) return;

    const auto size = end - start + tail.size ();
    source.replace (start, size, "\n#ifdef GL_ARB_gpu_shader5\n"
        "                vec3(fma(minimum_dist, 0.75, 0.1875));\n#else\n                "
        + source.substr (start, size) + "\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Four-edge shine samples both signs of one ray and its perpendicular.
// Rotate once so the two pairs land on the same texture sample boundaries.
void preserveShineDirection (std::string& vertex) {
    constexpr std::string_view ratio = "float ratio = g_Texture0Resolution.x / g_Texture0Resolution.y;";
    const auto start = vertex.find (ratio);
    const auto end = vertex.find ("v_TexCoord23.z = 0.0;", start);
    if (end == std::string::npos || vertex.find ("vec2(-baseDirection.y, baseDirection.x)", start) >= end) return;
    const auto begin = start + ratio.size ();
    vertex.replace (begin, end - begin, R"(
#ifdef GL_ARB_gpu_shader5
    vec2 cs = vec2(cos(g_Direction), sin(g_Direction));
    precise vec2 ray = fma(vec2(-baseDirection.y, baseDirection.y), cs.yx, baseDirection.xx * cs);
    v_TexCoord01.zw = ray;
    v_TexCoord23.xy = vec2(-ray.y, ray.x);
#else)" + vertex.substr (begin, end - begin) + "\n#endif\n    ");
    vertex.insert (vertex.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// The eight-tap shine pass multiplies by a rounded reciprocal before
// accumulating each sample. Round the final gain before modulating RGBA.
void preserveShineCast (std::string& source) {
    constexpr std::string_view tap = "albedo += (_sample * (float(i) / 7.0));";
    constexpr std::string_view output =
        "out_FragColor = vec4(albedo.xyz * (g_Intensity * 0.375), clamp((g_Intensity * 0.375) * albedo.w, 0.0, 1.0));";
    const auto at = source.find (tap);
    const auto end = source.find (output, at);
    if (end == std::string::npos) return;

    source.replace (end, output.size (),
        "\n#ifdef GL_ARB_gpu_shader5\n"
        "    precise float gain = g_Intensity * 0.375;\n"
        "    out_FragColor = vec4(albedo.xyz * gain, clamp(gain * albedo.w, 0.0, 1.0));\n"
        "#else\n    " + std::string (output) + "\n#endif\n");
    source.replace (at, tap.size (),
        "\n#ifdef GL_ARB_gpu_shader5\n"
        "        albedo = fma(_sample, vec4(float(i) * (1.0 / 7.0)), albedo);\n"
        "#else\n        " + std::string (tap) + "\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Keep sample weight and final gain separate. Combining either factor
// with the tap first can change the rounded opacity of a light shaft.
void preserveGodrayCast (std::string& source) {
    for (const int count : { 30, 50 }) {
        const auto span = std::to_string (count - 1) + ".0";
        const auto intensity = count == 30 ? "0.100000001490116119384765625" : "0.0599999986588954925537109375";
        const auto tap = std::string ("albedo += (_sample * (float(i) / ") + span + "));";
        const auto gain = std::string ("(g_Intensity * ") + intensity + ")";
        const auto at = source.find (tap);
        if (at == std::string::npos) continue;
        const auto output = source.find ("out_FragColor = ", at);
        const auto first = source.find (gain, output);
        const auto entry = source.rfind ("void main()", at);
        if (entry == std::string::npos || first == std::string::npos) return;
        const auto second = source.find (gain, first + gain.size ());
        // Older casts scale the entire RGBA vector once. Newer casts
        // apply the same gain separately to RGB and saturated alpha.
        if (second != std::string::npos) {
            source.replace (second, gain.size (), "lwe_RayGain");
            source.replace (first, gain.size (), "lwe_RayGain");
        } else {
            const auto legacy = "out_FragColor = albedo * " + gain + ";";
            if (source.compare (output, legacy.size (), legacy) != 0) return;
            // A single vector multiply lets the driver fold intensity into
            // the accumulated opacity even with a precise gain.
            source.replace (output, legacy.size (),
                "out_FragColor = vec4(albedo.rgb * lwe_RayGain, albedo.a * lwe_RayGain);");
        }
        source.insert (output,
            "\n#ifdef GL_ARB_gpu_shader5\n"
            "    precise\n"
            "#endif\n"
            "    float lwe_RayGain = " + gain + ";\n    ");
        // The 30-tap single-color cast accumulates each weighted sample
        // with one rounding. A separate multiply can shift opacity by one level.
        const bool fused = count == 30 && second == std::string::npos
            && source.find ("uniform vec3 g_ColorRays;") != std::string::npos;
        source.replace (at, tap.size (), fused
            ? "\n#ifdef GL_ARB_gpu_shader5\n"
              "        albedo = fma(_sample, vec4(lwe_RayWeights[i]), albedo);\n"
              "#else\n        albedo += _sample * lwe_RayWeights[i];\n#endif\n"
            : "albedo += _sample * lwe_RayWeights[i];");
        // A loop-local weight can still be reassociated into sample * i * reciprocal.
        std::string weights = "const float lwe_RayWeights[] = float[](";
        for (int i = 0; i < count; ++i) {
            if (i) weights += ", ";
            weights += std::to_string (i) + ".0 * (1.0 / " + span + ")";
        }
        source.insert (entry, weights + ");\n");
        source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
        return;
    }
}

// A one-bit change in the vertical noise coordinate can cross a filtered
// texel boundary for every pixel covered by a pulse mask.
void preservePulseNoise (std::string& source) {
    constexpr std::string_view original =
        "vec2(g_Time, g_Time * 0.333000004291534423828125) * g_NoiseSpeed";
    const auto offset = source.find (original);
    if (offset == std::string::npos) return;
    const auto entry = source.rfind ("void main()", offset);
    if (entry == std::string::npos) return;
    source.replace (offset, original.size (), "lwe_PulseNoiseUV()");
    source.insert (entry, R"(vec2 lwe_PulseNoiseUV() {
#ifdef GL_ARB_gpu_shader5
    precise float u = g_Time * g_NoiseSpeed;
#else
    float u = g_Time * g_NoiseSpeed;
#endif
    return vec2(u, u * 0.333);
}
)");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// The grading shader interpolates saturation and vibrance with MADs.
// A separate multiply and add can round the final channel up by one.
void preserveGradeArithmetic (std::string& source) {
    constexpr std::string_view vibrance =
        "mix(vec3(luma), color, vec3(1.0 + (u_vibrance * (1.0 - (sign(u_vibrance) * color_saturation)))))";
    constexpr std::string_view prefix = "mix(vec3(luma), ";
    constexpr std::string_view suffix = ", vec3(u_saturation + 1.0))";
    const auto vib = source.find (vibrance);
    const auto end = source.find (suffix, vib);
    if (end == std::string::npos) return;
    const auto sat = source.rfind (prefix, end);
    if (sat == std::string::npos || sat <= vib || source.find (';', sat) < end) return;
    // The temporary name depends on which material combinations were compiled.
    const auto color = source.substr (sat + prefix.size (), end - sat - prefix.size ());
    const auto replace = [&] (size_t pos, size_t length, const std::string& fused) {
        source.replace (pos, length, "\n#ifdef GL_ARB_gpu_shader5\n        " + fused
            + "\n#else\n        " + source.substr (pos, length) + "\n#endif\n");
    };
    replace (sat, end + suffix.size () - sat, "fma(vec3(u_saturation + 1.0), " + color + " - vec3(luma), vec3(luma))");
    replace (vib, vibrance.size (), "fma(vec3(fma(u_vibrance, fma(-sign(u_vibrance), color_saturation, 1.0), 1.0)), "
        "color - vec3(luma), vec3(luma))");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Legacy masked foliage uses a single wave with asymmetric friction.
// Stock centers the normalized noise in a MAD before doubling it.
void preserveLegacyFoliage (std::string& source) {
    const auto start = source.find ("vec2 flowColors = normalize(_noise.xy);");
    constexpr std::string_view last = "out_FragColor = texture(g_Texture0, texCoordOffset + v_TexCoord.xy);";
    const auto end = source.find (last, start);
    if (end == std::string::npos || source.find ("float time = (_lweFragment_g_Speed * g_Time) + flowPhase;", start) >= end
        || source.find ("amplitude *= texture(g_Texture1, v_TexCoord.zw).x;", start) >= end) return;
    const auto size = end + last.size () - start;
    source.replace (start, size, R"(
#ifdef GL_ARB_gpu_shader5
    precise float time = fma(_lweFragment_g_Speed, g_Time, flowPhase);
    precise float angle = fract(time * 0.15915493667125702) * 6.2831854820251465;
    precise float wave = fma(sin(angle), 0.498, 0.5);
    precise float falling = 1.0 - exp2(log2(1.0 - wave) * g_Friction.x);
    precise float rising = exp2(log2(wave) * g_Friction.y);
    precise float offset = fma(step(0.0, cos(time)), rising - falling, falling);
    precise float weight = clamp((offset - v_Bounds.x) * v_Bounds.y, 0.0, 1.0);
    precise float amplitude = (_lweFragment_g_Strength * 0.01) * texture(g_Texture1, v_TexCoord.zw).x;
    precise vec2 centered = fma(_noise.xy, vec2(inversesqrt(dot(_noise.xy, _noise.xy))), vec2(-0.5));
    precise vec2 uv = fma(vec2(amplitude * weight), centered + centered, v_TexCoord.xy);
    out_FragColor = texture(g_Texture0, uv);
#else
    )" + source.substr (start, size) + "\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// The stock foliage shader fuses the phase, sums the four harmonics in
// order, then fuses the UV offset. Changing only the last step shifts other texels.
void preserveFoliageArithmetic (std::string& source) {
    constexpr std::string_view wave = R"(float phase = ((((_noise.y * 3.1415927410125732421875) * 2.0) + (v_Params.x * 10.0)) + (v_Params.y * 5.0)) * _lweFragment_g_Phase;
    vec4 sines = vec4(phase) + (vec4(1.0, -0.16161616146564483642578125, 0.008333300240337848663330078125, -0.00019840999448206275701522827148438) * (_lweFragment_g_Speed * g_Time));
    sines = sin(sines);
    vec4 csines = vec4(0.4000000059604644775390625 + phase) + (vec4(-0.5, 0.041666664183139801025390625, -0.001388888922519981861114501953125, 2.4801587642286904156208038330078e-05) * (_lweFragment_g_Speed * g_Time));
    csines = sin(csines);)";
    constexpr std::string_view offset =
        "vec2 texCoordOffset;\n"
        "    texCoordOffset.x = v_TexCoordNoise.z * dot(sines, vec4(amp));\n"
        "    texCoordOffset.y = v_TexCoordNoise.w * dot(csines, vec4(amp));";
    constexpr std::string_view uv = "texCoordOffset + v_TexCoord.xy";
    const auto pos = source.find (wave);
    const auto at = source.find (offset, pos);
    if (at == std::string::npos) return;
    const auto entry = source.rfind ("void main()", pos);
    const auto sample = source.find (uv, at);
    if (entry == std::string::npos || sample >= source.find ("\n}", at)) return;
    source.replace (sample, uv.size (), "lwe_FoliageUV");
    source.replace (at, offset.size (),
        "\n#ifdef GL_ARB_gpu_shader5\n"
        "    vec2 motion = vec2(lwe_FoliageDot(sines, amp), lwe_FoliageDot(csines, amp));\n"
        "    vec2 lwe_FoliageUV = lwe_FoliageAdd(motion, v_TexCoordNoise.zw, v_TexCoord.xy);\n"
        "#else\n    " + std::string (offset) + "\n"
        "    vec2 lwe_FoliageUV = texCoordOffset + v_TexCoord.xy;\n"
        "#endif");
    source.replace (pos, wave.size (), R"(
#ifdef GL_ARB_gpu_shader5
    precise float lwe_P0 = v_Params.x * 10.0;
    precise float lwe_P1 = fma(_noise.y, 6.283185482025146484375, lwe_P0);
    precise float lwe_P2 = fma(v_Params.y, 5.0, lwe_P1);
    precise float phase = lwe_P2 * _lweFragment_g_Phase;
    precise float lwe_CPhase = fma(lwe_P2, _lweFragment_g_Phase, 0.4);
    precise float lwe_T = _lweFragment_g_Speed * g_Time;
    precise vec4 lwe_S = fma(vec4(lwe_T), vec4(1.0, -0.16161616, 0.0083333, -0.00019841), vec4(phase));
    precise vec4 lwe_C = fma(vec4(lwe_T), vec4(-0.5, 0.041666664, -0.0013888889, 0.000024801587), vec4(lwe_CPhase));
    vec4 sines = sin(lwe_S);
    vec4 csines = sin(lwe_C);
#else
)" + std::string (wave) + "\n#endif\n");
    source.insert (entry, R"(#ifdef GL_ARB_gpu_shader5
float lwe_FoliageDot(vec4 v, float amp) {
    precise float x = v.x * amp;
    precise float xy = fma(v.y, amp, x);
    precise float xyz = fma(v.z, amp, xy);
    precise float xyzw = fma(v.w, amp, xyz);
    return xyzw;
}
vec2 lwe_FoliageAdd(vec2 motion, vec2 axis, vec2 uv) {
    precise vec2 result = fma(motion, axis, uv);
    return result;
}
#endif
)");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// The 24-step depth shader uses one MAD per displacement and adds the
// weighted previous sample last. Keep the final interpolation precise so
// the driver cannot reassociate the projection and ray steps.
void preserveDepthProjection (std::string& source) {
    constexpr std::string_view step = "currentTexCoords -= deltaTexCoords;";
    constexpr std::string_view back = "vec2 prevTexCoords = currentTexCoords + deltaTexCoords;";
    constexpr std::string_view blend = "vec2 finalTexCoords = (prevTexCoords * weight) + (currentTexCoords * (1.0 - weight));";
    constexpr std::string_view project = "mix(v_TexCoord.xy, ((v_TexCoord.xy - vec2(0.5)) / vec2(1.0 + (g_Sensitivity * 0.20000000298023223876953125))) + vec2(0.5), vec2(ctrlSign))";
    const auto start = source.find ("vec2 ParallaxMapping(vec2 texCoords, vec2 viewDir)");
    const auto layers = source.find ("float numLayers = 24.0;", start);
    const auto scale = source.find ("vec2 P = (viewDir * g_Scale) * 0.100000001490116119384765625;", layers);
    const auto delta = source.find ("vec2 deltaTexCoords = P / vec2(numLayers);", scale);
    const auto move = source.find (step, delta);
    const auto prev = source.find (back, move);
    const auto result = source.find (blend, prev);
    const auto sign = source.find ("float ctrlSign = step(0.0, g_Sensitivity);", result);
    const auto uv = source.find (project, sign);
    if (uv == std::string::npos) return;

    auto replace = [&] (size_t pos, std::string_view original, const char* replacement) {
        source.replace (pos, original.size (), std::string ("\n#ifdef GL_ARB_gpu_shader5\n    ") + replacement
            + "\n#else\n    " + std::string (original) + "\n#endif\n");
    };
    replace (uv, project, "ctrlSign > 0.0 ? fma(v_TexCoord.xy - vec2(0.5), vec2(1.0 / fma(g_Sensitivity, 0.2, 1.0)), vec2(0.5)) : v_TexCoord.xy");
    replace (result, blend, "precise vec2 finalTexCoords = fma(prevTexCoords, vec2(weight), currentTexCoords * (1.0 - weight));");
    replace (prev, back, "vec2 prevTexCoords = fma(viewDir * g_Scale, vec2(0.004166666883975267), currentTexCoords);");
    replace (move, step, "currentTexCoords = fma(-viewDir * g_Scale, vec2(0.004166666883975267), currentTexCoords);");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Reflected particle trails retain the original cross product's multiply-add order.
// Refraction also uses the normalized right axis directly and offsets the
// projected half-coordinate before adding the texture center.
void preserveTrailArithmetic (std::string& vertex, std::string& fragment) {
    constexpr std::string_view cross = "right = cross(localVelocity, eyeDirection);\n    right = normalize(right);";
    constexpr std::string_view normalize = "right = normalize(right);\n    up = normalize(up);";
    constexpr std::string_view offset =
        "screenRefractionOffset = (v_ScreenTangents.xy * normal.x) + (v_ScreenTangents.zw * normal.y);";
    constexpr std::string_view uv =
        "vec2 refractTexCoord = (((v_ScreenCoord.xy / vec2(v_ScreenCoord.z)) * vec2(0.5)) + vec2(0.5)) + screenRefractionOffset;";
    const auto axis = vertex.find (cross, vertex.find ("void ComputeParticleTrailTangents("));
    const auto screen = vertex.find (normalize, vertex.find ("void ComputeScreenRefractionTangents("));
    const auto shift = fragment.find (offset);
    const auto sample = fragment.find (uv);

    auto replace = [] (std::string& source, size_t pos, std::string_view original, const char* replacement) {
        source.replace (pos, original.size (), std::string ("\n#ifdef GL_ARB_gpu_shader5\n    ") + replacement
            + "\n#else\n    " + std::string (original) + "\n#endif\n");
    };
    constexpr auto extension = "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n";
    if (screen != std::string::npos && shift != std::string::npos && sample != std::string::npos && sample > shift) {
        if (axis != std::string::npos && screen > axis)
            replace (vertex, screen, normalize, "up = normalize(up);");
        replace (fragment, sample, uv,
            "precise vec2 moved = fma(v_ScreenCoord.xy / vec2(v_ScreenCoord.z), vec2(0.5), screenRefractionOffset);\n"
            "    precise vec2 refractTexCoord = moved + vec2(0.5);");
        replace (fragment, shift, offset,
            "screenRefractionOffset = fma(v_ScreenTangents.zw, vec2(normal.y), v_ScreenTangents.xy * normal.x);");
        fragment.insert (fragment.find ('\n') + 1, extension);
    }
    if (axis == std::string::npos) return;
    replace (vertex, axis, cross,
        "precise vec3 product = eyeDirection.zxy * localVelocity.yzx;\n"
        "    right = -fma(eyeDirection.yzx, localVelocity.zxy, -product);\n"
        "    right = normalize(right);");
    vertex.insert (vertex.find ('\n') + 1, extension);
}

// Match the fused texture-coordinate steps of the unmasked perspective caustics pass.
void preserveCausticsCoordinates (std::string& fragment) {
    if (fragment.find ("in vec3 v_TexCoordPerspective;") == std::string::npos
        || fragment.find ("texture(g_Texture1,") != std::string::npos
        || fragment.find ("dot(caustics, vec3(") == std::string::npos
        || fragment.find ("ApplyBlending(32, param, param_1, param_2)") == std::string::npos) return;
    const auto begin = fragment.find ("vec2 noiseCoords = causticsCoords;");
    const auto end = fragment.find ("vec3 caustics = vec3(texture(", begin);
    if (end == std::string::npos || end >= fragment.find ("\n}", begin)) return;
    fragment.replace (begin, end - begin, R"(
#ifdef GL_ARB_gpu_shader5
    precise float time = fma(g_Time, u_speed, u_timeoffset);
    precise vec2 noiseCoords = vec2(fma(causticsCoords.x, 0.02, time * 0.005), causticsCoords.y * 0.02);
    precise vec2 noiseCoords2 = vec2(causticsCoords.x * 0.0333, fma(causticsCoords.y, 0.0333, time * 0.004111));
    precise vec2 blendCoords = fma(causticsCoords, vec2(0.01333), vec2(time * 0.003777));
    precise vec2 shiftCoords = fma(causticsCoords, vec2(0.05), vec2(time * 0.01));
    vec2 first = fma(texture(g_Texture3, noiseCoords).xy, vec2(2.0), vec2(-1.0));
    vec2 second = fma(texture(g_Texture3, noiseCoords2).xy, vec2(2.0), vec2(-1.0));
    vec2 shift = fma(texture(g_Texture4, shiftCoords).xy, vec2(2.0), vec2(-1.0));
    precise vec2 uv = fma(first * u_distortion, vec2(0.025), causticsCoords);
    uv = fma(second * u_distortion, vec2(0.025), uv);
    uv = fma(shift, vec2(u_distortion), uv);
    causticsCoords = uv;
    precise vec2 causticsCoordsLeft = vec2(fma(-u_chromatic, 0.01, uv.x), uv.y);
    precise vec2 causticsCoordsRight = vec2(fma(u_chromatic, 0.01, uv.x), uv.y);
#else
    )" + fragment.substr (begin, end - begin) + "\n#endif\n    ");
    fragment.insert (fragment.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// Reproduce the native geometry shader's independent smoothstep weights,
// cubic multiply-add order and rounded UV endpoints for ordinary ropes.
void preserveRopeCurve (std::string& vertex) {
    constexpr std::string_view last = "v_TexCoord.y = mix(uvMinimum, uvMinimum + uvDelta, uvs.y);";
    const auto begin = vertex.find ("float uvMinimum = 1.0 - (a_TexCoordVec4C1.w / usableLength);");
    const auto end = vertex.find (last, begin);
    const auto entry = vertex.rfind ("void main()", begin);
    if (end == std::string::npos || entry == std::string::npos || vertex.find ("a_TexCoordVec4C2.xyz") >= begin
        || vertex.find ("vec3 eyeDirection = ", entry) >= begin
        || vertex.find ("vec3 trailDelta = ", entry) >= begin
        || vertex.find ("float t = uvs.y;", begin) >= end
        || vertex.find ("vec4 color = mix(colorStart", begin) >= end) return;
    vertex.replace (begin, end + last.size () - begin, R"(
#ifdef GL_ARB_gpu_shader5
    precise float x = lwe_RopeFraction;
    precise float slope = fma(-2.0, x, 3.0);
    precise float t = slope * (x * x);
    precise float u = fma(-slope, x * x, 1.0);
    precise vec3 cp0 = endPosition - a_TexCoordVec4C1.xyz;
    precise vec3 cp1 = startPosition - a_TexCoordVec4C2.xyz;
    precise vec3 p1 = fma(cp0, vec3(0.15), startPosition);
    precise vec3 p2 = fma(cp1, vec3(0.15), endPosition);
    precise vec3 position = fma(vec3(u * (u * u)), startPosition, p1 * ((u * u) * (3.0 * t)));
    position = fma(vec3(u * (t * (3.0 * t))), p2, position);
    position = fma(vec3(t * (t * t)), endPosition, position);
    // The stock geometry shader rounds the end control offset before subtraction.
    precise vec3 endTangent = trailDelta - (cp1 + trailDelta);
    precise vec3 product0 = eyeDirection.zxy * cp0.yzx;
    precise vec3 product1 = eyeDirection.zxy * endTangent.yzx;
    vec3 n0 = normalize(fma(eyeDirection.yzx, cp0.zxy, -product0));
    vec3 n1 = normalize(fma(eyeDirection.yzx, endTangent.zxy, -product1));
    precise vec3 edge = n0 * sizeStart;
    precise vec3 right = fma(vec3(t), fma(n1, vec3(sizeEnd), -edge), edge);
    float side = uvs.x * 2.0 - 1.0;
    if (x == 0.0) position = fma(n0, vec3(side * sizeStart), startPosition);
    else if (x == 1.0) position = fma(n1, vec3(side * sizeEnd), endPosition);
    else position += side * right;
    mat4 rows = transpose(g_ModelViewProjectionMatrix);
    vec4 corner = vec4(position, 1.0);
    gl_Position = vec4(dot(rows[0], corner), dot(rows[1], corner), dot(rows[2], corner), dot(rows[3], corner));
    precise float inv = 1.0 / usableLength;
    precise float lo = fma(-a_TexCoordVec4C1.w, inv, 1.0);
    precise float hi = lo - inv;
    precise float v = x == 1.0 ? hi : fma(t, hi - lo, lo);
    v_TexCoord.xy = vec2(1.0 - uvs.x, v);
    precise vec4 color = x == 1.0 ? colorEnd : fma(vec4(t), colorEnd - colorStart, colorStart);
#else
    )" + vertex.substr (begin, end + last.size () - begin) + "\n#endif\n");
    vertex.insert (entry, "#ifdef GL_ARB_gpu_shader5\nin float lwe_RopeFraction;\n#endif\n");
    vertex.insert (vertex.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// SM5 reduces both scalar atan and atan2 to the first octant. Round the
// product for the quadrant correction before the final fused multiply-add.
constexpr std::string_view reducedAtan = R"(
    precise float lweAtanT = (1.0 / max(lweAxes.x, lweAxes.y)) * min(lweAxes.x, lweAxes.y);
    precise float lweAtanS = lweAtanT * lweAtanT;
    precise float lweAtanP = fma(lweAtanS, 0.0208351, -0.085133);
    lweAtanP = fma(lweAtanS, lweAtanP, 0.180141);
    lweAtanP = fma(lweAtanS, lweAtanP, -0.3302995);
    lweAtanP = fma(lweAtanS, lweAtanP, 0.999866);
    precise float lweCorrection = lweAxes.y < lweAxes.x ? fma(lweAtanT * lweAtanP, -2.0, 1.57079637) : 0.0;
    precise float lweAngle = fma(lweAtanT, lweAtanP, lweCorrection);)";

// Reciprocal-radius UVs use the signed slope, so keep the division before
// reduction and omit atan2's extra half-turn for negative x.
void preserveProjectedAngle (std::string& fragment) {
    if (fragment.find (" = atan(") == std::string::npos) return;
    constexpr std::string_view polar = R"(    float $radius = length($point);
    float $angle = atan($point.y / $point.x);
    vec2 $uv = vec2(@scale / $radius, $angle / 3.1415927410125732421875);)";
    std::string angle = R"(    float $radius = length($point);
    precise float lweSlope = $point.y / $point.x;
    precise vec2 lweAxes = vec2(abs(lweSlope), 1.0);)" + std::string (reducedAtan) + R"(
    precise float $angle = lweSlope < 0.0 ? -lweAngle : lweAngle;
    vec2 $uv = vec2(@scale / $radius, $angle * 0.3183098733425140380859375);)";
    if (fragment.find (" *= vec2((1.0 - ") != std::string::npos) {
        // Keep the two parts together. The signed slope must use the same
        // projected point. Only the dot before sqrt needs precise rounding.
        auto warpedAngle = angle;
        constexpr std::string_view qualifier = "precise ";
        for (auto at = warpedAngle.find (qualifier); at != std::string::npos; at = warpedAngle.find (qualifier, at))
            warpedAngle.erase (at, qualifier.size ());
        if (rewriteArithmetic (fragment,
R"(    vec2 $point = $clip.xy / vec2($clip.w);
    float $fov = ($field * (-@factor)) + @base;
    $point += vec2(((-2.0) * $center) + 1.0, 0.0);
    float $aspect = $texel.y / $texel.x;
    $point.x *= $aspect;
    $point *= vec2((1.0 - $fov) + (length($point) * $fov));
    $point *= vec2($zoom);
)" + std::string (polar),
R"(    vec2 $point = $clip.xy / vec2($clip.w);
    precise float $fov = fma($field, -@factor, @base);
    $point.x = fma(-2.0, $center, $point.x) + 1.0;
    precise float $aspect = $texel.y / $texel.x;
    $point.x *= $aspect;
    precise float lwePointX2 = $point.x * $point.x;
    precise float lwePointSquared = fma($point.y, $point.y, lwePointX2);
    $point *= vec2(fma(sqrt(lwePointSquared), $fov, 1.0 - $fov));
    $point *= vec2($zoom);
)" + warpedAngle)) return;
    }
    rewriteArithmetic (fragment, polar, angle);
}

void preserveFlareArithmetic (std::string& source) {
    const auto start = source.find ("vec2 rotateVec2(vec2 v, float r)");
    if (start == std::string::npos || source.find ("vec3 lensflare(inout vec2 uv, vec2 pos)", start) == std::string::npos) return;
    auto adjusted = source.substr (start);
    const auto replace = [&] (std::string_view from, std::string_view to) {
        const auto at = adjusted.find (from);
        if (at == std::string::npos) return false;
        adjusted.replace (at, from.size (), to);
        return true;
    };
    if (!replace ("float ang = atan(main.x, main.y);", R"(precise vec2 lweAxes = abs(main);)" + std::string (reducedAtan) + R"(
    precise float ang = lweAngle;
    if (main.y < 0.0) ang -= 3.14159274;
    if ((main.x < 0.0) != (main.y < 0.0)) ang = -ang;)")
        || !replace ("(sin((ang * 2.0) + pos.x) * 4.0) - cos((ang * 3.0) + pos.y)",
                     "fma(sin(fma(ang, 2.0, pos.x)), 4.0, -cos(fma(ang, 3.0, pos.y)))")) return;

    // Preserve the rounded inputs to the angle and distance calculations.
    if (!replace ("return vec2((v.x * cs.x) - (v.y * cs.y), (v.x * cs.y) + (v.y * cs.x));",
                  "precise vec2 rotated = fma(v, vec2(cs.x), vec2(-v.y, v.x) * cs.y);\n    return rotated;")
        || !replace ("vec2 uv = (((v_TexCoord.xy / vec2(g_Texture0Resolution.y)) / vec2(u_Scale)) * 100.0) - vec2(0.5);",
                     "precise vec2 uv = fma(v_TexCoord.xy / g_Texture0Resolution.y / u_Scale, vec2(100.0), vec2(-0.5));")
        || !replace ("vec2 param_3 = (rotation_1 + vec2(timer_1 * timer2_1)) + ((g_PointerPosition * u_pointerSpeed) + vec2(pointer));",
                     "precise vec2 param_3 = fma(vec2(timer_1), vec2(timer2_1), rotation_1) + vec2(pointer + pointer, fma(u_pointerSpeed, g_PointerPosition.y, pointer));")
        || !replace ("vec2 main = uv - pos;", "precise vec2 main = uv - pos;")
        || !replace ("float dist = length(main);",
                     "precise float radius = sqrt(fma(main.y, main.y, main.x * main.x));\n    float dist = radius;")
        || !replace ("((length(uv - pos) * u_SunScale) + 1.0)", "fma(radius, u_SunScale, 1.0)")
        || !replace ("f0 += (f0 * (((sin(_noise(param_3) * 16.0) * 0.100000001490116119384765625) + (dist * 0.100000001490116119384765625)) + 0.800000011920928955078125));",
                     "f0 = fma(f0, fma(sin(_noise(param_3) * 16.0), 0.1, dist * 0.1) + 0.8, f0);")) return;

    // The aspect multiply contracts with the horizontal offset, and the
    // radial interpolation uses uv * length(uv) - uv in a single MAD. Rounding
    // either product first moves samples across the noise and color boundaries.
    const auto saved = adjusted;
    if (!replace ("uv.x *= (g_Texture0Resolution.x / g_Texture0Resolution.y);", "")
        || !replace ("uv += (u_OffSet + rotateVec2(param, param_1));",
                     "precise vec2 offset = u_OffSet + rotateVec2(param, param_1);\n"
                     "    uv = fma(uv, vec2(g_Texture0Resolution.x / g_Texture0Resolution.y, 1.0), offset);")
        || !replace ("vec2 uvd = uv * length(uv);",
                     "float radiusUV = length(uv);\n"
                     "    vec2 uvd = uv * radiusUV;\n"
                     "    vec2 rayR = fma(pos, vec2(0.8), uvd);\n"
                     "    vec2 rayG = fma(pos, vec2(0.85), uvd);\n"
                     "    vec2 rayB = fma(uv, vec2(radiusUV), pos * 0.9);\n"
                     "    vec2 radialDelta = fma(uv, vec2(radiusUV), -uv);")
        || !replace ("1.0 + (32.0 * pow(length(uvd + (pos * 0.800000011920928955078125)), 2.0))", "fma(32.0, dot(rayR, rayR), 1.0)")
        || !replace ("1.0 + (32.0 * pow(length(uvd + (pos * 0.85000002384185791015625)), 2.0))", "fma(32.0, dot(rayG, rayG), 1.0)")
        || !replace ("1.0 + (32.0 * pow(length(uvd + (pos * 0.89999997615814208984375)), 2.0))", "fma(32.0, dot(rayB, rayB), 1.0)")
        // Preserve the rounded FP32 mix weight without propagating 'precise'
        // into the earlier multiply-adds that produce the flare color.
        || !replace ("return mix(color, vec3(w, 0.0, 0.0) * factor, vec3(w * factor2));",
                     "float weight = w * factor2;\n"
                     "    return mix(color, vec3(w, 0.0, 0.0) * factor, vec3(sign(weight) * abs(weight)));")
        || !replace ("mix(uv, uvd, vec2(-0.5))", "fma(radialDelta, vec2(-0.5), uv)")
        || !replace ("mix(uv, uvd, vec2(-0.4000000059604644775390625))", "fma(radialDelta, vec2(-0.4), uv)")
        || !replace ("mix(uv, uvd, vec2(-0.5))", "fma(radialDelta, vec2(-0.5), uv)")) {
        adjusted = saved;
    }

    source.insert (start, "#ifdef GL_ARB_gpu_shader5\n" + adjusted + "\n#else\n");
    source.append ("\n#endif\n");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}

// The iris motion curve uses a rounded lower edge, then fused interpolation
// and noise. A tiny shift in the resulting UV can change a filtered texel.
void preserveIrisMotion (std::string& source) {
    if (source.find ("cos(fract(") == std::string::npos) return;
    rewriteArithmetic (source,
R"(    float $time = ($clock * $speed) + $offset;
    float $tick = floor($time);
    vec2 $pair = sin((vec2($tick) + vec2(0.0, 1.0)) * @freq);
    vec4 $quad = sin(((vec4($tick) + vec4(0.0, 0.0, 1.0, 1.0)) * @rate) + vec4(1.0, 2.0, 1.0, 2.0));
    vec2 $a = $pair.xx + $quad.xy;
    vec2 $b = $pair.yy + $quad.zw;
    vec2 $delta = mix($a, $b, vec2(smoothstep(1.0 - $rough, 1.0, (cos(fract($time) * @pi) * (-0.5)) + 0.5)));
    $delta.x += (sin($time) * $noise);
    $delta.y += (cos($time) * $noise);
    $delta *= ($scale * @unit);
    $out = $delta;)",
R"(    precise float $time = fma($clock, $speed, $offset);
    float $tick = floor($time);
    vec2 $pair = sin((vec2($tick) + vec2(0.0, 1.0)) * @freq);
    vec4 $quad = sin(fma(vec4($tick) + vec4(0.0, 0.0, 1.0, 1.0), vec4(@rate), vec4(1.0, 2.0, 1.0, 2.0)));
    vec2 $a = $pair.xx + $quad.xy;
    vec2 $b = $pair.yy + $quad.zw;
    precise float lweCurve = fma(cos(fract($time) * @pi), -0.5, 0.5);
    precise float lweEdge = $rough - 1.0;
    precise float lwePhase = clamp((lweEdge + lweCurve) * (1.0 / (lweEdge + 1.0)), 0.0, 1.0);
    precise float lweBlend = (lwePhase * lwePhase) * fma(lwePhase, -2.0, 3.0);
    precise vec2 $delta = fma(vec2(lweBlend), $b - $a, $a);
    $delta = fma(vec2(sin($time), cos($time)), vec2($noise), $delta);
    $delta = ($delta * $scale) * @unit;
    $out = $delta;)");
}

constexpr std::string_view standardRotation = R"(vec2 rotateVec2(vec2 v, float r)
{
    vec2 cs = vec2(cos(r), sin(r));
    return vec2((v.x * cs.x) - (v.y * cs.y), (v.x * cs.y) + (v.y * cs.x));
})";

void preserveFoliageRotation (std::string& vertex) {
    if (vertex.find (standardRotation) == std::string::npos) return;
    // Only the phase rotation rounds the sine product before the cosine MAD.
    // Leave the independent noise-axis rotation unchanged.
    rewriteArithmetic (vertex,
R"(    vec2 $uv = a_TexCoord;
    float $angle = g_Direction;
    vec2 $phase = rotateVec2($uv, $angle);
    v_Params.x = $phase.x;
    v_Params.y = $phase.y;)",
R"(    vec2 $uv = a_TexCoord;
    float $angle = g_Direction;
    vec2 $phase = rotateVec2($uv, $angle);
    v_Params.x = $phase.x;
    precise float lweFoliageSine = $uv.x * sin($angle);
    v_Params.y = fma($uv.y, cos($angle), lweFoliageSine);)");
}

// The second phase rounds the time product first. Both phases add the
// rotated velocity in a final MAD, before the authored scale and aspect.
void preserveRippleScroll (std::string& source) {
    if (source.find (standardRotation) == std::string::npos) return;
    // Native shaders square the speed first for both authored multiplication orders.
    for (const std::string phase : { "($speed * $speed) * $time", "($time * $speed) * $speed" }) {
        if (rewriteArithmetic (source,
R"(    vec2 $base = $uv.xy;
    vec2 $offset = $uv.xy * @freq;
    vec2 $axis = vec2(0.0, 1.0);
    float $angle = $direction;
    vec2 $scroll = ((rotateVec2($axis, $angle) * $rate) * $rate) * $time;
    vec2 $first = ($base + vec2()" + phase + R"()) + $scroll;
    $out.x = $first.x;
    $out.y = $first.y;
    vec2 $second = ($offset - vec2()" + phase + R"()) + $scroll;
    $out.z = $second.x;
    $out.w = $second.y;)",
R"(    vec2 $base = $uv.xy;
    vec2 $offset = $uv.xy * @freq;
    vec2 $axis = vec2(0.0, 1.0);
    float $angle = $direction;
    vec2 lweDirection = rotateVec2($axis, $angle);
    vec2 $scroll = ((lweDirection * $rate) * $rate) * $time;
    precise vec2 lweVelocity = lweDirection * ($rate * $rate);
    precise vec2 lweSpeed = vec2($speed * $speed);
    precise vec2 $first = fma(lweVelocity, vec2($time), fma(lweSpeed, vec2($time), $base));
    $out.x = $first.x;
    $out.y = $first.y;
    precise vec2 $second = fma(lweVelocity, vec2($time), fma($base, vec2(@freq), -lweSpeed * $time));
    $out.z = $second.x;
    $out.w = $second.y;)")) return;
    }
}

void preserveRippleArithmetic (std::string& source, bool stockMask) {
    // The masked variant rounds the displacement before applying the mask.
    // Earlier revisions bind the normal map before the mask.
    const bool maskLast = stockMask && source.find ("float mask = texture(g_Texture2, v_TexCoord.zw).x;") != std::string::npos;
    const std::string normalMap = maskLast ? "g_Texture1" : "g_Texture2";
    // The non-perspective variant of later revisions copies the varying before sampling.
    constexpr std::string_view copy = "vec4 rippleCoords = v_TexCoordRipple;\n    ";
    const bool local = stockMask && source.find (copy) != std::string::npos;
    const std::string coords = local ? "rippleCoords" : "v_TexCoordRipple";
    const std::string ripple = (local ? std::string (copy) : std::string ()) +
        "vec3 n1 = (texture(" + normalMap + ", " + coords + ".xy).xyz * 2.0) - vec3(1.0);\n"
        "    vec3 n2 = (texture(" + normalMap + ", " + coords + ".zw).xyz * 2.0) - vec3(1.0);\n"
        "    vec3 normal = normalize(vec3(n1.xy + n2.xy, n1.z));\n"
        "    texCoord += (((normal.xy * g_Strength) * g_Strength) * mask);";
    const auto at = source.find (ripple);
    if (at == std::string::npos) return;
    const std::string_view prefix (source.data (), at);
    const bool masked = stockMask && prefix.ends_with (maskLast
        ? "float mask = texture(g_Texture2, v_TexCoord.zw).x;\n    "
        : "float mask = texture(g_Texture1, v_TexCoord.zw).x;\n    ");
    if (!masked && !prefix.ends_with ("float mask = 1.0;\n    ")) return;
    source.replace (at, ripple.size (),
        "\n#ifdef GL_ARB_gpu_shader5\n"
        "    vec3 n1 = texture(" + normalMap + ", v_TexCoordRipple.xy).xyz * 2.0 - 1.0;\n"
        "    precise vec2 xy = fma(texture(" + normalMap + ", v_TexCoordRipple.zw).xy, vec2(2.0), n1.xy) - 1.0;\n"
        "    vec3 normal = normalize(vec3(xy, n1.z));\n"
        + std::string (masked
            ? "    precise vec2 rippleUV = fma(normal.xy * (g_Strength * g_Strength), vec2(mask), texCoord);\n"
            : "    precise vec2 rippleUV = fma(normal.xy, vec2(g_Strength * g_Strength), texCoord);\n") +
        "    texCoord = rippleUV;\n"
        "#else\n    " + ripple + "\n#endif");
    source.insert (source.find ('\n') + 1, "#ifdef GL_ARB_gpu_shader5\n#extension GL_ARB_gpu_shader5 : enable\n#endif\n");
}
}

TBuiltInResource BuiltInResource = { .maxLights = 32,
				     .maxClipPlanes = 6,
				     .maxTextureUnits = 32,
				     .maxTextureCoords = 32,
				     .maxVertexAttribs = 64,
				     .maxVertexUniformComponents = 4096,
				     .maxVaryingFloats = 64,
				     .maxVertexTextureImageUnits = 32,
				     .maxCombinedTextureImageUnits = 80,
				     .maxTextureImageUnits = 32,
				     .maxFragmentUniformComponents = 4096,
				     .maxDrawBuffers = 32,
				     .maxVertexUniformVectors = 128,
				     .maxVaryingVectors = 8,
				     .maxFragmentUniformVectors = 16,
				     .maxVertexOutputVectors = 16,
				     .maxFragmentInputVectors = 15,
				     .minProgramTexelOffset = -8,
				     .maxProgramTexelOffset = 7,
				     .maxClipDistances = 8,
				     .maxComputeWorkGroupCountX = 65535,
				     .maxComputeWorkGroupCountY = 65535,
				     .maxComputeWorkGroupCountZ = 65535,
				     .maxComputeWorkGroupSizeX = 1024,
				     .maxComputeWorkGroupSizeY = 1024,
				     .maxComputeWorkGroupSizeZ = 64,
				     .maxComputeUniformComponents = 1024,
				     .maxComputeTextureImageUnits = 16,
				     .maxComputeImageUniforms = 8,
				     .maxComputeAtomicCounters = 8,
				     .maxComputeAtomicCounterBuffers = 1,
				     .maxVaryingComponents = 60,
				     .maxVertexOutputComponents = 64,
				     .maxGeometryInputComponents = 64,
				     .maxGeometryOutputComponents = 128,
				     .maxFragmentInputComponents = 128,
				     .maxImageUnits = 8,
				     .maxCombinedImageUnitsAndFragmentOutputs = 8,
				     .maxCombinedShaderOutputResources = 8,
				     .maxImageSamples = 0,
				     .maxVertexImageUniforms = 0,
				     .maxTessControlImageUniforms = 0,
				     .maxTessEvaluationImageUniforms = 0,
				     .maxGeometryImageUniforms = 0,
				     .maxFragmentImageUniforms = 8,
				     .maxCombinedImageUniforms = 8,
				     .maxGeometryTextureImageUnits = 16,
				     .maxGeometryOutputVertices = 256,
				     .maxGeometryTotalOutputComponents = 1024,
				     .maxGeometryUniformComponents = 1024,
				     .maxGeometryVaryingComponents = 64,
				     .maxTessControlInputComponents = 128,
				     .maxTessControlOutputComponents = 128,
				     .maxTessControlTextureImageUnits = 16,
				     .maxTessControlUniformComponents = 1024,
				     .maxTessControlTotalOutputComponents = 4096,
				     .maxTessEvaluationInputComponents = 128,
				     .maxTessEvaluationOutputComponents = 128,
				     .maxTessEvaluationTextureImageUnits = 16,
				     .maxTessEvaluationUniformComponents = 1024,
				     .maxTessPatchComponents = 120,
				     .maxPatchVertices = 32,
				     .maxTessGenLevel = 64,
				     .maxViewports = 16,
				     .maxVertexAtomicCounters = 0,
				     .maxTessControlAtomicCounters = 0,
				     .maxTessEvaluationAtomicCounters = 0,
				     .maxGeometryAtomicCounters = 0,
				     .maxFragmentAtomicCounters = 8,
				     .maxCombinedAtomicCounters = 8,
				     .maxAtomicCounterBindings = 1,
				     .maxVertexAtomicCounterBuffers = 0,
				     .maxTessControlAtomicCounterBuffers = 0,
				     .maxTessEvaluationAtomicCounterBuffers = 0,
				     .maxGeometryAtomicCounterBuffers = 0,
				     .maxFragmentAtomicCounterBuffers = 1,
				     .maxCombinedAtomicCounterBuffers = 1,
				     .maxAtomicCounterBufferSize = 16384,
				     .maxTransformFeedbackBuffers = 4,
				     .maxTransformFeedbackInterleavedComponents = 64,
				     .maxCullDistances = 8,
				     .maxCombinedClipAndCullDistances = 8,
				     .maxSamples = 4,
				     .maxMeshOutputVerticesNV = 256,
				     .maxMeshOutputPrimitivesNV = 512,
				     .maxMeshWorkGroupSizeX_NV = 32,
				     .maxMeshWorkGroupSizeY_NV = 1,
				     .maxMeshWorkGroupSizeZ_NV = 1,
				     .maxTaskWorkGroupSizeX_NV = 32,
				     .maxTaskWorkGroupSizeY_NV = 1,
				     .maxTaskWorkGroupSizeZ_NV = 1,
				     .maxMeshViewCountNV = 4,
				     .limits = {
					 .nonInductiveForLoops = true,
					 .whileLoops = true,
					 .doWhileLoops = true,
					 .generalUniformIndexing = true,
					 .generalAttributeMatrixVectorIndexing = true,
					 .generalVaryingIndexing = true,
					 .generalSamplerIndexing = true,
					 .generalVariableIndexing = true,
					 .generalConstantMatrixVectorIndexing = true,
				     } };

namespace {
class ShaderCompiler final : public spirv_cross::CompilerGLSL {
public:
    using CompilerGLSL::CompilerGLSL;

    void initializePartialVaryings () {
	struct OutputWrites {
	    uint32_t allLanes;
	    uint32_t entryLanes = 0;
	    bool partialStore = false;
	};
	std::unordered_map<uint32_t, OutputWrites> outputs;
	for (const auto& resource : get_shader_resources ().stage_outputs) {
	    const auto& type = get_type (resource.type_id);
	    if (type.basetype == spirv_cross::SPIRType::Float && type.columns == 1
		&& type.array.empty () && type.vecsize > 1) {
		outputs.emplace (resource.id, OutputWrites { (1u << type.vecsize) - 1u });
	    }
	}
	if (outputs.empty ()) return;

	struct Component {
	    uint32_t output;
	    uint32_t lane;
	};
	std::unordered_map<uint32_t, Component> components;
	const auto& entry = get<spirv_cross::SPIRFunction> (ir.default_entry_point);
	for (const auto block : entry.blocks) {
	    for (const auto& instruction : get<spirv_cross::SPIRBlock> (block).ops) {
		const auto* operands = stream (instruction);
		if ((instruction.op == spv::OpAccessChain || instruction.op == spv::OpInBoundsAccessChain)
		    && instruction.length == 4 && outputs.contains (operands[2])) {
		    const auto* index = maybe_get<spirv_cross::SPIRConstant> (operands[3]);
		    const uint32_t lane = index && index->scalar () < 4 ? 1u << index->scalar () : 0;
		    components.emplace (operands[1], Component { operands[2], lane });
		} else if (instruction.op == spv::OpStore) {
		    if (const auto component = components.find (operands[0]); component != components.end ()) {
			auto& output = outputs.at (component->second.output);
			output.partialStore = true;
			if (block == entry.entry_block) output.entryLanes |= component->second.lane;
		    } else if (const auto output = outputs.find (operands[0]);
			       output != outputs.end () && block == entry.entry_block) {
			output->second.entryLanes = output->second.allLanes;
		    }
		}
	    }
	}

	// Stock supplies zero for unwritten interpolator lanes. Seed only partial
	// outputs without a complete entry-block write; later authored stores win.
	for (const auto& [id, writes] : outputs) {
	    if (!writes.partialStore || writes.entryLanes == writes.allLanes) continue;
	    auto& variable = get<spirv_cross::SPIRVariable> (id);
	    if (variable.initializer) continue;
	    const uint32_t type = get_variable_data_type_id (variable);
	    const auto zero = ir.increase_bound_by (1);
	    ir.make_constant_null (zero, type, false);
	    get<spirv_cross::SPIRVariable> (id).initializer = zero;
	}
    }

private:
    void emit_glsl_op (
        uint32_t resultType, uint32_t resultId, uint32_t opcode, const uint32_t* args, uint32_t count
    ) override {
        if (opcode != GLSLstd450FClamp || get_type (resultType).basetype != spirv_cross::SPIRType::Float
            || orderedConstantBounds (args[1], args[2])) {
            CompilerGLSL::emit_glsl_op (resultType, resultId, opcode, args, count);
            return;
        }

        // GLSL leaves reversed bounds undefined. Stock applies the lower bound first,
        // then the upper bound, independently in each lane.
        const bool forward = should_forward (args[0]) && should_forward (args[1]) && should_forward (args[2]);
        emit_op (resultType, resultId,
                 spirv_cross::join ("min(max(", to_unpacked_expression (args[0]), ", ",
                                   to_unpacked_expression (args[1]), "), ", to_unpacked_expression (args[2]), ")"),
                 forward);
        for (uint32_t operand = 0; operand < count; ++operand) {
            inherit_expression_dependencies (resultId, args[operand]);
        }
    }

    bool orderedConstantBounds (uint32_t lowerId, uint32_t upperId) const {
        const auto* lower = maybe_get<spirv_cross::SPIRConstant> (lowerId);
        const auto* upper = maybe_get<spirv_cross::SPIRConstant> (upperId);
        if (!lower || !upper || lower->specialization || upper->specialization) return false;
        for (uint32_t lane = 0; lane < lower->vector_size (); ++lane) {
            if (!(lower->scalar_f32 (0, lane) <= upper->scalar_f32 (0, lane))) return false;
        }
        return true;
    }
};

std::unique_ptr<glslang::TShader> parseTranslationStage (
    const EShLanguage stage, const char* const* source, bool& loweredScalarSwizzle
) {
    const auto makeShader = [&] {
        auto shader = std::make_unique<glslang::TShader> (stage);
        shader->setStrings (source, 1);
        shader->setEntryPoint ("main");
        shader->setEnvInput (glslang::EShSourceGlsl, stage, glslang::EShClientOpenGL, 330);
        shader->setEnvClient (glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
        shader->setEnvTarget (glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
        shader->setAutoMapLocations (true);
        shader->setAutoMapBindings (true);
        return shader;
    };
    auto shader = makeShader ();
    if (shader->parse (&BuiltInResource, 100, false, EShMsgDefault)) return shader;

    const std::string_view diagnostics = shader->getInfoLog ();
    constexpr std::string_view scalarSwizzleUnsupported =
        "'scalar swizzle' : not supported for this version or the enabled extensions";
    constexpr std::string_view wrappedSwizzle = "vector swizzle selection out of range";
    if (diagnostics.find (scalarSwizzleUnsupported) != std::string_view::npos
        && diagnostics.find (wrappedSwizzle) == std::string_view::npos) {
        auto retry = makeShader ();
        retry->setPreamble ("#extension GL_ARB_shading_language_420pack : enable\n");
        // The bundled compiler warns and wraps out-of-range selectors, including
        // scalar .yyyy. A successful retry must not rely on that recovery.
        if (retry->parse (&BuiltInResource, 100, false, EShMsgDefault)
            && std::string_view (retry->getInfoLog ()).find (wrappedSwizzle) == std::string_view::npos) {
            loweredScalarSwizzle = true;
            return retry;
        }
    }

    sLog.error (stage == EShLangVertex ? "GLSL vertex unit parsing Failed: " : "GLSL fragment unit parsing Failed: ",
                diagnostics);
    return {};
}
} // namespace

GLSLContext::GLSLContext () {
    assert (this->sInstance == nullptr);

    glslang::InitializeProcess ();
}

GLSLContext::~GLSLContext () { glslang::FinalizeProcess (); }

GLSLContext& GLSLContext::get () {
    if (sInstance == nullptr) {
	sInstance = std::make_unique<GLSLContext> ();
    }

    return *sInstance;
}

std::string GLSLContext::preprocess (const UnitType type, const std::string& source) {
    const EShLanguage stage = type == UnitType_Vertex ? EShLangVertex : EShLangFragment;
    glslang::TShader shader (stage);
    const char* text = source.c_str ();
    shader.setStrings (&text, 1);
    shader.setEnvInput (glslang::EShSourceGlsl, stage, glslang::EShClientOpenGL, 330);
    shader.setEnvClient (glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
    shader.setEnvTarget (glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
    glslang::TShader::ForbidIncluder includer;
    std::string result;
    if (!shader.preprocess (&BuiltInResource, 100, ENoProfile, false, false, EShMsgDefault, &result, includer)) {
	sLog.exception ("Cannot preprocess shader macros: ", shader.getInfoLog ());
    }
    return result;
}

std::pair<std::string, std::string> GLSLContext::toGlsl (const std::string& vertex, const std::string& fragment) {
    return toGlsl (vertex, fragment, false);
}

std::pair<std::string, std::string> GLSLContext::toGlsl (
    const std::string& vertex, const std::string& fragment, const bool flipVertexY
) {
    // The generated raster epilogue is part of the program identity. The whole
    // glslang -> SPIR-V -> SPIRV-Cross round trip is memoized; failed translations are
    // not cached so repeated attempts keep logging their cause
    std::string cacheKey;
    cacheKey.reserve (vertex.size () + fragment.size () + 32);
    const bool gaussian = fragment.find ("// Processed shader workshop/2798319181/effects/gaussian\n") != std::string::npos;
    if (gaussian) cacheKey.append ("gaussian-v2:");
    const bool lensFlare = fragment.find ("// Processed shader workshop/2487531853/effects/lens_flare_sun\n") != std::string::npos;
    if (lensFlare) cacheKey.append ("flare-v2:");
    const bool worley = vertex.find ("// LWE perspective Worley projection\n") != std::string::npos
        && fragment.find ("\n#define PERSPSWITCH 1\n") != std::string::npos
        && fragment.find ("\n#define AB_TYPECOLOR 3\n") != std::string::npos
        && fragment.find ("\n#define AA_CATEGORY 1\n") == std::string::npos;
    const bool worleyGain = worley && fragment.find ("\n#define AC_COLORMODE 0\n") != std::string::npos
        && fragment.find ("\n#define WORLEYMIX 0\n") != std::string::npos;
    if (worleyGain) cacheKey.append ("worley-gain-v1:");
    if (flipVertexY) cacheKey.append ("model-y:");
    cacheKey.append (std::to_string (vertex.size ())).push_back (':');
    cacheKey.append (vertex);
    cacheKey.push_back ('\x1F');
    cacheKey.append (fragment);

    {
	const std::lock_guard<std::mutex> lock (m_cacheMutex);
	const auto it = m_cache.find (cacheKey);

	if (it != m_cache.end ()) {
	    return it->second;
	}
    }

    std::pair<std::string, std::string> result;
    if (auto cached = ShaderDiskCache::get ().load ("glsl", cacheKey)) {
        Debug::RenderHealth::count ("shader.disk_glsl_hit");
        result = std::move (*cached);
    } else {
        Debug::RenderHealth::count ("shader.disk_glsl_miss");
	bool loweredScalarSwizzle = false;
	const char* vertexSource = vertex.c_str ();
	auto vertexShader = parseTranslationStage (EShLangVertex, &vertexSource, loweredScalarSwizzle);
	if (!vertexShader) return { "", "" };

	const char* fragmentSource = fragment.c_str ();
	auto fragmentShader = parseTranslationStage (EShLangFragment, &fragmentSource, loweredScalarSwizzle);
	if (!fragmentShader) return { "", "" };

	glslang::TProgram program;
	program.addShader (vertexShader.get ());
	program.addShader (fragmentShader.get ());

	if (!program.link (EShMsgDefault)) {
	    sLog.error ("Program Linking Failed: ", program.getInfoLog ());
	    return { "", "" };
	}

	std::vector<uint32_t> spirv;
	glslang::GlslangToSpv (*program.getIntermediate (EShLangVertex), spirv);

	ShaderCompiler vertexCompiler (spirv);
	vertexCompiler.initializePartialVaryings ();
	spirv_cross::CompilerGLSL::Options options;
	options.version = 330;
	options.es = false;
	// Sampler units are set by the renderer. Lowered scalar swizzles need
	// no 420pack feature in the GLSL 330 sent to the driver.
	options.enable_420pack_extension = !loweredScalarSwizzle;
	options.vertex.flip_vert_y = flipVertexY;
	vertexCompiler.set_common_options (options);

	spirv.clear ();
	glslang::GlslangToSpv (*program.getIntermediate (EShLangFragment), spirv);

	ShaderCompiler fragmentCompiler (spirv);
	options.version = 330;
	options.es = false;
	options.vertex.flip_vert_y = false;
	fragmentCompiler.set_common_options (options);

        auto driverFragment = fragmentCompiler.compile ();
        if (fragment.find ("// Legacy arithmetic flowimage\n") != std::string::npos) {
            preserveLayeredFlow (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic effects/waterflow\n") != std::string::npos) {
            preserveWaterFlow (driverFragment);
        } else {
            preserveFourTapFlow (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic workshop/2811235087/effects/lens_distortion\n") != std::string::npos) {
            preserveLensDistortion (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic workshop/2718465779/effects/pulse_\n") != std::string::npos) {
            preservePulsePhase (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic workshop/2798319181/effects/bokeh\n") != std::string::npos) {
            preserveBokehAverage (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic workshop/2798319181/effects/gaussian\n") != std::string::npos) {
            preservePreciseGaussian (driverFragment);
        }
        if (gaussian) preserveGaussianArithmetic (driverFragment);
        if (fragment.find ("// Processed shader effects/depthparallax\n") != std::string::npos) {
            preserveDepthProjection (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic effects/glitter_prepare\n") != std::string::npos) {
            preserveGlitterPhase (driverFragment);
        }
        if (fragment.find ("// Processed shader effects/godrays_downsample2\n") != std::string::npos) {
            preserveRayNoise (driverFragment);
        }
        if (fragment.find ("// Processed shader effects/godrays_cast\n") != std::string::npos) {
            preserveGodrayCast (driverFragment);
        }
        if (fragment.find ("staticDrops") != std::string::npos) {
            preserveDropSeed (driverFragment);
        }
        if (fragment.find ("// Processed shader workshop/3706822104/effects/raindrop_on_glass\n") != std::string::npos) {
            preserveRainGradients (driverFragment);
        }
        if (fragment.find ("// Processed shader effects/pulse\n") != std::string::npos) {
            preservePulseNoise (driverFragment);
        }
        if (fragment.find ("// Processed shader workshop/2795521260/effects/color_grading\n") != std::string::npos) {
            preserveGradeArithmetic (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic effects/foliagesway\n") != std::string::npos) {
            preserveLegacyFoliage (driverFragment);
        } else if (fragment.find ("// Processed shader effects/foliagesway\n") != std::string::npos) {
            preserveFoliageArithmetic (driverFragment);
        }
        if (fragment.find ("flowPhase") != std::string::npos) {
            preserveShakeArithmetic (driverFragment);
        }
        // Perspective image lighting uses the unrounded view direction for the
        // half vector. The two normal-map subtractions are also native MADs.
        if (fragment.find ("// Processed shader genericimage3\n") != std::string::npos
            && driverFragment.find ("vec3 normalizedViewVector = normalize(v_ViewDir.xyz);") != std::string::npos
            && driverFragment.find ("vec3 ComputePBRLight(") != std::string::npos) {
            constexpr std::string_view half = "vec3 H = normalize(V + L);";
            if (const auto at = driverFragment.find (half); at != std::string::npos)
                replaceShader5Block (driverFragment, at, half.size (),
                    "vec3 H = normalize(fma(v_ViewDir.xyz, vec3(inversesqrt(dot(v_ViewDir.xyz, v_ViewDir.xyz))), L));\n");
            rewriteArithmetic (driverFragment,
R"(    vec3 $n = vec3($xy, sqrt(clamp((1.0 - ($xy.x * $xy.x)) - ($xy.y * $xy.y), 0.0, 1.0)));)",
R"(    vec3 $n = vec3($xy, sqrt(clamp(fma(-$xy.y, $xy.y, fma(-$xy.x, $xy.x, 1.0)), 0.0, 1.0)));)");
            preserveGgxArithmetic (driverFragment, false, true);
            preserveSchlickFresnel (driverFragment);
            // The stock reflection rounds the Fresnel subtraction before multiplying.
            // The factor is nonnegative, so the upper bound keeps that rounding
            // without propagating precise into the normal and UV calculations.
            rewriteArithmetic (driverFragment,
R"(    $color = ($color * (1.0 - $fresnel)) * $reflectivity;)",
R"(    $color = ($color * min(1.0 - $fresnel, 1.0)) * $reflectivity;)");
        }
        const bool legacyModel = fragment.find ("// Processed shader generic3\n") != std::string::npos
            && driverFragment.find ("vec3 PerformLighting_Deprecated(") != std::string::npos;
        if (legacyModel || fragment.find ("// Legacy arithmetic genericimage2\n") != std::string::npos)
            preservePointLighting (driverFragment, legacyModel);
        if (legacyModel) {
            // The spotlight radius is squared before it scales the sampled cookie.
            rewriteArithmetic (driverFragment,
R"(        vec3 $dst = ((g_LSpot_Color[int($i)].xyz * $cookie) * g_LSpot_Color[int($i)].w) * g_LSpot_Color[int($i)].w;)",
R"(        vec3 $dst = (g_LSpot_Color[int($i)].xyz * $cookie) * (g_LSpot_Color[int($i)].w * g_LSpot_Color[int($i)].w);)",
                "vec3 PerformLighting_Deprecated(");
            // Stock takes the square root directly after the two fused subtractions.
            rewriteArithmetic (driverFragment,
R"(    $n.z = sqrt(clamp((1.0 - ($n.x * $n.x)) - ($n.y * $n.y), 0.0, 1.0));)",
R"(    precise float lweZ2 = max(fma(-$n.y, $n.y, fma(-$n.x, $n.x, 1.0)), 0.0);
    $n.z = sqrt(lweZ2);)", "vec3 DecompressNormal(");
            rewriteArithmetic (driverFragment,
R"(    mat3 $basis = mat3(vec3(v_Tangent), vec3(v_Bitangent), vec3(v_Normal));
    $n = $basis * $n;)",
R"(    mat3 $basis = mat3(vec3(v_Tangent), vec3(v_Bitangent), vec3(v_Normal));
    $n = fma($basis[2], vec3($n.z), fma($basis[0], vec3($n.x), $basis[1] * $n.y));)");
        }
        if (fragment.find ("// begin of include from file common_pbr_2.h") != std::string::npos) {
            // Match the row dots and signed viewport scale before filtering a shadow cascade.
            constexpr auto cascade = "vec4 CalculateProjectedCoordsCascades(";
            if (driverFragment.find (cascade) != std::string::npos) {
                rewriteArithmetic (driverFragment,
R"(    vec4 $proj = $transform * vec4($world, 1.0);)",
R"(    mat4 lweShadowRows = transpose($transform);
    vec4 lweShadowPoint = vec4($world, 1.0);
    vec4 $proj = vec4(dot(lweShadowRows[0], lweShadowPoint), dot(lweShadowRows[1], lweShadowPoint),
        dot(lweShadowRows[2], lweShadowPoint), dot(lweShadowRows[3], lweShadowPoint));)", cascade);
                rewriteArithmetic (driverFragment,
R"(    vec4 $prev = $proj;
    vec2 $uv = ($prev.xy * vec2(0.5)) + vec2(0.5);
    $proj.x = $uv.x;
    $proj.y = $uv.y;
    $proj.y = 1.0 - $proj.y;)",
R"(    $proj.xy = fma($proj.xy, vec2(0.5, -0.5), vec2(0.5));)", cascade);
            }
            // Reflective pigment models share the direct-light calculation
            // with ordinary meshes. Their reflection pass remains separate.
            const bool meshLighting = vertex.find ("lwe_ModelRows(") != std::string::npos
                && (driverFragment.find ("vec3 ApplyReflection(") == std::string::npos
                    || driverFragment.find ("g_TintPigmentation") != std::string::npos);
            preserveGgxArithmetic (driverFragment,
                meshLighting || vertex.find ("lwe_MulRows(") != std::string::npos, meshLighting);
            if (meshLighting) {
                preserveSchlickFresnel (driverFragment);
                // Both complements round before the diffuse product. Back-facing
                // tints can make Fresnel negative, as rim lighting can for metallic.
                // Bound each by 1 + abs(x) to preserve that range without propagating
                // precise into the preceding half-vector calculations.
                for (const auto entry : { "vec3 ComputePBRLightShadow(", "vec3 ComputePBRLightShadowInfinite(" })
                    rewriteArithmetic (driverFragment,
R"(    vec3 $diffuse = (vec3(1.0) - $f) * (1.0 - $metal);)",
R"(    vec3 $diffuse = min(vec3(1.0) - $f, vec3(1.0) + abs($f)) * min(1.0 - $metal, 1.0 + abs($metal));)", entry);
            }
        }
        if (fragment.find ("v_TexCoordRipple") != std::string::npos) {
            preserveRippleArithmetic (driverFragment,
                fragment.find ("// Processed shader effects/waterripple\n") != std::string::npos);
        }
        if (flipVertexY) preserveProjectedAngle (driverFragment);
        if (lensFlare) {
            preserveFlareArithmetic (driverFragment);
        }
        auto driverVertex = vertexCompiler.compile ();
        preserveArithmetic (driverVertex, driverFragment);
        if (driverFragment.find ("float lwe_FoliageDot(") != std::string::npos)
            preserveFoliageRotation (driverVertex);
        if (worley) preserveWorleyProjection (driverVertex);
        if (worleyGain) preserveWorleyGain (driverFragment);
        if (fragment.find ("// Legacy arithmetic neongrid\n") != std::string::npos) {
            // Keep the scroll fused with the grid position. A rounded 1/50
            // step changes depth and moves the projected grid between pixels.
            constexpr std::string_view scroll = "localPos.z -= (speedFrac * 2.0);";
            if (const auto at = driverVertex.find (scroll); at != std::string::npos)
                replaceShader5Block (driverVertex, at, scroll.size (),
                    "    localPos.z = fma(-fract(speed), 0.04, localPos.z);\n");
        }
        if (vertex.find ("// Legacy arithmetic dna\n") != std::string::npos) {
            preserveHelixProjection (driverVertex);
        }
        if (vertex.find ("// Legacy arithmetic curve\n") != std::string::npos) {
            preserveCurveScroll (driverVertex);
        }
        if (vertex.find ("// Legacy arithmetic composelayer\n") != std::string::npos) {
            preserveCompositionProjection (driverVertex);
        }
        // Retain the separate centering and projection steps of offset shadow quads.
        if (rewriteArithmetic (driverVertex,
R"(    vec2 $center = vec2(0.5);
    vec2 $delta = $coord - $center;
    $delta += ($offset / vec2(100.0));
    $out = $center + $delta;)",
R"(    vec2 $center = vec2(0.5);
    precise vec2 $delta = $coord - $center;
    $delta = fma($offset, vec2(0.01), $delta);
    $out = $center + $delta;)")) {
            rewriteArithmetic (driverVertex,
R"(    gl_Position = g_ModelViewProjectionMatrix * vec4(a_Position, 1.0);)",
R"(    precise vec4 lwePoint = g_ModelViewProjectionMatrix[0] * a_Position.x;
    lwePoint = fma(g_ModelViewProjectionMatrix[1], vec4(a_Position.y), lwePoint);
    lwePoint = fma(g_ModelViewProjectionMatrix[2], vec4(a_Position.z), lwePoint);
    gl_Position = lwePoint + g_ModelViewProjectionMatrix[3];)");
        }
        preserveRippleScroll (driverVertex);
        preserveIrisMotion (driverVertex);
        if (vertex.find ("// Legacy arithmetic effects/shine_cast\n") != std::string::npos) {
            preserveShineDirection (driverVertex);
        }
        if (fragment.find ("// Legacy arithmetic effects/shine_cast\n") != std::string::npos) {
            preserveShineCast (driverFragment);
        }
        if (vertex.find ("// Processed shader genericparticle\n") != std::string::npos) {
            preserveTrailArithmetic (driverVertex, driverFragment);
        }
        // D3D shares the opacity gradient across each 2x2 quad. Fine derivatives
        // can flip individual samples of the cutout, including in reflections.
        if (driverFragment.find ("lwe_SingleSampleCoverageHeight") != std::string::npos) {
            const auto direct = driverFragment.find ("fwidth(out_FragColor.w)");
            const auto width = direct == std::string::npos ? driverFragment.find ("fwidth(alpha)") : direct;
            if (width != std::string::npos) {
                driverFragment.replace (width, std::string_view ("fwidth").size (), "lweCoverageWidth");
                driverFragment.insert (driverFragment.find ('\n') + 1,
                    "#ifdef GL_ARB_derivative_control\n#extension GL_ARB_derivative_control : enable\n"
                    "#define lweCoverageWidth fwidthCoarse\n#else\n#define lweCoverageWidth fwidth\n#endif\n");
            }
        }
        if (fragment.find ("// Legacy arithmetic neongrid\n") != std::string::npos) {
            preserveGridLighting (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic effects/filmgrain\n") != std::string::npos) {
            preserveFilmGrain (driverFragment);
        } else if (fragment.find ("// Processed shader effects/filmgrain\n") != std::string::npos) {
            preserveSoftLight (driverFragment);
        }
        if (fragment.find ("// Legacy arithmetic effects/caustics\n") != std::string::npos) {
            preserveCausticsCoordinates (driverFragment);
        }
        if (vertex.find ("// Processed shader genericropeparticle\n") != std::string::npos) {
            preserveRopeCurve (driverVertex);
        }
        result = { driverVertex + "#if 0\n" + vertex + "\n#endif",
                   driverFragment + "#if 0\n" + fragment + "\n#endif" };

        ShaderDiskCache::get ().store ("glsl", cacheKey, result);
    }

    {
	const std::lock_guard<std::mutex> lock (m_cacheMutex);
	const size_t entryBytes = cacheKey.size () + result.first.size () + result.second.size ();
	if (entryBytes > GLSL_CACHE_BUDGET_BYTES) {
	    return result;
	}
	if (m_cacheBytes + entryBytes > GLSL_CACHE_BUDGET_BYTES) {
	    m_cache.clear ();
	    m_cacheBytes = 0;
	}
	if (m_cache.emplace (std::move (cacheKey), result).second) {
	    m_cacheBytes += entryBytes;
	}
    }

    return result;
}

std::unique_ptr<GLSLContext> GLSLContext::sInstance = nullptr;
