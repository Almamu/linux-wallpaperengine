#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cctype>
#include <cstdlib>
#include <regex>
#include <tuple>

#include "WallpaperEngine/Assets/AssetLocator.h"
#include "WallpaperEngine/Data/Model/UserSetting.h"
#include "WallpaperEngine/Render/Shaders/GLSLContext.h"
#include "WallpaperEngine/Render/Shaders/Shader.h"
#include "WallpaperEngine/Render/Shaders/ShaderUnit.h"
#include "WallpaperEngine/Render/Shaders/Variables/ShaderVariable.h"

using WallpaperEngine::Assets::AssetLocator;
using WallpaperEngine::Data::Model::ComboMap;
using WallpaperEngine::Data::Model::ShaderConstantMap;
using WallpaperEngine::Data::Model::TextureMap;
using WallpaperEngine::FileSystem::Container;
using WallpaperEngine::Render::Shaders::GLSLContext;
using WallpaperEngine::Render::Shaders::Shader;
using WallpaperEngine::Render::Shaders::ShaderUnit;

namespace {
constexpr auto nativeCoverageRemap =
    "out_FragColor.a=(clamp((out_FragColor.a-0.5)/max(fwidth(out_FragColor.a),0.0001)+0.5,0.0,1.0));";

std::string preprocessFragmentMain (const AssetLocator& assets, const std::string& name, const ComboMap& combos) {
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    Shader shader (assets, name, combos, overrides, textures, textures, constants);
    auto source = GLSLContext::get ().preprocess (GLSLContext::UnitType_Fragment, shader.fragment ());
    std::erase_if (source, [] (unsigned char character) { return std::isspace (character); });
    // Ignore the shared clip() helpers emitted before the fragment entry point.
    const auto main = source.find ("voidmain(");
    REQUIRE (main != std::string::npos);
    return source.substr (main);
}

std::unique_ptr<AssetLocator> shaderAssets (const std::string& header, const std::string& nestedHeader = "") {
    auto container = std::make_unique<Container> ();
    container->getVFS ().add ("shaders/test_ordering.h", header);
    if (!nestedHeader.empty ()) {
	container->getVFS ().add ("shaders/test_nested.h", nestedHeader);
    }
    return std::make_unique<AssetLocator> (std::move (container));
}

std::string
compileFragment (const std::string& header, const std::string& source, const std::string& nestedHeader = "") {
    const auto assets = shaderAssets (header, nestedHeader);
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    ShaderUnit unit (
	GLSLContext::UnitType_Fragment, "test_ordering.frag", source, *assets, constants, textures, textures, combos,
	combos
    );
    return unit.compile ();
}

std::pair<std::string, std::string>
compileLinked (const std::string& vertexSource, const std::string& fragmentSource, const ComboMap& combos) {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    ShaderUnit vertex (
	GLSLContext::UnitType_Vertex, "test_linked.vert", vertexSource, *assets, constants, textures, textures, combos,
	combos
    );
    ShaderUnit fragment (
	GLSLContext::UnitType_Fragment, "test_linked.frag", fragmentSource, *assets, constants, textures, textures,
	combos, combos
    );
    vertex.linkToUnit (&fragment);
    fragment.linkToUnit (&vertex);
    return { vertex.compile (), fragment.compile () };
}
} // namespace

TEST_CASE ("Only rad2deg scalar shader controls use degrees in scripts", "[shader][script-angle]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    const std::string source = R"(
uniform float g_Spin; // {"material":"spin","conversion":"rad2deg","default":1.0}
uniform float g_Direction; // {"material":"angle","direction":true,"default":1.0}
void main() { gl_FragColor = vec4(g_Spin + g_Direction); }
)";
    ShaderUnit unit (GLSLContext::UnitType_Fragment, "angle.frag", source, *assets, constants, textures,
                     textures, combos, combos);
    const auto& parameters = unit.getParameters ();
    REQUIRE (parameters.size () == 2);
    CHECK (parameters[0]->getFloat () == 1.0f);
    CHECK (parameters[0]->getScriptFloat () == 57.295780181884766f);
    CHECK (parameters[0]->fromScriptFloat (90.0f) == 1.5707963267948966f);
    CHECK (parameters[1]->getScriptFloat () == 1.0f);
    CHECK (parameters[1]->fromScriptFloat (90.0f) == 90.0f);
}

TEST_CASE ("shared material controls retain their stage defaults", "[shader][stage-defaults]") {
    auto container = std::make_unique<Container> ();
    container->getVFS ().add ("shaders/sway.vert", R"(
uniform float g_Phase; // {"material":"phase","default":0}
uniform float g_Power; // {"material":"power","default":1}
void main() { gl_Position = vec4(g_Power); }
)");
    container->getVFS ().add ("shaders/sway.frag", R"(
uniform float g_Phase; // {"material":"phase","default":0.5}
uniform float g_Power; // {"material":"power","default":1}
void main() { gl_FragColor = vec4(g_Power * g_Phase); }
)");
    const AssetLocator assets (std::move (container));
    const ComboMap combos;
    const TextureMap textures;
    const ShaderConstantMap constants;
    Shader shader (assets, "sway", combos, combos, textures, textures, constants);
    const auto phase = shader.findParameter ("phase");
    REQUIRE (phase.vertex);
    REQUIRE (phase.fragment);
    CHECK (phase.vertex->getFloat () == 0.0f);
    CHECK (phase.fragment->getFloat () == 0.5f);
    CHECK (phase.vertex->getName () != phase.fragment->getName ());
    CHECK_THAT (shader.fragment (), Catch::Matchers::ContainsSubstring ("g_Power * " + phase.fragment->getName ()));
    const auto power = shader.findParameter ("power");
    REQUIRE (power.vertex);
    REQUIRE (power.fragment);
    CHECK (power.vertex->getName () == power.fragment->getName ());
}

TEST_CASE ("native depth buffer sampling compiles without a comparison sampler", "[shader][backbuffer]") {
    const auto sources = compileLinked (
        "void main() { gl_Position = vec4(0.0); }",
        "uniform sampler2DBackBuffer g_Texture1; // {\"hidden\":true,\"default\":\"_rt_volumetricsBack\"}\n"
        "uniform sampler2D g_Texture3;\n"
        "void main() { gl_FragColor = texSample2DBackBuffer(g_Texture1, vec2(.25), vec2(32))"
        " + texLoad2D(g_Texture3, vec2(.25), vec2(32)); }", {}
    );
    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
    REQUIRE_FALSE (translated.second.empty ());
    CHECK_THAT (translated.second, Catch::Matchers::ContainsSubstring ("texelFetch"));
}

TEST_CASE ("trailing terminators preserve native audio sample branch selection", "[shader][audio-elif]") {
    const std::string fragment = R"(
void main() {
#if AUDIOSAMPLES == 16
    float bandWidth = 0.0625;
#elif AUDIOSAMPLES == 32;
    float bandWidth = 0.03125;
#elif AUDIOSAMPLES == 64;
    float bandWidth = 0.015625;
#endif
    gl_FragColor = vec4(bandWidth);
}
)";
    for (const auto& [samples, reciprocal] : std::map<int, std::string> {
	     { 16, "0.0625" }, { 32, "0.03125" }, { 64, "0.015625" }
	 }) {
	CAPTURE (samples);
	const auto sources = compileLinked (
	    "void main() { gl_Position = vec4(0.0); }", fragment, { { "AUDIOSAMPLES", samples } }
	);
	const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
	REQUIRE_FALSE (translated.second.empty ());
	CHECK_THAT (translated.second, Catch::Matchers::ContainsSubstring (reciprocal));
    }

    const auto control = compileLinked (
	"void main() { gl_Position = vec4(0.0); }",
	"/*\n#elif AUDIOSAMPLES == 32;\n*/\n"
	"#if 1\nvoid main() { gl_FragColor = vec4(1.0); }\n"
	"#elif AUDIOSAMPLES == 64; + 1\n#endif\n", {}
    );
    CHECK_THAT (control.second, Catch::Matchers::ContainsSubstring ("/*\n#elif AUDIOSAMPLES == 32;\n*/"));
    CHECK_THAT (control.second, Catch::Matchers::ContainsSubstring ("#elif AUDIOSAMPLES == 64; + 1"));
}

TEST_CASE ("numeric negation preserves scalar and vector shader arguments", "[shader][typed-expression]") {
    const auto sources = compileLinked (
	R"(
uniform float amount;
varying vec2 uv;
void main() {
    float selected = amount;
    bool accept = amount > 0.0;
    float choice = amount > 0.0 ? !selected : selected;
    uv = vec2(!selected, selected) + vec2(selected, !selected) + vec2(choice) + vec2(!accept, accept);
    gl_Position = vec4(0.0);
}
)",
	"varying vec2 uv;\nvoid main() { gl_FragColor = vec4(uv, 0.0, 1.0); }", {}
    );
    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
    REQUIRE_FALSE (translated.first.empty ());
    CHECK_THAT (sources.first, Catch::Matchers::ContainsSubstring ("float(selected == 0.0)"));
    CHECK_THAT (sources.first, Catch::Matchers::ContainsSubstring ("vec2(!accept, accept)"));
}

TEST_CASE ("vec2 texture-resolution division narrows both componentwise operands", "[shader][typed-expression]") {
    const auto sources = compileLinked (
	R"(
uniform vec4 g_Texture0Resolution;
uniform vec4 g_Texture1Resolution;
uniform vec2 pixelOffset;
varying vec2 uv;
void main() {
    vec2 fit = (g_Texture1Resolution - g_Texture0Resolution) * 0.5 / g_Texture0Resolution;
    vec2 delta = pixelOffset / g_Texture0Resolution;
    vec4 widthControl = g_Texture1Resolution / g_Texture0Resolution;
    uv = fit + delta + widthControl.zw;
    gl_Position = vec4(0.0);
}
)",
	"varying vec2 uv;\nvoid main() { gl_FragColor = vec4(uv, 0.0, 1.0); }", {}
    );
    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
    REQUIRE_FALSE (translated.first.empty ());
    CHECK_THAT (sources.first, Catch::Matchers::ContainsSubstring ("* 0.5) / g_Texture0Resolution.xy"));
    CHECK_THAT (sources.first, Catch::Matchers::ContainsSubstring ("g_Texture1Resolution / g_Texture0Resolution"));
}

TEST_CASE ("a scalar step sample broadcasts to both components of a vec2 edge", "[shader][typed-expression]") {
    const auto sources = compileLinked (
	"varying vec2 uv;\nvoid main() { gl_Position = vec4(0.0); uv = vec2(0.1, 2.1); }",
	R"(
varying vec2 uv;
void main() {
    vec2 gate = step(abs(floor(uv)) + 0.001, 1);
    float scalar = step(uv.x, 1.0);
    gl_FragColor = vec4(gate, scalar, 1.0);
}
)", {}
    );
    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
    REQUIRE_FALSE (translated.second.empty ());
    CHECK_THAT (sources.second, Catch::Matchers::ContainsSubstring ("step(abs(floor(uv)) + 0.001, vec2(1))"));
    CHECK_THAT (sources.second, Catch::Matchers::ContainsSubstring ("step(uv.x, 1.0)"));

    const auto custom = compileLinked (
	"void main() { gl_Position = vec4(0.0); }",
	R"(
vec2 step(vec2 edge, float sampleValue) { return edge - sampleValue; }
void main() {
    vec2 value = step(vec2(0.5), 1);
    gl_FragColor = vec4(value, 0.0, 1.0);
}
)", {}
    );
    REQUIRE_FALSE (GLSLContext::get ().toGlsl (custom.first, custom.second).second.empty ());
    CHECK_THAT (custom.second, Catch::Matchers::ContainsSubstring ("step(vec2(0.5),float( 1))"));
}

TEST_CASE ("native varying declarations ignore component suffixes", "[shader][varying-suffix]") {
    for (const std::string suffix : { "", ".xy", ".rgba" }) {
	for (const bool vertexSuffix : { false, true }) {
	    CAPTURE (suffix, vertexSuffix);
	    const auto sources = compileLinked (
		"varying vec4 v_Size" + (vertexSuffix ? suffix : "") + ";\n"
		"void main() { v_Size = vec4(0.25, 0.5, 0.75, 1.0); gl_Position = vec4(0.0); }\n",
		"// varying vec4 v_Comment.xy;\n"
		"varying vec4 v_Size" + (vertexSuffix ? "" : suffix) + ";\n"
		"void main() { gl_FragColor = v_Size; }\n", {}
	    );
	    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
	    REQUIRE_FALSE (translated.first.empty ());
	    REQUIRE_FALSE (translated.second.empty ());
	    CHECK_THAT (sources.second, Catch::Matchers::ContainsSubstring ("// varying vec4 v_Comment.xy;"));
	}
    }
}

TEST_CASE ("native RGB products truncate a wider vector before constructing RGBA", "[shader][vector-product]") {
    const std::string vertex =
	"varying lowp vec3 color;\n"
	"void main() { gl_Position = vec4(0.0); color = vec3(0.25, 0.5, 0.75); }\n";
    const std::string fragment =
	"varying lowp vec3 color;\n"
	"vec3 convertColor(vec3 color) { return abs(color); }\n"
	"uniform vec4 tint;\n"
	"void main() {\n"
	"    vec4 sampleColor = tint;\n";

    for (const std::string product : { "color * sampleColor", "sampleColor * color" }) {
	CAPTURE (product);
	const auto sources = compileLinked (
	    vertex,
	    fragment + "    gl_FragColor = vec4(" + product + ", 1.0);\n"
	    "    gl_FragColor.a = sampleColor.a;\n}\n", {}
	);
	const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
	REQUIRE_FALSE (translated.second.empty ());
	CHECK_THAT (sources.second, Catch::Matchers::ContainsSubstring ("sampleColor.xyz"));
	CHECK_THAT (sources.second, Catch::Matchers::ContainsSubstring ("sampleColor.a"));
    }

    const auto control = compileLinked (
	vertex, fragment + "    gl_FragColor = vec4(color * sampleColor.rgb, 1.0);\n}\n", {}
    );
    REQUIRE_FALSE (GLSLContext::get ().toGlsl (control.first, control.second).second.empty ());
    CHECK_THAT (control.second, Catch::Matchers::ContainsSubstring ("color * sampleColor.rgb"));

    const auto shadowed = compileLinked (
	vertex, "varying lowp vec3 color;\nuniform vec4 otherColor;\n"
	"void main() { vec3 temp = vec3(0.5), otherColor = temp; gl_FragColor = vec4(color * otherColor, 1.0); }", {}
    );
    REQUIRE_FALSE (GLSLContext::get ().toGlsl (shadowed.first, shadowed.second).second.empty ());
    CHECK_THAT (shadowed.second, Catch::Matchers::ContainsSubstring ("color * otherColor, 1.0"));
}

TEST_CASE ("varying suffix normalization preserves conditional types and expression swizzles", "[shader][varying-suffix]") {
    const std::string declarations =
        "#if SMALL\nvarying vec2 v_Size.xy;\n#else\nvarying vec4 v_Size.rgba;\n#endif\n"
        "/* varying vec4 v_Comment.xy; */\nvarying vec4 v_Offset . xy;\n";
    for (const int small : { 0, 1 }) {
	CAPTURE (small);
	const auto sources = compileLinked (
	    declarations + "void main() {\n#if SMALL\nv_Size = vec2(0.25, 0.5);\n"
	    "#else\nv_Size = vec4(0.25, 0.5, 0.75, 1.0);\n#endif\n"
	    "v_Offset = vec4(0.0, 0.0, 0.75, 1.0); gl_Position = vec4(0.0); }\n",
	    declarations + "void main() { gl_FragColor = vec4(v_Size.xy, v_Offset.zw); }\n",
	    ComboMap { { "SMALL", small } }
	);
	const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
	REQUIRE_FALSE (translated.first.empty ());
	REQUIRE_FALSE (translated.second.empty ());
	CHECK_THAT (sources.second, Catch::Matchers::ContainsSubstring ("vec4(v_Size.xy, v_Offset.zw)"));
	CHECK_THAT (sources.second, Catch::Matchers::ContainsSubstring ("/* varying vec4 v_Comment.xy; */"));
    }
}

TEST_CASE ("linked translation keys distinguish separators inside source comments", "[shader][cache-key]") {
    const std::string vertex = "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n// vertex";
    const std::string fragment = "\n#version 330\nout vec4 color;\nvoid main() { color = vec4(1.0); }\n";
    const std::string extra = "// extra comment";
    const std::string firstFragment = extra + '\x1f' + fragment;
    const std::string secondVertex = vertex + '\x1f' + extra;
    // These pairs collided when a single separator joined the two strings.
    const auto first = GLSLContext::get ().toGlsl (vertex, firstFragment);
    const auto second = GLSLContext::get ().toGlsl (secondVertex, fragment);
    REQUIRE_FALSE (first.first.empty ());
    REQUIRE_FALSE (second.first.empty ());
    CHECK (first.first.ends_with (vertex + "\n#endif"));
    CHECK (second.first.ends_with (secondVertex + "\n#endif"));
    CHECK (second.second.ends_with (fragment + "\n#endif"));
}

TEST_CASE ("native clip discards fragments with a negative component", "[shader][clip]") {
    for (const std::string type : { "float", "vec2", "vec3", "vec4" }) {
        CAPTURE (type);
        const auto sources = compileLinked (
            "void main() { gl_Position = vec4(0.0); }",
            "uniform " + type + " value;\nvoid main() { clip(value); gl_FragColor = vec4(1.0); }", {}
        );
        const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
        REQUIRE_FALSE (translated.second.empty ());
        CHECK_THAT (translated.second, Catch::Matchers::ContainsSubstring ("discard"));
        CHECK_THAT (translated.second, Catch::Matchers::ContainsSubstring (
            type == "float" ? "< 0.0" : "lessThan"));
    }
}

TEST_CASE ("normal-mapped image lighting fuses the perspective half vector", "[.][shader][image-half-vector]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const ComboMap overrides;
    const TextureMap textures;
    const ShaderConstantMap constants;
    for (int ortho : { 0, 1 }) {
        const ComboMap combos { { "SCENE_ORTHO", ortho }, { "PRELIGHTING", 1 }, { "LIGHTING", 1 },
                                { "LIGHTS_POINT", 1 }, { "NORMALMAP", 1 }, { "REFLECTION", 1 } };
        Shader shader (assets, "genericimage3", combos, overrides, textures, textures, constants);
        const auto [vertex, driver] = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
        REQUIRE_FALSE (vertex.empty ());
        CHECK ((shader.vertex ().find ("lwe_PrelightRows(vec4(localPos, 1.0), M_MDL)") != std::string::npos) == !ortho);
        CHECK ((shader.vertex ().find ("lwe_PrelightRows(vec4(worldPos), M_VP)") != std::string::npos) == !ortho);
        REQUIRE_FALSE (driver.empty ());
        CHECK ((driver.find ("normalize(fma(v_ViewDir.xyz, vec3(inversesqrt(") != std::string::npos) == !ortho);
        CHECK ((driver.find ("fma(-compressedNormal.y, compressedNormal.y") != std::string::npos) == !ortho);
        CHECK ((driver.find ("(lweSquared * lweSquared) * lweFalloff") != std::string::npos) == !ortho);
        CHECK ((driver.find ("return rSqr2 / abs((denominator * denominator)") != std::string::npos) == !ortho);
        CHECK ((driver.find ("float divisor = fma(NV, 1.0 - roughnessScaled, roughnessScaled)") != std::string::npos) == !ortho);
        CHECK ((driver.find ("min(1.0 - fresnelTerm, 1.0)") != std::string::npos) == !ortho);
    }
}

