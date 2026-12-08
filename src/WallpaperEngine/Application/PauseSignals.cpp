#include "PauseSignals.h"

#include <atomic>
#include <csignal>

using namespace WallpaperEngine::Application;

namespace {
std::atomic<ApplicationContext*> gContext = nullptr;

void pauseHandler (const int signal) {
    ApplicationContext* context = gContext.load ();

    if (context == nullptr) {
	return;
    }

    // only lock-free atomics are safe in a signal handler, the render loop does the actual pausing and resuming
    context->state.general.pauseRequested.store (signal == SIGUSR1);
}
} // namespace

static_assert (std::atomic<bool>::is_always_lock_free, "pauseRequested is written from a signal handler");
static_assert (std::atomic<ApplicationContext*>::is_always_lock_free, "gContext is read from a signal handler");

PauseSignals::PauseSignals (ApplicationContext& context) {
    gContext.store (&context);
    std::signal (SIGUSR1, pauseHandler);
    std::signal (SIGUSR2, pauseHandler);
}

PauseSignals::~PauseSignals () {
    std::signal (SIGUSR1, SIG_IGN);
    std::signal (SIGUSR2, SIG_IGN);
    gContext.store (nullptr);
}
