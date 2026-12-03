#include "ApplicationContext.h"

#include "Steam/FileSystem/FileSystem.h"
#include "WallpaperEngine/Data/JSON.h"
#include "WallpaperEngine/Logging/Log.h"
#include "WallpaperEngine/Render/Shaders/ShaderDiskCache.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>

#include <argparse/argparse.hpp>

#define WORKSHOP_APP_ID 431960
#define APP_DIRECTORY "wallpaper_engine"

using namespace WallpaperEngine::Application;
using WallpaperEngine::Data::JSON::JSON;
using WallpaperEngine::Data::JSON::parseCompatible;

uint32_t ApplicationContext::calculateTextureReduction (
    TextureResolution quality, bool perspective, glm::ivec2 authoredSize, glm::ivec2 outputSize
) {
    if (quality == TextureResolution::Full) return 1;
    if (quality == TextureResolution::Half) return 2;
    const float outputArea = float (std::max (2, outputSize.x)) * float (std::max (2, outputSize.y));
    // Native multiplies authored dimensions as signed 32-bit integers before conversion.
    const int32_t authoredArea = static_cast<int32_t> (
	static_cast<uint32_t> (authoredSize.x) * static_cast<uint32_t> (authoredSize.y)
    );
    const bool reduced = perspective ? outputArea < 1969920.0f
	: outputArea * 3.9000000953674316f < static_cast<float> (authoredArea);
    return reduced ? 2 : 1;
}

std::filesystem::path ApplicationContext::resolvePlaylistItemPath (const std::string& raw) const {
    if (raw.empty ()) {
	return {};
    }

    std::string cleaned = raw;

    constexpr std::string_view windowsPrefix = "\\\\?\\";

    if (cleaned.rfind (windowsPrefix, 0) == 0) {
	cleaned = cleaned.substr (windowsPrefix.length ());
    }

    std::replace (cleaned.begin (), cleaned.end (), '\\', '/');

    if (cleaned.size () > 1 && cleaned[1] == ':') {
	cleaned = cleaned.substr (2);
    }

    if (!cleaned.empty () && cleaned.front () != '/') {
	cleaned.insert (cleaned.begin (), '/');
    }

    std::filesystem::path path = std::filesystem::path (cleaned).lexically_normal ();

    if (std::filesystem::is_regular_file (path)) {
	path = path.parent_path ();
    }

    return path;
}

std::filesystem::path ApplicationContext::configFilePath () const {
    try {
	return Steam::FileSystem::appDirectory (APP_DIRECTORY, "") / "config.json";
    } catch (std::runtime_error&) {
	sLog.exception ("Cannot locate wallpaper engine installation to read config.json");
	return {};
    }
}

std::optional<JSON> ApplicationContext::parseConfigJson (const std::filesystem::path& path) const {
    if (path.empty ()) {
	return std::nullopt;
    }

    std::ifstream configFile (path);

    if (!configFile.is_open ()) {
	sLog.exception ("Cannot open wallpaper engine config file at ", path);
	return std::nullopt;
    }

    try {
	std::ostringstream contents;
	contents << configFile.rdbuf ();
	return parseCompatible (contents.str (), path.string ());
    } catch (const std::exception& e) {
	sLog.error ("Failed parsing wallpaper engine config.json: ", e.what ());
	return std::nullopt;
    }
}

std::optional<ApplicationContext::PlaylistDefinition>
ApplicationContext::buildPlaylistDefinition (const JSON& playlistJson, const std::string& fallbackName) const {
    PlaylistDefinition definition;
    definition.name = playlistJson.optional<std::string> ("name", fallbackName);
    definition.settings = this->parsePlaylistSettings (playlistJson);
    definition.items
	= this->collectPlaylistItems (playlistJson, definition.name.empty () ? fallbackName : definition.name);

    if (definition.items.empty ()) {
	return std::nullopt;
    }

    if (definition.name.empty ()) {
	if (fallbackName.empty ()) {
	    sLog.error ("Skipping playlist with no name");
	    return std::nullopt;
	}

	definition.name = fallbackName;
    }

    return definition;
}

ApplicationContext::PlaylistSettings ApplicationContext::parsePlaylistSettings (const JSON& playlistJson) const {
    PlaylistSettings settings;
    const auto settingsJson = playlistJson.optional ("settings");
    settings.delayMinutes = settingsJson ? settingsJson->optional<uint32_t> ("delay", 60) : 60;
    settings.mode = settingsJson ? settingsJson->optional<std::string> ("mode", "timer") : "timer";
    settings.order = settingsJson ? settingsJson->optional<std::string> ("order", "sequential") : "sequential";
    settings.updateOnPause = settingsJson ? settingsJson->optional<bool> ("updateonpause", false) : false;
    settings.videoSequence = settingsJson ? settingsJson->optional<bool> ("videosequence", false) : false;
    return settings;
}

