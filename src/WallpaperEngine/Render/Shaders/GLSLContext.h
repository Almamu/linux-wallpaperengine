#pragma once

#include <memory>
#include <mutex>
#include <ostream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace WallpaperEngine::Render::Shaders {
inline constexpr char AuthoredModelClip[] = "LWE_AUTHORED_MODEL_CLIP";

inline bool usesStockAmbientBlend (const std::string& shader) {
    return shader == "generic" || shader == "generic2" || shader == "generic3" || shader == "generic4"
	|| shader == "chroma4";
}

class GLSLContext {
public:
    /**
     * Types of shaders
     */
    enum UnitType { UnitType_Vertex = 0, UnitType_Fragment = 1 };

    GLSLContext ();
    ~GLSLContext ();

    [[nodiscard]] std::pair<std::string, std::string> toGlsl (const std::string& vertex, const std::string& fragment);

    [[nodiscard]] std::pair<std::string, std::string> toGlsl (
	const std::string& vertex, const std::string& fragment, bool flipVertexY
    );

    [[nodiscard]] std::string preprocess (UnitType type, const std::string& source);

    [[nodiscard]] static GLSLContext& get ();

private:
    static std::unique_ptr<GLSLContext> sInstance;
    /**
     * toGlsl is a pure function of the source strings and raster convention; wallpapers share the stock
     * assets/shaders sources and switch-backs reuse identical units, so the
     * glslang -> SPIR-V -> SPIRV-Cross round trip is memoized here. Guarded by a
     * mutex so a future worker-thread caller stays safe.
     */
    std::mutex m_cacheMutex;
    std::unordered_map<std::string, std::pair<std::string, std::string>> m_cache;
    /** Source and translated text retained by m_cache (map overhead excluded). */
    size_t m_cacheBytes = 0;
};
} // namespace WallpaperEngine::Render::Shaders