TEST_CASE ("legacy image lighting preserves point light and skinning order", "[.][shader][legacy-image-light]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    ComboMap combos { { "LIGHTING", 1 }, { "LIGHTS_POINT", 3 }, { "PRELIGHTING", 1 }, { "SKINNING", 1 },
                      { "BONECOUNT", 41 }, { "REFLECTION", 1 }, { "NORMALMAP", 1 } };
    const ComboMap overrides;
    const TextureMap textures;
    const ShaderConstantMap constants;
    auto translate = [&] {
        Shader shader (assets, "genericimage2", combos, overrides, textures, textures, constants);
        auto result = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
        REQUIRE_FALSE (result.first.empty ());
        REQUIRE_FALSE (result.second.empty ());
        return result;
    };

    const auto first = translate ();
    CHECK (translate () == first);
    const auto active = first.second.substr (0, first.second.find ("#if 0"));
    CHECK_THAT (first.first, Catch::Matchers::ContainsSubstring ("lwe_SkinRows"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("lightColor / vec3(dist2)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("abs((denominator * denominator) * 3.1415927410125732421875)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(-compressedNormal.y"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(NH * NH, fma(rSqr, rSqr, -1.0), 1.0)"));

    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("vec3 diffuse = lwe_Diffuse(F, metallic);"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("vec3(x * (x2 * x2))"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(vec3(metallic), color.xyz - f0, f0)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring (" * vec2(1.0, g_Screen.z) * 0.15;"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(v_ScreenPos.xy / vec2(v_ScreenPos.z)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("screenUV = fma(fma(tangent, vec2(normal.x), bitangent * normal.y)"));

    combos["LIGHTING"] = 0;
    const auto unlit = translate ();
    CHECK (unlit.second.find ("lwe_Diffuse") == std::string::npos);
    CHECK (unlit.first.find ("lwe_SkinRows") == std::string::npos);
    CHECK (unlit.second.find ("// Legacy arithmetic genericimage2") == std::string::npos);
}

TEST_CASE ("stock GGX uses native multiply-add order on cold and cached translations", "[.][shader][ggx]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const ComboMap combos { { "LIGHTING", 1 }, { "LIGHTS_DIRECTIONAL", 1 }, { "SCENE_ORTHO", 1 } };
    const ComboMap overrides;
    const TextureMap textures;
    const ShaderConstantMap constants;
    Shader shader (assets, "genericimage4", combos, overrides, textures, textures, constants);
    auto& context = GLSLContext::get ();
    const auto first = context.toGlsl (shader.vertex (), shader.fragment ());
    const auto second = context.toGlsl (shader.vertex (), shader.fragment ());
    REQUIRE_FALSE (first.second.empty ());
    CHECK (first.second == second.second);
    const auto active = first.second.substr (0, first.second.find ("#if 0"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("#ifdef GL_ARB_gpu_shader5"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(NH * NH, fma(rSqr, rSqr, -1.0), 1.0)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(NV, 1.0 - roughnessScaled, roughnessScaled)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("return NV / ((NV * (1.0 - roughnessScaled))"));
}

TEST_CASE ("the 24-step depth pass preserves its projected UV and interpolation", "[shader][depth-parallax]") {
    auto container = std::make_unique<Container> ();
    container->getVFS ().add ("shaders/effects/depthparallax.vert", R"(
varying vec4 v_TexCoord;
void main() { gl_Position = vec4(0.0); v_TexCoord = vec4(0.5); }
)");
    container->getVFS ().add ("shaders/effects/depthparallax.frag", R"(
varying vec4 v_TexCoord;
uniform float g_Sensitivity;
uniform vec2 g_Scale;
vec2 ParallaxMapping(vec2 texCoords, vec2 viewDir) {
#if QUALITY == 1
    float numLayers = 24.0;
#else
    float numLayers = 64.0;
#endif
    vec2 P = viewDir * g_Scale * 0.1;
    vec2 deltaTexCoords = P / numLayers;
    vec2 currentTexCoords = texCoords;
    currentTexCoords -= deltaTexCoords;
    vec2 prevTexCoords = currentTexCoords + deltaTexCoords;
    float weight = g_Sensitivity;
    vec2 finalTexCoords = prevTexCoords * weight + currentTexCoords * (1.0 - weight);
    return finalTexCoords;
}
void main() {
    float ctrlSign = step(0.0, g_Sensitivity);
    vec2 coords = mix(v_TexCoord.xy, (v_TexCoord.xy - vec2(0.5)) / (1.0 + g_Sensitivity * 0.2) + vec2(0.5), ctrlSign);
    gl_FragColor = vec4(ParallaxMapping(coords, v_TexCoord.zw), 0.0, 1.0);
}
)");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    for (int quality : { 1, 2 }) {
        const ComboMap combos { { "QUALITY", quality } };
        Shader shader (assets, "effects/depthparallax", combos, overrides, textures, textures, constants);
        const auto result = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
        const auto active = result.second.substr (0, result.second.find ("#if 0"));
        CHECK ((active.find ("precise vec2 finalTexCoords = fma(") != std::string::npos) == (quality == 1));
        CHECK ((active.find ("currentTexCoords = fma(-viewDir * g_Scale") != std::string::npos) == (quality == 1));
        CHECK ((active.find ("ctrlSign > 0.0 ? fma(") != std::string::npos) == (quality == 1));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("currentTexCoords -= deltaTexCoords;"));
    }
}

TEST_CASE ("light shaft opacity follows the rounded noise and smoothstep inputs", "[shader][ray-opacity]") {
    auto container = std::make_unique<Container> ();
    container->getVFS ().add ("shaders/effects/godrays_downsample2.vert", "void main() { gl_Position = vec4(0.0); }");
    container->getVFS ().add ("shaders/effects/godrays_downsample2.frag", R"(
uniform sampler2D g_Texture0;
uniform float g_NoiseAmount;
uniform float g_NoiseSmoothness;
void main() {
    vec4 sample = texSample2D(g_Texture0, vec2(0.5));
    float noiseSample = sample.x;
    noiseSample = mix(sample.a, sample.a * noiseSample, g_NoiseAmount);
    gl_FragColor = sample;
    gl_FragColor.a *= smoothstep(0.5 - g_NoiseSmoothness, 0.5 + g_NoiseSmoothness, noiseSample);
}
)");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    Shader shader (assets, "effects/godrays_downsample2", combos, combos, textures, textures, constants);
    const auto result = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
    const auto active = result.second.substr (0, result.second.find ("#if 0"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(_sample.w, noiseSample, -_sample.w)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(u, -2.0, 3.0)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("out_FragColor.w *= smoothstep("));
}

TEST_CASE ("pulse scales the clock before computing vertical noise motion", "[shader][pulse]") {
    auto container = std::make_unique<Container> ();
    container->getVFS ().add ("shaders/effects/pulse.vert", "void main() { gl_Position = vec4(0.0); }");
    container->getVFS ().add ("shaders/effects/pulse.frag", R"(
uniform float g_Time;
uniform float g_NoiseSpeed;
uniform sampler2D g_Texture1;
void main() {
    gl_FragColor = texSample2D(g_Texture1, vec2(g_Time, g_Time * 0.333) * g_NoiseSpeed);
}
)");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    Shader shader (assets, "effects/pulse", combos, combos, textures, textures, constants);
    const auto result = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
    const auto active = result.second.substr (0, result.second.find ("#if 0"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("precise float u = g_Time * g_NoiseSpeed;"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("texture(g_Texture1, lwe_PulseNoiseUV())"));
}

TEST_CASE ("color grading keeps saturation and vibrance interpolation together", "[shader][grade]") {
    auto container = std::make_unique<Container> ();
    container->getVFS ().add ("shaders/workshop/2795521260/effects/color_grading.vert",
        "void main() { gl_Position = vec4(0.0); }");
    container->getVFS ().add ("shaders/workshop/2795521260/effects/color_grading.frag", R"(
uniform float u_vibrance;
uniform float u_saturation;
uniform sampler2D g_Texture0;
varying vec4 v_TexCoord;
vec3 vibrance(vec3 color, float luma) {
    float color_saturation = max(color.x, max(color.y, color.z)) - min(color.x, min(color.y, color.z));
    return mix(vec3(luma), color, vec3(1.0 + (u_vibrance * (1.0 - (sign(u_vibrance) * color_saturation)))));
}
void main() {
    vec4 albedo = texSample2D(g_Texture0, v_TexCoord.xy);
    float luma = dot(albedo.rgb, vec3(0.2126, 0.7152, 0.0722));
#if CUSTOM
    albedo.rgb = mix(vec3(luma), albedo.rgb, vec3(u_saturation));
#else
    albedo.rgb = mix(vec3(luma), albedo.rgb, vec3(u_saturation + 1.0));
#endif
    gl_FragColor = vec4(vibrance(albedo.rgb, luma), albedo.a);
}
)");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    for (int custom : { 0, 1 }) {
        const ComboMap combos { { "CUSTOM", custom } };
        Shader shader (assets, "workshop/2795521260/effects/color_grading", combos, overrides,
            textures, textures, constants);
        const auto result = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
        const auto active = result.second.substr (0, result.second.find ("#if 0"));
        CHECK ((active.find ("fma(vec3(u_saturation + 1.0)") != std::string::npos) == !custom);
        CHECK ((active.find ("fma(u_vibrance, fma(") != std::string::npos) == !custom);
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("mix(vec3(luma), color"));
    }
}

TEST_CASE ("two-tap water flow keeps uncentered phases and fused sample positions", "[shader][two-tap-flow]") {
    const auto sources = compileLinked ("void main() { gl_Position = vec4(0.0); }", R"(
varying vec4 v_TexCoord;
uniform sampler2D g_Texture0;
uniform sampler2D g_Texture1;
uniform sampler2D g_Texture2;
uniform float g_FlowPhaseScale;
uniform float g_Time;
uniform float g_FlowSpeed;
uniform float g_FlowAmp;
void main() {
    float flowPhase = texSample2D(g_Texture2, v_TexCoord.xy * g_FlowPhaseScale).r - 0.5;
    vec2 flowMask = texSample2D(g_Texture1, v_TexCoord.zw).rg;
    float flowAmount = length(flowMask);
    vec2 cycles = vec2(frac(g_Time * g_FlowSpeed), frac(g_Time * g_FlowSpeed + 0.5));
    float blend = smoothstep(max(flowPhase, 0.0), min(1.0, 1.0 + flowPhase), 2.0 * abs(cycles.x - 0.5));
    vec2 flowUVOffset1 = flowMask * g_FlowAmp * 0.1 * cycles.x;
    vec2 flowUVOffset2 = flowMask * g_FlowAmp * 0.1 * cycles.y;
    vec4 albedo = texSample2D(g_Texture0, v_TexCoord.xy);
    vec4 flowAlbedo = mix(texSample2D(g_Texture0, v_TexCoord.xy + flowUVOffset1),
        texSample2D(g_Texture0, v_TexCoord.xy + flowUVOffset2), blend);
    gl_FragColor = mix(albedo, flowAlbedo, flowAmount);
}
)", {});
    for (bool legacy : { false, true }) {
        auto fragment = sources.second;
        if (legacy) fragment.insert (fragment.find ('\n') + 1, "// Legacy arithmetic effects/waterflow\n");
        const auto driver = GLSLContext::get ().toGlsl (sources.first, fragment).second;
        const auto active = driver.substr (0, driver.find ("#if 0"));
        CHECK ((active.find ("precise vec2 cycles = fract(fma(") != std::string::npos) == legacy);
        CHECK ((active.find ("fma(scale.xyxy, cycles.xxyy, v_TexCoord.xyxy)") != std::string::npos) == legacy);
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("v_TexCoord.xy + flowUVOffset1"));
    }
}

TEST_CASE ("stock ripples round displacement before masking in either sampler layout", "[shader][legacy-ripple]") {
    for (const auto& [mask, local] : { std::pair { 1, false }, std::pair { 2, false }, std::pair { 1, true } }) {
        const std::string coords = local ? "rippleCoords" : "v_TexCoordRipple";
        const std::string copy = local ? "vec4 rippleCoords = v_TexCoordRipple;" : "";
        const std::string waves = "g_Texture" + std::to_string (3 - mask);
        const std::string opacity = "g_Texture" + std::to_string (mask);
        const auto shaders = compileLinked ("void main() { gl_Position = vec4(0.0); }", R"(
uniform sampler2D g_Texture0;
uniform sampler2D g_Texture1;
uniform sampler2D g_Texture2;
uniform float g_Strength;
varying vec4 v_TexCoord;
varying vec4 v_TexCoordRipple;
void main() {
    vec2 texCoord = v_TexCoord.xy;
    float mask = texSample2D()" + opacity + R"(, v_TexCoord.zw).r;
    )" + copy + R"(
    vec3 n1 = texSample2D()" + waves + R"(, )" + coords + R"(.xy).xyz * 2.0 - 1.0;
    vec3 n2 = texSample2D()" + waves + R"(, )" + coords + R"(.zw).xyz * 2.0 - 1.0;
    vec3 normal = normalize(vec3(n1.xy + n2.xy, n1.z));
    texCoord += normal.xy * g_Strength * g_Strength * mask;
    gl_FragColor = texSample2D(g_Texture0, texCoord);
}
)", {});
        for (bool stock : { false, true }) {
            CAPTURE (mask, local, stock);
            auto fragment = shaders.second;
            if (stock) fragment.insert (fragment.find ('\n') + 1, "// Processed shader effects/waterripple\n");
            const auto driver = GLSLContext::get ().toGlsl (shaders.first, fragment);
            const auto active = driver.second.substr (0, driver.second.find ("#if 0"));
            CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("mask = texture(" + opacity + ", v_TexCoord.zw).x"));
            CHECK ((active.find ("fma(texture(" + waves + ", v_TexCoordRipple.zw)") != std::string::npos) == stock);
            CHECK ((active.find ("fma(normal.xy * (g_Strength * g_Strength), vec2(mask), texCoord)") != std::string::npos) == stock);
        }
    }
}

TEST_CASE ("legacy foliage uses the measured displacement only with its mask", "[shader][legacy-foliage]") {
    for (int mask : { 0, 1 }) {
        const auto shaders = compileLinked ("void main() { gl_Position = vec4(0.0); }", R"(
uniform sampler2D g_Texture0;
uniform sampler2D g_Texture1;
uniform sampler2D g_Texture2;
uniform float _lweFragment_g_Speed;
uniform float _lweFragment_g_Strength;
uniform float g_Time;
uniform vec2 g_Friction;
varying vec2 v_Bounds;
varying vec4 v_TexCoord;
void main() {
    vec3 noise = texSample2D(g_Texture2, v_TexCoord.xy).xyz;
    float flowPhase = noise.z * 6.28318548;
    vec2 flowColors = normalize(noise.xy);
    float time = _lweFragment_g_Speed * g_Time + flowPhase;
    float amplitude = _lweFragment_g_Strength * 0.01;
#if MASK
    amplitude *= texSample2D(g_Texture1, v_TexCoord.zw).x;
#endif
    float weight = clamp((sin(time) - v_Bounds.x) * v_Bounds.y, 0.0, 1.0);
    vec2 texCoordOffset = flowColors * (amplitude * pow(weight, g_Friction.x));
    gl_FragColor = texSample2D(g_Texture0, texCoordOffset + v_TexCoord.xy);
}
)", { { "MASK", mask } });
        for (bool legacy : { false, true }) {
            auto fragment = shaders.second;
            if (legacy) fragment.insert (fragment.find ('\n') + 1, "// Legacy arithmetic effects/foliagesway\n");
            const auto driver = GLSLContext::get ().toGlsl (shaders.first, fragment);
            const auto active = driver.second.substr (0, driver.second.find ("#if 0"));
            CHECK ((active.find ("centered + centered") != std::string::npos) == (legacy && mask));
            CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("texCoordOffset + v_TexCoord.xy"));
        }
    }
}

TEST_CASE ("foliage keeps the stock phase and multiply-add order together", "[shader][foliage]") {
    auto container = std::make_unique<Container> ();
    container->getVFS ().add ("shaders/effects/foliagesway.vert", R"(
attribute vec2 a_TexCoord;
uniform float g_Direction;
varying vec3 v_Params;
vec2 rotateVec2(vec2 v, float r) {
    vec2 cs = vec2(cos(r), sin(r));
#if EDIT_ROTATION
    return vec2(v.x, v.y * cs.x);
#else
    return vec2(v.x * cs.x - v.y * cs.y, v.x * cs.y + v.y * cs.x);
#endif
}
void main() {
    v_Params.xy = rotateVec2(a_TexCoord, g_Direction);
    v_Params.z = 1.0;
    gl_Position = vec4(a_TexCoord, 0.0, 1.0);
}
)");
    container->getVFS ().add ("shaders/effects/foliagesway.frag", R"(
uniform float _lweFragment_g_Phase;
uniform float _lweFragment_g_Speed;
uniform float g_Time;
uniform sampler2D g_Texture0;
varying vec3 v_Params;
varying vec4 v_TexCoordNoise;
varying vec4 v_TexCoord;
void main() {
    vec3 noise = v_TexCoordNoise.xyz;
    float amp = v_Params.z;
    float phase = (noise.y * 3.14159274 * 2.0 + v_Params.x * 10.0 + v_Params.y * 5.0) * _lweFragment_g_Phase;
    vec4 sines = phase + _lweFragment_g_Speed * g_Time * vec4(1.0, -0.16161616, 0.0083333, -0.00019841);
    sines = sin(sines);
#if CUSTOM
    vec4 csines = vec4(phase);
#else
    vec4 csines = 0.4 + phase + _lweFragment_g_Speed * g_Time * vec4(-0.5, 0.041666666, -0.0013888889, 0.000024801587);
#endif
    csines = sin(csines);
    vec2 texCoordOffset;
    texCoordOffset.x = v_TexCoordNoise.z * dot(sines, vec4(amp));
    texCoordOffset.y = v_TexCoordNoise.w * dot(csines, vec4(amp));
    gl_FragColor = texSample2D(g_Texture0, texCoordOffset + v_TexCoord.xy);
}
)");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    for (int edit : { 0, 1, 2 }) {
        const bool custom = edit == 1;
        const ComboMap combos { { "CUSTOM", custom }, { "EDIT_ROTATION", edit == 2 } };
        Shader shader (assets, "effects/foliagesway", combos, overrides, textures, textures, constants);
        const auto result = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
        const auto vertex = result.first.substr (0, result.first.find ("#if 0"));
        CHECK ((vertex.find ("precise float lweFoliageSine = ") != std::string::npos) == (edit == 0));
        const auto active = result.second.substr (0, result.second.find ("#if 0"));
        CHECK ((active.find ("lwe_CPhase = fma(") != std::string::npos) == !custom);
        CHECK ((active.find ("lwe_FoliageDot(csines, amp)") != std::string::npos) == !custom);
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("texCoordOffset + v_TexCoord.xy"));
    }
}

TEST_CASE ("light shafts round gain before applying it to color and opacity", "[shader][godray-gain]") {
    auto container = std::make_unique<Container> ();
    container->getVFS ().add ("shaders/effects/godrays_cast.vert", "void main() { gl_Position = vec4(0.0); }");
    container->getVFS ().add ("shaders/effects/godrays_cast.frag", R"(
uniform float g_Intensity;
#if SINGLE_COLOR
uniform vec3 g_ColorRays;
#endif
uniform sampler2D g_Texture0;
void main() {
#if SAMPLES
    const float strength = 0.06;
    const int taps = 50;
#else
    const float strength = 0.1;
    const int taps = 30;
#endif
    vec4 albedo = vec4(0.0);
    for (int i = 0; i < taps; ++i) {
        vec4 sample = texSample2D(g_Texture0, vec2(float(i)));
        albedo += sample * (i / (taps - 1.0));
    }
#if SINGLE_COLOR
    albedo.rgb *= g_ColorRays;
#endif
#if LEGACY
    gl_FragColor = g_Intensity * strength * albedo;
#else
    gl_FragColor = vec4(g_Intensity * strength * albedo.rgb, saturate(g_Intensity * strength * albedo.a));
#endif
}
)");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    for (const auto& [samples, legacy, singleColor] : {
             std::tuple { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { 0, 1, 1 }, { 1, 1, 1 }
         }) {
        CAPTURE (samples, legacy, singleColor);
        const ComboMap combos { { "SAMPLES", samples }, { "LEGACY", legacy }, { "SINGLE_COLOR", singleColor } };
        Shader shader (assets, "effects/godrays_cast", combos, overrides, textures, textures, constants);
        const auto result = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
        const auto active = result.second.substr (0, result.second.find ("#if 0"));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("albedo += _sample * lwe_RayWeights[i]"));
        const bool fused = active.find ("albedo = fma(_sample, vec4(lwe_RayWeights[i]), albedo);") != std::string::npos;
        CHECK (fused == (singleColor && !samples));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("float lwe_RayGain = (g_Intensity * "));
        if (legacy) {
            CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("vec4(albedo.rgb * lwe_RayGain, albedo.a * lwe_RayGain)"));
            continue;
        }
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("albedo.xyz * lwe_RayGain"));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("lwe_RayGain * albedo.w"));
    }
}

TEST_CASE ("eight-tap shine accumulates rounded weights on the measured revision", "[shader][shine-gain]") {
    const auto shaders = compileLinked ("void main() { gl_Position = vec4(0.0); }", R"(
uniform float g_Intensity;
uniform sampler2D g_Texture0;
void main() {
    vec4 albedo = vec4(0.0);
    for (int i = 0; i < 8; ++i) {
        vec4 sample = texSample2D(g_Texture0, vec2(float(i)));
        albedo += sample * (float(i) / 7.0);
    }
    gl_FragColor = vec4(g_Intensity * 0.375 * albedo.rgb, saturate(g_Intensity * 0.375 * albedo.a));
}
)", {});
    for (bool legacy : { false, true }) {
        auto fragment = shaders.second;
        if (legacy) fragment.insert (fragment.find ('\n') + 1, "// Legacy arithmetic effects/shine_cast\n");
        const auto result = GLSLContext::get ().toGlsl (shaders.first, fragment);
        const auto active = result.second.substr (0, result.second.find ("#if 0"));
        CHECK ((active.find ("albedo = fma(_sample, vec4(float(i) * (1.0 / 7.0)), albedo)") != std::string::npos) == legacy);
        CHECK ((active.find ("precise float gain = g_Intensity * 0.375") != std::string::npos) == legacy);
    }
}

TEST_CASE ("static drop noise rounds the X product before adding Y", "[shader][drop-seed]") {
    const std::string fragment = R"(
uniform float g_Time;
vec3 n13(float p) { return fract(vec3(p) * vec3(0.1, 0.2, 0.3)); }
float staticDrops(vec2 uv) {
    vec2 id = floor(uv);
    vec3 noise = n13(id.x * 107.45 + id.y * 3543.654);
    return noise.x;
}
float dropLayer2(vec2 uv) {
    vec2 id = floor(uv);
    return n13(id.x * 35.2 + id.y * 2376.1).y;
}
void main() { gl_FragColor = vec4(staticDrops(vec2(g_Time)) + dropLayer2(vec2(g_Time))); }
)";
    const auto shaders = compileLinked ("void main() { gl_Position = vec4(1.0); }", fragment, {});
    const auto driver = GLSLContext::get ().toGlsl (shaders.first, shaders.second);
    const auto active = driver.second.substr (0, driver.second.find ("#if 0"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(id.y, 3543.654052734375, id.x * 107.4499969482421875)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("(id.x * 107.4499969482421875) + (id.y * 3543.654052734375)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(id.y, 2376.10009765625, id.x * 35.200000762939453125)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("(id.x * 35.200000762939453125) + (id.y * 2376.10009765625)"));
}

TEST_CASE ("shake retains native phase and displaced sample rounding", "[shader][shake-uv]") {
    const std::string vertex = R"(
varying vec4 v_TexCoord;
void main() { gl_Position = vec4(0.0); v_TexCoord = vec4(0.5); }
)";
    const std::string fragment = R"(
varying vec4 v_TexCoord;
uniform sampler2D g_Texture0;
uniform float g_Speed;
uniform float g_Time;
uniform float g_Amp;
void main() {
    float flowPhase = v_TexCoord.z;
    vec2 flowMask = v_TexCoord.zw;
    float time = g_Speed * g_Time + flowPhase;
    float offset = sin(time);
    offset = offset * 0.498 + 0.5;
    vec2 texCoordOffset = offset * g_Amp * g_Amp * flowMask;
    gl_FragColor = texSample2D(g_Texture0, texCoordOffset + v_TexCoord.xy);
}
)";
    const auto sources = compileLinked (vertex, fragment, {});
    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
    const auto active = translated.second.substr (0, translated.second.find ("#if 0"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("fma(g_Speed, g_Time, flowPhase)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("offset = fma(offset,"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("offset * (g_Amp * g_Amp)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("precise vec2 result = fma(flow, vec2(factor), uv)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("texture(g_Texture0, lwe_ShakeUV)"));
    CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("((offset * g_Amp) * g_Amp)"));
}

TEST_CASE ("direct shake fuses the final sample without bypassing custom UV edits", "[shader][shake-uv]") {
    const std::string fragment = R"(
varying vec4 v_TexCoord;
uniform sampler2D g_Texture0;
uniform float g_Amp;
uniform float g_Time;
uniform float g_Speed;
void main() {
    float flowPhase = v_TexCoord.z;
    vec2 flowMask = v_TexCoord.zw;
    float time = g_Speed * g_Time + flowPhase;
    float offset = sin(time);
    vec2 texCoord = offset * g_Amp * g_Amp * flowMask + v_TexCoord.xy;
#if CUSTOM
    texCoord.x += 0.125;
#endif
    gl_FragColor = texSample2D(g_Texture0, texCoord);
}
)";
    for (int custom : { 0, 1 }) {
        const auto sources = compileLinked ("void main() { gl_Position = vec4(0.0); }", fragment, { { "CUSTOM", custom } });
        const auto driver = GLSLContext::get ().toGlsl (sources.first, sources.second).second;
        const auto active = driver.substr (0, driver.find ("#if 0"));
        CHECK ((active.find ("texture(g_Texture0, lwe_ShakeUV)") != std::string::npos) == !custom);
        CHECK ((active.find ("fma(g_Speed, g_Time, flowPhase)") != std::string::npos) == !custom);
        if (!custom) CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("vec2 lwe_ShakeUV = texCoord;"));
    }
}

TEST_CASE ("only unmasked water ripples use the direct UV multiply-add", "[shader][ripple-uv]") {
    const std::string vertex = R"(
varying vec4 v_TexCoordRipple;
void main() { gl_Position = vec4(0.0); v_TexCoordRipple = vec4(0.5); }
)";
    const std::string fragment = R"(
uniform sampler2D g_Texture2;
uniform float g_Strength;
varying vec4 v_TexCoordRipple;
void main() {
    vec2 texCoord = v_TexCoordRipple.xy;
#if MASK
    float mask = v_TexCoordRipple.z;
#else
    float mask = 1.0;
#endif
    vec3 n1 = texSample2D(g_Texture2, v_TexCoordRipple.xy).xyz * 2.0 - 1.0;
    vec3 n2 = texSample2D(g_Texture2, v_TexCoordRipple.zw).xyz * 2.0 - 1.0;
    vec3 normal = normalize(vec3(n1.xy + n2.xy, n1.z));
    texCoord += normal.xy * g_Strength * g_Strength * mask;
    gl_FragColor = vec4(texCoord, 0.0, 1.0);
}
)";
    for (int mask : { 0, 1 }) {
        const auto sources = compileLinked (vertex, fragment, { { "MASK", mask } });
        const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
        REQUIRE_FALSE (translated.second.empty ());
        const auto active = translated.second.substr (0, translated.second.find ("#if 0"));
        CHECK ((active.find ("fma(normal.xy, vec2(g_Strength * g_Strength), texCoord)") != std::string::npos)
               == (mask == 0));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("* mask)"));
    }
}