std::vector<std::filesystem::path>
ApplicationContext::collectPlaylistItems (const JSON& playlistJson, const std::string& name) const {
    std::vector<std::filesystem::path> items;
    const auto jsonItems = playlistJson.optional ("items");

    if (!jsonItems.has_value () || !jsonItems->is_array ()) {
	sLog.error ("Skipping playlist ", name, ": missing items");
	return items;
    }

    for (const auto& rawItem : *jsonItems) {
	if (!rawItem.is_string ()) {
	    continue;
	}

	auto resolvedPath = this->resolvePlaylistItemPath (rawItem.get<std::string> ());

	if (resolvedPath.empty ()) {
	    continue;
	}

	if (!std::filesystem::exists (resolvedPath)) {
	    sLog.error ("Skipping playlist item not found: ", resolvedPath.string ());
	    continue;
	}

	items.push_back (resolvedPath);
    }

    if (items.empty ()) {
	sLog.error ("Skipping playlist ", name, ": no usable items found");
    }

    return items;
}

void ApplicationContext::registerPlaylist (PlaylistDefinition&& definition) {
    this->m_configPlaylists.insert_or_assign (definition.name, std::move (definition));
}

void ApplicationContext::loadPlaylistsFromConfig () {
    if (this->m_loadedConfigPlaylists) {
	return;
    }

    this->m_loadedConfigPlaylists = true;

    const auto configPath = this->configFilePath ();
    const auto root = this->parseConfigJson (configPath);
    if (!root.has_value ()) {
	return;
    }

    const auto steamUser = root->optional ("steamuser");

    if (!steamUser.has_value ()) {
	sLog.exception ("Cannot find steamuser section in config.json");
    }

    auto addPlaylist = [this] (const JSON& playlistJson, const std::string& fallbackName) {
	auto definition = this->buildPlaylistDefinition (playlistJson, fallbackName);
	if (!definition) {
	    return;
	}
	this->registerPlaylist (std::move (*definition));
    };

    if (const auto general = steamUser->optional ("general")) {
	if (const auto playlists = general->optional ("playlists")) {
	    for (const auto& playlist : *playlists) {
		try {
		    addPlaylist (playlist, playlist.optional<std::string> ("name", ""));
		} catch (const std::exception& e) {
		    sLog.error ("Failed parsing playlist: ", e.what ());
		}
	    }
	}
    }

    if (const auto wallpaperConfig = steamUser->optional ("wallpaperconfig")) {
	if (const auto selected = wallpaperConfig->optional ("selectedwallpapers")) {
	    for (const auto& entry : selected->items ()) {
		const auto playlist = entry.value ().optional ("playlist");

		if (!playlist.has_value ()) {
		    continue;
		}

		try {
		    addPlaylist (*playlist, entry.key ());
		} catch (const std::exception& e) {
		    sLog.error ("Failed parsing playlist for ", entry.key (), ": ", e.what ());
		}
	    }
	}
    }
}

const ApplicationContext::PlaylistDefinition& ApplicationContext::getPlaylistFromConfig (const std::string& name) {
    if (!this->m_loadedConfigPlaylists) {
	this->loadPlaylistsFromConfig ();
    }

    const auto cur = this->m_configPlaylists.find (name);

    if (cur == this->m_configPlaylists.end ()) {
	std::string available;

	for (auto it = this->m_configPlaylists.begin (); it != this->m_configPlaylists.end (); ++it) {
	    available += it->first;
	    if (std::next (it) != this->m_configPlaylists.end ()) {
		available += ", ";
	    }
	}

	const std::string availableText = available.empty () ? "" : std::string (". Available: ") + available;

	sLog.exception ("Playlist not found in config.json: ", name, availableText);
	throw std::runtime_error ("Playlist not found: " + name);
    }

    return cur->second;
}

ApplicationContext::ApplicationContext (int argc, char* argv[]) : m_argc (argc), m_argv (argv) {
    for (const char* name : { "LC_ALL", "LC_MESSAGES", "LANG" }) {
	if (const char* value = std::getenv (name); value && *value) {
	    this->setLanguage (value);
	    break;
	}
    }
}

