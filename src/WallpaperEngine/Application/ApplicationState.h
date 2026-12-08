#pragma once

#include <atomic>

#include "ApplicationContext.h"

namespace WallpaperEngine::Application {
/**
 * Represents current application state
 */
class ApplicationState {
public:
    struct {
	bool keepRunning;
	/** Set by SIGUSR1 and cleared by SIGUSR2, lets other programs pause the wallpaper */
	std::atomic<bool> pauseRequested;
	/**
	 * Becomes readable when pauseRequested changes (an eventfd, -1 if there's none), so a driver
	 * waiting on the display server can wake up and let the render loop act on it
	 */
	int pauseWakeFd = -1;
    } general {};

    struct {
	bool enabled;
	int volume;
    } audio {};

    struct {
	bool enabled;
    } mouse {};
};
} // namespace WallpaperEngine::Application