TEST_CASE ("shared-base HSL blends retain separate weights only in normal mode", "[.][shader][hsl-blend]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    container->getVFS ().add ("shaders/hsl_probe.vert", "void main() { gl_Position = vec4(0.0); }");
    container->getVFS ().add ("shaders/hsl_probe.frag", R"(
#include "common.h"
#include "common_blending.h"
uniform float u_alpha;
uniform vec3 u_channelMultiplier;
void main() {
    vec4 albedo = vec4(0.25);
    vec4 baseAlbedo = albedo;
    vec3 hsl = vec3(0.5);
    float mask = 1.0;
    float colorMultiplier = 1.0;
    albedo.rgb = mix(albedo.rgb, HSLToRGB(hsl), u_channelMultiplier * mask * u_alpha);
    albedo.rgb = ApplyBlending(BLENDMODE, baseAlbedo.rgb, albedo.rgb, colorMultiplier * mask * albedo.a * u_alpha);
    gl_FragColor = albedo;
}
)");
    const AssetLocator assets (std::move (container));
    const ComboMap luminosity { { "TOOLS", 2 }, { "BLENDMODE", 29 }, { "LINEAR", 0 } };
    const TextureMap textures;
    const ComboMap overrides;
    const ShaderConstantMap constants;
    Shader shader (assets, "hsl_probe", luminosity, overrides, textures, textures, constants);
    CHECK_THAT (shader.fragment (), Catch::Matchers::ContainsSubstring ("hsl.x - 0.6666666269302368"));
    CHECK_THAT (shader.fragment (), Catch::Matchers::ContainsSubstring ("hsl.x + 0.6666666269302368"));
    const auto glsl = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ()).second;
    CHECK_THAT (glsl, Catch::Matchers::ContainsSubstring ("precise vec3 lweDelta = BlendLuminosity"));
    for (const int mode : { 0, 1 }) {
        for (const int linear : { 0, 1 }) {
            const auto main = preprocessFragmentMain (assets, "hsl_probe",
                { { "TOOLS", 2 }, { "BLENDMODE", mode }, { "LINEAR", linear } });
            const bool folded = mode == 0 && linear == 0;
            CAPTURE (mode, linear, main);
            CHECK ((main.find ("-albedo.rgb)*(u_channelMultiplier*mask*u_alpha)") != std::string::npos) == folded);
            CHECK ((main.find ("baseAlbedo.rgb+albedo.rgb*") != std::string::npos) == folded);
            CHECK ((main.find ("ApplyBlending(") != std::string::npos) == !folded);
        }
    }
}

TEST_CASE ("directional shadows select matching cascade coordinates and atlas transforms", "[.][shader][model-cascades]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const TextureMap textures;
    const ComboMap overrides;
    const ShaderConstantMap constants;
    ComboMap combos { { "SCENE_ORTHO", 0 }, { "LIGHTING", 1 }, { "LIGHTS_DIRECTIONAL", 1 },
                      { "LIGHTS_DIRECTIONAL_SHADOW", 1 }, { "LIGHTS_DIRECTIONAL_SHADOW_MASK", 1 },
                      { "LIGHTS_SHADOW_MAPPING", 1 }, { "LIGHTS_SHADOW_MAPPING_QUALITY", 2 }, { "REVERSEDEPTH", 1 },
                      { "LIGHTS_SHADOW_FEATURES", 3 }, { WallpaperEngine::Render::Shaders::AuthoredModelClip, 1 } };
    Shader shader (assets, "generic4", combos, overrides, textures, textures, constants);
    const auto fragment = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ()).second;
    REQUIRE (fragment.find ("CalculateProjectedCoordsCascades(") != std::string::npos);
    CHECK (fragment.find ("fma(diffuse * albedo, vec3(0.31830987334251404), specular * specularTint)") != std::string::npos);
    CHECK (fragment.find ("(lweSquared * lweSquared) * lweFalloff") != std::string::npos);
    CHECK (fragment.find ("dot(lweShadowRows[0], lweShadowPoint)") != std::string::npos);
    CHECK (fragment.find ("fma(proj.xy, vec2(0.5, -0.5), vec2(0.5))") != std::string::npos);
    CHECK (fragment.find ("mix(g_LFeature_ShadowProjectionTransform") == std::string::npos);
    CHECK (fragment.find ("if (projectedCoords1.w > 0.5)") != std::string::npos);
    CHECK (fragment.find ("if (projectedCoords2.w > 0.5)") != std::string::npos);
}

TEST_CASE ("stock perspective models square diffuse attenuation before applying light", "[.][shader][model-light]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const TextureMap textures;
    const ComboMap overrides;
    const ShaderConstantMap constants;
    for (const int ortho : { 0, 1, 0 }) {
        for (const bool model : { false, true }) {
            CAPTURE (ortho, model);
            ComboMap combos { { "SCENE_ORTHO", ortho } };
            if (model) combos.emplace (WallpaperEngine::Render::Shaders::AuthoredModelClip, 1);
            Shader shader (assets, "generic2", combos, overrides, textures, textures, constants);
            const auto& source = shader.fragment ();
            const bool squared = model && !ortho;
            CHECK ((source.find ("(saturate(lightDot) + rim) * (lightAttn * lightAttn);") != std::string::npos) == squared);
            CHECK ((source.find ("(saturate(lightDot) + rim) * lightAttn * lightAttn;") != std::string::npos) == !squared);
        }
    }
}

TEST_CASE ("orthographic legacy models keep layer parallax in the view transform", "[.][shader][model-view]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const TextureMap textures;
    const ComboMap overrides;
    const ShaderConstantMap constants;
    for (const int canvas : { 0, 1 }) {
        const ComboMap combos { { "SCENE_ORTHO", 1 }, { "LWE_REFLECTED_AMBIENT_Y", canvas } };
        Shader shader (assets, "generic2", combos, overrides, textures, textures, constants);
        const auto& source = shader.vertex ();
        CHECK ((source.find ("rasterModel[3].xyz -= lwe_CanvasParallax") != std::string::npos) == bool (canvas));
        CHECK ((source.find ("rasterVP[3] += g_ViewProjectionMatrix") != std::string::npos) == bool (canvas));
        const auto frag = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ()).second;
        CHECK ((frag.find ("clamp(1.0 - dot(normal, viewDir)") != std::string::npos) == bool (canvas));
        CHECK ((shader.fragment ().find ("(saturate(lightDot) + rim) * (lightAttn * lightAttn);")
                != std::string::npos) == bool (canvas));
    }
}

TEST_CASE ("stock orthographic models use the projected position for the view vector", "[.][shader][model-view]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const TextureMap textures;
    const ComboMap overrides;
    const ShaderConstantMap constants;
    for (const int reflected : { 0, 1 }) {
	const ComboMap combos { { "LWE_REFLECTED_AMBIENT_Y", reflected } };
	Shader shader (assets, "generic4", combos, overrides, textures, textures, constants);
	const auto& source = shader.vertex ();
	CHECK ((source.find ("(g_EyePosition + lwe_CanvasOffset) - rasterWorld.xyz") != std::string::npos) == (reflected == 1));
	CHECK_THAT (source, Catch::Matchers::ContainsSubstring ("v_ViewDir.w = worldPos.y"));
    }
}

TEST_CASE ("Shared model alpha coverage uses the same quad derivative as inline coverage", "[.][shader][model-a2c]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");

    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const TextureMap textures;
    const ShaderConstantMap constants;
    for (const char* name : { "foliage4", "chroma4" }) {
        for (const int coverage : { 0, 1 }) {
            CAPTURE (name, coverage);
            const ComboMap combos { { "ALPHATOCOVERAGE", coverage } }, overrides;
            Shader shader (assets, name, combos, overrides, textures, textures, constants);
            const auto driver = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ()).second;
            // The driver text keeps a disabled copy of the original shader for diagnostics.
            const auto active = driver.substr (0, driver.find ("#if 0"));
            REQUIRE_FALSE (active.empty ());
            CHECK ((active.find ("lwe_SingleSampleCoverageHeight") != std::string::npos) == (coverage == 1));
            CHECK ((active.find ("lweCoverageWidth(alpha)") != std::string::npos) == (coverage == 1));
            CHECK ((active.find ("#define lweCoverageWidth fwidthCoarse") != std::string::npos) == (coverage == 1));
        }
    }
}

TEST_CASE ("stock generic4 selects its coverage fallback at draw time", "[.][shader][generic4-a2c]") {
    // The production compatibility rule recognizes the original fragment by its full contents.
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory from Steam build 23967692");

    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));

    for (const int coverage : { 0, 1 }) {
        CAPTURE (coverage);
        const auto fragment = preprocessFragmentMain (assets, "generic4", { { "ALPHATOCOVERAGE", coverage } });
        CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("out_FragColor=albedo;"));
        CHECK ((fragment.find (nativeCoverageRemap) != std::string::npos) == (coverage == 1));
        for (const char* fallback : {
            "if(lwe_SingleSampleCoverageHeight!=0){",
            "if(lwe_SingleSampleCoverageHeight>0){coveragePixel.y=lwe_SingleSampleCoverageHeight-1-coveragePixel.y;}",
            "vec4coverageThresholds=lwe_CoverageUnorm8!=0"
            "?vec4(0.12353515625,0.625732421875,0.876708984375,0.37451171875)"
            ":vec4(0.125,0.625,0.875,0.375);",
            "2*(coveragePixel.y&1)+(coveragePixel.x&1)",
            "if(out_FragColor.a<coverageThresholds[coveragePhase])discard;"
        }) {
            CAPTURE (fallback);
            CHECK ((fragment.find (fallback) != std::string::npos) == (coverage == 1));
        }
        const ComboMap combos { { "ALPHATOCOVERAGE", coverage } }, overrides;
        const TextureMap textures;
        const ShaderConstantMap constants;
        Shader shader (assets, "generic4", combos, overrides, textures, textures, constants);
        const auto driver = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ()).second;
        REQUIRE_FALSE (driver.empty ());
        CHECK ((driver.find ("lweCoverageWidth(out_FragColor.w)") != std::string::npos) == (coverage == 1));
        CHECK ((driver.find ("#define lweCoverageWidth fwidthCoarse") != std::string::npos) == (coverage == 1));
        CHECK ((driver.find ("#define lweCoverageWidth fwidth\n") != std::string::npos) == (coverage == 1));
        CHECK_THAT (fragment, !Catch::Matchers::ContainsSubstring ("if(out_FragColor.a<0.5)discard;"));
    }
}

TEST_CASE ("custom generic4 and other shaders retain authored coverage and alpha-test cutoffs", "[shader][generic4-a2c]") {
    const std::string source = R"(
uniform vec4 g_TestAlbedo;
void main() {
    vec4 albedo = g_TestAlbedo;
#if ALPHATEST
    if (albedo.a < 0.25) discard;
#endif
	gl_FragColor = albedo;
#if ALPHATOCOVERAGE
	gl_FragColor.a = saturate((gl_FragColor.a - 0.5) / max(fwidth(gl_FragColor.a), 0.0001) + 0.5);
#if GLSL
	if (gl_FragColor.a < 0.5) discard;
#endif
#endif
}
)";
    auto container = std::make_unique<Container> ();
    for (const std::string name : { "generic4", "custom-a2c" }) {
        container->getVFS ().add ("shaders/" + name + ".vert", "void main() { gl_Position = vec4(0.0); }");
        container->getVFS ().add ("shaders/" + name + ".frag", source);
    }
    const AssetLocator assets (std::move (container));

    for (const std::string name : { "generic4", "custom-a2c" }) {
        for (const int alphaTest : { 0, 1 }) {
            CAPTURE (name, alphaTest);
            const ComboMap combos { { "ALPHATOCOVERAGE", 1 }, { "ALPHATEST", alphaTest } };
            const auto fragment = preprocessFragmentMain (assets, name, combos);
            CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring (nativeCoverageRemap));
            CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("if(out_FragColor.a<0.5)discard;"));
            CHECK_THAT (fragment, !Catch::Matchers::ContainsSubstring ("lwe_SingleSampleCoverageHeight"));
            CHECK ((fragment.find ("if(albedo.a<0.25)discard;") != std::string::npos) == (alphaTest == 1));
        }
    }
}

TEST_CASE ("planar projection correction follows each linked texture slot", "[shader][planar-reflection]") {
    const std::string vertex = R"(
varying vec3 v_ScreenPos;
void main() { gl_Position = vec4(0.0, 0.0, 0.5, 1.0); v_ScreenPos = gl_Position.xyw; }
)";
    const std::string fragment = R"(
varying vec3 v_ScreenPos;
uniform sampler2D g_Texture1;
uniform sampler2D g_Texture2;
uniform vec2 g_Offset;
#define ReflectionSampler g_Texture1
#define OtherSampler g_Texture2
vec4 rawSample() {
    vec2 ambiguousUV = g_Offset;
    return texSample2D(g_Texture1, ambiguousUV);
}
void mutate(inout vec2 uv) { uv = vec2(0.2, 0.7); }
void main() {
    vec2 projectedUV = (v_ScreenPos.xy / v_ScreenPos.z) * 0.5 + 0.5;
#ifdef HLSL_SM30
    projectedUV += g_Offset;
#endif
    vec2 ambiguousUV = (v_ScreenPos.xy / v_ScreenPos.z) * 0.5 + 0.5;
    vec2 reassignedUV = (v_ScreenPos.xy / v_ScreenPos.z) * 0.5 + 0.5;
    reassignedUV = g_Offset;
    vec2 escapedUV = (v_ScreenPos.xy / v_ScreenPos.z) * 0.5 + 0.5;
    mutate(escapedUV);
    gl_FragColor = texSample2D(ReflectionSampler, vec2(projectedUV.x, 1.0 - projectedUV.y) + g_Offset)
        + texSample2DLod(OtherSampler, projectedUV, 0.0) + texSample2D(g_Texture1, g_Offset)
        + texSample2D(g_Texture2, ambiguousUV) + texSample2D(g_Texture1, reassignedUV)
        + texSample2D(g_Texture1, escapedUV) + rawSample();
}
)";
    CHECK_THAT (compileLinked (vertex, fragment, {}).second,
        !Catch::Matchers::ContainsSubstring ("lwe_LegacyProjectedUV"));
    for (const bool wide : { false, true }) {
        CAPTURE (wide);
        const auto widen = [wide] (std::string source) {
            if (!wide) return source;
            source = std::regex_replace (source, std::regex ("vec3 v_ScreenPos"), "vec4 v_ScreenPos");
            return std::regex_replace (source, std::regex ("gl_Position\\.xyw;"), "vec4(gl_Position.xyw, 0.0);");
        };
        const auto [v, f] = compileLinked (widen (vertex), widen (fragment), { { "LWE_LEGACY_REFLECTION_UV", 1 } });
        auto preprocessed = GLSLContext::get ().preprocess (GLSLContext::UnitType_Fragment, f);
        std::erase_if (preprocessed, [] (unsigned char character) { return std::isspace (character); });
        CHECK_THAT (preprocessed, Catch::Matchers::ContainsSubstring ("int(1)).x,1.0-lwe_LegacyProjectedUV"));
        CHECK_THAT (preprocessed, Catch::Matchers::ContainsSubstring ("int(1)).y)+g_Offset"));
        CHECK_THAT (preprocessed, Catch::Matchers::ContainsSubstring ("int(2)),0.0"));
        CHECK_THAT (preprocessed, Catch::Matchers::ContainsSubstring ("texture(g_Texture1,g_Offset)"));
        CHECK_THAT (preprocessed, Catch::Matchers::ContainsSubstring ("texture(g_Texture2,ambiguousUV)"));
        CHECK_THAT (preprocessed, Catch::Matchers::ContainsSubstring ("texture(g_Texture1,reassignedUV)"));
        CHECK_THAT (preprocessed, Catch::Matchers::ContainsSubstring ("texture(g_Texture1,escapedUV)"));
        CHECK_FALSE (GLSLContext::get ().toGlsl (v, f).second.empty ());
    }
}

TEST_CASE ("statement macros expand before numeric shader conversions", "[shader][statement-macro]") {
    for (const std::string expression : { "mask", "MASK_ALIAS", "GET_MASK()" }) {
	std::string firstVariant;
	for (const int masked : { 0, 1, 0 }) {
	    CAPTURE (expression, masked);
	    const std::string source =
		"#if MASK\nfloat mask = 0.25;\n#else\n#define mask 1.0;\n#endif\n"
		"#define MASK_ALIAS mask\n#define GET_MASK() MASK_ALIAS\n"
		"#define SET_RED() color.r = 0.2;\n"
		"#define SCALE 1.0\n#define SCALE 0.75\n"
		"void main() {\nvec4 color = vec4(0.0);\n"
		"float opacity = SCALE * " + expression + ";\n"
		"float narrowed = vec2(0.2, 0.8);\n"
		"#if MASK\nvec3 widened = mask;\n#else\nvec3 widened = vec3(1.0);\nmask\n#endif\n"
		"SET_RED()\ngl_FragColor = vec4(opacity, widened.x, color.r + narrowed, 1.0);\n}\n";
	    const auto compiled = compileLinked (
		"void main() { gl_Position = vec4(0.0); }\n", source, ComboMap { { "MASK", masked } }
	    );
	    const auto translated = GLSLContext::get ().toGlsl (compiled.first, compiled.second);
	    REQUIRE_FALSE (translated.first.empty ());
	    REQUIRE_FALSE (translated.second.empty ());
	    if (firstVariant.empty ()) firstVariant = translated.second;
	    else if (masked) CHECK (translated.second != firstVariant);
	    else CHECK (translated.second == firstVariant);
	}
    }
}

TEST_CASE ("failed macro preprocessing never caches an incomplete shader", "[shader][statement-macro-error]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    ShaderUnit unit (
	GLSLContext::UnitType_Fragment, "macro_error.frag",
	"#define TERMINATED 1.0;\n#error deliberate\nvoid main() { gl_FragColor = vec4(1.0); }\n",
	*assets, constants, textures, textures, combos, combos
    );
    CHECK_THROWS (unit.compile ());
    CHECK_THROWS (unit.compile ());
}

TEST_CASE ("shader text scans distinguish changed source at the same filename", "[shader][scan-cache]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    // Reuse both changed and unchanged source, including a negative macro scan.
    for (const bool terminated : { false, true, false, true }) {
        CAPTURE (terminated);
        const std::string source =
            "// input output and #define IGNORED 1.0; stay comments\n"
            "/*\n#define ALSO_IGNORED 1.0;\n*/\n"
            "uniform float output; // {\"material\":\"input\",\"default\":0.5}\n"
            "#define VALUE 0.25" + std::string (terminated ? ";\n" : "\n") +
            "void main() { float input = VALUE; gl_FragColor = vec4(input * output); }\n";
        ShaderUnit unit (
            GLSLContext::UnitType_Fragment, "scan_cache.frag", source, *assets, constants, textures,
            textures, combos, combos
        );
        const auto& parameters = unit.getParameters ();
        REQUIRE (parameters.size () == 1);
        CHECK (parameters[0]->getName () == "_lweReserved_output");
        CHECK (parameters[0]->getIdentifierName () == "input");
        CHECK (parameters[0]->getFloat () == 0.5f);
        const auto fragment = unit.compile ();
        if (terminated) {
            CHECK (fragment.find ("#define VALUE") == std::string::npos);
        } else {
            CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("#define VALUE 0.25\n"));
            CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("#define ALSO_IGNORED 1.0;"));
            CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("\"material\":\"input\""));
        }
        const auto translated = GLSLContext::get ().toGlsl (
            "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment
        );
        CHECK_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("reserved identifier scans preserve tokens and quoted metadata on reuse", "[shader][scan-cache]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    for (const std::string name : { "input", "inputValue", "output", "output_2", "input" }) {
        CAPTURE (name);
        const bool reserved = name == "input" || name == "output";
        const std::string source = "uniform float " + name +
            "; // {\"material\":\"output\",\"default\":0.75}\n"
            "#if 0\n\"input \\\" output\"\n'input'\n#endif\n"
            "void main() { gl_FragColor = vec4(" + name + "); }\n";
        ShaderUnit unit (
            GLSLContext::UnitType_Fragment, "reserved_cache.frag", source, *assets, constants,
            textures, textures, combos, combos
        );
        REQUIRE (unit.getParameters ().size () == 1);
        CHECK (unit.getParameters ()[0]->getName () == (reserved ? "_lweReserved_" + name : name));
        CHECK (unit.getParameters ()[0]->getIdentifierName () == "output");
        const auto fragment = unit.compile ();
        CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("\"input \\\" output\""));
        CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("'input'"));
    }
}

TEST_CASE ("audio bar circle masks preserve integer and antialiased amplitudes", "[shader][audio-bar-mask]") {
    for (const int antialias : { 0, 1 }) {
	DYNAMIC_SECTION ("antialias " << antialias) {
	    const auto sources = compileLinked (
		"void main() { gl_Position = vec4(0.0); }",
		"uniform vec2 shapeCoord;\nuniform float startAngle;\nuniform float endAngle;\n"
		"void main() {\n#if ANTIALIAS\nfloat bar = 0.375;\n#else\nint bar = 1;\n#endif\n"
		// Simple Audio Bars uses a boolean semicircle mask with both numeric types.
		"bar *= shapeCoord.x > 0.0 && shapeCoord.x * sign(endAngle - startAngle) < 1.0;\n"
		"gl_FragColor = vec4(bar);\n}", ComboMap { { "ANTIALIAS", antialias } }
	    );
	    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
	    REQUIRE_FALSE (translated.second.empty ());
	    CHECK_THAT (translated.second, Catch::Matchers::ContainsSubstring ("&&"));
	    if (antialias) CHECK_THAT (translated.second, Catch::Matchers::ContainsSubstring ("0.375"));
	}
    }
}