std::string ApplicationContext::normalizeLanguage (std::string language) {
    std::transform (language.begin (), language.end (), language.begin (), [] (unsigned char c) {
	return c == '_' ? '-' : static_cast<char> (std::tolower (c));
    });
    language = language.substr (0, language.find_first_of (".@:"));
    const std::string base = language.substr (0, language.find ('-'));
    if (base == "zh") {
	return language == "zh-cht" || language.starts_with ("zh-hant")
	    || language == "zh-tw" || language == "zh-hk" || language == "zh-mo" ? "zh-cht" : "zh-chs";
    }
    if (base == "no") return "nb-no";
    // Wallpaper Engine exposes UI translation codes, not arbitrary locale regions.
    static constexpr std::string_view languages[] = {
	"ar-sa", "be-by", "bg-bg", "cs-cz", "da-dk", "de-de", "el-gr", "en-us", "es-es", "eu-es",
	"fa-ir", "fi-fi", "fr-fr", "he-il", "hu-hu", "id-id", "it-it", "ja-jp", "ko-kr", "lt-lt",
	"nb-no", "nl-nl", "pl-pl", "pt-pt", "pt-br", "ro-ro", "ru-ru", "sk-sk", "sl-si", "sv-se",
	"th-th", "tr-tr", "uk-ua", "vi-vn"
    };
    for (const auto code : languages) if (code == language) return std::string (code);
    for (const auto code : languages) if (code.starts_with (base + "-")) return std::string (code);
    return "en-us";
}

std::string ApplicationContext::getLanguage () const {
    const std::lock_guard lock (m_languageMutex);
    return m_language;
}

void ApplicationContext::setLanguage (const std::string& language) {
    const auto normalized = normalizeLanguage (language);
    const std::lock_guard lock (m_languageMutex);
    m_language = normalized;
}

