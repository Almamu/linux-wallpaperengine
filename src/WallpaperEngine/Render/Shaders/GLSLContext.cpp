#include "GLSLContext.h"
#include "WallpaperEngine/Logging/Log.h"

#include <cassert>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <vector>

#include "SPIRV/GlslangToSpv.h"
#include "glslang/Include/ResourceLimits.h"
#include "glslang/Public/ShaderLang.h"
#include "spirv_glsl.hpp"

using namespace WallpaperEngine::Render::Shaders;

namespace {
// Wallpaper Engine compiles its shaders as HLSL, which accepts a few things GLSL rejects. When glslang
// reports one of them, the offending line is rewritten the way HLSL would have read it and the shader is
// parsed again. Each fixer returns the new source, or an empty string when the error isn't its kind or
// the spot can't be identified unambiguously (then nothing is guessed and the error is reported).

/** applies `fix` to line `lineNumber` (1-based); empty result when the line doesn't exist or didn't change */
std::string rewriteLine (const std::string& source, int lineNumber, const std::function<std::string (const std::string&)>& fix) {
    std::vector<std::string> lines;
    std::istringstream stream (source);
    for (std::string line; std::getline (stream, line);) {
	lines.push_back (line);
    }
    if (lineNumber < 1 || lineNumber > static_cast<int> (lines.size ())) {
	return "";
    }
    const std::string rewritten = fix (lines[lineNumber - 1]);
    if (rewritten.empty () || rewritten == lines[lineNumber - 1]) {
	return "";
    }
    lines[lineNumber - 1] = rewritten;
    std::string result;
    for (const auto& line : lines) {
	result += line + "\n";
    }
    return result;
}

/** `vec4 * vec2`: HLSL truncates the bigger vector, so shorten the one variable declared with that size */
std::string truncateMismatchedVectors (const std::string& source, const std::string& log) {
    static const std::regex error (
	R"(ERROR: 0:(\d+): '[^']*' :\s+wrong operand types: no operation '[^']*' exists that takes a left-hand operand of type '[^']*?(\d)-component vector[^']*' and a right operand of type '[^']*?(\d)-component vector)"
    );
    std::smatch match;
    if (!std::regex_search (log, match, error) || match[2] == match[3]) {
	return "";
    }
    const int bigger = std::max (std::stoi (match[2]), std::stoi (match[3]));
    const int smaller = std::min (std::stoi (match[2]), std::stoi (match[3]));

    // sizes of the vectors declared anywhere in the shader (uniforms, varyings, locals, parameters)
    static const std::regex declaration (R"(\bvec([234])\s+([A-Za-z_]\w*))");
    std::map<std::string, int> sizes;
    for (auto it = std::sregex_iterator (source.begin (), source.end (), declaration); it != std::sregex_iterator ();
	 ++it) {
	sizes[(*it)[2]] = std::stoi ((*it)[1]);
    }

    return rewriteLine (source, std::stoi (match[1]), [&] (const std::string& line) -> std::string {
	// operands only: no swizzled/indexed names, no calls, not the variable being assigned
	static const std::regex identifier (R"((^|[^.\w])([A-Za-z_]\w*)(?!\s*([.\[(\w]|=[^=])))");
	std::set<std::string> candidates;
	for (auto it = std::sregex_iterator (line.begin (), line.end (), identifier); it != std::sregex_iterator ();
	     ++it) {
	    const auto size = sizes.find ((*it)[2]);
	    if (size != sizes.end () && size->second == bigger) {
		candidates.insert ((*it)[2]);
	    }
	}
	if (candidates.size () != 1) {
	    return "";
	}
	const std::string& name = *candidates.begin ();
	const std::string swizzle = std::string (".xyzw").substr (0, smaller + 1);
	sLog.out ("Applied HLSL-style vector truncation (", name, swizzle, ") on shader line ", match[1].str ());
	return std::regex_replace (
	    line, std::regex ("(^|[^.\\w])" + name + "(?!\\s*([.\\[(\\w]|=[^=]))"), "$1" + name + swizzle
	);
    });
}

/** `x ? a : b` with a numeric condition: HLSL treats non-zero as true */
std::string booleanizeCondition (const std::string& source, const std::string& log) {
    static const std::regex error (R"(ERROR: 0:(\d+): '' : boolean expression expected)");
    std::smatch match;
    if (!std::regex_search (log, match, error)) {
	return "";
    }
    return rewriteLine (source, std::stoi (match[1]), [&] (const std::string& line) -> std::string {
	static const std::regex ternary (R"((=|return|\(|,)\s*([A-Za-z_][\w.]*)\s*\?)");
	if (std::distance (std::sregex_iterator (line.begin (), line.end (), ternary), std::sregex_iterator ()) != 1) {
	    return "";
	}
	sLog.out ("Applied HLSL-style boolean condition on shader line ", match[1].str ());
	return std::regex_replace (line, ternary, "$1 bool($2) ?");
    });
}

/** `const float X = u_Value * 0.5;` at global scope: HLSL allows non-constant initializers, use a macro */
std::string macroizeGlobalConstant (const std::string& source, const std::string& log) {
    static const std::regex error (R"(ERROR: 0:(\d+): '=' : global const initializers must be constant)");
    std::smatch match;
    if (!std::regex_search (log, match, error)) {
	return "";
    }
    return rewriteLine (source, std::stoi (match[1]), [&] (const std::string& line) -> std::string {
	static const std::regex constant (R"(^(\s*)const\s+[A-Za-z_]\w*\s+([A-Za-z_]\w*)\s*=\s*([^;]+);\s*$)");
	if (!std::regex_match (line, constant)) {
	    return "";
	}
	sLog.out ("Applied HLSL-style global constant on shader line ", match[1].str ());
	return std::regex_replace (line, constant, "$1#define $2 ($3)");
    });
}

/** a shader defines a function that the renderer's compatibility header already provides as a macro
 *  (e.g. log10): drop the macro before the shader's own definition */
std::string undefineShadowedMacro (const std::string& source, const std::string& log) {
    static const std::regex error (R"(ERROR: 0:(\d+): '' :\s+syntax error, unexpected LEFT_PAREN)");
    std::smatch match;
    if (!std::regex_search (log, match, error)) {
	return "";
    }
    return rewriteLine (source, std::stoi (match[1]), [&] (const std::string& line) -> std::string {
	static const std::regex function (R"(^\s*[A-Za-z_]\w*\s+([A-Za-z_]\w*)\s*\()");
	std::smatch name;
	if (!std::regex_search (line, name, function)
	    || source.find ("#define " + name[1].str () + "(") == std::string::npos) {
	    return "";
	}
	sLog.out ("Dropped the compatibility macro ", name[1].str (), " shadowed by a shader function");
	return "#undef " + name[1].str () + "\n" + line;
    });
}

std::string fixHlslLeniency (const std::string& source, const std::string& log) {
    for (const auto fixer :
	 { truncateMismatchedVectors, booleanizeCondition, macroizeGlobalConstant, undefineShadowedMacro }) {
	if (auto fixed = fixer (source, log); !fixed.empty ()) {
	    return fixed;
	}
    }
    return "";
}

std::unique_ptr<glslang::TShader> parseStage (EShLanguage stage, std::string source, const TBuiltInResource& resources) {
    // a shader can contain several of these spots; each retry fixes one
    for (int attempt = 0; attempt < 16; attempt++) {
	auto shader = std::make_unique<glslang::TShader> (stage);
	const char* text = source.c_str ();
	shader->setStrings (&text, 1);
	shader->setEntryPoint ("main");
	shader->setEnvInput (glslang::EShSourceGlsl, stage, glslang::EShClientOpenGL, 330);
	shader->setEnvClient (glslang::EShClientOpenGL, glslang::EShTargetOpenGL_450);
	shader->setEnvTarget (glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
	shader->setAutoMapLocations (true);
	shader->setAutoMapBindings (true);
	if (shader->parse (&resources, 100, false, EShMsgDefault)) {
	    return shader;
	}

	auto fixed = fixHlslLeniency (source, shader->getInfoLog ());
	if (fixed.empty ()) {
	    sLog.error (
		"GLSL ", stage == EShLangVertex ? "vertex" : "fragment", " unit parsing Failed: ", shader->getInfoLog ()
	    );
	    // for compatibility work: WALLORA_DUMP_FAILED_SHADERS=<folder> keeps the source that failed
	    if (const char* folder = std::getenv ("WALLORA_DUMP_FAILED_SHADERS"); folder != nullptr && *folder != 0) {
		const auto name = std::string (folder) + "/" + std::to_string (std::hash<std::string> {} (source))
		    + (stage == EShLangVertex ? ".vert" : ".frag");
		std::ofstream (name) << source;
		sLog.error ("Failed shader saved to ", name);
	    }
	    return nullptr;
	}
	source = std::move (fixed);
    }
    sLog.error ("GLSL ", stage == EShLangVertex ? "vertex" : "fragment", " unit parsing Failed: too many fixes needed");
    return nullptr;
}
} // namespace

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

std::pair<std::string, std::string> GLSLContext::toGlsl (const std::string& vertex, const std::string& fragment) {
    // the shaders must outlive the program that links them
    const auto vertexShader = parseStage (EShLangVertex, vertex, BuiltInResource);
    if (vertexShader == nullptr) {
	return { "", "" };
    }
    const auto fragmentShader = parseStage (EShLangFragment, fragment, BuiltInResource);
    if (fragmentShader == nullptr) {
	return { "", "" };
    }
    glslang::TProgram program;
    program.addShader (vertexShader.get ());
    program.addShader (fragmentShader.get ());

    if (!program.link (EShMsgDefault)) {
	sLog.error ("Program Linking Failed: ", program.getInfoLog ());
	return { "", "" };
    }

    std::vector<uint32_t> spirv;
    glslang::GlslangToSpv (*program.getIntermediate (EShLangVertex), spirv);

    spirv_cross::CompilerGLSL vertexCompiler (spirv);
    spirv_cross::CompilerGLSL::Options options;
    options.version = 330;
    options.es = false;
    vertexCompiler.set_common_options (options);

    spirv.clear ();
    glslang::GlslangToSpv (*program.getIntermediate (EShLangFragment), spirv);

    spirv_cross::CompilerGLSL fragmentCompiler (spirv);
    options.version = 330;
    options.es = false;
    fragmentCompiler.set_common_options (options);

    return { vertexCompiler.compile () + "#if 0\n" + vertex + "\n#endif",
	     fragmentCompiler.compile () + "#if 0\n" + fragment + "\n#endif" };
}

std::unique_ptr<GLSLContext> GLSLContext::sInstance = nullptr;