TEST_CASE ("scalar swizzles lower to GLSL 330 constructors", "[shader][scalar-swizzle]") {
    const std::string vertex = "#version 330\n"
        "uniform float vertexTone;\nout vec4 v_Tone;\n"
        "void main() { gl_Position = vec4(0.0); v_Tone = vertexTone.xxxx; }\n";
    const std::string fragment = "#version 330\n"
        "uniform float gammaValue;\nuniform sampler2D g_Texture1;\nin vec4 v_Tone;\nout vec4 outColor;\n"
        "void main() { float g = gammaValue; outColor = texture(g_Texture1, vec2(0.0)).wzyx * g.xxxx + v_Tone; }\n";
    const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
    REQUIRE_FALSE (translated.first.empty ());
    REQUIRE_FALSE (translated.second.empty ());
    const auto activeVertex = translated.first.substr (0, translated.first.find ("#if 0\n"));
    const auto activeFragment = translated.second.substr (0, translated.second.find ("#if 0\n"));
    CHECK_THAT (activeVertex, Catch::Matchers::ContainsSubstring ("vec4(vertexTone)"));
    CHECK_THAT (activeFragment, Catch::Matchers::ContainsSubstring ("vec4(g)"));
    CHECK_THAT (activeFragment, Catch::Matchers::ContainsSubstring (".wzyx"));
    CHECK_THAT (activeFragment, !Catch::Matchers::ContainsSubstring ("420pack"));
    CHECK_THAT (activeFragment, !Catch::Matchers::ContainsSubstring ("layout(binding"));
}

TEST_CASE ("scalar swizzle fallback refuses wrapped selectors", "[shader][scalar-swizzle]") {
    const std::string vertex = "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n";
    const auto fragment = [] (std::string_view source) {
        return "#version 330\nuniform float scalarColor;\nuniform vec2 pairColor;\nout vec4 outColor;\n"
            "void main() { outColor = " + std::string (source) + "; }\n";
    };
    auto& compiler = GLSLContext::get ();
    CHECK (compiler.toGlsl (vertex, fragment ("scalarColor.yyyy")).second.empty ());
    CHECK (compiler.toGlsl (vertex, fragment ("scalarColor.xxxx + scalarColor.yyyy")).second.empty ());
    CHECK (compiler.toGlsl (vertex, fragment ("scalarColor.xxxx + vec4(pairColor.zw, 0.0, 1.0)")).second.empty ());
    CHECK_FALSE (compiler.toGlsl (vertex, fragment ("vec4(scalarColor) + vec4(pairColor.zw, 0.0, 1.0)")).second.empty ());
}

TEST_CASE ("shader parameter declarations accept aligned whitespace", "[shader][parameter][regression]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    for (const std::string declaration : { "uniform vec3 u_Color", "uniform vec3  u_Color",
					  "uniform vec3\tu_Color", "uniform\tvec3\tu_Color",
					  "\tuniform \tvec3 \t u_Color \t ", "uniform highp vec3 u_Color" }) {
	DYNAMIC_SECTION (declaration) {
	    // Misty Sea aligns its six color declarations with two spaces after vec3.
	    const std::string source
		= declaration + "; // {\"material\":\"color\",\"default\":\"0.25 0.5 0.75\"}\n"
		  "void main() { gl_FragColor = vec4(u_Color, 1.0); }\n";
	    ShaderUnit unit (
		GLSLContext::UnitType_Fragment, "aligned_parameters.frag", source, *assets, constants, textures,
		textures, combos, combos
	    );
	    const auto& parameters = unit.getParameters ();
	    REQUIRE (parameters.size () == 1);
	    CHECK (parameters[0]->getName () == "u_Color");
	    CHECK (parameters[0]->getIdentifierName () == "color");
	    CHECK (parameters[0]->getVec3 () == glm::vec3 (0.25f, 0.5f, 0.75f));
	    const auto translated = GLSLContext::get ().toGlsl (
		"#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", unit.compile ()
	    );
	    CHECK_FALSE (translated.second.empty ());
	}
    }
}

TEST_CASE ("shader parameter annotations accept optional whitespace after the comment delimiter",
           "[shader][parameter][compact-comments]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    for (const std::string space : { "", " ", "\t", " \t  " }) {
        CAPTURE (space);
        const std::string source =
            "    uniform float u_Opacity; //" + space + "{\"material\":\"Alpha\",\"default\":0.3}\n"
            "uniform float u_Prose; // Authored example {\"material\":\"Prose\",\"default\":0.5}\n"
            "// uniform float u_Removed; //{\"material\":\"Removed\",\"default\":0.7}\n"
            "void main() { gl_FragColor = vec4(u_Opacity); }\n";
        ShaderUnit unit (
            GLSLContext::UnitType_Fragment, "compact_comments.frag", source, *assets, constants, textures,
            textures, combos, combos
        );
        const auto& parameters = unit.getParameters ();
        CHECK (parameters.size () == 1);
        if (parameters.size () == 1) {
            CHECK (parameters[0]->getName () == "u_Opacity");
            CHECK (parameters[0]->getIdentifierName () == "Alpha");
            CHECK (parameters[0]->getFloat () == 0.3f);
        }
    }
}

TEST_CASE ("engine-bound texture resolutions accept resolution metadata", "[shader][parameter][regression]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    for (const std::string name : { "g_Texture0Resolution", "g_Texture9Resolution" }) {
        CAPTURE (name);
        const std::string source =
            "uniform vec4 " + name + "; // {\"type\":\"resolution\"}\n"
            "uniform float u_Width; // {\"material\":\"Width\",\"default\":3}\n"
            "void main() { gl_FragColor = vec4(u_Width / " + name + ".y); }\n";
        ShaderUnit unit (
            GLSLContext::UnitType_Fragment, "texture_resolution.frag", source, *assets, constants, textures,
            textures, combos, combos
        );
        const auto& parameters = unit.getParameters ();
        REQUIRE (parameters.size () == 1);
        CHECK (parameters[0]->getIdentifierName () == "Width");
        CHECK (parameters[0]->getFloat () == 3.0f);
        const auto translated = GLSLContext::get ().toGlsl (
            "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", unit.compile ()
        );
        CHECK_THAT (translated.second, Catch::Matchers::ContainsSubstring (name));
    }
}

TEST_CASE ("resolution metadata keeps validation for other uniforms", "[shader][parameter][regression]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    for (const std::string declaration : {
             "vec3 g_Texture0Resolution; // {\"type\":\"resolution\"}",
             "vec4 g_Texture10Resolution; // {\"type\":\"resolution\"}",
             "vec4 u_Resolution; // {\"type\":\"resolution\"}",
             "vec4 g_Texture0Resolution; // {\"type\":\"color\"}",
             "vec4 g_Texture0Resolution; // {\"type\":\"resolution\",\"combo\":\"FEATURE\"}",
             "vec4 g_Texture0Resolution; // {\"type\":\"resolution\",\"material\":\"Width\"}",
             "float u_Width; // {\"material\":\"Width\"}",
         }) {
        CAPTURE (declaration);
        const std::string source = "uniform " + declaration + "\nvoid main() { gl_FragColor = vec4(1.0); }\n";
        CHECK_THROWS (ShaderUnit (
            GLSLContext::UnitType_Fragment, "invalid_resolution.frag", source, *assets, constants, textures,
            textures, combos, combos
        ));
    }
}

