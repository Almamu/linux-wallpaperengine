#pragma once

#include "ApplicationContext.h"

namespace WallpaperEngine::Application {
/**
 * Lets other programs pause the wallpaper: SIGUSR1 pauses it and SIGUSR2 resumes it, the same way
 * a fullscreen window does.
 *
 * While alive, both signals set or clear ApplicationState's pauseRequested on the given context and
 * make its pauseWakeFd readable, so a driver waiting on the display server wakes up to act on them.
 * Once destroyed they're ignored, so a late signal neither reaches a destroyed context nor
 * terminates the process (their default action). Only one may exist at a time.
 */
class PauseSignals {
public:
    explicit PauseSignals (ApplicationContext& context);
    ~PauseSignals ();

    PauseSignals (const PauseSignals&) = delete;
    PauseSignals& operator= (const PauseSignals&) = delete;
    PauseSignals (PauseSignals&&) = delete;
    PauseSignals& operator= (PauseSignals&&) = delete;

    /**
     * Clears a readable pauseWakeFd once a driver has woken up on it
     *
     * @param fd The context's pauseWakeFd
     */
    static void drainWakeFd (int fd);

private:
    ApplicationContext& m_context;
};
} // namespace WallpaperEngine::Application
