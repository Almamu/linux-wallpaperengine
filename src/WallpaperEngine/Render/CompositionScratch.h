#pragma once

#include <memory>

namespace WallpaperEngine::Render::Wallpapers { class CScene; }

namespace WallpaperEngine::Render {
class CFBO;

struct CompositionScratchBinding {
    const Wallpapers::CScene* scene;
    const CFBO* logicalSource;
    std::shared_ptr<const CFBO> scratch;
};

extern thread_local const CompositionScratchBinding* activeCompositionScratch;
}