TEST_CASE ("vector shader defaults accept numbers without dropping the layer", "[shader][parameter][regression]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    for (const std::string value : { "0", "0.375", "-2" }) {
	CAPTURE (value);
	// Deformer Simulation on 3761619125 declares a numeric vec2 default
	// inside an inactive option. Metadata is still read before preprocessing.
	const std::string source
	    = "#if 0\nuniform vec2 u_Pos; // {\"material\":\"pos\",\"default\":" + value + "}\n#endif\n"
	      "uniform vec3 u_Color; // {\"material\":\"color\",\"default\":" + value + "}\n"
	      "uniform vec4 u_Depth; // {\"material\":\"depth\",\"default\":" + value + "}\n"
	      "uniform vec4 u_Components; // {\"material\":\"components\",\"default\":\"0.5 1 2 3\"}\n"
	      "void main() { gl_FragColor = vec4(u_Color, 1.0) * u_Depth * u_Components; }\n";
	ShaderUnit unit (
	    GLSLContext::UnitType_Fragment, "vector_defaults.frag", source, *assets, constants, textures, textures,
	    combos, combos
	);
	const auto& parameters = unit.getParameters ();
	REQUIRE (parameters.size () == 4);
	CHECK (parameters[0]->getIdentifierName () == "pos");
	CHECK (parameters[0]->getVec2 () == glm::vec2 (std::stof (value)));
	CHECK (parameters[1]->getVec3 () == glm::vec3 (std::stof (value)));
	CHECK (parameters[2]->getVec4 () == glm::vec4 (std::stof (value)));
	CHECK (parameters[3]->getVec4 () == glm::vec4 (0.5f, 1.0f, 2.0f, 3.0f));
	const auto translated = GLSLContext::get ().toGlsl (
	    "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", unit.compile ()
	);
	CHECK_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("shader vector defaults accept comma separated components", "[shader][parameter][regression]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos;
    // Rain Drop on Glass (3755078205) uses comma-separated color defaults.
    // Metadata must load even when the effect supplies its own color values.
    ShaderUnit unit (
	GLSLContext::UnitType_Fragment, "rain_defaults.frag",
	"uniform vec2 u_Pos; // {\"material\":\"pos\",\"default\":\"0.10, 0.11\"}\n"
	"uniform vec3 u_Color; // {\"material\":\"color\",\"default\":\"0.10,0.11,0.12\"}\n"
	"uniform vec4 u_Depth; // {\"material\":\"depth\",\"default\":\"0.10 , 0.11 ,0.12, 0.13\"}\n"
	"void main() { gl_FragColor = vec4(u_Pos, u_Color.x, 1.0) * u_Depth; }\n",
	*assets, constants, textures, textures, combos, combos
    );
    const auto& parameters = unit.getParameters ();
    REQUIRE (parameters.size () == 3);
    CHECK (parameters[0]->getVec2 () == glm::vec2 (0.10f, 0.11f));
    CHECK (parameters[1]->getVec3 () == glm::vec3 (0.10f, 0.11f, 0.12f));
    CHECK (parameters[2]->getVec4 () == glm::vec4 (0.10f, 0.11f, 0.12f, 0.13f));
    const auto translated = GLSLContext::get ().toGlsl (
	"#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", unit.compile ()
    );
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("legacy shaders can use GLSL reserved input and output identifiers", "[shader][regression]") {
    const auto fragment = compileFragment (
	"", "// input and output in comments stay intact\n"
	"uniform float output; // {\"material\":\"input\",\"default\":0.5}\n"
	"#define COLOR(input) ((input) * output)\n"
	"vec4 blend(vec4 input) { return COLOR(input); }\n"
	"void main() { vec4 input = vec4(1.0); gl_FragColor = blend(input); }\n"
    );
    CHECK (fragment.find ("// input and output in comments stay intact") != std::string::npos);
    CHECK (fragment.find ("\"material\":\"input\"") != std::string::npos);
    const auto translated = GLSLContext::get ().toGlsl (
	"#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment
    );
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("continued shader lines are joined before metadata and GLSL parsing", "[shader][continuation]") {
    for (const std::string newline : { "\n", "\r\n" }) {
	const std::string continued = "\\" + newline;
	const auto fragment = compileFragment (
	    "#define INCLUDED_VALUE (1 " + continued + "+ 2)\n",
	    "#include \"test_ordering.h\"\n"
	    "// continued comment " + continued + "#include \"does_not_exist.h\"\n"
	    "#define COMBINED to" + continued + "ken\n"
	    "#if INCLUDED_VALUE != 3\n#error broken macro continuation\n#endif\n"
	    "uniform vec2 u_Pos; // {\"material\":\"pos\", " + continued + "\"default\":\"0 0\"}\n"
	    "void main() {\nfloat token = 1.0 " + continued + "+ 2.0;\n"
	    "gl_FragColor = vec4(COMBINED + u_Pos.x);\n}\n"
	);
	CHECK (fragment.find ("#define COMBINED token") != std::string::npos);
	CHECK (fragment.find ("\\\n") == std::string::npos);
	CHECK (fragment.find ("\\\r\n") == std::string::npos);
	const auto translated = GLSLContext::get ().toGlsl (
	    "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment
	);
	CHECK_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("writable fragment inputs preserve conditional types across cached variants", "[shader][varying]") {
    const std::string declarations
	= "#if SHAPE == 1\nvarying vec4 v_TexCoord;\n"
	  "#elif SHAPE == 2\nvarying vec3 v_TexCoord;\n"
	  "#else\nvarying vec2 v_TexCoord;\n#endif\n"
	  "varying vec2 v_Depth;\nvarying float v_ReadOnly;\n";
    for (const int shape : { 0, 1, 2, 0 }) {
	const auto [vertex, fragment] = compileLinked (
	    declarations
		+ "void main() {\n#if SHAPE == 1\nv_TexCoord = vec4(0.5);\n"
		  "#elif SHAPE == 2\nv_TexCoord = vec3(0.5);\n#else\nv_TexCoord = vec2(0.5);\n#endif\n"
		  "v_Depth = vec2(0.25); v_ReadOnly = 1.0; gl_Position = vec4(0.0);\n}\n",
	    declarations
		+ "void main() {\nv_Depth += vec2(0.125); v_TexCoord.xy *= 0.5;\n"
		  "if (v_ReadOnly == 1.0) gl_FragColor = vec4(v_Depth, v_TexCoord.xy);\n}\n",
	    { { "SHAPE", shape } }
	);
	CHECK (fragment.find ("float v_ReadOnly = v_ReadOnly;") == std::string::npos);
	const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
	CHECK_FALSE (translated.first.empty ());
	CHECK_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("writable fragment TexCoord is widened before the local copy is made", "[shader][texcoord-width]") {
    const auto [vertex, fragment] = compileLinked (
        "varying vec4 v_TexCoord;\n"
        "void main() { v_TexCoord = vec4(0.25, 0.5, 0.75, 1.0); gl_Position = vec4(0.0); }\n",
        "varying vec2 v_TexCoord;\n"
        "void main() { vec2 uv = v_TexCoord; v_TexCoord.x *= 2.0;\n"
        "gl_FragColor = vec4(uv, v_TexCoord.x, v_TexCoord.y); }\n", {}
    );
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("vec4 v_TexCoord = vec4(v_TexCoord);"));
    const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
    REQUIRE_FALSE (translated.first.empty ());
    REQUIRE_FALSE (translated.second.empty ());
}

TEST_CASE ("power assignment splats a scalar only into its locally declared vector", "[shader][compat]") {
    for (const int audio : { 0, 1 }) {
        const auto [vertex, fragment] = compileLinked (
            "void main() { gl_Position = vec4(0.0); }\n",
            "void main() {\nvec2 wave = vec2(0.0);\n"
            "#if AUDIO\nwave = pow(0.5, 2.0);\n#else\nwave = pow(0.25, 0.5);\n#endif\n"
            "{ float wave = 0.0; wave = pow(0.5, 2.0); gl_FragColor = vec4(wave); }\n"
            "gl_FragColor.xy = wave;\n}\n", { { "AUDIO", audio } }
        );
        CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("wave = vec2(pow("));
        CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("float wave = float(0.0); wave = pow("));
        const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
        REQUIRE_FALSE (translated.first.empty ());
        REQUIRE_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("authored local copies of fragment inputs are left intact", "[shader][varying]") {
    // Lens Flare Sun (Last Train, 2488626583) declares unused vec4 inputs
    // then shadows them with scalar locals. Chromatic Aberration also makes
    // its own copies; injecting another declaration would break both effects.
    const auto [vertex, fragment] = compileLinked (
	"varying vec4 timer;\nvarying vec4 rValue;\n"
	"void main() { timer = vec4(0.0); rValue = vec4(0.0); gl_Position = vec4(0.0); }\n",
	"varying vec4 timer;\nvarying vec4 rValue;\n"
	"void main() { float timer = 0.25; vec4 rValue = vec4(0.5);\n"
	"timer += 0.25; rValue.xy *= timer; gl_FragColor = rValue; }\n", {}
    );
    const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
    CHECK_FALSE (translated.first.empty ());
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("writable vertex inputs preserve their incoming values and conditional types", "[shader][attribute]") {
    for (const int wide : { 0, 1, 0 }) {
	const auto [vertex, fragment] = compileLinked (
	    "#if WIDE\nattribute vec4 a_TexCoord;\n#else\nattribute vec2 a_TexCoord;\n#endif\n"
	    "attribute vec3 a_Position;\nvarying vec2 v_TexCoord;\n"
	    "void main() { a_TexCoord *= 0.5; a_TexCoord += 0.25;\n"
	    "v_TexCoord = a_TexCoord.xy; gl_Position = vec4(a_Position, 1.0); }\n",
	    "varying vec2 v_TexCoord;\nvoid main() { gl_FragColor = vec4(v_TexCoord, 0.0, 1.0); }\n",
	    { { "WIDE", wide } }
	);
	const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
	CHECK_FALSE (translated.first.empty ());
	CHECK_FALSE (translated.second.empty ());
	CHECK (vertex.find ("a_Position = a_Position;") == std::string::npos);
    }
}

TEST_CASE ("authored local copies of vertex inputs are left intact", "[shader][attribute]") {
    const auto [vertex, fragment] = compileLinked (
	"attribute vec2 a_TexCoord;\nvarying vec2 v_TexCoord;\n"
	"void main() { vec2 a_TexCoord = a_TexCoord; a_TexCoord *= 0.5;\n"
	"v_TexCoord = a_TexCoord; gl_Position = vec4(0.0); }\n",
	"varying vec2 v_TexCoord;\nvoid main() { gl_FragColor = vec4(v_TexCoord, 0.0, 1.0); }\n", {}
    );
    const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
    CHECK_FALSE (translated.first.empty ());
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("uniform comparisons only collapse identical macro branches", "[shader][compat]") {
    const std::string prefix =
        "uniform vec4 g_Resolution;\n"
        "#if g_Resolution.x < g_Resolution.y\n"
        "#define scale (g_Resolution.xy)\n"
        "#else\n";
    const std::string suffix = "#endif\nvoid main() { gl_FragColor = vec4(scale, 0.0, 1.0); }\n";
    const std::string vertexSource = "void main() { gl_Position = vec4(0.0); }\n";
    const auto [vertex, fragment] = compileLinked (
        vertexSource, prefix + "#define scale (g_Resolution.xy)\n" + suffix, {}
    );
    CHECK_THAT (fragment, !Catch::Matchers::ContainsSubstring ("#if g_Resolution.x"));
    REQUIRE_FALSE (GLSLContext::get ().toGlsl (vertex, fragment).second.empty ());

    const auto different = compileLinked (
        vertexSource, prefix + "#define scale (g_Resolution.yx)\n" + suffix, {}
    );
    CHECK_THAT (different.second, Catch::Matchers::ContainsSubstring ("#if g_Resolution.x"));
}

TEST_CASE ("each conditional fragment entry point gets writable inputs", "[shader][varying]") {
    for (const int mode : { 0, 1, 2 }) {
	const auto [vertex, fragment] = compileLinked (
	    "varying vec2 v_Depth;\nvoid main() { v_Depth = vec2(0.5); gl_Position = vec4(0.0); }\n",
	    "varying vec2 v_Depth;\n"
	    "#if MODE == 0\nvoid main() { float v_Depth = 0.5; gl_FragColor = vec4(v_Depth); }\n"
	    "#elif MODE == 1\nvoid main() { /* } vec2 v_Depth; */\n"
	    "// vec2 v_Depth = v_Depth;\nv_Depth += vec2(0.5); gl_FragColor = vec4(v_Depth, 0.0, 1.0); }\n"
	    "#else\nvoid main() { v_Depth *= 0.5; gl_FragColor = vec4(v_Depth, 0.0, 1.0); }\n#endif\n",
	    { { "MODE", mode } }
	);
	const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
	CHECK_FALSE (translated.first.empty ());
	CHECK_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("malformed includes fail at their own line", "[shader][include][regression]") {
    for (const std::string directive : { "#include", "#include test_ordering.h", "#include \"\"",
					 "#include \"test_ordering.h", "#include \"test_ordering.h\" junk" }) {
	CAPTURE (directive);
	CHECK_THROWS_WITH (
	    compileFragment (
		"#define INCLUDED_SCALE 2.0\n", directive + "\n#include \"test_ordering.h\"\nvoid main() {}\n"
	    ),
	    Catch::Matchers::ContainsSubstring ("Malformed #include")
	);
	CHECK_THROWS_WITH (
	    compileFragment (directive, "#include \"test_ordering.h\"\nvoid main() {}\n"),
	    Catch::Matchers::ContainsSubstring ("Malformed #include")
	);
    }
}

TEST_CASE ("commented includes are ignored and spaced includes are expanded", "[shader][include][regression]") {
    const auto fragment = compileFragment (
	"#define LIVE_INCLUDE 2.0\n# include \"test_nested.h\"",
	"// #include \"missing.h\"\n/*\n#include \"missing.h\"\n*/\n"
	"# include \"test_ordering.h\" /* a comment continues\n#include \"missing.h\"\n*/\n"
	"void main() { gl_FragColor = vec4(LIVE_INCLUDE * NESTED_INCLUDE); }\n",
	"#define NESTED_INCLUDE 3.0\n"
    );
    CHECK (fragment.find ("#define LIVE_INCLUDE 2.0") != std::string::npos);
    CHECK (fragment.find ("#define NESTED_INCLUDE 3.0") != std::string::npos);
    CHECK (fragment.find ("tried including file missing.h") == std::string::npos);
    const auto translated
	= GLSLContext::get ().toGlsl ("#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment);
    CHECK_FALSE (translated.first.empty ());
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("combo editor requirements do not enable other shader options", "[shader][combo][regression]") {
    // The reference metadata reader stores only combo/default for [COMBO].
    // Deformer Simulation leaves these child settings on while SHOW_LOCATOR
    // is off; forcing the parent on replaces the image with an editor grid.
    const std::string vertexSource
	= "// [COMBO] {\"combo\":\"SHOW_LOCATOR\",\"default\":0}\n"
	  "// [COMBO] {\"combo\":\"DEFORMER_LOCATOR\",\"default\":0,\"require\":{\"SHOW_LOCATOR\":1}}\n"
	  "// [COMBO] {\"combo\":\"OVERLAY_LOCATOR\",\"default\":1,\"require\":{\"SHOW_LOCATOR\":1,\"DEFORMER_LOCATOR\":1}}\n"
	  "void main() { gl_Position = vec4(float(SHOW_LOCATOR)); }\n";
    const std::string fragmentSource
	= "// [COMBO] {\"combo\":\"LIGHTING\",\"default\":1}\n"
	  "// [COMBO] {\"combo\":\"RIMLIGHTING\",\"default\":0,\"require\":{\"LIGHTING\":1}}\n"
	  "void main() { gl_FragColor = vec4(float(SHOW_LOCATOR + LIGHTING)); }\n";
    for (const ComboMap combos : {
	     ComboMap { { "DEFORMER_LOCATOR", 1 }, { "RIMLIGHTING", 1 }, { "LIGHTING", 0 } },
	     ComboMap { { "DEFORMER_LOCATOR", 1 }, { "SHOW_LOCATOR", 0 }, { "LIGHTING", 0 } },
	     ComboMap { { "SHOW_LOCATOR", 1 }, { "RIMLIGHTING", 1 }, { "LIGHTING", 1 } },
	 }) {
	const auto [vertex, fragment] = compileLinked (vertexSource, fragmentSource, combos);
	const int locator = combos.contains ("SHOW_LOCATOR") ? combos.at ("SHOW_LOCATOR") : 0;
	for (const auto& source : { vertex, fragment }) {
	    CHECK (source.find ("#define SHOW_LOCATOR " + std::to_string (locator) + "\n") != std::string::npos);
	    CHECK (source.find ("#define LIGHTING " + std::to_string (combos.at ("LIGHTING")) + "\n")
		   != std::string::npos);
	}
	const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
	CHECK_FALSE (translated.first.empty ());
	CHECK_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("invalid combo names do not corrupt shader definitions", "[shader][combo][regression]") {
    for (const std::string metadata : { "{}", "{\"combo\":null}", "{\"combo\":false}", "{\"combo\":\"\"}",
					"{\"combo\":\"1INVALID\"}", "{\"combo\":\"HAS SPACE\"}" }) {
	CAPTURE (metadata);
	const auto fragment = compileFragment (
	    "",
	    "// [COMBO] " + metadata
		+ "\n// [COMBO] {\"combo\":\"VALID_DEFAULT\"}\n"
		  "void main() { gl_FragColor = vec4(float(VALID_DEFAULT)); }\n"
	);
	CHECK (fragment.find ("#define VALID_DEFAULT 0") != std::string::npos);
	const auto translated
	    = GLSLContext::get ().toGlsl ("#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment);
	CHECK_FALSE (translated.first.empty ());
	CHECK_FALSE (translated.second.empty ());
    }
    const auto [vertex, fragment] = compileLinked (
	"void main() { gl_Position = vec4(float(VALID)); }\n", "void main() { gl_FragColor = vec4(float(VALID)); }\n",
	{ { "", 1 }, { "HAS SPACE", 1 }, { "1INVALID", 1 }, { "VALID", 1 } }
    );
    CHECK (vertex.find ("#define VALID 1") != std::string::npos);
    CHECK (fragment.find ("#define VALID 1") != std::string::npos);
    CHECK (fragment.find ("#define  1") == std::string::npos);
    CHECK (fragment.find ("#define HAS SPACE") == std::string::npos);
    const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
    CHECK_FALSE (translated.first.empty ());
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE (
    "include macros reach authored helpers without moving header functions before uniforms", "[shader][include]"
) {
    const std::string fragment = compileFragment (
	"#define INCLUDED_SCALE 2.0\n"
	"#include \"test_nested.h\"\n"
	"vec4 sampleSource(vec2 uv) {\n"
	"    return texSample2D(g_Texture0, uv) * INCLUDED_SCALE * NESTED_SCALE;\n"
	"}\n",
	"#include \"test_ordering.h\"\n"
	"float authoredHelper() {\n"
	"    return INCLUDED_SCALE * NESTED_SCALE;\n"
	"}\n"
	"uniform sampler2D g_Texture0;\n"
	"void main() {\n"
	"    gl_FragColor = sampleSource(vec2(0.0)) * authoredHelper();\n"
	"}\n",
	"#define NESTED_SCALE 3.0\n"
    );

    const size_t define = fragment.find ("#define INCLUDED_SCALE");
    const size_t nestedDefine = fragment.find ("#define NESTED_SCALE");
    const size_t authoredHelper = fragment.find ("float authoredHelper");
    const size_t uniform = fragment.find ("uniform sampler2D g_Texture0");
    const size_t includedHelper = fragment.find ("vec4 sampleSource");

    REQUIRE (define != std::string::npos);
    REQUIRE (nestedDefine != std::string::npos);
    REQUIRE (authoredHelper != std::string::npos);
    REQUIRE (uniform != std::string::npos);
    REQUIRE (includedHelper != std::string::npos);
    CHECK (define < authoredHelper);
    CHECK (nestedDefine < authoredHelper);
    CHECK (define < includedHelper);
    CHECK (nestedDefine < includedHelper);
    CHECK (uniform < includedHelper);

    const auto translated = GLSLContext::get ().toGlsl (
	"#version 330\n"
	"void main() {\n"
	"    gl_Position = vec4(0.0);\n"
	"}\n",
	fragment
    );
    CHECK_FALSE (translated.first.empty ());
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("conditional include macros keep their preprocessor scope", "[shader][include]") {
    const std::string fragment = compileFragment (
	"#if FEATURE_ENABLED\n"
	"#define CONDITIONAL_SCALE 2.0\n"
	"#endif\n"
	"vec4 sampleSource(vec2 uv) {\n"
	"    return texSample2D(g_Texture0, uv);\n"
	"}\n",
	"#include \"test_ordering.h\"\n"
	"uniform sampler2D g_Texture0;\n"
	"void main() {\n"
	"    gl_FragColor = sampleSource(vec2(0.0));\n"
	"}\n"
    );

    const size_t conditional = fragment.find ("#if FEATURE_ENABLED");
    const size_t define = fragment.find ("#define CONDITIONAL_SCALE");
    const size_t endif = fragment.find ("#endif", define);

    REQUIRE (conditional != std::string::npos);
    REQUIRE (define != std::string::npos);
    REQUIRE (endif != std::string::npos);
    CHECK (conditional < define);
    CHECK (define < endif);
}

TEST_CASE ("conditionally included headers do not contribute early macros", "[shader][include]") {
    const std::string fragment = compileFragment (
	"#define ROOT_CONDITIONAL_SCALE 2.0\n"
	"vec4 sampleSource(vec2 uv) {\n"
	"    return texSample2D(g_Texture0, uv);\n"
	"}\n",
	"#if FEATURE_ENABLED\n"
	"#include \"test_ordering.h\"\n"
	"#endif\n"
	"uniform sampler2D g_Texture0;\n"
	"void main() {\n"
	"    gl_FragColor = sampleSource(vec2(0.0));\n"
	"}\n"
    );

    const size_t rootEndif = fragment.find ("#endif");
    const size_t define = fragment.find ("#define ROOT_CONDITIONAL_SCALE");
    const size_t uniform = fragment.find ("uniform sampler2D g_Texture0");
    const size_t includedHelper = fragment.find ("vec4 sampleSource");

    REQUIRE (rootEndif != std::string::npos);
    REQUIRE (define != std::string::npos);
    REQUIRE (uniform != std::string::npos);
    REQUIRE (includedHelper != std::string::npos);
    CHECK (rootEndif < define);
    CHECK (uniform < includedHelper);
}

TEST_CASE ("numbered TexCoord inputs retain animated higher components", "[shader][texcoord-width]") {
    for (const std::string qualifier : { "", "mediump ", "highp " }) {
	for (const std::string name : { "v_TexCoord", "v_TexCoord1" }) {
	    INFO ("qualifier=" << qualifier << " name=" << name);
	    const auto sources = compileLinked (
		"uniform float g_Time;\nvarying " + qualifier + "vec4 " + name + ";\n"
		"void main() { " + name + " = vec4(.25, .5, .75, g_Time); gl_Position = vec4(0); }\n",
		"varying " + qualifier + "vec2 " + name + ";\n"
		"void main() { vec2 uv = " + name + "; gl_FragColor = vec4(" + name + ".wz, "
		"vec2(0.0) + " + name + ".zw) + vec4(uv, 0, 0); }\n", {}
	    );
	    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
	    REQUIRE_FALSE (translated.second.empty ());
	    // Inspect emitted executable GLSL, excluding the appended original-source diagnostic.
	    const std::string executable = translated.second.substr (0, translated.second.find ("#if 0"));
	    CHECK_THAT (executable, Catch::Matchers::ContainsSubstring (name + ".wz"));
	    CHECK_THAT (executable, Catch::Matchers::ContainsSubstring (name + ".zw"));
	    CHECK_THAT (executable, Catch::Matchers::ContainsSubstring (name + ".xy"));
	}
    }
}

TEST_CASE ("matching conditional TexCoord widths stay synchronized", "[shader][compat]") {
    const std::string vertexSource =
	"uniform float g_Test;\n"
	"#if LIGHTMAP\n"
	"attribute vec4 a_TexCoordVec4;\n"
	"varying vec4 v_TexCoord;\n"
	"#else\n"
	"attribute vec2 a_TexCoord;\n"
	"varying vec2 v_TexCoord;\n"
	"#endif\n"
	"void main() {\n"
	"#if LIGHTMAP\n"
	"    v_TexCoord = a_TexCoordVec4;\n"
	"#else\n"
	"    v_TexCoord = a_TexCoord;\n"
	"#endif\n"
	"    gl_Position = vec4(0.0);\n"
	"}\n";
    const std::string fragmentSource =
	"uniform float g_Test;\n"
	"#if LIGHTMAP\n"
	"varying vec4 v_TexCoord;\n"
	"#else\n"
	"varying vec2 v_TexCoord;\n"
	"#endif\n"
	"void main() { out_FragColor = vec4(v_TexCoord.xy, 0.0, 1.0); }\n";
    const ComboMap combos { { "LIGHTMAP", 0 } };

    const auto [vertex, fragment] = compileLinked (vertexSource, fragmentSource, combos);
    CHECK (vertex.find ("varying vec2 v_TexCoord;") != std::string::npos);
    CHECK (fragment.find ("varying vec2 v_TexCoord;") != std::string::npos);

    const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
    REQUIRE_FALSE (translated.first.empty ());
    REQUIRE_FALSE (translated.second.empty ());
    CHECK (translated.first.find ("out vec2 v_TexCoord;") != std::string::npos);
    CHECK (translated.second.find ("in vec2 v_TexCoord;") != std::string::npos);
}

TEST_CASE ("unwritten vertex varying lanes read as zero", "[shader][partial-varying]") {
    const std::string vertex = R"(
varying vec4 v_MaskUV;
varying vec3 v_Probe;
varying vec4 v_Full;
void main() {
    v_MaskUV.xy = vec2(.25, .5);
    v_Probe.x = .625;
#if MASK
    v_MaskUV.zw = vec2(.75, .25);
    v_Probe.yz = vec2(.25, .75);
#endif
    v_Full = vec4(.25, .5, .75, 1.);
    gl_Position = vec4(0.0);
}
)";
    const std::string fragment = R"(
varying vec4 v_MaskUV;
varying vec3 v_Probe;
varying vec4 v_Full;
void main() { gl_FragColor = v_MaskUV + vec4(v_Probe, 1.) + v_Full; }
)";
    for (const int mask : { 0, 1 }) {
	CAPTURE (mask);
	const auto sources = compileLinked (vertex, fragment, { { "MASK", mask } });
	const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
	REQUIRE_FALSE (translated.first.empty ());
	REQUIRE_FALSE (translated.second.empty ());
	const std::string executable = translated.first.substr (0, translated.first.find ("#if 0"));
	INFO (executable);
	const auto checkInitializer = [&] (const std::string& name, const std::string& type, bool expected) {
	    std::smatch assigned;
	    const std::regex initStore ("\\b" + name + R"(\s*=\s*(_[0-9]+_init)\s*;)");
	    const bool found = std::regex_search (executable, assigned, initStore);
	    CHECK (found == expected);
	    if (found) {
		CHECK_THAT (executable, Catch::Matchers::ContainsSubstring (
		    "const " + type + " " + assigned[1].str () + " = " + type + "(0.0);"
		));
	    }
	};
	checkInitializer ("v_MaskUV", "vec4", mask == 0);
	checkInitializer ("v_Probe", "vec3", mask == 0);
	checkInitializer ("v_Full", "vec4", false);
	CHECK ((executable.find ("v_MaskUV.z") != std::string::npos) == (mask == 1));
	CHECK ((executable.find ("v_Probe.y") != std::string::npos) == (mask == 1));
    }
}

TEST_CASE ("packed audio spectrum indexing preserves the flat band index", "[shader][audio-spectrum]") {
    const std::string fragment = compileFragment (
	"",
	"uniform float g_AudioSpectrum64Left[64];\n"
	"uniform float g_AudioSpectrum64Right[64];\n"
	"uniform vec4 packed[16];\n"
	"// g_AudioSpectrum64Left[barID / 4][barID % 4]\n"
	"float volume(float barID) {\n"
	"    return g_AudioSpectrum64Left[barID / 4][barID % 4];\n"
	"}\n"
	"void main() {\n"
	"    int band = int(gl_FragCoord.x) % 64;\n"
	"    gl_FragColor = vec4(volume(float(band)), g_AudioSpectrum64Right[band], packed[band / 4][band % 4], 1.0);\n"
	"}\n"
    );
    CHECK (fragment.find ("return lwe_ReadAudioSpectrum64Left(uint((int(barID))));") != std::string::npos);
    CHECK (fragment.find ("// g_AudioSpectrum64Left[barID / 4][barID % 4]") != std::string::npos);
    CHECK (fragment.find ("lwe_ReadAudioSpectrum64Right(uint((band)))") != std::string::npos);
    CHECK (fragment.find ("packed[band / 4][band % 4]") != std::string::npos);

    const auto translated = GLSLContext::get ().toGlsl (
	"#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment
    );
    REQUIRE_FALSE (translated.second.empty ());
    const auto compiledFragment = translated.second.substr (0, translated.second.find ("\n#if 0"));
    CHECK (compiledFragment.find ("uniform float g_AudioSpectrum64Left[64];") != std::string::npos);
}

TEST_CASE ("audio spectrum reads return zero outside the declared array", "[shader][audio-spectrum]") {
    const auto [vertex, fragment] = compileLinked (R"(
#define AUDIO_BANDS 16
uniform highp float g_AudioSpectrum16Left[AUDIO_BANDS];
uniform float g_AudioSpectrum32Right[32];
uniform float g_AudioSpectrum64Left[64];
attribute vec2 a_TexCoord;
void main() {
    int band = int(a_TexCoord.x * 16 + 0.5);
    float left = g_AudioSpectrum16Left /* band from UV */ [band++];
    float nested = g_AudioSpectrum32Right[(band++, int(g_AudioSpectrum64Left[band]))];
    gl_Position = vec4(left, nested, float(band), 1.0);
}
)", R"(
uniform float g_AudioSpectrum16Right[16];
uniform float g_AudioSpectrum32Left[32];
uniform float g_AudioSpectrum64Right[64];
uniform float other[2];
// g_AudioSpectrum16Right[20]
void main() {
    float negative = g_AudioSpectrum16Right[-1];
    float pastEnd = g_AudioSpectrum32Left[32u];
    float last = g_AudioSpectrum64Right[63];
    gl_FragColor = vec4(negative, pastEnd, last, other[1]);
}
)", {});

    const auto checkReader = [] (const std::string& source, const std::string& suffix) {
	const auto name = "g_AudioSpectrum" + suffix;
	CHECK_THAT (source, Catch::Matchers::ContainsSubstring (
	    "float lwe_ReadAudioSpectrum" + suffix + "(uint band) {\n"
	    "    if (band >= uint(" + name + ".length())) return 0.0;\n"
	    "    return " + name + "[band];\n"
	    "}"));
    };
    for (const auto* suffix : { "16Left", "32Right", "64Left" }) checkReader (vertex, suffix);
    for (const auto* suffix : { "16Right", "32Left", "64Right" }) checkReader (fragment, suffix);
    CHECK_THAT (vertex, Catch::Matchers::ContainsSubstring ("uniform highp float g_AudioSpectrum16Left[AUDIO_BANDS];"));
    CHECK_THAT (vertex, Catch::Matchers::ContainsSubstring ("lwe_ReadAudioSpectrum16Left /* band from UV */ (uint((band++)))"));
    CHECK_THAT (vertex, Catch::Matchers::ContainsSubstring (
	"lwe_ReadAudioSpectrum32Right(uint(((band++, int(lwe_ReadAudioSpectrum64Left(uint((band))))))))"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("lwe_ReadAudioSpectrum16Right(uint((-1)))"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("lwe_ReadAudioSpectrum32Left(uint((32u)))"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("lwe_ReadAudioSpectrum64Right(uint((63)))"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("// g_AudioSpectrum16Right[20]"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("other[1]"));

    const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
    CHECK_FALSE (translated.first.empty ());
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("audio spectrum translation preserves local arrays that share uniform names", "[shader][audio-spectrum]") {
    const auto fragment = compileFragment ("", R"(
uniform float g_AudioSpectrum16Left[16];
uniform float g_AudioSpectrum32Right[32];
#define RIGHT_BAND g_AudioSpectrum32Right[32]
float sampleLocal(float g_AudioSpectrum16Left[2]) {
    return g_AudioSpectrum16Left[0];
}
void main() {
    float values[2];
    values[0] = 0.5;
    gl_FragColor = vec4(sampleLocal(values), g_AudioSpectrum16Left[1], RIGHT_BAND, 1.0);
}
)");
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("float sampleLocal(float g_AudioSpectrum16Left[2])"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("return g_AudioSpectrum16Left[0];"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("g_AudioSpectrum16Left[1]"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("#define RIGHT_BAND lwe_ReadAudioSpectrum32Right(uint((32)))"));
    CHECK_FALSE (GLSLContext::get ().toGlsl (
	"#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment
    ).second.empty ());
}

TEST_CASE ("min max preserve native vector scalar overloads", "[shader][minmax]") {
    struct NumericType {
        const char* vectorPrefix;
        const char* scalar;
    };
    for (const NumericType type : { NumericType { "vec", "0.5" }, NumericType { "ivec", "-2" },
                                    NumericType { "uvec", "2u" } }) {
        for (const int width : { 2, 3, 4 }) {
            const std::string vectorType = std::string (type.vectorPrefix) + std::to_string (width);
            const std::string scalar = type.scalar;
            CAPTURE (vectorType);
            const std::string fragment = compileFragment (
                "", "uniform " + vectorType + " value;\nvoid main() {\n"
                    + vectorType + " a = min(value, " + scalar + ");\n"
                    + vectorType + " b = max(value, " + scalar + ");\n"
                    + vectorType + " c = max(a, b);\n"
                    + vectorType + " d = min(b, a);\n"
                    + "gl_FragColor = vec4(float(c.x + d.x));\n}\n"
            );
            const auto translated = GLSLContext::get ().toGlsl (
                "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment
            );
            CHECK_FALSE (translated.first.empty ());
            CHECK_FALSE (translated.second.empty ());
        }
    }
}

TEST_CASE ("min max retain constant expressions and fluid vector clamps", "[shader][minmax]") {
    const std::string fragment = compileFragment (
        "",
        "const int low = min(-3, -2);\n"
        "const int high = max(-3, -2);\n"
        "const uint ulow = min(4294967293u, 4294967294u);\n"
        "const uint uhigh = max(4294967293u, 4294967294u);\n"
        // Native built-ins retain integer precision and compile-time evaluation.
        "float signedCheck[low == -3 && high == -2 ? 1 : -1];\n"
        "float unsignedCheck[ulow == 4294967293u && uhigh == 4294967294u ? 1 : -1];\n"
        "const float mixed = max(1, 0.5);\n"
        "float mixedCheck[mixed == 1.0 ? 1 : -1];\n"
        "const vec2 constantVector = max(vec2(-2.0, 2.0), 1);\n"
        "float vectorCheck[constantVector == vec2(1.0, 2.0) ? 1 : -1];\n"
        "uniform vec2 velocity;\n"
        "void main() {\n"
        // The stock vorticity shader clamps velocity in this order.
        "vec2 clamped = min(max(velocity, -1000.0), 1000.0);\n"
        "vec2 implicit = min(max(velocity, -1000), 1000);\n"
        "gl_FragColor = vec4(clamped, implicit);\n"
        "}\n"
    );
    const auto translated = GLSLContext::get ().toGlsl (
        "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment
    );
    CHECK_FALSE (translated.first.empty ());
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("literal-first max keeps bloom vectors and nested calls", "[shader][minmax]") {
    const std::string fragment = compileFragment (
        "", "uniform sampler2D image;\n"
        "// max(0, not a call\n/* max(0, also not a call */\n"
        "void main() {\n"
        "vec4 bloom = max(0, (texture(image, vec2(0.5)) - 1.0) / 2.0 + 1.0);\n"
        "vec4 nested = max(0, max(-1.0, bloom));\n"
        "gl_FragColor = max(1e-3, nested);\n}\n"
    );
    const auto translated = GLSLContext::get ().toGlsl (
        "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", fragment
    );
    CHECK_FALSE (translated.first.empty ());
    CHECK_FALSE (translated.second.empty ());
}

TEST_CASE ("max compatibility leaves authored macros and function ownership intact", "[shader][minmax]") {
    const std::string macro = compileFragment (
        "", "#define max(a,b) ((a) - (b))\n"
        "const int result = max(3, 2);\nfloat check[result == 1 ? 1 : -1];\n"
        "void main() { gl_FragColor = vec4(float(result)); }\n"
    );
    const auto translated = GLSLContext::get ().toGlsl (
        "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", macro
    );
    CHECK_FALSE (translated.second.empty ());
    const std::string comments = compileFragment (
        "", "// max(0, this is not code\n/* max(0, nor is this */\n"
        "float maximum(float x) { return x; }\n"
        "float max(float a, float b) { return a - b; }\n"
        "void main() { gl_FragColor = vec4(max(3.0, maximum(2.0))); }\n"
    );
    CHECK_FALSE (GLSLContext::get ().toGlsl (
        "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n", comments
    ).second.empty ());
}

TEST_CASE ("conditional function signatures preserve output arguments", "[shader][out-parameter]") {
    // Auto Sway versions share a function name and argument count but place
    // writable outputs at different positions. Never cast those l-values.
    for (const int mode : { 0, 1 }) {
        const auto [vertex, fragment] = compileLinked (
            "void main() { gl_Position = vec4(0.0); }\n",
            "#if MODE\nvoid calculate(float amount, out vec2 result) { result = vec2(amount); }\n"
            "#else\nvoid calculate(out vec2 result, float amount) { result = vec2(amount); }\n#endif\n"
            "void main() { vec2 result;\n#if MODE\ncalculate(0.5, result);\n"
            "#else\ncalculate(result, 0.5);\n#endif\ngl_FragColor = vec4(result, 0.0, 1.0); }\n",
            { { "MODE", mode } }
        );
        const auto translated = GLSLContext::get ().toGlsl (vertex, fragment);
        CHECK_FALSE (translated.first.empty ());
        CHECK_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("cursor ripple input and decay use elapsed time with bounded float history", "[shader][cursor-ripple]") {
    const std::string apply =
        "uniform float g_Frametime;\nvarying vec2 v_PointDelta;\nvoid main() {\n"
        "vec4 albedo = vec4(0.0);\n"
        "float timeAmt = min(1.0 / 30.0, g_Frametime) / 0.02;\n"
        "float pointerMoveAmt = v_PointDelta.x;\n"
        "vec4 colorAdd = vec4(timeAmt * pointerMoveAmt);\n"
        "gl_FragColor = albedo + colorAdd;\n}\n";
    const std::string simulate =
        "uniform float g_Frametime;\nuniform float g_RippleDecay;\nvoid main() {\n"
        "vec4 albedo = vec4(0.0);\nvec4 force = vec4(0.5);\nfloat decay = 1.5;\n"
        "float drop = max(1.001 / 255.0, decay / 255.0 * (g_Frametime / 0.02) * g_RippleDecay);\n"
        "force -= drop;\nalbedo = force;\ngl_FragColor = albedo;\n}\n";
    for (const auto& [name, source] : std::vector<std::pair<std::string, std::string>> {
        { "effects/cursorripple_apply_force", apply }, { "effects/cursorripple_simulate_force", simulate }
    }) {
        CAPTURE (name);
        auto container = std::make_unique<Container> ();
        container->getVFS ().add ("shaders/" + name + ".frag", source);
        container->getVFS ().add ("shaders/custom.frag", source);
        AssetLocator assets (std::move (container));
        const auto normalized = assets.fragmentShader (name);
        CHECK (normalized != source);
        CHECK (assets.fragmentShader ("custom") == source);
        CHECK_THAT (normalized, Catch::Matchers::ContainsSubstring ("saturate("));
        if (name.ends_with ("apply_force")) {
            CHECK_THAT (normalized, Catch::Matchers::ContainsSubstring ("30.0 * max(g_Frametime, 0.0001)"));
        } else {
            CHECK_THAT (normalized, Catch::Matchers::ContainsSubstring ("g_Frametime * 30.0"));
        }
        const auto linked = compileLinked (
            "varying vec2 v_PointDelta;\nvoid main() { v_PointDelta = vec2(1); gl_Position = vec4(0); }",
            normalized, {}
        );
        CHECK_FALSE (GLSLContext::get ().toGlsl (linked.first, linked.second).second.empty ());
    }
    // A customized shader at a stock path must retain its own equations.
    auto container = std::make_unique<Container> ();
    const std::string custom = "void main() { gl_FragColor = vec4(0.25); }";
    container->getVFS ().add ("shaders/effects/cursorripple_simulate_force.frag", custom);
    AssetLocator assets (std::move (container));
    CHECK (assets.fragmentShader ("effects/cursorripple_simulate_force") == custom);
}

TEST_CASE ("native volume samplers retain defaults and compile RGB and RGBA reads", "[shader][volume]") {
    const auto sources = compileLinked (
	"void main() { gl_Position = vec4(0.0); }",
	"uniform sampler3D g_Texture1; // {\"default\":\"lut/neutral\"}\n"
	"uniform sampler3D g_Texture2; // {\"hidden\":true}\n"
	"void main() {\n"
	"vec3 lutColor = texSample3D(g_Texture1, vec3(0.25,0.5,0.75));\n"
	"gl_FragColor = vec4(lutColor,1) + texSample3D(g_Texture2, vec3(0.5));\n}\n", {}
    );
    const auto translated = GLSLContext::get ().toGlsl (sources.first, sources.second);
    REQUIRE_FALSE (translated.second.empty ());
    CHECK_THAT (translated.second, Catch::Matchers::ContainsSubstring ("sampler3D"));
}

TEST_CASE ("CPU puppet mask alpha precedes coverage multiplication and inversion", "[shader][puppet-mask-alpha]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    const std::string vertexSource = "attribute vec3 a_Position;\nvoid main() { gl_Position = vec4(a_Position, 1.0); }";
    const std::string fragmentSource = "void main() { vec4 color = vec4(.5);\ncolor.r *= color.a;\n"
        "color.r = 1.0 - color.r;\ngl_FragColor = color; }";
    for (const bool maskShader : { false, true }) {
        for (const int enabled : { 0, 1 }) {
            const ComboMap combos { { "PUPPET_MORPH_ALPHA", enabled } };
            const std::string name = maskShader ? "clippingmaskimage4" : "custom-mask";
            ShaderUnit vertex (GLSLContext::UnitType_Vertex, name, vertexSource, *assets,
                constants, textures, textures, combos, overrides);
            ShaderUnit fragment (GLSLContext::UnitType_Fragment, name, fragmentSource, *assets,
                constants, textures, textures, combos, overrides);
            vertex.linkToUnit (&fragment);
            fragment.linkToUnit (&vertex);
            const auto& compiledVertex = vertex.compile ();
            const auto& compiledFragment = fragment.compile ();
            const bool injected = maskShader && enabled;
            CHECK ((compiledVertex.find ("v_PuppetMaskAlpha = a_Color.x") != std::string::npos) == injected);
            CHECK ((compiledFragment.find ("color.a *= v_PuppetMaskAlpha") != std::string::npos) == injected);
            if (injected) {
                CHECK (compiledFragment.find ("color.a *= v_PuppetMaskAlpha") < compiledFragment.find ("color.r *= color.a"));
                CHECK (compiledFragment.find ("color.r *= color.a") < compiledFragment.find ("color.r = 1.0 - color.r"));
            }
            const auto translated = GLSLContext::get ().toGlsl (compiledVertex, compiledFragment);
            REQUIRE_FALSE (translated.first.empty ());
            REQUIRE_FALSE (translated.second.empty ());
        }
    }
}

TEST_CASE ("perspective screen ropes use the native segment midpoint facing", "[shader][rope-facing]") {
    const std::string source = R"(
uniform mat4 g_ModelMatrixInverse;
uniform vec3 g_OrientationForward;
uniform vec3 g_EyePosition;
attribute vec4 a_PositionVec4;
attribute vec4 a_TexCoordVec4;
#define in_ParticleTrailLength a_TexCoordVec4.w
void main() {
    vec3 startPosition = a_PositionVec4.xyz;
    vec3 endPosition = a_TexCoordVec4.xyz;
    vec3 eyeDirection = mul(g_OrientationForward, CAST3X3(g_ModelMatrixInverse));
    vec3 trailRightStart = normalize(cross(eyeDirection, endPosition - startPosition));
    gl_Position = vec4(startPosition + trailRightStart, 1.0);
}
)";
    for (const auto& [facing, curve] : { std::pair { 0, false }, { 1, false }, { 1, true }, { 0, true }, { 1, false } }) {
        CAPTURE (facing, curve);
        ComboMap combos { { "LWE_ROPE_SCREEN_FACING", facing } };
        if (curve) combos["LWE_ROPE_CURVE"] = 1;
        const auto shaders = compileLinked (source, "void main() { gl_FragColor = vec4(1.0); }", combos);
        const auto preprocessed = GLSLContext::get ().preprocess (GLSLContext::UnitType_Vertex, shaders.first);
        CHECK ((preprocessed.find ("eyeModel") != std::string::npos) == (facing != 0));
        CHECK ((preprocessed.find (".zxy") != std::string::npos) == (facing && curve));
        const auto translated = GLSLContext::get ().toGlsl (shaders.first, shaders.second);
        REQUIRE_FALSE (translated.first.empty ());
        REQUIRE_FALSE (translated.second.empty ());
    }
}

TEST_CASE ("particle and spin projection preserve native dot products across cached variants", "[shader][particle]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    const std::string source = "uniform mat4 g_ModelViewProjectionMatrix;\n"
        "void main() { vec3 position = vec3(1.0);\n"
        "gl_Position = mul(vec4(position, 1.0), g_ModelViewProjectionMatrix); }\n";
    for (const auto* name : { "genericparticle", "effects/spin", "custom" }) {
        for (const int ortho : { 0, 1, 0 }) {
            CAPTURE (name, ortho);
            const ComboMap combos { { "SCENE_ORTHO", ortho } };
            ShaderUnit vertex (GLSLContext::UnitType_Vertex, name, source, *assets, constants, textures, textures,
                combos, overrides);
            const bool projected = std::string_view (name) == "genericparticle"
                || (std::string_view (name) == "effects/spin" && !ortho);
            const auto& result = vertex.compile ();
            CHECK ((result.find ("dot(rows[3], corner)") != std::string::npos) == projected);
            CHECK ((result.find ("mul(vec4(position, 1.0), g_ModelViewProjectionMatrix)") != std::string::npos)
                == !projected);
        }
    }
}

TEST_CASE ("unlit perspective images project all four components in row order", "[shader][image-projection]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap combos { { "SCENE_ORTHO", 0 }, { "LIGHTING", 0 }, { "REFLECTION", 0 } };
    for (const auto* flag : { "", "SCENE_ORTHO", "LIGHTING", "REFLECTION", "SKINNING", "PRELIGHTING" }) {
        CAPTURE (flag);
        ComboMap overrides;
        if (*flag) overrides.emplace (flag, 1);
        Shader shader (assets, "genericimage4", combos, overrides, textures, textures, constants);
        const auto& source = shader.vertex ();
        CHECK ((source.find ("dot(rows[3], corner)") != std::string::npos) == !*flag);
    }
    const ComboMap overrides;
    ShaderUnit custom (GLSLContext::UnitType_Vertex, "genericimage4", assets.vertexShader ("genericimage4") + "\n",
        assets, constants, textures, textures, combos, overrides);
    CHECK (custom.compile ().find ("dot(rows[3], corner)") == std::string::npos);
}

TEST_CASE ("projected effect corners retain native dot products", "[shader][waterwaves]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    const std::string source = "uniform mat4 g_ModelViewProjectionMatrix;\n"
        "attribute vec3 a_Position;\n"
        "void main() { gl_Position = mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix); }\n";
    for (const auto* name : { "custom", "effects/waterwaves", "effects/foliagesway", "effects/twirl", "effects/blur_combine" }) {
        for (int ortho : { 0, 1 }) {
            CAPTURE (name, ortho);
            const ComboMap combos { { "SCENE_ORTHO", ortho } };
            ShaderUnit vertex (GLSLContext::UnitType_Vertex, name, source, *assets, constants, textures, textures,
                combos, overrides);
            const auto& result = vertex.compile ();
            const bool projected = std::string_view (name) == "effects/waterwaves"
                || (!ortho && (std::string_view (name) == "effects/foliagesway" || std::string_view (name) == "effects/twirl"));
            CHECK ((result.find ("dot(rows[3], corner)") != std::string::npos) == projected);
            CHECK ((result.find ("mul(vec4(a_Position, 1.0), g_ModelViewProjectionMatrix)") != std::string::npos) == !projected);
        }
    }
}

TEST_CASE ("perspective and orthographic sprite trails preserve the native texture direction", "[shader][particle][trail-axis]") {
    const std::string source = R"(
attribute vec3 a_Position;
uniform vec3 g_EyePosition;
void ComputeParticleTrailTangents(vec3 localVelocity, vec3 eyeDirection, out vec3 right) {
    right = cross(eyeDirection, localVelocity);
    right = normalize(right);
}
void main() {
    vec3 right;
    ComputeParticleTrailTangents(a_Position, g_EyePosition, right);
    gl_Position = vec4(right, 1.0);
}
)";
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    for (int ortho : { 0, 1, -1, 0 }) {
        CAPTURE (ortho);
        ComboMap combos;
        if (ortho >= 0) combos.emplace ("SCENE_ORTHO", ortho);
        ShaderUnit vertex (GLSLContext::UnitType_Vertex, "genericparticle", source, *assets,
            constants, textures, textures, combos, overrides);
        ShaderUnit fragment (GLSLContext::UnitType_Fragment, "genericparticle",
            "void main() { gl_FragColor = vec4(1.0); }", *assets, constants, textures, textures, combos, overrides);
        vertex.linkToUnit (&fragment);
        fragment.linkToUnit (&vertex);
        const auto translated = GLSLContext::get ().toGlsl (vertex.compile (), fragment.compile ());
        REQUIRE_FALSE (translated.first.empty ());
        const auto active = translated.first.substr (0, translated.first.find ("#if 0"));
        CHECK ((active.find ("-fma(eyeDirection.yzx, localVelocity.zxy, -product)") != std::string::npos) == (ortho >= 0));
        CHECK (translated.second.find ("screenRefractionOffset") == std::string::npos);
    }
}

TEST_CASE ("refractive sprites and trails share the projected sample order", "[.][shader][sprite-refract]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const ComboMap overrides;
    const TextureMap textures;
    const ShaderConstantMap constants;
    for (const int trail : { 0, 1 }) {
        CAPTURE (trail);
        ComboMap combos { { "SCENE_ORTHO", 1 }, { "REFRACT", 1 }, { "NORMALMAP", 1 },
                          { "THICKFORMAT", 1 }, { "TRAILRENDERER", trail } };
        auto translate = [&] {
            Shader shader (assets, "genericparticle", combos, overrides, textures, textures, constants);
            return GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ());
        };
        const auto first = translate ();
        CHECK (translate () == first);
        const auto active = first.second.substr (0, first.second.find ("#if 0"));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("screenRefractionOffset = fma(v_ScreenTangents.zw"));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("precise vec2 refractTexCoord = moved + vec2(0.5);"));
        CHECK ((first.first.find ("-fma(eyeDirection.yzx, localVelocity.zxy, -product)") != std::string::npos) == (trail != 0));
    }
}

TEST_CASE ("refractive sprites and trails reflect both off-diagonal entries only in 2D", "[shader][particle]") {
    const auto assets = shaderAssets ("");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    const std::string source = "varying vec4 v_ScreenTangents;\nuniform float g_RefractAmount;\n"
        "void main() { v_ScreenTangents = vec4(1.0); v_ScreenTangents *= g_RefractAmount; }\n";
    for (const auto* name : { "genericparticle", "custom" }) {
        for (const int ortho : { 0, 1 }) {
            const ComboMap combos { { "SCENE_ORTHO", ortho } };
            ShaderUnit vertex (GLSLContext::UnitType_Vertex, name, source, *assets, constants, textures, textures,
                combos, overrides);
            const auto& result = vertex.compile ();
            const auto flip = result.find ("#if REFRACT\n\tv_ScreenTangents.yz = -v_ScreenTangents.yz;");
            CHECK ((flip != std::string::npos) == (ortho && std::string_view (name) == "genericparticle"));
        }
    }
}

TEST_CASE ("stock model ambient blend follows the orthographic model basis", "[shader][model-ambient]") {
    const std::string blend = "mix(g_LightSkylightColor, g_LightAmbientColor, dot(normal, vec3(0, 1, 0)) * 0.5 + 0.5)";
    const std::string inlineBlend = "void main() { gl_Position = vec4(" + blend + ", 1.0); }\n";
    const auto assets = shaderAssets ("vec3 ambient(vec3 normal) { return " + blend + "; }\n");
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap noOverrides;
    const std::string reflectedUp = "dot(normal, vec3(0, -1, 0))";

    const auto compile = [&] (GLSLContext::UnitType type, const std::string& name, const std::string& source, int reflected) {
        const ComboMap combos { { "LWE_REFLECTED_AMBIENT_Y", reflected } };
        ShaderUnit shader (type, name, source, *assets, constants, textures, textures, combos, noOverrides);
        return shader.compile ();
    };

    for (const auto* shader : { "generic", "generic2", "generic3", "generic4" }) {
        CHECK_THAT (compile (GLSLContext::UnitType_Vertex, shader, inlineBlend, 1),
            Catch::Matchers::ContainsSubstring (reflectedUp));
        CHECK_THAT (compile (GLSLContext::UnitType_Vertex, shader, inlineBlend, 0),
            Catch::Matchers::ContainsSubstring (blend));
    }
    CHECK_THAT (compile (GLSLContext::UnitType_Vertex, "chroma4",
        "#include \"test_ordering.h\"\nvoid main() { gl_Position = vec4(ambient(vec3(1.0)), 1.0); }\n", 1),
        Catch::Matchers::ContainsSubstring (reflectedUp));

    for (const int disabled : { 0, 2, -1 }) {
        CHECK_THAT (compile (GLSLContext::UnitType_Vertex, "generic4", inlineBlend, disabled),
            Catch::Matchers::ContainsSubstring (blend));
    }
    CHECK_THAT (compile (GLSLContext::UnitType_Fragment, "generic4", inlineBlend, 1),
        Catch::Matchers::ContainsSubstring (blend));
    CHECK_THAT (compile (GLSLContext::UnitType_Vertex, "custom-model", inlineBlend, 1),
        Catch::Matchers::ContainsSubstring (blend));
    CHECK_THAT (compile (GLSLContext::UnitType_Vertex, "generic4",
        "void main() { gl_Position = vec4(dot(normal, vec3(0, 1, 0))); }\n", 1),
        !Catch::Matchers::ContainsSubstring (reflectedUp));
}

TEST_CASE ("shader clamps preserve stock order for potentially reversed float bounds", "[shader][clamp-bounds]") {
    const auto translated = GLSLContext::get ().toGlsl (R"(
#version 330
uniform float x;
uniform float hi;
void main() {
    gl_Position = vec4(clamp(x, 0.15, hi));
}
)", R"(
#version 330
uniform vec2 coord;
uniform vec2 lowBound;
uniform vec2 highBound;
uniform float lo;
uniform float hi;
uniform int iv;
out vec4 color;
const float folded = clamp(0.0, 0.15, 0.0);
float checkFolded[folded == 0.0 ? 1 : -1];
float nextValue(inout float value) {
    value += 1.0;
    return value;
}
void main() {
    float counter = 0.0;
    float sampled = clamp(nextValue(counter), lo, hi);
    vec2 dynamicBounds = clamp(coord, lowBound, highBound);
    vec2 scalarBounds = clamp(coord, lo, hi);
    vec2 ordered = clamp(coord, vec2(0.0, 0.25), vec2(1.0, 0.75));
    int signedValue = clamp(iv, 0, 2);
    color = vec4(dynamicBounds + scalarBounds + ordered, sampled, counter + float(signedValue));
}
)");
    REQUIRE_FALSE (translated.first.empty ());
    REQUIRE_FALSE (translated.second.empty ());
    const auto vertex = translated.first.substr (0, translated.first.find ("#if 0"));
    const auto fragment = translated.second.substr (0, translated.second.find ("#if 0"));
    CHECK_THAT (vertex, Catch::Matchers::ContainsSubstring ("min(max(x,"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("min(max(coord, lowBound), highBound)"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("min(max(coord, vec2(lo)), vec2(hi))"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("clamp(coord, vec2(0.0, 0.25), vec2(1.0, 0.75))"));
    CHECK_THAT (fragment, Catch::Matchers::ContainsSubstring ("clamp(iv, 0, 2)"));
    const auto call = fragment.find ("nextValue(", fragment.find ("void main()"));
    REQUIRE (call != std::string::npos);
    CHECK (fragment.find ("nextValue(", call + 1) == std::string::npos);
}

TEST_CASE ("perspective cutout skinning keeps GL coverage orientation", "[shader][model-clip][cutout-rows]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    for (const int ortho : { 0, 1 }) {
        const ComboMap combos { { "SCENE_ORTHO", ortho }, { "ALPHATOCOVERAGE", 1 }, { "SKINNING", 1 }, { "BONECOUNT", 2 } };
        Shader shader (assets, "generic4", combos, overrides, textures, textures, constants);
        const auto& source = shader.vertex ();
        CHECK ((source.find ("lwe_SkinRows(vec4(localPos") != std::string::npos) == !ortho);
        CHECK ((source.find ("lwe_ModelRows(vec4(localPos") != std::string::npos) == !ortho);
        CHECK_THAT (source, Catch::Matchers::ContainsSubstring ("#define GLSL 1"));
    }
}

TEST_CASE ("Morph normals are normalized before skinning even at rest", "[shader][model-clip][model-morph]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    for (const auto* name : { "generic3", "generic4", "chroma4", "foliage4", "fur4" }) {
        CAPTURE (name);
        for (const int morph : { 0, 1 }) {
            const ComboMap combos { { "LWE_MORPH_NORMALS", morph }, { "MORPHING", 0 }, { "SKINNING", 1 }, { "BONECOUNT", 2 } };
            Shader shader (assets, name, combos, overrides, textures, textures, constants);
            const auto& vertex = shader.vertex ();
            const auto start = vertex.find ("vec3 localNormal = ");
            REQUIRE (start != std::string::npos);
            const auto init = vertex.substr (start, vertex.find (';', start) - start);
            CHECK ((init.find ("normalize(a_Normal)") != std::string::npos) == bool (morph));
        }
    }
}

TEST_CASE ("Perspective model helpers transform world normals with row dots", "[shader][model-clip]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const ShaderConstantMap constants;
    const TextureMap textures;
    const ComboMap overrides;
    for (const int ortho : { 0, 1 }) {
        const ComboMap combos { { WallpaperEngine::Render::Shaders::AuthoredModelClip, 1 }, { "SCENE_ORTHO", ortho } };
        Shader shader (assets, "chroma4", combos, overrides, textures, textures, constants);
        const auto& vertex = shader.vertex ();
        CHECK ((vertex.find ("lwe_MulBasis(vec3(normal), g_NormalModelMatrix)") != std::string::npos) == !ortho);
        CHECK ((vertex.find ("mul(normal, g_NormalModelMatrix)") != std::string::npos) == bool (ortho));
    }
}

TEST_CASE ("Perspective skinning transforms positions and normals with row dots", "[shader][model-clip]") {
    const std::string vertex = R"(
uniform mat4x3 g_Bones[2];
uniform mat4 g_ModelMatrix;
uniform mat3 g_NormalModelMatrix;
attribute vec3 a_Position;
attribute vec3 a_Normal;
void main() {
    vec3 localPos = a_Position;
    vec3 localNormal = a_Normal;
    localPos = mul(vec4(localPos, 1.0), g_Bones[0] * 0.6 + g_Bones[1] * 0.4);
    localNormal = mul(localNormal, CAST3X3(g_Bones[0]));
    localPos += normalize(mul(localNormal, g_NormalModelMatrix));
    gl_Position = mul(vec4(localPos, 1.0), g_ModelMatrix);
}
)";
    const auto fragment = "void main() { gl_FragColor = vec4(1.0); }";
    const auto [vs, fs] = compileLinked (vertex, fragment,
        {{WallpaperEngine::Render::Shaders::AuthoredModelClip, 1}, {"SCENE_ORTHO", 0}, {"SKINNING", 1}});
    CHECK_THAT (vs, Catch::Matchers::ContainsSubstring ("lwe_SkinRows(vec4(localPos, 1.0), g_Bones[0]"));
    CHECK_THAT (vs, Catch::Matchers::ContainsSubstring ("lwe_MulBasis(vec3(localNormal), CAST3X3(g_Bones[0]))"));
    CHECK_THAT (vs, Catch::Matchers::ContainsSubstring ("lwe_MulBasis(vec3(localNormal), g_NormalModelMatrix)"));
    REQUIRE_FALSE (GLSLContext::get ().toGlsl (vs, fs, true).first.empty ());
    const auto unskinned = compileLinked (vertex, fragment,
        {{WallpaperEngine::Render::Shaders::AuthoredModelClip, 1}, {"SCENE_ORTHO", 0}, {"SKINNING", 0}});
    CHECK (unskinned.first.find ("lwe_SkinRows") == std::string::npos);
}

TEST_CASE ("perspective models project homogeneous positions with row dots", "[shader][model-clip]") {
    const std::string vertex = R"(
uniform mat4 g_ModelMatrix;
uniform mat4 g_ViewProjectionMatrix;
uniform mat4 g_ModelViewProjectionMatrix;
attribute vec3 a_Position;
void main() {
    vec3 displaced = a_Position * 2.0;
    vec4 world = mul(vec4(displaced, 1.0), g_ModelMatrix);
    gl_Position = mul(world, g_ViewProjectionMatrix);
    vec4 deferred;
    deferred = world;
    gl_Position += mul(deferred, g_ViewProjectionMatrix);
    gl_Position += mul(vec4(displaced, 1.0), g_ModelViewProjectionMatrix);
    // mul(vec4(displaced, 1.0), g_ModelViewProjectionMatrix)
}
)";
    const auto fragment = "void main() { gl_FragColor = vec4(1.0); }";
    const auto [vs, fs] = compileLinked (vertex, fragment,
        {{WallpaperEngine::Render::Shaders::AuthoredModelClip, 1}, {"SCENE_ORTHO", 0}});
    CHECK_THAT (vs, Catch::Matchers::ContainsSubstring ("lwe_ModelRows(vec4(displaced, 1.0), g_ModelMatrix)"));
    CHECK_THAT (vs, Catch::Matchers::ContainsSubstring ("lwe_ModelRows(vec4(world), g_ViewProjectionMatrix)"));
    CHECK_THAT (vs, Catch::Matchers::ContainsSubstring ("lwe_ModelRows(vec4(deferred), g_ViewProjectionMatrix)"));
    CHECK_THAT (vs, Catch::Matchers::ContainsSubstring ("lwe_ModelRows(vec4(displaced, 1.0), g_ModelViewProjectionMatrix)"));
    CHECK_THAT (vs, Catch::Matchers::ContainsSubstring ("// mul(vec4(displaced, 1.0), g_ModelViewProjectionMatrix)"));
    REQUIRE_FALSE (GLSLContext::get ().toGlsl (vs, fs, true).first.empty ());
    CHECK (compileLinked (vertex, fragment, {}).first.find ("lwe_ModelRows") == std::string::npos);
}

TEST_CASE ("model color shaders retain native clip values until raster export", "[shader][model-clip]") {
    const std::string vertex = R"(
attribute vec2 a_Position;
varying float v_AuthoredY;
#if HLSL && HLSL_SM40 && !defined(GLSL)
in uint gl_VertexID;
in uint gl_InstanceID;
#endif
void main() {
    gl_Position = vec4(a_Position, 0.0, 1.0);
    v_AuthoredY = gl_Position.y;
#if HLSL && HLSL_SM40 && !defined(GLSL)
    uint index = gl_VertexID + gl_InstanceID;
    if (index == 2u) return;
    v_AuthoredY += 11.0;
#endif
}
)";
    const std::string fragment = "varying float v_AuthoredY;\nvoid main() { gl_FragColor = vec4(v_AuthoredY); }";
    const auto ordinary = compileLinked (vertex, fragment, {});
    const auto native = compileLinked (vertex, fragment, {{WallpaperEngine::Render::Shaders::AuthoredModelClip, 1}});
    auto& context = GLSLContext::get ();
    const auto active = [] (const std::string& generated) { return generated.substr (0, generated.find ("#if 0")); };
    const auto geometry = active (context.toGlsl (ordinary.first, ordinary.second).first);
    const auto authored = active (context.toGlsl (native.first, native.second, true).first);
    REQUIRE_FALSE (geometry.empty ());
    REQUIRE_FALSE (authored.empty ());
    CHECK (geometry.find ("gl_InstanceID") == std::string::npos);
    CHECK (authored.find ("uint(gl_InstanceID)") != std::string::npos);
    CHECK (authored.find ("uint(gl_VertexID)") != std::string::npos);
    constexpr auto epilogue = "gl_Position.y = -gl_Position.y;";
    CHECK (geometry.find (epilogue) == std::string::npos);
    const auto earlyExport = authored.find (epilogue);
    REQUIRE (earlyExport != std::string::npos);
    CHECK (authored.find ("v_AuthoredY = gl_Position.y;") < earlyExport);
    const auto earlyReturn = authored.find ("return;", earlyExport);
    REQUIRE (earlyReturn != std::string::npos);
    CHECK (authored.find (epilogue, earlyReturn) != std::string::npos);
    // Both cache orders must distinguish the export mode for identical shader inputs.
    CHECK (active (context.toGlsl (native.first, native.second).first).find (epilogue) == std::string::npos);
    CHECK (active (context.toGlsl (native.first, native.second, true).first) == authored);
}

namespace {
std::pair<std::string, std::string> translateArithmetic (
    const std::string& vertex, const std::string& fragment, const ComboMap& combos, bool modelClip = false
) {
    const auto sources = compileLinked (vertex, fragment, combos);
    auto result = GLSLContext::get ().toGlsl (sources.first, sources.second, modelClip);
    REQUIRE_FALSE (result.first.empty ());
    REQUIRE_FALSE (result.second.empty ());
    result.first = result.first.substr (0, result.first.find ("#if 0"));
    result.second = result.second.substr (0, result.second.find ("#if 0"));
    return result;
}

constexpr auto passthroughVertex = "void main() { gl_Position = vec4(0.0); }";
} // namespace

TEST_CASE ("two cloud layers keep fused scroll and radial gradient arithmetic", "[shader][arithmetic]") {
    const std::string vertex = R"(
attribute vec2 a_UV;
varying vec2 v_RampUV;
varying vec4 v_Scroll;
uniform float u_Clock;
uniform vec4 u_ScrollBias;
void main() {
    gl_Position = vec4(a_UV, 0.0, 1.0);
    v_RampUV = a_UV;
    v_Scroll = vec4(a_UV + u_Clock * 0.04, a_UV * 3.0 - u_Clock * 0.02)
#if CUSTOM
        + u_ScrollBias
#endif
    ;
}
)";
    const std::string fragment = R"(
uniform sampler2D u_Field;
uniform sampler2D u_Detail;
uniform vec3 u_TintA;
uniform vec3 u_TintB;
uniform vec3 u_ColorBias;
varying vec2 v_RampUV;
varying vec4 v_Scroll;
void main() {
    float density = pow(texture(u_Field, v_Scroll.xy).a * texture(u_Field, v_Scroll.zw).a * 1.25, 2.0);
    float rim = smoothstep(1.4, 0.0, length(v_RampUV - 0.5)) * 2.0;
    float detail = texture(u_Detail, v_RampUV).a * 0.125;
    detail *= smoothstep(0.125, 0.75, length(v_RampUV - 0.5));
    vec3 color = mix(u_TintA, u_TintB, v_RampUV.y * v_RampUV.y) * (density + detail) * rim
#if CUSTOM
        + u_ColorBias
#endif
    ;
    float opacity = 1.0;
#if GRADIENT_FADE
    opacity = smoothstep(0.25, 0.4, abs(v_RampUV.y - 0.5));
#endif
    gl_FragColor = vec4(color, opacity);
}
)";
    for (int custom : { 0, 1 }) {
        for (int fade : { 0, 1 }) {
            CAPTURE (custom, fade);
            const auto [v, f] = translateArithmetic (vertex, fragment, { { "CUSTOM", custom }, { "GRADIENT_FADE", fade } });
            CHECK ((v.find ("fma(vec4(") != std::string::npos) == !custom);
            CHECK ((f.find ("float lweRadius") != std::string::npos) == !custom);
            CHECK ((v.find (" + u_ScrollBias") != std::string::npos) == bool (custom));
            CHECK ((f.find (" + u_ColorBias") != std::string::npos) == bool (custom));
        }
    }
}

TEST_CASE ("a fifth-power glow blends using the measured multiply order", "[shader][arithmetic]") {
    const std::string fragment = R"(
uniform sampler2D u_Mask;
uniform vec2 u_UV;
uniform vec3 u_Tint;
uniform vec3 u_GlowBias;
void main() {
    float strength = texture(u_Mask, u_UV).x;
    strength = pow(strength, 5.0);
    vec3 color = mix(u_Tint * strength, vec3(strength), strength)
#if CUSTOM
        + u_GlowBias
#endif
    ;
    gl_FragColor = vec4(color, 0.75);
}
)";
    for (int custom : { 0, 1 }) {
        CAPTURE (custom);
        const auto [v, f] = translateArithmetic (passthroughVertex, fragment, { { "CUSTOM", custom } });
        CHECK ((f.find ("precise float lweFourth") != std::string::npos) == !custom);
        CHECK ((f.find (" + u_GlowBias") != std::string::npos) == bool (custom));
    }
}

TEST_CASE ("mesh highlights keep clip, facing and flash arithmetic", "[shader][arithmetic]") {
    const std::string vertex = R"(
attribute vec3 a_Vertex;
attribute vec3 a_SurfaceNormal;
uniform mat4 u_ClipMatrix;
uniform vec3 u_View;
uniform vec4 u_ClipBias;
uniform float u_FacingBias;
varying float v_Highlight;
void main() {
    gl_Position = u_ClipMatrix * vec4(a_Vertex, 1.0)
#if CUSTOM
        + u_ClipBias
#endif
    ;
    vec3 view = normalize(u_View - a_Vertex);
    float facing = dot(view, a_SurfaceNormal);
    float amount = facing * 0.5 + 0.5;
    amount = pow(amount, 4.0);
    amount *= abs(facing);
    v_Highlight = amount * 10.0
#if CUSTOM
        + u_FacingBias
#endif
    ;
}
)";
    const std::string fragment = R"(
uniform sampler2D u_Mask;
uniform vec2 u_UV;
uniform float u_FlashBias;
varying float v_Highlight;
void main() {
    vec3 sampleColor = texture(u_Mask, u_UV).rgb;
    float pulse = sampleColor.y - sampleColor.z;
    pulse = smoothstep(0.23, 0.25, pulse) * sampleColor.x
#if CUSTOM
        + u_FlashBias
#endif
    ;
    gl_FragColor = vec4(vec3(pulse * v_Highlight), 1.0);
}
)";
    for (int custom : { 0, 1 }) {
        CAPTURE (custom);
        const auto [v, f] = translateArithmetic (vertex, fragment, { { "CUSTOM", custom } }, true);
        CHECK ((v.find ("precise vec4 lweClip") != std::string::npos) == !custom);
        CHECK ((v.find ("float lweNorm") != std::string::npos) == !custom);
        CHECK ((f.find ("float lweRamp") != std::string::npos) == !custom);
        CHECK ((v.find (" + u_ClipBias") != std::string::npos) == bool (custom));
        CHECK ((v.find (" + u_FacingBias") != std::string::npos) == bool (custom));
        CHECK ((f.find (" + u_FlashBias") != std::string::npos) == bool (custom));
    }
}

TEST_CASE ("a cloud orbit rounds its offsets before scaling the UVs", "[shader][arithmetic]") {
    const std::string vertex = R"(
attribute vec3 a_Vertex;
attribute vec2 a_UV;
uniform mat4 u_ClipMatrix;
uniform float u_Clock;
uniform float u_ScrollBias;
varying vec4 v_MovingUV;
void main() {
    v_MovingUV.xy = a_UV;
    v_MovingUV.zw = a_UV;
#if CLOUDS && !RAYS
    v_MovingUV *= 1.25;
    v_MovingUV.x += u_Clock * 0.02;
    v_MovingUV.x *= 8.0;
    v_MovingUV.z = v_MovingUV.z * 8.0 + u_Clock * -0.02;
    v_MovingUV.y += u_Clock * 0.15;
    v_MovingUV.w += u_Clock * 0.25
#if CUSTOM
        + u_ScrollBias
#endif
    ;
#else
    v_MovingUV.x += u_Clock;
#endif
    gl_Position = u_ClipMatrix * vec4(a_Vertex, 1.0);
}
)";
    const std::string fragment = "varying vec4 v_MovingUV; void main() { gl_FragColor = v_MovingUV; }";
    for (const auto& [clouds, rays, custom] : { std::tuple { 1, 0, 0 }, { 0, 0, 0 }, { 1, 1, 0 }, { 1, 0, 1 } }) {
        CAPTURE (clouds, rays, custom);
        const auto [v, f] = translateArithmetic (vertex, fragment,
            { { "CLOUDS", clouds }, { "RAYS", rays }, { "CUSTOM", custom } }, true);
        const bool cloudScroll = clouds && !rays && !custom;
        CHECK ((v.find ("precise vec4 lweOffset") != std::string::npos) == cloudScroll);
        if (cloudScroll) CHECK_THAT (v, Catch::Matchers::ContainsSubstring ("precise vec4 lweClip"));
        CHECK ((v.find (" + u_ScrollBias") != std::string::npos) == bool (custom));
    }
}

TEST_CASE ("a horizon bend fuses the vertical distance scale", "[shader][arithmetic]") {
    const std::string fragment = R"(
uniform vec2 u_UV;
uniform float u_BendBias;
void main() {
    float bend = 1.0 - cos(clamp(u_UV.x * 2.0 - 0.5, 0.0, 1.0) * 6.0);
    vec2 displacement = (u_UV - vec2(0.4, 0.6)) * vec2(0.75,
        1.25 - bend * 0.375
#if CUSTOM
        + u_BendBias
#endif
    );
    gl_FragColor = vec4(length(displacement));
}
)";
    for (int custom : { 0, 1 }) {
        CAPTURE (custom);
        const auto [v, f] = translateArithmetic (passthroughVertex, fragment, { { "CUSTOM", custom } });
        CHECK ((f.find ("dot(vec2(") != std::string::npos) == !custom);
        CHECK ((f.find (" + u_BendBias") != std::string::npos) == bool (custom));
    }
}

TEST_CASE ("a descending halo ramp fuses its scaled radius and bias", "[shader][arithmetic]") {
    const std::string fragment = R"(
uniform vec2 u_UV;
uniform float u_HaloBias;
void main() {
    float radiusSquared = dot(u_UV, u_UV);
    float opacity = pow(smoothstep(0.09, 0.05, radiusSquared), 2.0)
#if CUSTOM
        + u_HaloBias
#endif
    ;
    gl_FragColor = vec4(vec3(0.5), opacity);
}
)";
    for (int custom : { 0, 1 }) {
        CAPTURE (custom);
        const auto [v, f] = translateArithmetic (passthroughVertex, fragment, { { "CUSTOM", custom } });
        CHECK ((f.find ("precise float lweRamp") != std::string::npos) == !custom);
        CHECK ((f.find (" + u_HaloBias") != std::string::npos) == bool (custom));
    }
}

TEST_CASE ("paired stripe masks keep the moving edges and rounded cubic products", "[shader][arithmetic]") {
    const std::string fragment = R"(
uniform float u_Height;
uniform float u_Clock;
uniform float u_Bias;
uniform vec4 u_Color;
#if SAME_EDGE
#define INNER_SLOPE 6.0
#else
#define INNER_SLOPE 7.0
#endif
void main() {
    float local = u_Height + 0.1;
    float narrow = 1.0 - clamp(smoothstep(0.0, 0.01, local) * smoothstep(1.0 - local * INNER_SLOPE, 1.0 - local * 6.0, sin(local * 125.0 + u_Clock)), 0.0, 1.0);
    float broad = 1.0 - clamp(smoothstep(0.0, 0.125, local) * smoothstep(-1.0 - local * 6.0, 1.0 - local * 6.0, sin(local * 125.0 + u_Clock)), 0.0, 1.0)
#if CUSTOM
        + u_Bias
#endif
    ;
    gl_FragColor = u_Color;
    gl_FragColor.w = max(u_Bias * broad, u_Color.w * narrow);
}
)";
    for (const auto& [custom, sameEdge] : { std::pair { 0, 0 }, { 1, 0 }, { 0, 1 } }) {
        CAPTURE (custom, sameEdge);
        const auto [v, f] = translateArithmetic (passthroughVertex, fragment, { { "CUSTOM", custom }, { "SAME_EDGE", sameEdge } });
        const bool matched = !custom && !sameEdge;
        CHECK ((f.find ("float lweStripeWave = sin(fma(") != std::string::npos) == matched);
        CHECK ((f.find ("precise float lweHaloAlpha = u_Bias * broad;") != std::string::npos) == matched);
        CHECK ((f.find ("1.0 / 0.125") != std::string::npos) == matched);
        CHECK ((f.find (" + u_Bias") != std::string::npos) == bool (custom));
        if (matched) {
            const auto fallback = f.find ("#else", f.find ("float lweStripeWave"));
            REQUIRE (fallback != std::string::npos);
            CHECK (f.find ("1.0 - clamp(smoothstep(", fallback) < f.find ("#endif", fallback));
        }
    }
}

TEST_CASE ("linear dodge fuses the constant-edge mask before the clamped blend", "[shader][arithmetic]") {
    const std::string fragment = R"(
uniform vec4 u_Color;
uniform vec3 u_Noise;
uniform float u_Strength;
void main() {
    vec4 base = u_Color;
    vec4 source = u_Color;
#if CUSTOM
    vec3 ceiling = vec3(0.85);
#else
    const vec3 ceiling = vec3(1.0);
#endif
    vec3 result = mix(base.xyz, min(source.xyz + smoothstep(vec3(0.6), vec3(0.9), u_Noise), ceiling), vec3(u_Strength));
    gl_FragColor = vec4(result, u_Color.a);
}
)";
    for (int custom : { 0, 1 }) {
        CAPTURE (custom);
        const auto [v, f] = translateArithmetic (passthroughVertex, fragment, { { "CUSTOM", custom } });
        CHECK ((f.find ("fma(u_Noise, vec3(lweDodgeScale)") != std::string::npos) == !custom);
        CHECK (f.find ("smoothstep(vec3(") != std::string::npos); // Preserved for drivers without GPU shader 5.
    }
}

TEST_CASE ("a signed fourth power squares clamped sine twice", "[shader][arithmetic]") {
    const std::string fragment = R"(
uniform float u_Time;
void main() {
    float wave = sin(u_Time);
    wave = sign(wave) * pow(abs(max(wave, 0.00001)), float(POWER));
    gl_FragColor = vec4(wave);
}
)";
    for (const int power : { 3, 4 }) {
        const auto [v, f] = translateArithmetic (passthroughVertex, fragment, { { "POWER", power } });
        CHECK ((f.find ("lweBand2 * lweBand2") != std::string::npos) == (power == 4));
    }
}

TEST_CASE ("film noise folds coordinate scales and fuses both soft-light branches", "[shader][arithmetic]") {
    const std::string vertex = R"(
attribute vec2 a_UV;
uniform float u_Clock;
uniform float u_Zoom;
uniform vec4 u_Size;
uniform vec2 u_NoiseBias;
uniform float u_Artifacts;
varying vec4 v_NoiseUV;
varying vec4 v_StreakUV;
void main() {
    gl_Position = vec4(a_UV, 0.0, 1.0);
    float ratio = u_Size.z / u_Size.w;
    float tick = fract(u_Clock);
    v_NoiseUV.xy = (a_UV + tick) * u_Zoom;
    v_NoiseUV.zw = (a_UV - tick * 2.5) * u_Zoom * 0.52;
    v_NoiseUV *= vec4(ratio, 1.0, ratio, 1.0);
    v_StreakUV.xy = v_NoiseUV.xy * vec2(0.01, 1.0)
#if ARTIFACTS
        * u_Artifacts
#endif
    ;
    v_StreakUV.zw = v_NoiseUV.zw * vec2(0.001, 0.2)
#if ARTIFACTS
        * u_Artifacts
#endif
#if CUSTOM_UV
        + u_NoiseBias
#endif
    ;
    v_NoiseUV.xz *= 0.5;
}
)";
    const std::string fragment = R"(
uniform sampler2D u_Mask;
uniform vec3 u_Base;
uniform float u_Opacity;
uniform float u_BlendBias;
varying vec4 v_NoiseUV;
varying vec4 v_StreakUV;
#define CHANNEL(base, layer) ((layer < 0.5) \
    ? (2.0 * base * layer + base * base * (1.0 - 2.0 * layer)) \
    : (sqrt(base) * (2.0 * layer - 1.0) + 2.0 * base * (1.0 - layer)))
vec3 layerColor(int mode, vec3 base, vec3 layer, float opacity) {
#if BLENDMODE == 12
    return mix(base, vec3(CHANNEL(base.x, layer.x)
#if CUSTOM_BLEND
        + u_BlendBias
#endif
        , CHANNEL(base.y, layer.y), CHANNEL(base.z, layer.z)), vec3(opacity));
#else
    return mix(base, base * layer, vec3(opacity));
#endif
}
void main() {
    vec3 noiseColor = texture(u_Mask, v_NoiseUV.xy).rgb * texture(u_Mask, v_NoiseUV.zw).rgb;
    vec3 color = layerColor(BLENDMODE, u_Base, noiseColor, u_Opacity);
    gl_FragColor = vec4(color, texture(u_Mask, v_StreakUV.xy).x + texture(u_Mask, v_StreakUV.zw).x);
}
)";
    const auto [scaledVertex, scaledFragment] = translateArithmetic (vertex, fragment, {
        { "ARTIFACTS", 1 }, { "BLENDMODE", 12 }, { "CUSTOM_UV", 0 }, { "CUSTOM_BLEND", 0 }, { "MASK", 0 }
    });
    CHECK_THAT (scaledVertex, Catch::Matchers::ContainsSubstring ("(v_NoiseUV.zw * u_Artifacts) * (vec2("));
    CHECK_THAT (scaledFragment, Catch::Matchers::ContainsSubstring ("precise vec3 lweLow"));
    for (const auto& [customUV, customBlend, mode] : { std::tuple { 0, 0, 12 }, { 1, 0, 12 }, { 0, 1, 12 }, { 0, 0, 2 } }) {
        CAPTURE (customUV, customBlend, mode);
        const auto [v, f] = translateArithmetic (vertex, fragment, {
            { "ARTIFACTS", 0 }, { "CUSTOM_UV", customUV }, { "CUSTOM_BLEND", customBlend }, { "BLENDMODE", mode }, { "MASK", 0 }
        });
        const bool softLight = !customUV && !customBlend && mode == 12;
        if (softLight) CHECK_THAT (v, Catch::Matchers::ContainsSubstring (" * (vec2("));
        CHECK ((f.find ("precise vec3 lweLow") != std::string::npos) == softLight);
        CHECK ((v.find (" + u_NoiseBias") != std::string::npos) == bool (customUV));
        CHECK ((f.find (" + u_BlendBias") != std::string::npos) == bool (customBlend));
    }
}

TEST_CASE ("ripple scroll retains the second frequency and custom phase edits", "[shader][ripple-scroll]") {
    for (int edit : { 0, 1, 2, 3 }) {
        CAPTURE (edit);
        const auto shaders = compileLinked (R"(
uniform float direction;
uniform float rate;
uniform float speed;
uniform float elapsed;
attribute vec2 a_TexCoord;
varying vec4 ripple;
vec2 rotateVec2(vec2 v, float r) {
    vec2 cs = vec2(cos(r), sin(r));
#if EDIT == 2
    cs *= 0.5;
#endif
    return vec2(v.x * cs.x - v.y * cs.y, v.x * cs.y + v.y * cs.x);
}
void main() {
    gl_Position = vec4(a_TexCoord, 0.0, 1.0);
    vec4 uv = a_TexCoord.xyxy;
    vec2 start = uv.xy;
    vec2 other = uv.xy * 1.75;
    vec2 drift = rotateVec2(vec2(0.0, 1.0), direction) * rate * rate * elapsed;
#if EDIT == 3
    ripple.xy = start + elapsed * speed * speed + drift;
    ripple.zw = other - elapsed * speed * speed + drift;
#else
    ripple.xy = start + speed * speed * elapsed + drift;
#if EDIT == 1
    other.x += 0.125;
#endif
    ripple.zw = other - speed * speed * elapsed + drift;
#endif
    ripple *= 2.125;
    ripple.xy += other + drift;
}
)", "varying vec4 ripple;\nvoid main() { gl_FragColor = ripple; }", { { "EDIT", edit } });
        const auto driver = GLSLContext::get ().toGlsl (shaders.first, shaders.second).first;
        const auto active = driver.substr (0, driver.find ("#if 0"));
        CHECK ((active.find ("fma(start, vec2(1.75)") != std::string::npos) == (edit == 0 || edit == 3));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("2.125"));
        CHECK_THAT (active, Catch::Matchers::ContainsSubstring ("other + drift"));
    }
}

TEST_CASE ("four-tap flow fuses both pairs of texture coordinates", "[shader][arithmetic][four-tap-flow]") {
    const std::string vertex = R"(
attribute vec4 a_Coords;
varying vec4 v_DistortionUV;
void main() {
    v_DistortionUV = a_Coords;
    gl_Position = vec4(a_Coords.xy, 0.0, 1.0);
}
)";
    const std::string fragment = R"(
varying vec4 v_DistortionUV;
uniform sampler2D u_PhaseMap;
uniform sampler2D u_Vectors;
uniform sampler2D u_Paint;
uniform float u_Frequency;
uniform float u_Clock;
uniform float u_Rate;
uniform float u_Depth;
uniform vec2 u_TapBias;
void main() {
    float phase = texture(u_PhaseMap, v_DistortionUV.xy * u_Frequency).x;
    vec2 encoded = texture(u_Vectors, v_DistortionUV.zw).xy;
    vec2 displacement = (encoded - vec2(0.4375)) * 2.0;
    float strength = length(displacement);
    vec4 lattice = vec4(fract(u_Clock * u_Rate), fract(u_Clock * u_Rate + 0.5),
        fract(0.25 + u_Clock * u_Rate), fract(0.25 + u_Clock * u_Rate + 0.5));
    float leadingWeight = 2.0 * abs(lattice.x - 0.5);
    float trailingWeight = 2.0 * abs(lattice.z - 0.5);
    lattice -= vec4(0.5);
    vec4 leading = displacement.xyxy * u_Depth * 0.125 * lattice.xxyy;
    vec4 trailing = displacement.xyxy * u_Depth * 0.125 * lattice.zzww;
    vec4 original = texture(u_Paint, v_DistortionUV.xy);
    vec4 firstPair = mix(texture(u_Paint, v_DistortionUV.xy + leading.xy),
        texture(u_Paint, v_DistortionUV.xy + leading.zw), vec4(leadingWeight));
    vec4 secondPair = mix(texture(u_Paint, v_DistortionUV.xy + trailing.xy),
        texture(u_Paint, v_DistortionUV.xy + trailing.zw
#if EXTRA_TAP
            + u_TapBias
#endif
        ), vec4(trailingWeight));
    firstPair = mix(firstPair, secondPair, vec4(smoothstep(0.25, 0.75, phase)));
    gl_FragColor = mix(original, firstPair, vec4(strength));
}
)";
    for (int extraTap : { 0, 1 }) {
        CAPTURE (extraTap);
        const auto [v, f] = translateArithmetic (vertex, fragment, { { "EXTRA_TAP", extraTap } });
        CHECK ((f.find ("fma(lweScale, lattice.xxyy, v_DistortionUV.xyxy)") != std::string::npos) == !extraTap);
        CHECK ((f.find ("fma(lweScale, lattice.zzww, v_DistortionUV.xyxy)") != std::string::npos) == !extraTap);
        if (extraTap) {
            CHECK_THAT (f, Catch::Matchers::ContainsSubstring (" + u_TapBias"));
        } else {
            CHECK_THAT (f, Catch::Matchers::ContainsSubstring ("texture(u_Paint, lweFirst.xy)"));
            CHECK_THAT (f, Catch::Matchers::ContainsSubstring ("texture(u_Paint, lweSecond.zw)"));
        }
    }
}

TEST_CASE ("iris motion keeps the authored phase and custom offsets", "[shader][arithmetic][iris-motion]") {
    const std::string vertex = R"(
uniform float elapsed, rate, phase, roughness, noise;
uniform vec2 scale;
varying vec2 result;
void main() {
    gl_Position = vec4(0.0);
    float t = elapsed * rate + phase;
    float k = floor(t);
    vec2 x = sin((vec2(k) + vec2(0.0, 1.0)) * 1.75);
    vec4 y = sin((vec4(k) + vec4(0.0, 0.0, 1.0, 1.0)) * 2.25 + vec4(1.0, 2.0, 1.0, 2.0));
    vec2 start = x.xx + y.xy;
    vec2 end = x.yy + y.zw;
    vec2 shift = mix(start, end, smoothstep(1.0 - roughness, 1.0, cos(fract(t) * 3.0) * -0.5 + 0.5));
    shift.x += sin(t) * noise;
#if CUSTOM
    shift.x += 0.25;
#endif
    shift.y += cos(t) * noise;
    shift *= scale * 0.002;
    result = shift;
}
)";
    for (int custom : { 0, 1 }) {
        const auto [v, f] = translateArithmetic (vertex,
            "varying vec2 result;\nvoid main() { gl_FragColor = vec4(result, 0.0, 1.0); }", { { "CUSTOM", custom } });
        CHECK ((v.find ("fma(vec2(lweBlend), end - start, start)") != std::string::npos) == !custom);
        CHECK ((v.find ("shift.x += 0.25") != std::string::npos) == bool (custom));
        CHECK_THAT (v, Catch::Matchers::ContainsSubstring ("1.75"));
    }
}

TEST_CASE ("planar highlights preserve ordered dot products and custom normals", "[shader][arithmetic][planar-highlight]") {
    const std::string vertex = R"(
varying vec3 v_ScreenPos;
varying vec3 v_HalfDir;
void main() {
    gl_Position = vec4(0.0, 0.0, 0.5, 1.0);
    v_ScreenPos = gl_Position.xyw;
    v_HalfDir = vec3(1.0, 2.0, 3.0);
}
)";
    const std::string fragment = R"(
varying vec3 v_ScreenPos;
varying vec3 v_HalfDir;
uniform sampler2D g_Texture0;
void main() {
    vec3 detail = texture(g_Texture0, v_ScreenPos.xy).xyz;
#if CUSTOM
    float shine = max(dot(normalize(v_HalfDir), normalize(vec3(-detail.y, 0.75, detail.z))), 0.0);
#else
    float shine = max(dot(normalize(v_HalfDir), normalize(vec3(-detail.y, 1.0, detail.z))), 0.0);
#endif
    gl_FragColor = vec4(vec3(pow(shine, 12.0)), 1.0);
}
)";
    for (int custom : { 0, 1 }) {
        const auto [v, f] = translateArithmetic (vertex, fragment, { { "CUSTOM", custom } });
        CHECK ((f.find ("fma(lweDir.z, lweN.z, fma(lweDir.y, lweN.y, lweDir.x * lweN.x))") != std::string::npos) == !custom);
        CHECK ((f.find ("0.75") != std::string::npos) == bool (custom));
        CHECK_THAT (f, Catch::Matchers::ContainsSubstring ("pow(shine, 12.0)"));
    }
}