void ApplicationContext::loadSettingsFromArgv () {
    std::string lastScreen;

    argparse::ArgumentParser program ("linux-wallpaperengine", "0.0", argparse::default_arguments::help);

    auto& backgroundGroup = program.add_group ("Background options");
    auto& backgroundMode = backgroundGroup.add_mutually_exclusive_group (false);

    backgroundGroup.add_argument ("background id")
	.help ("The background to use as default for screens with no background specified")
	.default_value ("")
	.action ([this] (const std::string& value) -> void {
	    if (!value.empty ()) {
		this->settings.general.defaultBackground = translateBackground (value);
	    }
	});

    backgroundMode.add_argument ("-w", "--window")
	.help ("Window geometry to use for the given screen")
	.action ([this] (const std::string& value) -> void {
	    if (this->settings.render.mode == DESKTOP_BACKGROUND) {
		sLog.exception ("Cannot run in both background and window mode");
	    }
	    if (this->settings.render.mode == EXPLICIT_WINDOW) {
		sLog.exception ("Only one window at a time can be specified in explicit window mode");
	    }

	    this->settings.render.mode = EXPLICIT_WINDOW;

	    if (value.empty ()) {
		sLog.exception ("Window geometry cannot be empty");
	    }

	    const char* str = value.c_str ();
	    const char* delim1 = strchr (str, 'x');
	    const char* delim2 = delim1 ? strchr (delim1 + 1, 'x') : nullptr;
	    const char* delim3 = delim2 ? strchr (delim2 + 1, 'x') : nullptr;

	    if (delim1 == nullptr || delim2 == nullptr || delim3 == nullptr) {
		sLog.exception ("Window geometry must be in the format: XxYxWxH");
	    }

	    this->settings.render.window.geometry.x = strtol (str, nullptr, 10);
	    this->settings.render.window.geometry.y = strtol (delim1 + 1, nullptr, 10);
	    this->settings.render.window.geometry.z = strtol (delim2 + 1, nullptr, 10);
	    this->settings.render.window.geometry.w = strtol (delim3 + 1, nullptr, 10);
	})
	.append ();
    backgroundMode.add_argument ("-r", "--screen-root")
	.help ("The screen the following settings will have an effect on")
	.action ([this, &lastScreen] (const std::string& value) -> void {
	    if (this->settings.general.screenBackgrounds.find (value)
		!= this->settings.general.screenBackgrounds.end ()) {
		sLog.exception ("Cannot specify the same screen more than once: ", value);
	    }
	    for (const auto& group : this->settings.general.spanGroups) {
		if (std::find (group.screens.begin (), group.screens.end (), value) != group.screens.end ()) {
		    sLog.exception ("--screen-root: screen '", value, "' already belongs to a span group");
		}
	    }
	    if (this->settings.render.mode == EXPLICIT_WINDOW) {
		sLog.exception ("Cannot run in both background and window mode");
	    }

	    this->settings.render.mode = DESKTOP_BACKGROUND;
	    lastScreen = value;
	    this->settings.general.screenBackgrounds[lastScreen] = "";
	    this->settings.general.screenScalings[lastScreen] = this->settings.render.window.scalingMode;
	    this->settings.general.screenClamps[lastScreen] = this->settings.render.window.clamp;
	})
	.append ();
    backgroundGroup.add_argument ("--screen-span")
	.help ("Comma-separated list of screens to span a single wallpaper across")
	.action ([this, &lastScreen] (const std::string& value) -> void {
	    if (this->settings.render.mode == EXPLICIT_WINDOW) {
		sLog.exception ("Cannot run in both background and window mode");
	    }

	    this->settings.render.mode = DESKTOP_BACKGROUND;

	    SpanGroup group;
	    std::string screen;
	    std::istringstream ss (value);

	    while (std::getline (ss, screen, ',')) {
		if (screen.empty ()) {
		    continue;
		}
		if (this->settings.general.screenBackgrounds.find (screen)
		    != this->settings.general.screenBackgrounds.end ()) {
		    sLog.exception ("--screen-span: screen '", screen, "' is already configured individually");
		}
		// reject duplicates within this group
		if (std::find (group.screens.begin (), group.screens.end (), screen) != group.screens.end ()) {
		    sLog.exception ("--screen-span: duplicate screen name '", screen, "'");
		}
		// reject screens already claimed by another span group
		for (const auto& existing : this->settings.general.spanGroups) {
		    if (std::find (existing.screens.begin (), existing.screens.end (), screen)
			!= existing.screens.end ()) {
			sLog.exception ("--screen-span: screen '", screen, "' already belongs to another span group");
		    }
		}
		group.screens.push_back (screen);
	    }

	    if (group.screens.size () < 2) {
		sLog.exception ("--screen-span requires at least two comma-separated screen names");
	    }

	    group.scaling = this->settings.render.window.scalingMode;
	    group.clamp = this->settings.render.window.clamp;
	    this->settings.general.spanGroups.push_back (std::move (group));
	    // set lastScreen to a synthetic name so --bg/--scaling/--clamp can target this group
	    lastScreen = "span:" + value;
	    // register the synthetic name in screenBackgrounds so the rest of the pipeline sees it
	    this->settings.general.screenBackgrounds[lastScreen] = "";
	})
	.append ();
    backgroundGroup.add_argument ("-b", "--bg")
	.help ("After --screen-root or --screen-span, specifies the background to use")
	.action ([this, &lastScreen] (const std::string& value) -> void {
	    this->settings.general.screenBackgrounds[lastScreen] = translateBackground (value);
	    // set the default background to the last one used
	    this->settings.general.defaultBackground = translateBackground (value);
	    // if this targets a span group, update the group's background too
	    if (lastScreen.rfind ("span:", 0) == 0 && !this->settings.general.spanGroups.empty ()) {
		this->settings.general.spanGroups.back ().background = translateBackground (value);
	    }
	})
	.append ();
    backgroundGroup.add_argument ("--playlist")
	.help (
	    "Uses a playlist from wallpaper engine's config.json. If used after --screen-root it is applied to that "
	    "screen, otherwise it is used in window mode."
	)
	.action ([this, &lastScreen] (const std::string& value) -> void {
	    const auto& playlist = this->getPlaylistFromConfig (value);

	    if (lastScreen.empty ()) {
		this->settings.general.defaultPlaylist = playlist;
		if (this->settings.general.defaultBackground.empty () && !playlist.items.empty ()) {
		    this->settings.general.defaultBackground = playlist.items.front ();
		}
	    } else {
		this->settings.general.screenPlaylists[lastScreen] = playlist;
		if (!playlist.items.empty ()) {
		    this->settings.general.screenBackgrounds[lastScreen] = playlist.items.front ();
		}

		if (this->settings.general.defaultBackground.empty () && !playlist.items.empty ()) {
		    this->settings.general.defaultBackground = playlist.items.front ();
		}
	    }
	})
	.append ();
    backgroundGroup.add_argument ("--scaling")
	.help (
	    "Scaling mode to use when rendering the background, this applies to the previous --window, --screen-root, "
	    "or --screen-span output, or the default background if no other background is specified"
	)
	.choices ("stretch", "fit", "fill", "center", "default")
	.action ([this, &lastScreen] (const std::string& value) -> void {
	    WallpaperEngine::Render::WallpaperState::TextureUVsScaling mode;

	    if (value == "stretch") {
		mode = WallpaperEngine::Render::WallpaperState::TextureUVsScaling::StretchUVs;
	    } else if (value == "fit") {
		mode = WallpaperEngine::Render::WallpaperState::TextureUVsScaling::ZoomFitUVs;
	    } else if (value == "fill") {
		mode = WallpaperEngine::Render::WallpaperState::TextureUVsScaling::ZoomFillUVs;
	    } else if (value == "center") {
		mode = WallpaperEngine::Render::WallpaperState::TextureUVsScaling::CenterUVs;
	    } else if (value == "default") {
		mode = WallpaperEngine::Render::WallpaperState::TextureUVsScaling::DefaultUVs;
	    } else {
		sLog.exception ("Invalid scaling mode: ", value);
	    }

	    if (this->settings.render.mode == DESKTOP_BACKGROUND) {
		this->settings.general.screenScalings[lastScreen] = mode;
		// also update span group if targeting one
		if (lastScreen.rfind ("span:", 0) == 0 && !this->settings.general.spanGroups.empty ()) {
		    this->settings.general.spanGroups.back ().scaling = mode;
		}
	    } else {
		this->settings.render.window.scalingMode = mode;
	    }
	})
	.append ();
    backgroundGroup.add_argument ("--clamp")
	.help (
	    "Clamp mode to use when rendering the background, this applies to the previous --window, --screen-root, "
	    "or --screen-span output, or the default background if no other background is specified"
	)
	.choices ("clamp", "border", "repeat")
	.action ([this, &lastScreen] (const std::string& value) -> void {
	    TextureFlags flags;

	    if (value == "clamp") {
		flags = TextureFlags_ClampUVs;
	    } else if (value == "border") {
		flags = TextureFlags_ClampUVsBorder;
	    } else if (value == "repeat") {
		flags = TextureFlags_NoFlags;
	    } else {
		sLog.exception ("Invalid clamp mode: ", value);
	    }

	    if (this->settings.render.mode == DESKTOP_BACKGROUND) {
		this->settings.general.screenClamps[lastScreen] = flags;
		// also update span group if targeting one
		if (lastScreen.rfind ("span:", 0) == 0 && !this->settings.general.spanGroups.empty ()) {
		    this->settings.general.spanGroups.back ().clamp = flags;
		}
	    } else {
		this->settings.render.window.clamp = flags;
	    }
	})
	.append ();

    backgroundGroup.add_argument ("--layer")
	.help (
	    "Wayland-only: which wlr-layer-shell layer to anchor the wallpaper to "
	    "(background, bottom, top, overlay). Default: bottom. "
	    "Use 'background' on niri to pair with the `place-within-backdrop` layer-rule, "
	    "otherwise the wallpaper will be cloned to every workspace in the overview."
	)
	.choices ("background", "bottom", "top", "overlay")
	.default_value (std::string ("bottom"))
	.action ([this] (const std::string& value) -> void {
	    if (value == "background") {
		this->settings.render.wayland.layer = WAYLAND_LAYER_BACKGROUND;
	    } else if (value == "bottom") {
		this->settings.render.wayland.layer = WAYLAND_LAYER_BOTTOM;
	    } else if (value == "top") {
		this->settings.render.wayland.layer = WAYLAND_LAYER_TOP;
	    } else if (value == "overlay") {
		this->settings.render.wayland.layer = WAYLAND_LAYER_OVERLAY;
	    } else {
		sLog.exception ("Invalid wlr-layer-shell layer: ", value);
	    }
	});

    auto& performanceGroup = program.add_group ("Performance options");

    performanceGroup.add_argument ("--disable-persistent-cache")
        .help ("Bypass persistent shader cache reads and writes without deleting cached files. In-memory and driver caches remain enabled.")
        .flag ()
        .action ([] (const std::string&) { Render::Shaders::ShaderDiskCache::get ().disable (); });

    performanceGroup.add_argument ("-f", "--fps")
	.help ("Limits the FPS to the given number, useful to keep battery consumption low")
	.default_value (30)
	.store_into (this->settings.render.maximumFPS);

    performanceGroup.add_argument ("--show-fps")
        .help ("Show measured rendering FPS in the top-left corner of each wallpaper output")
        .flag ()
        .store_into (this->settings.render.showFps);

    performanceGroup.add_argument ("--show-load-details")
	.help ("Show the last wallpaper switch's load time with the phases that contributed to it, "
	       "beside the FPS counter. --show-fps alone shows only the total")
	.flag ()
	.store_into (this->settings.render.showLoadDetails);

    performanceGroup.add_argument ("--render-scale")
	.help (
	    "Scene supersampling factor (1.0 = native). Values above 1.0 improve edge quality at increased GPU "
	    "and VRAM cost; values below 1.0 trade quality for performance. Clamped to 0.5-2.0."
	)
	.scan<'g', float> ()
	.default_value (1.0f)
	.store_into (this->settings.render.renderScale);

    performanceGroup.add_argument ("--texture-resolution")
	.help ("Source texture and local image-effect resolution: full, half or auto. Default: full. "
	       "Half skips the largest authored mip when available; auto selects per scene at load time. Output resolution stays unchanged.")
	.choices ("full", "half", "auto")
	.default_value (std::string ("full"))
	.nargs (1)
	.action ([this] (const std::string& value) -> void {
	    this->settings.render.textureResolution = value == "half" ? TextureResolution::Half
		: value == "auto" ? TextureResolution::Auto : TextureResolution::Full;
	});

    performanceGroup.add_argument ("--msaa")
	.help (
	    "Scene geometry multisampling before post-processing: off, 2, 4, or 8 samples. Default: 2. "
	    "Independent from --render-scale."
	)
	.choices ("off", "2", "4", "8")
	.default_value (std::string ("2"))
	.nargs (1)
	.action ([this] (const std::string& value) -> void {
	    this->settings.render.msaaSamples = value == "off" ? 1 : static_cast<uint32_t> (std::stoul (value));
	});

    performanceGroup.add_argument ("--post-processing")
	.help ("Scene post-processing: disabled, enabled (ordinary bloom), or ultra (authored HDR bloom). Default: enabled.")
	.choices ("disabled", "enabled", "ultra")
	.default_value (std::string ("enabled"))
	.nargs (1)
	.action ([this] (const std::string& value) -> void {
	    this->settings.render.postProcessing = value == "disabled" ? PostProcessing::Disabled
		: value == "ultra" ? PostProcessing::Ultra : PostProcessing::Enabled;
	});

    performanceGroup.add_argument ("--reflection")
	.help ("Legacy planar reflections for perspective models: enabled or disabled. Default: enabled.")
	.choices ("enabled", "disabled")
	.default_value (std::string ("enabled"))
	.nargs (1)
	.action ([this] (const std::string& value) -> void {
	    this->settings.render.planarReflections = value == "enabled";
	});

    performanceGroup.add_argument ("--switch-pacing")
	.help ("How live switches load while the outgoing wallpaper keeps playing: adaptive (use each frame's idle "
	       "time), fixed (2 ms per frame), or off (load in one go; the outgoing wallpaper freezes). Default: adaptive.")
	.choices ("adaptive", "fixed", "off")
	.default_value (std::string ("adaptive"))
	.nargs (1)
	.action ([this] (const std::string& value) -> void {
	    this->settings.render.switchPacing = value == "off" ? SwitchPacing::Off
		: value == "fixed" ? SwitchPacing::Fixed : SwitchPacing::Adaptive;
	});

    performanceGroup.add_argument ("--contrast")
	.help ("Final-output contrast multiplier (1.0 = neutral). Clamped to 0.0-4.0.")
	.scan<'g', float> ()
	.default_value (1.0f)
	.store_into (this->settings.render.contrast);

    performanceGroup.add_argument ("--saturation")
	.help ("Final-output saturation multiplier (1.0 = neutral, 0.0 = grayscale). Clamped to 0.0-4.0.")
	.scan<'g', float> ()
	.default_value (1.0f)
	.store_into (this->settings.render.saturation);

    performanceGroup.add_argument ("--no-fullscreen-pause", "--no-full-screen-pause")
	.help ("Prevents the background pausing when an app is fullscreen")
	.flag ()
	.action ([this] (const std::string& value) -> void { this->settings.render.pauseOnFullscreen = false; });

    performanceGroup.add_argument ("--fullscreen-pause-only-active")
	.help ("Wayland only: pause only when a fullscreen window is active (activated)")
	.flag ()
	.action ([this] (const std::string& value) -> void {
	    this->settings.render.pauseOnFullscreenOnlyWhenActive = true;
	});

    performanceGroup.add_argument ("--fullscreen-pause-ignore-appid")
	.help ("Wayland only: ignore fullscreen windows whose app_id contains this value (repeatable)")
	.action ([this] (const std::string& value) -> void {
	    if (!value.empty ()) {
		this->settings.render.fullscreenPauseIgnoreAppIds.push_back (value);
	    }
	})
	.append ();

    auto& audioGroup = program.add_group ("Sound settings");
    auto& audioSettingsGroup = audioGroup.add_mutually_exclusive_group (false);

    audioSettingsGroup.add_argument ("-v", "--volume")
	.help ("Volume for all the sounds in the background")
	.default_value (15)
	.store_into (this->settings.audio.volume);

    audioSettingsGroup.add_argument ("-s", "--silent")
	.help ("Mutes all the sound the wallpaper might produce")
	.flag ()
	.action ([this] (const std::string& value) -> void { this->settings.audio.enabled = false; });

    audioGroup.add_argument ("--noautomute")
	.help ("Disables the automute when an app is playing sound")
	.flag ()
	.action ([this] (const std::string& value) -> void { this->settings.audio.automute = false; });

    audioGroup.add_argument ("--automute-ignore")
	.help ("Application-name substring whose audio never triggers automute (repeatable)")
	.action ([this] (const std::string& value) -> void { this->settings.audio.automuteIgnore.push_back (value); })
	.append ();

    audioGroup.add_argument ("--no-audio-processing")
	.help ("Disables audio processing for backgrounds")
	.flag ()
	.action ([this] (const std::string& value) -> void { this->settings.audio.audioprocessing = false; });

    auto& screenshotGroup = program.add_group ("Screenshot options");

    screenshotGroup.add_argument ("--screenshot")
	.help ("Takes a screenshot of the background for it's use with tools like PyWAL")
	.default_value ("")
	.action ([this] (const std::string& value) -> void {
	    this->settings.screenshot.take = true;
	    this->settings.screenshot.path = value;
	});

    screenshotGroup.add_argument ("--screenshot-delay")
	.help ("Minimum rendered frames before capture (video wallpapers also wait for a video frame)")
	.default_value<uint32_t> (5)
	.store_into (this->settings.screenshot.delay);

    auto& contentGroup = program.add_group ("Content options");

    contentGroup.add_argument ("--assets-dir")
	.help ("Folder where the assets are stored")
	.default_value ("")
	.action ([this] (const std::string& value) -> void { this->settings.general.assets = value; });

    auto& configurationGroup = program.add_group ("Wallpaper configuration options");

    configurationGroup.add_argument ("--disable-particles")
	.help ("Disables particles for the backgrounds")
	.flag ()
	.action ([this] (const std::string& value) -> void { this->settings.general.disableParticles = true; });

    configurationGroup.add_argument ("--disable-mouse")
	.help ("Disables mouse interaction with the backgrounds")
	.flag ()
	.action ([this] (const std::string& value) -> void { this->settings.mouse.enabled = false; });
    configurationGroup.add_argument ("--disable-parallax")
	.help ("Disables parallax effect for the backgrounds")
	.flag ()
	.action ([this] (const std::string& value) -> void { this->settings.mouse.disableparallax = true; });

    configurationGroup.add_argument ("-l", "--list-properties")
	.help ("List all the available properties and their configuration")
	.flag ()
	.store_into (this->settings.general.onlyListProperties);

    configurationGroup.add_argument ("--set-property", "--property")
	.help ("Overrides the default value of the given property")
	.action ([this] (const std::string& value) -> void {
	    const std::string::size_type equals = value.find ('=');

	    // properties without value are treated as booleans for now
	    if (equals == std::string::npos) {
		this->settings.general.properties[value] = "1";
	    } else {
		this->settings.general.properties[value.substr (0, equals)] = value.substr (equals + 1);
	    }
	})
	.append ();

    configurationGroup.add_argument ("--language")
	.help ("Wallpaper language (e.g. en-us, fr-fr, zh-cht). Defaults to LC_ALL, LC_MESSAGES, then LANG.")
	.action ([this] (const std::string& value) { this->setLanguage (value); });

    auto& debuggingGroup = program.add_group ("Debugging options");

    debuggingGroup.add_argument ("-z", "--dump-structure")
	.help ("Dumps the structure of the backgrounds")
	.flag ()
	.store_into (this->settings.general.dumpStructure);

    debuggingGroup.add_argument ("--render-debug")
	.help (
	    "Scene render debug mode: base-only, no-solid-final, pass-log, object=<id>, skip-object=<id>, or "
	    "skip-effect=<id>. Can be repeated."
	)
	.action ([this] (const std::string& value) -> void {
	    const auto parseDebugId = [&value] (const std::string& prefix) -> std::optional<int> {
		try {
		    return std::stoi (value.substr (prefix.length ()));
		} catch (const std::invalid_argument&) {
		    sLog.exception ("Invalid numeric value for --render-debug ", value);
		} catch (const std::out_of_range&) {
		    sLog.exception ("Out-of-range numeric value for --render-debug ", value);
		}
		return std::nullopt;
	    };

	    if (value == "base-only") {
		this->settings.render.debug.baseOnly = true;
	    } else if (value == "no-solid-final") {
		this->settings.render.debug.noSolidFinal = true;
	    } else if (value == "pass-log") {
		this->settings.render.debug.passLog = true;
	    } else if (value.rfind ("object=", 0) == 0) {
		this->settings.render.debug.objectFilter = parseDebugId ("object=");
	    } else if (value.rfind ("skip-object=", 0) == 0) {
		if (const auto id = parseDebugId ("skip-object="); id.has_value ()) {
		    this->settings.render.debug.skipObjects.emplace_back (*id);
		}
	    } else if (value.rfind ("skip-effect=", 0) == 0) {
		if (const auto id = parseDebugId ("skip-effect="); id.has_value ()) {
		    this->settings.render.debug.skipEffects.emplace_back (*id);
		}
	    } else {
		sLog.exception ("Invalid render debug mode: ", value);
	    }
	})
	.append ();

    program.add_epilog (
	"Usage examples:\n"
	"  linux-wallpaperengine --screen-root HDMI-1 --bg 2317494988 --scaling fill --clamp border\n"
	"    Runs the background 2317494988 on screen HDMI-1, scaling it to fill the screen and clamping the UVs to "
	"the border\n\n"
	"  linux-wallpaperengine 2317494988\n"
	"    Previews the background 2317494988 on a window\n\n"
	"  linux-wallpaperengine --screen-root HDMI-1 --bg 2317494988 --screen-root HDMI-2 --bg 1108150151\n"
	"    Runs two backgrounds on two screens, one on HDMI-1 and the other on HDMI-2\n\n"
	"  linux-wallpaperengine --screen-root HDMI-1 --screen-root HDMI-2 2317494988\n"
	"    Runs the background 2317494988 on two screens, one on HDMI-1 and the other on HDMI-2\n\n"
	"  linux-wallpaperengine --screen-span HDMI-1,HDMI-2 --bg 2317494988 --scaling fill\n"
	"    Spans the background 2317494988 across HDMI-1 and HDMI-2 as a single stretched wallpaper\n\n"
    );

    try {
	// parse_known_args returns whatever it could not match. Discarding it means a
	// misspelled option is accepted in silence and simply does nothing, so a user
	// passing --no-full-screen-pause instead of --no-fullscreen-pause keeps paying
	// for fullscreen detection while believing it is off. Unknown options stay
	// non-fatal so existing launcher configurations keep starting, but they are
	// reported loudly enough to be findable in the log.
	const auto unknownArguments = program.parse_known_args (this->m_argc, this->m_argv);

	for (const auto& argument : unknownArguments) {
	    sLog.error ("Ignoring unrecognized command line argument: ", argument);
	}

	if (this->settings.general.defaultBackground.empty ()) {
	    throw std::runtime_error ("At least one background ID must be specified");
	}

	this->settings.audio.volume = std::max (0, std::min (this->settings.audio.volume, 128));

	// use std::cout on this in case logging is disabled, this way it's easy to look at what is running
	std::stringbuf buffer;
	std::ostream bufferStream (&buffer);

	bufferStream << "Running with: ";

	for (int i = 0; i < this->m_argc; i++) {
	    bufferStream << this->m_argv[i];
	    bufferStream << " ";
	}

	std::cout << buffer.str () << std::endl;
	// perform some extra validation on the inputs
	this->validateAssets ();
	this->validateScreenshot ();

	// setup application state
	this->state.general.keepRunning = true;
	this->state.audio.enabled = this->settings.audio.enabled;
	this->state.audio.volume = this->settings.audio.volume;
	this->state.mouse.enabled = this->settings.mouse.enabled;

#if DEMOMODE
	sLog.error ("WARNING: RUNNING IN DEMO MODE WILL STOP WALLPAPERS AFTER 5 SECONDS SO VIDEO CAN BE RECORDED");
	// special settings for demomode
	this->settings.render.maximumFPS = 30;
	this->settings.screenshot.take = false;
	this->settings.render.pauseOnFullscreen = false;
#endif /* DEMOMODE */
    } catch (const std::runtime_error& e) {
	throw std::runtime_error (
	    std::string (e.what ()) + ". Use " + std::string (this->m_argv[0]) + " --help for more information"
	);
    }
}

