#include "VideoDriver.h"

#include "WallpaperEngine/Application/WallpaperApplication.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

#include <algorithm>

using namespace WallpaperEngine::Input;
using namespace WallpaperEngine::Render::Drivers;

VideoDriver::VideoDriver (WallpaperApplication& app, MouseInput& mouseInput) :
    m_app (app), m_inputContext (mouseInput) { }

WallpaperApplication& VideoDriver::getApp () const { return this->m_app; }

InputContext& VideoDriver::getInputContext () { return this->m_inputContext; }

std::chrono::milliseconds VideoDriver::FrameBudget::charge (const FrameClock::duration spent, const int fps) {
    if (fps <= 0) return {};
    this->remaining -= spent;
    if (this->remaining < FrameClock::duration::zero () || this->frameCount >= fps - 1) {
        this->remaining = std::chrono::seconds (1);
        this->frameCount = 0;
    } else {
        ++this->frameCount;
    }
    return std::max (std::chrono::milliseconds::zero (), std::chrono::duration_cast<std::chrono::milliseconds> (
        this->remaining / (fps - this->frameCount) - spent));
}

std::optional<VideoDriver::FrameClock::time_point> VideoDriver::spriteSheetFrameDeadline (
    const Output::OutputViewport* output, int fps, FrameClock::time_point now, bool reset
) {
    auto& pacing = this->m_spriteSheetPacing;
    const auto scene = output != nullptr && this->getOutput ().getViewports ().size () == 1
        ? this->getApp ().getSpriteSheetPacedScene (output->name) : nullptr;
    if (!scene) {
        pacing = {};
        return std::nullopt;
    }
    if (reset || pacing.scene.lock () != scene || pacing.viewport != output->viewport) {
        pacing = { .scene = scene, .viewport = output->viewport };
    }
    if (!pacing.spriteDeadline || now < *pacing.spriteDeadline || fps <= 0) return pacing.spriteDeadline;
    if (!pacing.fpsDeadline) {
        // Native charges the actual draw and sprite wait to a one-second frame
        // budget before applying any residual FPS wait.
        pacing.fpsWaitStart = now;
        pacing.fpsDeadline = now + pacing.budget.charge (now - pacing.frameStart, fps);
    }
    return pacing.fpsDeadline;
}

void VideoDriver::beginSpriteSheetFrame (FrameClock::time_point now) {
    auto& pacing = this->m_spriteSheetPacing;
    if (pacing.fpsDeadline) pacing.budget.remaining -= now - pacing.fpsWaitStart;
    pacing.frameStart = now;
}

bool VideoDriver::finishSpriteSheetFrame (FrameClock::time_point now) {
    auto& pacing = this->m_spriteSheetPacing;
    const auto scene = pacing.scene.lock ();
    if (!scene) return false;
    if (const auto delay = scene->getSpriteSheetRefreshDelay ()) {
        pacing.spriteDeadline = now + *delay;
        pacing.fpsDeadline.reset ();
        return true;
    }
    pacing = { .scene = scene, .viewport = pacing.viewport };
    return false;
}