TEST_CASE ("distance-scaled pigment preserves the reflected noise phase", "[shader][arithmetic][model-pigment]") {
    const std::string vertex = R"(
attribute vec4 a_Input;
varying vec4 v_ViewDir;
varying vec3 v_WorldNormal;
void main() {
    gl_Position = a_Input;
    v_ViewDir = a_Input;
    v_WorldNormal = a_Input.xyz;
}
)";
    const std::string fragment = R"(
uniform float g_TintPigmentation;
uniform vec3 u_Color;
varying vec4 v_ViewDir;
varying vec3 v_WorldNormal;
void main() {
    float radius = length(v_ViewDir.xyz);
    vec3 eye = v_ViewDir.xyz / radius;
    vec3 axis = normalize(v_WorldNormal);
#if CUSTOM
    float wave = abs(sin(3.5 * radius * dot(reflect(u_Color, eye), axis)));
#else
    float wave = abs(sin(3.5 * radius * dot(reflect(u_Color * vec3(2.0) - vec3(1.0), eye), axis)));
#endif
    gl_FragColor = vec4(vec3(wave * g_TintPigmentation), 1.0);
}
)";
    for (int custom : { 0, 1 }) {
        const auto [v, f] = translateArithmetic (vertex, fragment, { { "CUSTOM", custom } });
        CHECK ((f.find ("fma(u_Color, vec3(2.0), vec3(-1.0))") != std::string::npos) == !custom);
        CHECK ((f.find ("float radius = sqrt(lweView2);") != std::string::npos) == !custom);
        CHECK ((f.find ("v_ViewDir.xyz * inversesqrt(lweView2)") != std::string::npos) == !custom);
        CHECK ((f.find ("abs(3.5 * radius) * lweFacing") != std::string::npos) == !custom);
        CHECK ((f.find ("fma(v_ViewDir.z, v_ViewDir.z") != std::string::npos) == !custom);
    }
}