int ApplicationContext::getArgc () const { return this->m_argc; }

char** ApplicationContext::getArgv () const { return this->m_argv; }

std::filesystem::path ApplicationContext::translateBackground (const std::string& bgIdOrPath) {
    if (bgIdOrPath.find ('/') == std::string::npos) {
	return Steam::FileSystem::workshopDirectory (WORKSHOP_APP_ID, bgIdOrPath);
    }

    return bgIdOrPath;
}

void ApplicationContext::validateAssets () {
    if (!this->settings.general.assets.empty ()) {
	sLog.out (
	    "Using wallpaper engine's assets at ", this->settings.general.assets, " based on --assets-dir parameter"
	);
	return;
    }

    try {
	this->settings.general.assets = Steam::FileSystem::appDirectory (APP_DIRECTORY, "assets");
    } catch (std::runtime_error&) {
	// set current path as assets' folder
	this->settings.general.assets = std::filesystem::canonical ("/proc/self/exe").parent_path () / "assets";
    }
}

void ApplicationContext::validateScreenshot () const {
    if (!this->settings.screenshot.take) {
	return;
    }

    if (!this->settings.screenshot.path.has_extension ()) {
	sLog.exception ("Cannot determine screenshot format");
    }

    const std::string extension = this->settings.screenshot.path.extension ();

    if (extension != ".bmp" && extension != ".png" && extension != ".jpeg" && extension != ".jpg") {
	sLog.exception ("Cannot determine screenshot format, unknown extension ", extension);
    }
}
