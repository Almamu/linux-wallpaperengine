#include <catch2/catch_test_macros.hpp>

#include "WallpaperEngine/Application/ApplicationContext.h"
#include "WallpaperEngine/Application/PauseSignals.h"

#include <csignal>

using WallpaperEngine::Application::ApplicationContext;
using WallpaperEngine::Application::PauseSignals;

namespace {
const char* pauseArgv[] = { "linux-wallpaperengine" };
}

TEST_CASE ("SIGUSR1 requests a pause and SIGUSR2 clears it") {
    ApplicationContext context (1, const_cast<char**> (pauseArgv));
    PauseSignals signals (context);

    REQUIRE_FALSE (context.state.general.pauseRequested);

    // raise () runs the handler before returning
    REQUIRE (std::raise (SIGUSR1) == 0);
    REQUIRE (context.state.general.pauseRequested);

    // repeated requests change nothing
    REQUIRE (std::raise (SIGUSR1) == 0);
    REQUIRE (context.state.general.pauseRequested);

    REQUIRE (std::raise (SIGUSR2) == 0);
    REQUIRE_FALSE (context.state.general.pauseRequested);

    REQUIRE (std::raise (SIGUSR2) == 0);
    REQUIRE_FALSE (context.state.general.pauseRequested);
}

TEST_CASE ("SIGUSR1 and SIGUSR2 are ignored once PauseSignals is gone") {
    ApplicationContext context (1, const_cast<char**> (pauseArgv));

    { PauseSignals signals (context); }

    // their default action would terminate the test runner here
    REQUIRE (std::raise (SIGUSR1) == 0);
    REQUIRE (std::raise (SIGUSR2) == 0);
    REQUIRE_FALSE (context.state.general.pauseRequested);
}

TEST_CASE ("PauseSignals routes signals to the context it was last given") {
    ApplicationContext first (1, const_cast<char**> (pauseArgv));
    ApplicationContext second (1, const_cast<char**> (pauseArgv));

    {
	PauseSignals signals (first);
	REQUIRE (std::raise (SIGUSR1) == 0);
    }

    PauseSignals signals (second);
    REQUIRE (std::raise (SIGUSR1) == 0);

    REQUIRE (first.state.general.pauseRequested);
    REQUIRE (second.state.general.pauseRequested);

    REQUIRE (std::raise (SIGUSR2) == 0);

    // the first one is no longer routed to, so it keeps its last state
    REQUIRE (first.state.general.pauseRequested);
    REQUIRE_FALSE (second.state.general.pauseRequested);
}