TEST_CASE ("legacy model lighting keeps the hardware root of the two-channel normal", "[.][shader][legacy-normal]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const TextureMap textures;
    const ComboMap overrides;
    const ShaderConstantMap constants;
    for (int reflection : { 0, 1 }) {
        CAPTURE (reflection);
        ComboMap combos { { WallpaperEngine::Render::Shaders::AuthoredModelClip, 1 },
                          { "SCENE_ORTHO", 0 }, { "VERSION", 2 }, { "TEX4FORMAT", 9 },
                          { "LIGHTING", 1 }, { "LIGHTS_SPOT", 3 }, { "LIGHTS_DIRECTIONAL", 1 },
                          { "NORMALMAP", 1 }, { "TEX1FORMAT", 8 }, { "SHADINGGRADIENT", 1 },
                          { "REFLECTION", reflection }, { "RIMLIGHTING", 1 - reflection } };
        Shader model (assets, "generic3", combos, overrides, textures, textures, constants);
        const auto driver = GLSLContext::get ().toGlsl (model.vertex (), model.fragment ()).second;
        const auto active = driver.substr (0, driver.find ("#if 0"));
        REQUIRE (active.find ("PerformLighting_Deprecated(") != std::string::npos);
        CHECK (active.find ("fma(-normal.y, normal.y, fma(-normal.x, normal.x, 1.0))") != std::string::npos);
        CHECK (active.find ("normal.z = sqrt(lweZ2);") != std::string::npos);
        CHECK (active.find ("lwe_Diffuse(") == std::string::npos);
        CHECK (active.find ("precise vec2 lweDisplaced") == std::string::npos);
        CHECK ((active.find ("lweDisplaced = fma(") != std::string::npos) == bool (reflection));
    }
}

