#pragma once

#ifdef ENABLE_WAYLAND

#include <chrono>
#include <glm/vec4.hpp>

#include "FullScreenDetector.h"

struct wl_display;
struct wl_registry;
struct zwlr_foreign_toplevel_manager_v1;

namespace WallpaperEngine::Render::Drivers::Detectors {

class WaylandFullScreenDetector;

struct WaylandFullscreenDetectorCallbackData {
    WaylandFullScreenDetector* detector;
    uint32_t* fullscreenCount;
};

class WaylandFullScreenDetector final : public FullScreenDetector {
public:
    explicit WaylandFullScreenDetector (Application::ApplicationContext& appContext);
    ~WaylandFullScreenDetector () override;

    [[nodiscard]] bool anythingFullscreen () const override;
    void reset () override;

private:
    wl_display* m_display = nullptr;
    zwlr_foreign_toplevel_manager_v1* m_toplevelManager = nullptr;

    uint32_t m_fullscreenCount = 0;
    /** Last toplevel-state refresh; a roundtrip every rendered frame is wasted compositor I/O */
    mutable std::chrono::steady_clock::time_point m_lastRefresh {};

    WaylandFullscreenDetectorCallbackData m_callbackData {};

    friend void
    handleGlobal (void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version);
};
} // namespace WallpaperEngine::Render::Drivers::Detectors

#endif /* ENABLE_WAYLAND */
