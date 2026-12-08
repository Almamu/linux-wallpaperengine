#include "PauseSignals.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <sys/eventfd.h>
#include <unistd.h>

using namespace WallpaperEngine::Application;

namespace {
std::atomic<ApplicationContext*> gContext = nullptr;

void pauseHandler (const int signal) {
    ApplicationContext* context = gContext.load ();

    if (context == nullptr) {
	return;
    }

    // only lock-free atomics and write () are safe in a signal handler, the render loop does the actual
    // pausing and resuming
    context->state.general.pauseRequested.store (signal == SIGUSR1);

    // wake up a driver blocked waiting on the display server, which may not send anything while the
    // wallpaper isn't visible
    if (const int fd = context->state.general.pauseWakeFd; fd != -1) {
	const int savedErrno = errno;
	constexpr uint64_t one = 1;
	// can only fail if the counter is about to overflow, which still leaves it readable
	[[maybe_unused]] const ssize_t written = write (fd, &one, sizeof (one));
	errno = savedErrno;
    }
}
} // namespace

static_assert (std::atomic<bool>::is_always_lock_free, "pauseRequested is written from a signal handler");
static_assert (std::atomic<ApplicationContext*>::is_always_lock_free, "gContext is read from a signal handler");

PauseSignals::PauseSignals (ApplicationContext& context) : m_context (context) {
    // without it, a pause still happens, just not until the display server sends something
    context.state.general.pauseWakeFd = eventfd (0, EFD_NONBLOCK | EFD_CLOEXEC);

    gContext.store (&context);
    std::signal (SIGUSR1, pauseHandler);
    std::signal (SIGUSR2, pauseHandler);
}

PauseSignals::~PauseSignals () {
    std::signal (SIGUSR1, SIG_IGN);
    std::signal (SIGUSR2, SIG_IGN);
    gContext.store (nullptr);

    if (const int fd = this->m_context.state.general.pauseWakeFd; fd != -1) {
	this->m_context.state.general.pauseWakeFd = -1;
	close (fd);
    }
}

void PauseSignals::drainWakeFd (const int fd) {
    uint64_t count;

    // non-blocking, and one read resets an eventfd's counter
    while (read (fd, &count, sizeof (count)) == -1 && errno == EINTR) { }
}