TEST_CASE ("stock model reflection matches both helper and inline lighting", "[.][shader][planar-highlight]") {
    const auto* root = std::getenv ("LWE_TEST_STOCK_ASSETS");
    if (!root) SKIP ("Set LWE_TEST_STOCK_ASSETS to the Wallpaper Engine assets directory");
    auto container = std::make_unique<Container> ();
    container->mount (root, "/");
    const AssetLocator assets (std::move (container));
    const TextureMap textures;
    const ComboMap overrides;
    const ShaderConstantMap constants;
    ComboMap combos { { "LIGHTING", 1 }, { "LIGHTS_POINT", 1 }, { "LIGHTS_DIRECTIONAL", 1 },
                      { "REFLECTION", 1 }, { "PBRMASKS", 1 }, { "EMISSIVE_MAP", 1 } };
    Shader flat (assets, "chroma4", combos, overrides, textures, textures, constants);
    const auto flatFragment = GLSLContext::get ().toGlsl (flat.vertex (), flat.fragment ()).second;
    CHECK (flatFragment.find ("lweProjected") == std::string::npos);
    CHECK (flatFragment.find ("lweFalloff") == std::string::npos);
    CHECK (flatFragment.find ("lwePigment") == std::string::npos);
    CHECK (flatFragment.find ("rSqr2 / abs((denominator * denominator)") == std::string::npos);
    combos[WallpaperEngine::Render::Shaders::AuthoredModelClip] = 1;
    combos["SCENE_ORTHO"] = 0;
    Shader model (assets, "generic4", combos, overrides, textures, textures, constants);
    const auto direct = GLSLContext::get ().toGlsl (model.vertex (), model.fragment ()).second;
    REQUIRE (direct.find ("vec3 ApplyReflection(") == std::string::npos);
    CHECK (direct.find ("lweDisplaced = fma(normal.xy") != std::string::npos);
    CHECK (direct.find ("fma(screenUV.xxyy, lweScale") != std::string::npos);
    CHECK (direct.find ("(lweSquared * lweSquared) * lweFalloff") != std::string::npos);
    CHECK (direct.find ("rSqr2 / abs((denominator * denominator)") != std::string::npos);
    constexpr auto weight = "min(vec3(1.0) - F, vec3(1.0) + abs(F)) * min(1.0 - metallic, 1.0 + abs(metallic))";
    const auto diffuse = direct.find (weight);
    REQUIRE (diffuse != std::string::npos);
    CHECK (direct.find (weight, diffuse + 1) != std::string::npos);

    combos["RIMLIGHTING"] = 1;
    Shader rim (assets, "generic4", combos, overrides, textures, textures, constants);
    const auto lit = GLSLContext::get ().toGlsl (rim.vertex (), rim.fragment ()).second;
    const auto directional = lit.find ("vec3 ComputePBRLightShadowInfinite(");
    const auto adjust = lit.find ("metallic -= clamp(rimTerm", directional);
    REQUIRE (adjust != std::string::npos);
    CHECK (lit.find (weight, adjust) != std::string::npos);
    combos.erase ("RIMLIGHTING");

    Shader shader (assets, "chroma4", combos, overrides, textures, textures, constants);
    const auto driver = GLSLContext::get ().toGlsl (shader.vertex (), shader.fragment ()).second;
    const auto helper = driver.find ("vec3 ApplyReflection(");
    const auto main = driver.find ("void main()");
    REQUIRE (main != std::string::npos);
    REQUIRE (helper < main);
    CHECK (driver.find ("(lweSquared * lweSquared) * lweFalloff") < helper);
    CHECK (driver.find (weight) < helper);
    CHECK (driver.find ("fma(diffuse * albedo, vec3(0.31830987334251404), specular * specularTint)") < helper);
    CHECK (driver.find ("rSqr2 / abs((denominator * denominator)") < helper);
    CHECK (driver.find ("lwePigment = fma(pigmentFactor, pigmentFactor * pigmentFactor, -0.25);", main) != std::string::npos);
    CHECK (driver.find ("light = fma(vec3(lwePigment * g_TintPigmentation)", main) != std::string::npos);
    CHECK (driver.find ("lweProjected = fma(g_ViewProjectionMatrix[2].xyz", helper) < main);
    CHECK (driver.find ("lweDisplaced = fma(normal.xy * ((fresnelTerm * fresnelTerm)", helper) < main);
    CHECK (driver.find ("fma(screenUV.xxyy, lweScale", helper) < main);
    CHECK (driver.find ("min(1.0 - fresnelTerm, 1.0)", helper) < main);
}

TEST_CASE ("projected reflection fuses the final Fresnel offset", "[shader][arithmetic][planar-highlight]") {
    const std::string vertex = R"(
attribute vec4 a_Input;
varying vec3 v_ScreenPos;
void main() {
    gl_Position = a_Input;
    v_ScreenPos = a_Input.xyz;
}
)";
    const std::string fragment = R"(
uniform float u_Angle;
uniform vec3 u_Normal;
varying vec3 v_ScreenPos;
void main() {
    vec2 projected = v_ScreenPos.xy / v_ScreenPos.z;
#if CUSTOM
    projected += u_Normal.xy * pow(u_Angle, 3.0) * 6.5;
#else
    projected += u_Normal.xy * pow(u_Angle, 4.0) * 6.5;
#endif
    gl_FragColor = vec4(projected, 0.0, 1.0);
}
)";
    for (int custom : { 0, 1 }) {
        const auto [v, f] = translateArithmetic (vertex, fragment, { { "CUSTOM", custom } });
        CHECK ((f.find ("fma(u_Normal.xy * ((u_Angle * u_Angle) * (u_Angle * u_Angle)), vec2(6.5), projected)") != std::string::npos) == !custom);
    }
}

TEST_CASE ("scaled texture scroll fuses the clock term only on the scaled lane", "[shader][arithmetic][planar-highlight]") {
    const std::string vertex = R"(
attribute vec4 a_Input;
varying vec4 coords;
uniform float g_Time;
void main() {
    gl_Position = vec4(0.0);
    coords = a_Input;
    coords.w *= 0.25;
#if CUSTOM
    coords.z += g_Time * 0.125;
#else
    coords.w += g_Time * 0.125;
#endif
}
)";
    for (int custom : { 0, 1 }) {
        const auto [v, f] = translateArithmetic (
            vertex, "varying vec4 coords;\nvoid main() { gl_FragColor = coords; }", { { "CUSTOM", custom } });
        CHECK ((v.find ("fma(g_Time, 0.125, lweScaledW)") != std::string::npos) == !custom);
        CHECK_THAT (v, Catch::Matchers::ContainsSubstring ("0.25"));
    }
}

TEST_CASE ("only direct time-based spin rounds the sine products first", "[shader][arithmetic][spin-uv]") {
    const std::string vertex = R"(
uniform vec2 g_SpinCenter;
uniform float g_Speed;
uniform float g_Time;
uniform float phase;
varying vec2 uv;
vec2 rotate(vec2 point, float theta) {
    vec2 terms = vec2(cos(theta), sin(theta));
#if CUSTOM
    return vec2(point.x * terms.x + point.y * terms.y, point.x * terms.y + point.y * terms.x);
#else
    return vec2(point.x * terms.x - point.y * terms.y, point.x * terms.y + point.y * terms.x);
#endif
}
void main() {
    gl_Position = vec4(0.0);
#if PHASED
    uv = rotate(g_SpinCenter, g_Speed * g_Time + phase);
#else
    uv = rotate(g_SpinCenter, g_Speed * g_Time);
#endif
}
)";
    for (int variant : { 0, 1, 2 }) {
        const auto [v, f] = translateArithmetic (
            vertex, "varying vec2 uv;\nvoid main() { gl_FragColor = vec4(uv, 0.0, 1.0); }",
            { { "CUSTOM", variant == 1 }, { "PHASED", variant == 2 } });
        CHECK ((v.find ("fma(point, terms.xx, vec2(-point.y, point.x) * terms.yy)") != std::string::npos) == (variant == 0));
    }
}

TEST_CASE ("projected polar UVs reduce a signed slope before normalizing by pi", "[shader][arithmetic][projected-angle]") {
    const std::string vertex = R"(
attribute vec4 position;
varying vec4 clipValue;
void main() {
    gl_Position = position;
    clipValue = gl_Position;
}
)";
    const std::string fragment = R"(
varying vec4 clipValue;
uniform vec2 u_Step;
uniform float u_Angle;
uniform float u_Center;
uniform float u_Zoom;
void main() {
    vec2 ray2 = clipValue.xy / clipValue.w;
#if WARP
    float fov = u_Angle * -0.02 + 1.4;
    ray2 += vec2(-2.0 * u_Center + 1.0, 0.0);
    float aspect = u_Step.y / u_Step.x;
    ray2.x *= aspect;
    ray2 *= (1.0 - fov) + length(ray2) * fov;
    ray2 *= u_Zoom;
#endif
    float radius = length(ray2);
#if MODE == 1
    float theta = atan(ray2.x / ray2.y);
#elif MODE == 2
    float theta = atan(ray2.y, ray2.x);
#else
    float theta = atan(ray2.y / ray2.x);
#endif
#if MODE == 3
    vec2 coords = vec2(0.125 / radius, theta / 6.2831853);
#else
    vec2 coords = vec2(0.125 / radius, theta / 3.1415927);
#endif
    gl_FragColor = vec4(coords, 0.0, 1.0);
}
)";
    for (int mode : { 0, 1, 2, 3 }) {
        const auto [v, f] = translateArithmetic (vertex, fragment, { { "MODE", mode }, { "WARP", 0 } }, true);
        CHECK ((f.find ("precise float lweSlope = ray2.y / ray2.x;") != std::string::npos) == (mode == 0));
        if (mode == 0) {
            CHECK_THAT (f, Catch::Matchers::ContainsSubstring ("fma(lweAtanT * lweAtanP, -2.0, 1.57079637)"));
            CHECK_THAT (f, Catch::Matchers::ContainsSubstring ("float theta = lweSlope < 0.0 ? -lweAngle : lweAngle;"));
            CHECK_THAT (f, Catch::Matchers::ContainsSubstring ("vec2 coords = vec2(0.125 / radius, theta * 0.31830987"));
            CHECK_THAT (f, Catch::Matchers::ContainsSubstring ("float theta = atan(ray2.y / ray2.x);"));
        }
    }
    for (int mode : { 0, 1, 2, 3 }) {
        const auto [v, f] = translateArithmetic (vertex, fragment, { { "MODE", mode }, { "WARP", 1 } }, true);
        CHECK ((f.find ("fma(ray2.y, ray2.y, lwePointX2)") != std::string::npos) == (mode == 0));
        CHECK ((f.find ("float lweSlope = ray2.y / ray2.x;") != std::string::npos) == (mode == 0));
        CHECK (f.find ("precise float lweSlope") == std::string::npos);
    }
    const auto ordinary = translateArithmetic (vertex, fragment, { { "MODE", 0 }, { "WARP", 0 } });
    CHECK (ordinary.second.find ("lweSlope") == std::string::npos);
}

TEST_CASE ("projected refraction keeps the signed offset and tint phase", "[shader][arithmetic][refraction]") {
    const std::string fragment = R"(
uniform vec3 u_Basis;
uniform vec3 u_Camera;
uniform vec3 u_Screen;
uniform vec3 u_Light;
uniform vec3 u_Cool;
uniform vec3 u_Warm;
uniform float u_Level;
uniform float u_Height;
uniform float u_Bias;
uniform float u_Time;
uniform sampler2D u_Layer;
uniform sampler2D u_Backdrop;
void main() {
    vec4 base = texture(u_Layer, u_Screen.xy);
    vec3 n = normalize(u_Basis);
    vec2 uv = u_Screen.xy / u_Screen.z * 0.5 + 0.5;
    vec3 v = normalize(u_Camera);
    float edge = 1.0 - max(dot(v, n), 0.0);
    float strength = smoothstep(u_Height * 0.5, u_Height * 0.5 + 0.125, 6.0 * u_Level) * 0.625;
    strength += edge;
    strength += u_Bias;
    vec3 illumination = u_Light;
    base.rgb *= illumination;
    vec2 shift = refract(v, n, 0.875).xy / u_Screen.z;
#if SWAP
    vec3 ray = texture(u_Backdrop, vec2(uv.x, 1.0 - uv.y) + shift.yx).rgb;
#else
    vec3 ray = texture(u_Backdrop, vec2(uv.x, 1.0 - uv.y) + shift).rgb;
#endif
    ray = ray * 1.125 * (0.375 + strength * 2.5);
    float sheen = texture(u_Layer, n.xy + u_Height * 0.125).r;
    sheen *= sheen;
    sheen *= sheen;
    sheen *= sheen * 0.5;
    vec3 tinted = mix(ray, base.rgb, base.r * 0.25);
    float phase = abs((u_Time / 8.0 - 1.0 * trunc((u_Time / 8.0) / 1.0)) * 2.0 - 1.0);
    tinted *= mix(u_Cool, u_Warm, phase);
    tinted += sheen;
    gl_FragColor = vec4(tinted, 1.0);
}
)";
    for (int swap : { 0, 1 }) {
        const auto [v, f] = translateArithmetic (passthroughVertex, fragment, { { "SWAP", swap } }, true);
        CAPTURE (swap);
        CHECK ((f.find ("0.875 * 0.875") != std::string::npos) == !swap);
        CHECK ((f.find ("(shift.y - uv.y) + 1.0") != std::string::npos) == !swap);
        CHECK ((f.find ("u_Time * (1.0 / 8.0)") != std::string::npos) == !swap);
        CHECK_THAT (f, Catch::Matchers::ContainsSubstring ("refract(v, n, 0.875)"));
    }
}
