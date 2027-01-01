#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <array>
#include <limits>

#include "WallpaperEngine/Data/Builders/ColorBuilder.h"
#include "WallpaperEngine/Data/Builders/VectorBuilder.h"
#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Model/Property.h"
#include "WallpaperEngine/Data/Model/PropertyAnimation.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/Data/Parsers/PropertyParser.h"
#include "WallpaperEngine/Data/Parsers/ObjectParser.h"
#include "WallpaperEngine/Data/Parsers/UserSettingParser.h"
#include "WallpaperEngine/Data/Parsers/WallpaperParser.h"
#include "WallpaperEngine/FileSystem/Container.h"

using WallpaperEngine::Data::Builders::ColorBuilder;
using WallpaperEngine::Data::JSON::JSON;
using WallpaperEngine::Data::Model::DynamicValue;
using WallpaperEngine::Data::Model::PropertyAnimation;
using WallpaperEngine::Data::Model::PropertyKeyframe;
using WallpaperEngine::Data::Parsers::PropertyParser;
using WallpaperEngine::Data::Parsers::UserSettingParser;

TEST_CASE ("Legacy authored boolean and slider defaults keep their property types", "[property-defaults]") {
    for (const auto& value : { JSON (true), JSON ("true"), JSON (false), JSON ("false"), JSON (1), JSON (0) }) {
	const auto property = PropertyParser::parse ({ { "type", "bool" }, { "value", value } }, "logorings", true);
	CHECK (property->getType () == DynamicValue::Boolean);
	CHECK (property->getBool () == (value == true || value == "true" || value == 1));
    }
    for (const auto& value : { JSON (2), JSON (-1), JSON (0.5) }) {
	const auto property = PropertyParser::parse ({ { "type", "bool" }, { "value", value } }, "invalid", true);
	CHECK (property->getType () == DynamicValue::Boolean);
	CHECK_FALSE (property->getBool ());
    }
    const auto sceneProperty = PropertyParser::parse ({ { "type", "bool" }, { "value", 1 } }, "sceneProperty");
    CHECK_FALSE (sceneProperty->getBool ());
    const auto webProperty = PropertyParser::parse ({ { "type", "bool" }, { "value", 1 } }, "solarOn", true);
    webProperty->update (std::string ("0"), DynamicValue::UpdateSource::User);
    CHECK_FALSE (webProperty->getBool ());
    webProperty->update (std::string ("1"), DynamicValue::UpdateSource::User);
    CHECK (webProperty->getBool ());

    for (const auto& value : { JSON (150), JSON ("150") }) {
	const auto property = PropertyParser::parse ({ { "type", "slider" }, { "value", value } }, "showbottom", true);
	CHECK (property->getType () == DynamicValue::Float);
	CHECK (property->getFloat () == 150.0f);
    }
    const auto signedValue = PropertyParser::parse ({ { "type", "slider" }, { "value", "-0.25" } }, "signed");
    CHECK (signedValue->getFloat () == -0.25f);
    CHECK_THROWS (PropertyParser::parse ({ { "type", "slider" }, { "value", "150px" } }, "invalid"));
}

TEST_CASE ("Particle instance user links retain live project properties", "[user-property-binding][particle-instance-binding]") {
    using namespace WallpaperEngine::Data::Model;
    Project project {};
    const auto property = PropertyParser::parse (JSON {
	{ "type", "slider" }, { "value", .75f }, { "min", -1 }, { "max", 1 }, { "step", .25f },
    }, "scalar");
    project.properties.emplace ("scalar", property);
    JSON overrides = JSON::object ();
    for (const auto* name : { "alpha", "size", "count", "speed", "lifetime", "brightness", "rate" }) {
	overrides[name] = { { "value", 3.0f }, { "user", "scalar" } };
    }
    overrides["colorn"] = { { "value", "0.125 0.375 0.625" }, { "user", "scalar" } };
    for (int id = 0; id < PARTICLE_CONTROL_POINT_COUNT; ++id) {
	for (const auto* prefix : { "controlpoint", "controlpointangle" }) {
	    overrides[std::string (prefix) + std::to_string (id)] = {
		{ "value", "1 2 3" }, { "user", "scalar" },
	    };
	}
    }
    const auto object = WallpaperEngine::Data::Parsers::ObjectParser::parse (JSON {
	{ "id", 98 }, { "particle", JSON::object () }, { "instanceoverride", overrides },
    }, project);
    const auto* particle = object->as<Particle> ();
    REQUIRE (particle != nullptr);
    const auto& instance = particle->instanceOverride;
    const auto check = [&] (float expected) {
	for (const auto* setting : { instance.alpha.get (), instance.size.get (), instance.count.get (),
		instance.speed.get (), instance.lifetime.get (), instance.brightness.get (), instance.rate.get () }) {
	    CHECK (setting->property == property);
	    CHECK (setting->value->getFloat () == expected);
	}
	CHECK (instance.colorn->value->getVec3 () == glm::vec3 (expected));
	for (int id = 0; id < PARTICLE_CONTROL_POINT_COUNT; ++id) {
	    CHECK (instance.controlPointOffsets.at (id)->value->getVec3 () == glm::vec3 (expected));
	    CHECK (instance.controlPointAngles.at (id)->value->getVec3 () == glm::vec3 (expected));
	}
    };
    check (.75f);
    for (const float value : { .25f, -.5f, 0.0f, .75f }) {
	property->update (value, DynamicValue::UpdateSource::User);
	check (value);
    }
}

TEST_CASE ("Combo visibility user bindings match exact option strings", "[user-property-binding]") {
    const char* choices[] = { "1", "2", "3" };
    const struct {
	const char* condition;
	bool seed;
	bool visible[3];
    } bindings[] = {
	{ "1", false, { true, false, false } },
	{ "2", true, { false, true, false } },
	{ "3", false, { false, false, true } },
	{ "absent", true, { false, false, false } },
	{ "01", true, { false, false, false } },
	{ "1 ", true, { false, false, false } },
    };
    JSON data = JSON::parse (R"({"type":"combo","value":"1","options":[
        {"label":"Choice 1","value":"1"},{"label":"Choice 2","value":"2"},
        {"label":"Choice 3","value":"3"}]})");
    for (const auto& binding : bindings) {
	for (int initial = 0; initial < 3; ++initial) {
	    INFO ("condition=" << binding.condition << " initial=" << choices[initial]);
	    data["value"] = choices[initial];
	    const auto property = PropertyParser::parse (data, "choice");
	    const auto setting = UserSettingParser::parse (JSON {
		{ "value", binding.seed },
		{ "user", { { "name", "choice" }, { "condition", binding.condition } } },
	    }, { { "choice", property } });
	    const auto authored = UserSettingParser::parse (JSON { { "value", binding.seed } }, {});
	    CHECK (setting->value->getBool () == binding.visible[initial]);
	    CHECK (authored->value->getBool () == binding.seed);
	    CHECK (property->getString () == choices[initial]);

	    auto observedSource = DynamicValue::UpdateSource::Initialization;
	    const auto disconnect = setting->value->listen ([&] (const DynamicValue&, DynamicValue::UpdateSource source) {
		observedSource = source;
	    });
	    // Later transitions exercise the fork's listener path, not native live IPC.
	    for (const int selected : { 1, 2, 0 }) {
		INFO ("selected=" << choices[selected]);
		observedSource = DynamicValue::UpdateSource::Initialization;
		property->update (std::string (choices[selected]), DynamicValue::UpdateSource::User);
		CHECK (setting->value->getBool () == binding.visible[selected]);
		CHECK (observedSource == DynamicValue::UpdateSource::User);
		CHECK (authored->value->getBool () == binding.seed);
	    }
	    disconnect ();
	}
    }
}

TEST_CASE ("Boolean combo options preserve the authored web callback values", "[property-combo]") {
    using WallpaperEngine::Data::Model::PropertyCombo;
    const auto property = PropertyParser::parse (JSON::parse (R"({
        "type":"combo", "value":false, "options":[
            {"label":"Do Nothing","value":false},
            {"label":"Hide All","value":true},
            {"label":"Animate","value":1}
        ]
    })"), "hideWhenSilent");
    const auto* combo = property->as<PropertyCombo> ();
    REQUIRE (combo != nullptr);
    CHECK (property->getString () == "false");
    for (const std::string choice : { "false", "true", "1" }) {
	property->update (choice, DynamicValue::UpdateSource::User);
	CHECK (property->getString () == choice);
	const auto* literal = combo->getSelectedWebLiteral ();
	REQUIRE (literal != nullptr);
	CHECK (*literal == choice);
    }

    const auto fractional = PropertyParser::parse (JSON::parse (R"({
        "type":"combo", "value":1.5, "options":[
            {"label":"Disabled","value":false}, {"label":"Multiplier","value":1.5}
        ]
    })"), "multiplier");
    const auto* fractionalCombo = fractional->as<PropertyCombo> ();
    REQUIRE (fractionalCombo != nullptr);
    CHECK (fractional->getString () == "1.5");
    const auto* fractionalLiteral = fractionalCombo->getSelectedWebLiteral ();
    REQUIRE (fractionalLiteral != nullptr);
    CHECK (*fractionalLiteral == "1.5");

    const auto legacy = PropertyParser::parse (JSON::parse (R"({
        "type":"combo", "value":"false", "options":[
            {"label":"Literal text","value":"false"}, {"label":"Number","value":1.5}
        ]
    })"), "legacy");
    const auto* legacyCombo = legacy->as<PropertyCombo> ();
    REQUIRE (legacyCombo != nullptr);
    CHECK (legacy->getString () == "false");
    CHECK (legacyCombo->getSelectedWebLiteral () == nullptr);
    legacy->update (std::string ("1"), DynamicValue::UpdateSource::User);
    CHECK (legacy->getString () == "1");
    CHECK (legacyCombo->getSelectedWebLiteral () == nullptr);
}

TEST_CASE ("Boolean combos preserve the typed default before textual overrides", "[property-combo]") {
    using WallpaperEngine::Data::Model::PropertyCombo;
    for (const bool defaultIsBoolean : { false, true }) {
	const JSON literal = false;
	const JSON text = "false";
	const JSON& initial = defaultIsBoolean ? literal : text;
	const JSON& first = defaultIsBoolean ? text : literal;
	const auto property = PropertyParser::parse (
	    JSON { { "type", "combo" }, { "value", initial },
		   { "options", JSON::array ({ { { "label", "First" }, { "value", first } },
					       { { "label", "Second" }, { "value", initial } } }) } }, "collision"
	);
	const auto* combo = property->as<PropertyCombo> ();
	REQUIRE (combo != nullptr);
	CHECK (property->getString () == "false");
	CHECK ((combo->getSelectedWebLiteral () != nullptr) == defaultIsBoolean);
	property->update (std::string ("false"), DynamicValue::UpdateSource::User);
	CHECK (property->getString () == "false");
	CHECK ((combo->getSelectedWebLiteral () != nullptr) != defaultIsBoolean);
    }

    const auto property = PropertyParser::parse (JSON::parse (R"({
        "type":"combo", "value":1.0, "options":[
            {"label":"Disabled","value":false}, {"label":"One","value":1}
        ]
    })"), "numericDefault");
    const auto* combo = property->as<PropertyCombo> ();
    REQUIRE (combo != nullptr);
    CHECK (property->getString () == "1");
    const auto* literal = combo->getSelectedWebLiteral ();
    REQUIRE (literal != nullptr);
    CHECK (*literal == "1");
}

TEST_CASE ("Slider user bindings splat every vector component", "[user-property-binding]") {
    using WallpaperEngine::Data::Model::UserSettingUniquePtr;
    const char* seeds[] = { "0.125 0.375", "0.125 0.375 0.625", "0.125 0.375 0.625 0.875" };
    // These four initial scalar values and the distinct unbound vectors have native controls.
    for (const float initial : { 0.5f, 0.25f, 0.0f, -0.5f }) {
	INFO ("initial=" << initial);
	const auto property = PropertyParser::parse (JSON {
	    { "type", "slider" }, { "value", initial }, { "min", -1 }, { "max", 1 }, { "step", 0.125 },
	}, "scalar");
	std::array<UserSettingUniquePtr, 3> bound, authored;
	for (size_t i = 0; i < bound.size (); ++i) {
	    bound[i] = UserSettingParser::parse (JSON { { "value", seeds[i] }, { "user", "scalar" } },
		{ { "scalar", property } });
	    authored[i] = UserSettingParser::parse (JSON { { "value", seeds[i] } }, {});
	}
	const auto scalar = UserSettingParser::parse (
	    JSON { { "value", 0.125f }, { "user", "scalar" } }, { { "scalar", property } });
	const auto check = [&] (float expected) {
	    CHECK (bound[0]->value->getType () == DynamicValue::Vec2);
	    CHECK (bound[1]->value->getType () == DynamicValue::Vec3);
	    CHECK (bound[2]->value->getType () == DynamicValue::Vec4);
	    CHECK (bound[0]->value->getVec4 () == glm::vec4 (expected));
	    CHECK (bound[1]->value->getVec4 () == glm::vec4 (expected));
	    CHECK (scalar->value->getType () == DynamicValue::Float);
	    CHECK (scalar->value->getFloat () == expected);
	    CHECK (authored[0]->value->getType () == DynamicValue::Vec2);
	    CHECK (authored[1]->value->getType () == DynamicValue::Vec3);
	    CHECK (authored[2]->value->getType () == DynamicValue::Vec4);
	    CHECK (bound[0]->value->getVec2 () == glm::vec2 (expected, expected));
	    CHECK (bound[1]->value->getVec3 () == glm::vec3 (expected, expected, expected));
	    CHECK (bound[2]->value->getVec4 () == glm::vec4 (expected, expected, expected, expected));
	    CHECK (authored[0]->value->getVec2 () == glm::vec2 (0.125f, 0.375f));
	    CHECK (authored[1]->value->getVec3 () == glm::vec3 (0.125f, 0.375f, 0.625f));
	    CHECK (authored[2]->value->getVec4 () == glm::vec4 (0.125f, 0.375f, 0.625f, 0.875f));
	};
	check (initial);
	std::array<DynamicValue::UpdateSource, 3> sources;
	std::array<std::function<void ()>, 3> disconnect;
	for (size_t i = 0; i < bound.size (); ++i) {
	    disconnect[i] = bound[i]->value->listen ([&, i] (const DynamicValue& value, DynamicValue::UpdateSource source) {
		const DynamicValue::UnderlyingType type[] = { DynamicValue::Vec2, DynamicValue::Vec3, DynamicValue::Vec4 };
		CHECK (value.getType () == type[i]);
		sources[i] = source;
	    });
	}
	const struct { const char* input; float expected; } updates[] = {
	    { "0.25", 0.25f }, { "0", 0.0f }, { "-0.5", -0.5f }, { "0.5", 0.5f },
	};
	for (const auto& update : updates) {
	    INFO ("updated scalar=" << update.input);
	    sources.fill (DynamicValue::UpdateSource::Initialization);
	    property->update (std::string (update.input), DynamicValue::UpdateSource::User);
	    check (update.expected);
	    for (const auto source : sources) CHECK (source == DynamicValue::UpdateSource::User);
	}
	for (const auto& release : disconnect) release ();
    }
}

TEST_CASE ("User text bindings preserve numeric-looking strings", "[user-property-binding]") {
    const auto property = PropertyParser::parse (
	JSON { { "type", "textinput" }, { "value", "01" } }, "caption");
    const auto setting = UserSettingParser::parse (
	JSON { { "value", "authored caption" }, { "user", "caption" } }, { { "caption", property } });
    CHECK (setting->value->getType () == DynamicValue::String);
    CHECK (setting->value->getString () == "01");
    for (const std::string text : { "0.5", "0.125 0.375", "1,000", "song title with spaces", "" }) {
	property->update (text, DynamicValue::UpdateSource::User);
	CHECK (setting->value->getType () == DynamicValue::String);
	CHECK (setting->value->getString () == text);
    }
    const auto authoredNumber = UserSettingParser::parse (JSON { { "value", "0.5" } }, {});
    CHECK (authoredNumber->value->getType () == DynamicValue::Float);
    CHECK (authoredNumber->value->getFloat () == 0.5f);
    const auto authoredLabel = UserSettingParser::parse (JSON { { "value", "1,000" } }, {});
    CHECK (authoredLabel->value->getType () == DynamicValue::String);
    CHECK (authoredLabel->value->getString () == "1,000");
    const auto authoredVector = UserSettingParser::parse (JSON { { "value", "0.125 0.375" } }, {});
    CHECK (authoredVector->value->getType () == DynamicValue::Vec2);
    CHECK (authoredVector->value->getVec2 () == glm::vec2 (0.125f, 0.375f));
}

TEST_CASE ("Linked property curves share their parent's pause, seek and mirror clock", "[property-animation]") {
    PropertyAnimation parent { .fps = 10.0f, .length = 10.0f, .mode = "mirror", .relative = false,
	.playing = false };
    const auto setting = UserSettingParser::parse (JSON::parse (R"({"value":0,
        "animation":{"c0":[{"frame":0,"value":0},{"frame":10,"value":1}],
        "options":{"parent":{"key":"angles"},"fps":10,"length":10,"mode":"mirror",
        "events":[{"frame":5,"name":"middle"}]}}})"), {});
    auto& child = *setting->animation;
    CHECK (child.parentKey == "angles");
    child.timelineParent = &parent;
    CHECK (child.frameAt (20.0f) == 0.0f);
    CHECK (child.takeEvents (20.0f).empty ());
    parent.play (20.0f);
    CHECK (child.evaluateFloat (0.0f, 20.5f) == Catch::Approx (0.499249995f));
    REQUIRE (child.takeEvents (20.5f).size () == 1);
    parent.pause (21.25f);
    CHECK (child.frameAt (99.0f) == Catch::Approx (7.5f));
    child.play (22.0f);
    CHECK (parent.isPlaying (22.0f));
    CHECK (child.frameAt (22.25f) == Catch::Approx (5.0f));
    child.setFrame (3.0f, 23.0f);
    CHECK (parent.frameAt (23.0f) == Catch::Approx (3.0f));
    child.stop (23.0f);
    CHECK_FALSE (parent.isPlaying (23.0f));
}

TEST_CASE ("Named property animations start paused and emit markers once", "[property-animation]") {
    const auto setting = UserSettingParser::parse (JSON::parse (R"({"value":1,
        "animation":{"c0":[{"frame":0,"value":0},{"frame":90,"value":0}],"relative":true,
        "options":{"name":"bubbles","fps":30,"length":90,"mode":"single","startpaused":true,
        "events":[{"frame":0,"name":"on"},{"frame":30,"name":"off"}]}}})"), {});
    auto& animation = *setting->animation;
    CHECK (animation.name == "bubbles");
    CHECK_FALSE (animation.isPlaying (12.0f));
    CHECK (animation.takeEvents (12.0f).empty ());
    animation.play (12.0f);
    const auto started = animation.takeEvents (12.0f);
    REQUIRE (started.size () == 1);
    CHECK (started[0].name == "on");
    CHECK (animation.takeEvents (12.5f).empty ());
    const auto stopped = animation.takeEvents (13.1f);
    REQUIRE (stopped.size () == 1);
    CHECK (stopped[0].name == "off");
    CHECK (animation.takeEvents (13.1f).empty ());
    CHECK_FALSE (animation.isPlaying (16.0f));
    animation.play (16.0f);
    REQUIRE (animation.takeEvents (16.0f).size () == 1);
    CHECK (animation.frameAt (16.0f) == 0.0f);
}

TEST_CASE ("Played one-shots cross interior markers after an exact landing", "[property-animation]") {
    PropertyAnimation clock { .fps = 30.0f, .length = 90.0f, .mode = "single", .relative = false,
        .events = {{0.0f, "on"}, {30.0f, "off"}, {90.0f, "end"}}, .playing = false };
    double time = 1.5281;
    const auto advance = [&] (float step) {
        time += step;
        clock.advanceCurveClock (time);
        return clock.takeEvents (time);
    };
    clock.play (time);
    // Deep Sea Dive 1674, presentations 47 through 76. Float seconds land
    // exactly on frame 30 while summing the same deltas in double runs ahead.
    for (int i = 0; i < 30; ++i) {
        const auto events = advance (i >= 4 && i < 14 ? .034f : .033f);
        REQUIRE (events.size () == (i == 0 ? 1 : 0));
        if (i == 0) CHECK (events.front ().name == "on");
    }
    SECTION ("A pause at the marker preserves the pending event") {
        clock.pause (time);
        REQUIRE (advance (1.0f).empty ());
        clock.play (time);
        const auto off = advance (.033f);
        REQUIRE (off.size () == 1);
        CHECK (off.front ().name == "off");
        CHECK (advance (.033f).empty ());
    }
    SECTION ("A replacement looping clip keeps inclusive crossings") {
        clock.mode = "loop";
        clock.setFrame (0.0f, time);
        const auto loop = advance (1.0f);
        REQUIRE (loop.size () == 2);
        CHECK (loop.back ().name == "off");
    }
    SECTION ("Normal playback, replay and seek") {
        CHECK (clock.curveCursor.seconds == 1.0f);
        const auto off = advance (.033f);
        REQUIRE (off.size () == 1);
        CHECK (off.front ().name == "off");
        CHECK (advance (0.0f).empty ());
        const auto end = advance (2.0f);
        REQUIRE (end.size () == 1);
        CHECK (end.front ().name == "end");
        clock.play (time);
        REQUIRE (advance (.033f).size () == 1);
        clock.setFrame (27.0f, time);
        REQUIRE (advance (.1f).size () == 1);
    }
}

TEST_CASE ("One-shot replay waits for the marker clock to finish", "[property-animation]") {
    PropertyAnimation clock { .fps = 30.0f, .length = 90.0f, .mode = "single", .relative = false,
        .events = {{0.0f, "start"}, {90.0f, "end"}}, .playing = false };
    double time = 100.462;
    clock.play (time);
    REQUIRE (clock.takeEvents (time).size () == 1);
    // The 90 recorded ticks sum to just over three seconds in double.
    // The running float cursor still has one tick left when play() is called.
    for (int i = 0; i < 90; ++i) {
        time += i % 30 >= 6 && i % 30 < 16 ? .034f : .033f;
        if (i == 89) clock.play (time); // A timer runs before marker dispatch.
        clock.advanceCurveClock (time);
        CHECK (clock.takeEvents (time).empty ());
    }
    CHECK (clock.isPlaying (time));
    clock.play (time);
    time += .033f;
    clock.advanceCurveClock (time);
    const auto end = clock.takeEvents (time);
    REQUIRE (end.size () == 1);
    CHECK (end.front ().name == "end");
    CHECK_FALSE (clock.isPlaying (time));
    clock.play (time);
    const auto start = clock.takeEvents (time);
    REQUIRE (start.size () == 1);
    CHECK (start.front ().name == "start");
}

TEST_CASE ("Loop markers stay on the sampled curve across repeated wraps", "[property-animation]") {
    PropertyAnimation clock { .fps = 30.0f, .length = 120.0f, .mode = "loop", .relative = false,
        .events = {{0.0f, "start"}, {30.0f, "stop"}} };
    double time = 0.0;
    const auto step = [&] (float delta) {
        time += delta;
        clock.advanceCurveClock (time);
        return clock.takeEvents (time);
    };
    // Replay the 30 Hz presentation cadence through the 53rd wrap. Absolute
    // time has passed 212 s while the float curve is still on its final key.
    step (.0001f);
    for (int i = 0; i < 15; ++i) step (.034f);
    for (int i = 0; i < 14; ++i) step (.035f);
    for (int i = 0; i < 211 * 30 - 1; ++i) step (i % 30 < 20 ? .033f : .034f);
    CHECK (step (.034f).empty ());
    const auto start = step (.033f);
    REQUIRE (start.size () == 1);
    CHECK (start.front ().name == "start");
    for (int i = 1; i < 30; ++i) CHECK (step (i < 20 ? .033f : .034f).empty ());
    const auto stop = step (.033f);
    REQUIRE (stop.size () == 1);
    CHECK (stop.front ().name == "stop");
}

TEST_CASE ("Freezing a loop at a sampled marker cannot cross it backwards", "[property-animation]") {
    PropertyAnimation clock { .fps = 30.0f, .length = 120.0f, .mode = "loop", .relative = false,
        .events = {{30.0f, "stop"}} };
    double time = 0;
    for (int i = 0; i < 24; ++i) {
        time += i < 4 ? .030f : .044f;
        clock.advanceCurveClock (time);
    }
    REQUIRE (clock.takeEvents (time).size () == 1);
    clock.setRate (0.0f, time);
    CHECK (clock.takeEvents (time + .033f).empty ());
}

TEST_CASE ("A pre-tick loop command preserves markers already delivered", "[property-animation]") {
    for (const bool pause : {false, true}) {
        PropertyAnimation clock { .fps = 30.0f, .length = 6000.0f, .mode = "loop", .relative = false };
        PropertyAnimation track { .events = {{5605.0f, "pulse"}}, .timelineParent = &clock };
        double time = 0.0;
        for (int i = 0; i < 11676; ++i) {
            time += .016f;
            track.advanceCurveClock (time);
        }
        REQUIRE (track.takeEvents (time).size () == 1);
        // The next absolute frame is 5604.96. The sampled clock already passed 5605.
        time += .016f;
        if (pause) {
            track.pause (time);
            time += 1.0;
            track.play (time);
        } else {
            track.setRate (0.0f, time);
        }
        track.advanceCurveClock (time);
        CHECK (track.takeEvents (time).empty ());
    }
}

TEST_CASE ("Linked markers retain every loop across a late tick", "[property-animation]") {
    PropertyAnimation clock { .fps = 30.0f, .length = 120.0f, .mode = "loop", .relative = false };
    PropertyAnimation track { .events = {{30.0f, "pulse"}}, .timelineParent = &clock };
    track.advanceCurveClock (13.25);
    CHECK (track.takeEvents (13.25).size () == 4);
    clock.pause (13.25);
    clock.play (14.0);
    CHECK (track.takeEvents (14.0).empty ());
}

TEST_CASE ("Property animation pause preserves mirror direction and rate continuity", "[property-animation]") {
    PropertyAnimation animation { .fps = 10.0f, .length = 10.0f, .mode = "mirror", .relative = false };
    CHECK (animation.frameAt (1.5f) == Catch::Approx (5.0f));
    animation.pause (1.5f);
    CHECK (animation.frameAt (50.0f) == Catch::Approx (5.0f));
    animation.play (50.0f);
    CHECK (animation.frameAt (50.2f) == Catch::Approx (3.0f).margin (0.0001f));
    animation.setRate (2.0f, 50.2f);
    CHECK (animation.frameAt (50.3f) == Catch::Approx (1.0f).margin (0.0001f));
    animation.setFrame (4.0f, 51.0f);
    CHECK (animation.frameAt (51.1f) == Catch::Approx (6.0f).margin (0.0001f));
    animation.stop (51.1f);
    CHECK (animation.frameAt (100.0f) == 0.0f);
    CHECK_FALSE (animation.isPlaying (100.0f));
}

TEST_CASE ("Property animation events cross loop and mirror boundaries in order", "[property-animation]") {
    PropertyAnimation animation { .fps = 10.0f, .length = 10.0f, .mode = "loop", .relative = false,
        .events = {{0.0f, "start"}, {5.0f, "middle"}, {10.0f, "end"}} };
    const auto initial = animation.takeEvents (0.0f);
    REQUIRE (initial.size () == 1);
    CHECK (initial[0].name == "start");
    const auto loop = animation.takeEvents (1.2f);
    REQUIRE (loop.size () == 3);
    CHECK (loop[0].name == "middle");
    CHECK (loop[1].name == "end");
    CHECK (loop[2].name == "start");
    animation.mode = "mirror";
    animation.setFrame (10.0f, 2.0f);
    const auto mirror = animation.takeEvents (3.1f);
    REQUIRE (mirror.size () == 3);
    CHECK (mirror[0].name == "end");
    CHECK (mirror[1].name == "middle");
    CHECK (mirror[2].name == "start");
}

TEST_CASE ("Bool properties without a value default to false") {
    const JSON propertyData = {
	{ "type", "bool" },
	{ "text", "Enabled" },
    };

    const auto property = PropertyParser::parse (propertyData, "enabled");

    REQUIRE (property != nullptr);
    CHECK (property->getType () == DynamicValue::Boolean);
    CHECK_FALSE (property->getBool ());
}

TEST_CASE ("Directory properties are parsed as file-like properties") {
    const JSON propertyData = {
	{ "type", "directory" },
	{ "text", "Folder" },
    };

    const auto property = PropertyParser::parse (propertyData, "folder");

    REQUIRE (property != nullptr);
    CHECK (property->dump ().find ("folder - file") != std::string::npos);
}

TEST_CASE ("Scalar property animations evaluate absolute and relative values") {
    PropertyAnimation absolute {
	.channels = { { 0, { PropertyKeyframe { 0.0f, 1.0f }, PropertyKeyframe { 30.0f, 0.0f } } } },
	.fps = 30.0f,
	.length = 30.0f,
	.mode = "single",
	.relative = false,
    };
    CHECK (absolute.evaluateFloat (0.25f, 0.5f) == Catch::Approx (0.50001836f));
    CHECK (absolute.evaluateFloat (0.25f, 2.0f) == Catch::Approx (0.0f));

    PropertyAnimation relative {
	.channels = { { 0, { PropertyKeyframe { 0.0f, 0.0f }, PropertyKeyframe { 30.0f, 0.5f } } } },
	.fps = 30.0f,
	.length = 30.0f,
	.mode = "single",
	.relative = true,
    };
    CHECK (relative.evaluateFloat (0.25f, 0.5f) == Catch::Approx (0.49999082f));
}

TEST_CASE ("Relative angle animations resolve from the authored transform value") {
    // Tui and La (workshop 3642693674) rotate five times over a 75-second
    // timeline. The body stores four full turns in the base value and offsets
    // it with a relative c2 channel; all complete turns are visually identical.
    const auto data = JSON::parse (
	R"({
	    "value": "0 0 -31.41593",
	    "animation": {
		"c0": [{"frame": 0, "value": 0}, {"frame": 2249, "value": 0}],
		"c1": [{"frame": 0, "value": 0}, {"frame": 2249, "value": 0}],
		"c2": [{"frame": 0, "value": 6.2831898}, {"frame": 2249, "value": -25.132741}],
		"options": {"fps": 30, "length": 2250, "mode": "loop", "wraploop": true},
		"relative": true
	    }
	})"
    );

    const auto setting = UserSettingParser::parse (data, {});
    REQUIRE (setting->animation != nullptr);
    CHECK (setting->evaluateVec3 (0.0f).z == Catch::Approx (-25.1327402f));
    CHECK (setting->evaluateVec3 (2249.0f / 30.0f).z == Catch::Approx (-56.548671f));
    CHECK (setting->evaluateVec3 (75.0f).z == Catch::Approx (-25.1327402f));
}

TEST_CASE ("Disabled handles still use whole-frame curve samples", "[property-animation]") {
    PropertyAnimation spin {
	.channels = { { 1, { PropertyKeyframe { 0.0f, 0.0f }, PropertyKeyframe { 29.0f, 6.2860761f } } } },
	.fps = 0.96666664f,
	.length = 29.0f,
	.mode = "loop",
	.relative = true,
    };
    // Measured at the third presentation, after two 34 ms updates.
    const glm::vec3 base (0.17453f, 0.78540f, 0.0f);
    CHECK (spin.evaluateVec3 (base, 0.0) == base);
    CHECK (spin.evaluateVec3 (base, 0.0681).y == Catch::Approx (0.79961699f));
}

TEST_CASE ("Property animations follow authored Bezier handles") {
    // Cyberpunk: Edgerunner-Lucy (workshop 3521337568) eases its opening
    // camera zoom from 3 to 1 over three seconds with normalized 0.833 handles.
    const auto data = JSON::parse (
	R"({
	    "value": 3,
	    "animation": {
		"c0": [
		    {"frame": 0, "value": 3,
		     "front": {"enabled": true, "x": 0.83333331, "y": 0}},
		    {"frame": 36, "value": 1,
		     "back": {"enabled": true, "x": -0.83333331, "y": 0}}
		],
		"options": {"fps": 12, "length": 60, "mode": "single"}
	    }
	})"
    );

    const auto setting = UserSettingParser::parse (data, {});
    REQUIRE (setting->animation != nullptr);
    CHECK (setting->evaluateFloat (0.0f) == Catch::Approx (3.0f));
    CHECK (setting->evaluateFloat (0.75f) > 2.5f);
    CHECK (setting->evaluateFloat (1.5f) == Catch::Approx (2.00003672f).margin (0.000001f));
    CHECK (setting->evaluateFloat (2.25f) < 1.5f);
    CHECK (setting->evaluateFloat (3.0f) == Catch::Approx (1.0f));
    CHECK (setting->evaluateFloat (10.0f) == Catch::Approx (1.0f));

    const auto originData = JSON::parse (
	R"({
	    "value": "-244.73788 1468.74146 500",
	    "animation": {
		"c0": [{"frame":0,"value":159.19997},{"frame":36,"value":244.73788}],
		"c1": [{"frame":0,"value":1.59997},{"frame":36,"value":-1468.74146}],
		"c2": [{"frame":0,"value":0},{"frame":36,"value":0}],
		"options": {"fps":12,"length":60,"mode":"single"},
		"relative": true
	    }
	})"
    );
    const auto origin = UserSettingParser::parse (originData, {});
    CHECK (origin->evaluateVec3 (0.0f).x == Catch::Approx (-85.53791f));
    CHECK (origin->evaluateVec3 (0.0f).y == Catch::Approx (1470.34143f));
    CHECK (origin->evaluateVec3 (3.0f).x == Catch::Approx (0.0f).margin (0.0001f));
    CHECK (origin->evaluateVec3 (3.0f).y == Catch::Approx (0.0f).margin (0.0001f));
}

TEST_CASE ("Wrapped property animations return smoothly instead of holding and snapping") {
    // Sukuna Jujutsu Kaisen | Shinjuku Showdown Arc (4K), 3601846258,
    // HandDownLayer 67: the return stroke is generated by wraploop.
    const auto data = JSON::parse (R"({
        "value":"0 0 0", "animation":{
            "c2":[
                {"frame":8,"value":-0.1024953,"front":{"enabled":true,"x":0.97276264,"y":0}},
                {"frame":522,"value":0.18420318,"back":{"enabled":true,"x":-0.97276264,"y":0},
                 "front":{"enabled":true,"x":1,"y":0}}
            ],
            "options":{"fps":200,"length":1000,"mode":"loop","wraploop":true},"relative":true
        }
    })");
    const auto setting = UserSettingParser::parse (data, {});
    const float peak = setting->evaluateVec3 (2.61f).z;
    CHECK (peak == Catch::Approx (0.18420318f));
    CHECK (setting->evaluateVec3 (3.5f).z < peak - 0.05f);
    CHECK (setting->evaluateVec3 (4.5f).z < -0.05f);
    CHECK (setting->evaluateVec3 (4.999f).z == Catch::Approx (setting->evaluateVec3 (5.001f).z).margin (0.00001f));
    CHECK (setting->evaluateVec3 (3.5f) == setting->evaluateVec3 (8.5f));
    CHECK (setting->evaluateVec3 (-1.5f) == setting->evaluateVec3 (3.5f));
}

TEST_CASE ("Mirrored property animations keep reversing after the first sweep") {
    // Super Mario Voxel (2924081598), Root 228: a 10-second sweep each way.
    const auto setting = UserSettingParser::parse (
	JSON::parse (R"({
        "value":"0 0 0","animation":{
            "c1":[
                {"frame":0,"value":-0.57595867,"front":{"enabled":true,"x":0.50166667,"y":0}},
                {"frame":300,"value":0.57595867,"back":{"enabled":true,"x":-0.50166667,"y":0}}
            ],"options":{"fps":30,"length":300,"mode":"mirror"},"relative":true
        }
    })"),
	{}
    );
    CHECK (setting->evaluateVec3 (10.0f).y == Catch::Approx (0.57595867f));
    CHECK (setting->evaluateVec3 (12.5f).y < setting->evaluateVec3 (10.0f).y);
    CHECK (setting->evaluateVec3 (17.5f).y < 0.0f);
    CHECK (setting->evaluateVec3 (20.0f).y == Catch::Approx (-0.57595867f));
    CHECK (setting->evaluateVec3 (22.5f).y > setting->evaluateVec3 (20.0f).y);
    CHECK (setting->evaluateVec3 (7.5f) == setting->evaluateVec3 (12.5f));
    CHECK (setting->evaluateVec3 (2.5f) == setting->evaluateVec3 (42.5f));
}

TEST_CASE ("Property animation loading truncates frame indices before merging keys", "[property-animation]") {
    const auto setting = UserSettingParser::parse (
	JSON::parse (R"({
        "value":0,"animation":{
            "c0":[{"frame":0,"value":0},{"frame":1.75,"value":0.375},
                  {"frame":1.99,"value":7},{"frame":0.9,"value":8},{"frame":4.5,"value":1.25}],
            "options":{"fps":2.5,"length":4.5,"mode":"mirror"}
        }
    })"),
	{}
    );
    const auto& curve = *setting->animation;
    CHECK (curve.fps == 2.5f);
    CHECK (curve.length == 4.0f);
    const auto& keys = curve.channels.at (0);
    REQUIRE (keys.size () == 3);
    CHECK (keys[1].frame == 1.0f);
    CHECK (keys[1].value == 0.375f);
    CHECK (keys[2].frame == 4.0f);
    CHECK (setting->evaluateFloat (1.6) == Catch::Approx (1.25f));
    CHECK (setting->evaluateFloat (3.2) == Catch::Approx (0.0f));
}

TEST_CASE ("Property wrap closure trims excess keys and replaces an existing end key") {
    const auto setting = UserSettingParser::parse (
	JSON::parse (R"({
        "value":0,"animation":{
            "c0":[{"frame":0,"value":2,"front":{"enabled":true,"x":0.5,"y":1}},
                  {"frame":5,"value":4},{"frame":10,"value":6},{"frame":20,"value":8}],
            "options":{"fps":10,"length":10,"mode":"loop","wraploop":true}
        }
    })"),
	{}
    );
    const auto& keys = setting->animation->channels.at (0);
    REQUIRE (keys.size () == 3);
    CHECK (keys.back ().frame == 10.0f);
    CHECK (keys.back ().value == 2.0f);
    CHECK (keys.back ().incoming.offset == glm::vec2 (-0.5f, -1.0f));
}

TEST_CASE ("Property curve handles depend on the segment span rather than the playback FPS") {
    PropertyAnimation animation {
	.channels = { { 0,
			{ PropertyKeyframe { 0, 0, {}, { true, { 1, 0 } } },
			  PropertyKeyframe { 100, 1, { true, { -1, 0 } }, {} } } } },
	.fps = 10,
	.length = 100,
	.mode = "single",
	.relative = false,
    };
    const float slow = animation.evaluateFloat (0, 2.5f);
    animation.fps = 200;
    CHECK (animation.evaluateFloat (0, 0.125f) == Catch::Approx (slow));
    CHECK (slow < 0.2f); // Ease in, unlike linear 0.25.
    animation.channels.at (0).back ().incoming.enabled = false;
    CHECK (animation.evaluateFloat (0, 0.125f) < 0.25f); // A single enabled handle still shapes the curve.
}

TEST_CASE ("Property opacity uses the baked keyframe curve at a thunder pulse") {
    // Dark Leaf (3755078205), effect 176. Values read from the native shader at presentation 42.
    PropertyAnimation opacity {
	.channels = { { 0,
			{ PropertyKeyframe { 0, 1, {}, { true, { 0.50333333f, 0 } } },
			  PropertyKeyframe { 150, 0.01f, { true, { -0.50333333f, 0 } }, {} } } } },
	.fps = 30,
	.length = 150,
	.mode = "single",
	.relative = false,
    };
    CHECK (opacity.evaluateFloat (0, 1.3961) == Catch::Approx (0.78632891f).margin (0.0000005f));

    // Same native shader on consecutive mirror cycles at the recorded tick cadence.
    opacity.mode = "mirror";
    PropertyAnimation linked = opacity;
    linked.timelineParent = &opacity;
    double time = 0.0;
    for (int n = 1; n <= 549; ++n) {
	const float dt = n == 1 ? 0.0001f : n <= 16 ? 0.034f : n <= 30 ? 0.035f
	    : (n - 1) % 30 < 20 ? 0.033f : 0.034f;
	time += dt;
	linked.advanceCurveClock (time);
	opacity.advanceCurveClock (time);
	if (n == 249) CHECK (opacity.evaluateFloat (0, time) == 0.7119140625f);
    }
    CHECK (opacity.evaluateFloat (0, time) == 0.7119125723838806f);
    CHECK (linked.evaluateFloat (0, time) == opacity.evaluateFloat (0, time));
    linked.setFrame (0.0f, time);
    CHECK (opacity.evaluateFloat (0, time) == 1.0f);
}

TEST_CASE ("Live single and loop curves sample the float seconds cursor", "[property-animation]") {
    using namespace WallpaperEngine::Data::Model;
    // Hyuga's vertical blur and sunlight opacity, read from the stock draw constants.
    PropertyAnimation blur {
	.channels = { { 0, { { 0, .35f, {}, { true, { .75f, 0 } } },
	    { 60, .35f, { true, { -.75f, .035f } }, { true, { 1, -.017499998f } } },
	    { 90, 0, { true, { -1, 0 } }, {} } } } },
	.fps = 30, .length = 90, .mode = "single", .relative = false,
    };
    PropertyAnimation sun {
	.channels = { { 0, { { 0, .75f, {}, { true, { .9375f, 0 } } },
	    { 160, 1, { true, { -.9375f, 0 } }, { true, { 1, 0 } } },
	    { 300, .75f, { true, { -.9375f, 0 } }, {} } } } },
	.fps = 30, .length = 300, .mode = "loop", .relative = false,
    };
    double time = 0;
    for (int n = 1; n <= 119; ++n) {
	const float dt = n == 1 ? .0001f : n <= 16 ? .034f : n <= 30 ? .035f
	    : (n - 1) % 30 < 20 ? .033f : .034f;
	time += dt;
	blur.advanceCurveClock (time);
	sun.advanceCurveClock (time);
	if (n == 4) CHECK (blur.evaluateFloat (0, time) == .35021400451660156f);
    }
    CHECK (blur.evaluateFloat (0, time) == 0.0f);
    CHECK (sun.evaluateFloat (0, time) == .96970999240875244f);
    sun.advanceCurveClock (time + 7.0);
    CHECK (sun.evaluateFloat (0, time + 7.0) == Catch::Approx (sun.evaluateFloat (0, time - 3.0)));
}

TEST_CASE ("Short property rotations interpolate whole-frame curve samples") {
    // Bunk (2134765860), Fan auto 238. The baked middle sample falls slightly short of pi.
    const auto setting = UserSettingParser::parse (JSON::parse (R"({
        "value":"0 0 0", "animation":{
            "c2":[
                {"frame":0,"value":0,"front":{"enabled":true,"x":1,"y":0}},
                {"frame":2,"value":6.2831855,"back":{"enabled":true,"x":-1,"y":0}}
            ],"options":{"fps":4,"length":2,"mode":"loop"},"relative":true
        }
    })"), {});
    for (int tick = 0; tick < 32; ++tick) {
        constexpr float middle = 3.13688016f;
        const int phase = tick % 16;
        const float expected = phase < 8 ? middle * phase / 8.0f
            : middle + (6.2831855f - middle) * (phase - 8) / 8.0f;
        CHECK (setting->evaluateVec3 (static_cast<float> (tick) / 32.0f).z
            == Catch::Approx (expected).margin (0.00001f));
    }
    setting->animation->mode = "single";
    CHECK (setting->evaluateVec3 (0.5f).z == Catch::Approx (6.2831855f));
    CHECK (setting->evaluateVec3 (1.0f).z == Catch::Approx (6.2831855f));
}

TEST_CASE ("Scripted values retain their last finite result") {
    DynamicValue intensity (2.1f);
    intensity.update (std::numeric_limits<float>::quiet_NaN (), DynamicValue::UpdateSource::Script);
    CHECK (intensity.getFloat () == Catch::Approx (2.1f));
    intensity.update (std::numeric_limits<float>::infinity (), DynamicValue::UpdateSource::Script);
    CHECK (intensity.getFloat () == Catch::Approx (2.1f));

    DynamicValue color (glm::vec3 (0.2f, 0.4f, 0.6f));
    color.update (
	glm::vec3 (0.8f, std::numeric_limits<float>::quiet_NaN (), 1.0f),
	DynamicValue::UpdateSource::Script
    );
    CHECK (color.getVec3 () == glm::vec3 (0.2f, 0.4f, 0.6f));
}

TEST_CASE ("Integer-looking normalized colors are not treated as byte colors") {
    const auto white = ColorBuilder::parse ("1 1 1");
    CHECK (white.r == Catch::Approx (1.0f));
    CHECK (white.g == Catch::Approx (1.0f));
    CHECK (white.b == Catch::Approx (1.0f));
    CHECK (white.a == Catch::Approx (1.0f));

    const auto green = ColorBuilder::parse ("0 1 0");
    CHECK (green.r == Catch::Approx (0.0f));
    CHECK (green.g == Catch::Approx (1.0f));
    CHECK (green.b == Catch::Approx (0.0f));
}

TEST_CASE ("Legacy byte colors remain supported") {
    const auto orange = ColorBuilder::parse ("255 128 0 255");
    CHECK (orange.r == Catch::Approx (1.0f));
    CHECK (orange.g == Catch::Approx (128.0f / 255.0f));
    CHECK (orange.b == Catch::Approx (0.0f));
    CHECK (orange.a == Catch::Approx (1.0f));
}

TEST_CASE ("CSS hex colors decode RGB and RGBA channels", "[color-parsing]") {
    const auto rgb = ColorBuilder::parse ("#FF8000");
    CHECK (rgb.r == Catch::Approx (1.0f));
    CHECK (rgb.g == Catch::Approx (128.0f / 255.0f));
    CHECK (rgb.b == Catch::Approx (0.0f));
    CHECK (rgb.a == Catch::Approx (1.0f));
    CHECK (ColorBuilder::parse ("#f80", 0.5f).a == Catch::Approx (127.0f / 255.0f));
    CHECK (ColorBuilder::parse ("#f80a", 0.5f).a == Catch::Approx (10.0f / 15.0f));
    CHECK (ColorBuilder::parse ("#ff8000A0", 0.5f).a == Catch::Approx (160.0f / 255.0f));
    CHECK_THROWS (ColorBuilder::parse ("#ff00zz"));
    CHECK_THROWS (ColorBuilder::parse ("#12345"));
}

TEST_CASE ("Typed vectors and colors accept mixed whitespace and comma separators", "[color-parsing][material-vectors]") {
    using WallpaperEngine::Data::Builders::VectorBuilder;
    using ScalarVector = glm::vec<1, float, glm::defaultp>;
    CHECK (VectorBuilder::parse<ScalarVector> (" +1.5 ").x == 1.5f);
    CHECK (VectorBuilder::parse<glm::ivec2> ("-1 , 2") == glm::ivec2 (-1, 2));
    CHECK (VectorBuilder::parse<glm::vec3> ("1.0, 2.0\t3.0\r\n") == glm::vec3 (1.0f, 2.0f, 3.0f));
    CHECK (VectorBuilder::parse<glm::vec4> ("1,2,3,4,5") == glm::vec4 (1.0f, 2.0f, 3.0f, 4.0f));
    CHECK_THROWS (VectorBuilder::parse<glm::vec2> ("1,,2"));
    CHECK_THROWS (VectorBuilder::parse<glm::vec2> ("1,2,"));
    CHECK_THROWS (VectorBuilder::parse<glm::vec2> ("1,2x"));

    const auto color = ColorBuilder::parse ("0.1, 0.2, 0.3", 0.7f);
    CHECK (color.r == Catch::Approx (0.1f));
    CHECK (color.g == Catch::Approx (0.2f));
    CHECK (color.b == Catch::Approx (0.3f));
    CHECK (color.a == Catch::Approx (0.7f));
}

TEST_CASE ("Invalid color updates leave the property available for subsequent overrides", "[color-parsing]") {
    const auto property = PropertyParser::parse (JSON { { "type", "color" }, { "value", "0 1 0" } }, "scheme");
    CHECK_THROWS (property->update (std::string ("1 0 x"), DynamicValue::UpdateSource::User));
    CHECK_THROWS (property->update (std::string ("nan 0 0"), DynamicValue::UpdateSource::User));
    CHECK (property->getVec3 () == glm::vec3 (0.0f, 1.0f, 0.0f));
    property->update (std::string ("#f00"), DynamicValue::UpdateSource::User);
    CHECK (property->getVec3 () == glm::vec3 (1.0f, 0.0f, 0.0f));
}


TEST_CASE ("Scene force settings retain native defaults, scripts and live property bindings", "[scene-physics-fields][parser]") {
    using namespace WallpaperEngine::Data::Model;
    using WallpaperEngine::Data::Parsers::WallpaperParser;
    Project project {};
    project.type = Project::Type_Scene;
    const auto strength = PropertyParser::parse (JSON {
        { "type", "slider" }, { "value", 2.5f }, { "min", -5 }, { "max", 5 },
    }, "strength");
    project.properties.emplace ("strength", strength);
    const std::string script = "export function update(value) { return value; }";
    for (const bool authored : { false, true }) {
        JSON general = {{ "orthogonalprojection", {{ "width", 320 }, { "height", 180 }} }};
        if (authored) {
            general["gravitydirection"] = {{ "value", "2 -3 4" }, { "script", script }};
            general["gravitystrength"] = {{ "value", 1.0f }, { "user", "strength" }, { "script", script }};
            general["windenabled"] = {{ "value", true }, { "script", script }};
            general["winddirection"] = {{ "value", "-4 5 6" }, { "script", script }};
            general["windstrength"] = {{ "value", 3.25f }, { "script", script }};
        }
        const JSON data = {
            { "camera", {{ "eye", "0 0 1" }, { "center", "0 0 0" }, { "up", "0 1 0" }} },
            { "general", general }, { "objects", JSON::array () },
        };
        auto filesystem = std::make_unique<WallpaperEngine::FileSystem::Container> ();
        filesystem->getVFS ().add ("scene.json", data.dump ());
        project.assetLocator = std::make_unique<WallpaperEngine::Assets::AssetLocator> (std::move (filesystem));
        const auto wallpaper = WallpaperParser::parse (JSON ("scene.json"), project);
        REQUIRE (wallpaper->is<Scene> ());
        const auto& physics = wallpaper->as<Scene> ()->physics;
        CHECK (physics.gravityDirection->value->getVec3 () == (authored ? glm::vec3 (2, -3, 4) : glm::vec3 (0, -1, 0)));
        CHECK (physics.gravityStrength->value->getFloat () == (authored ? 2.5f : 1.0f));
        CHECK (physics.windEnabled->value->getBool () == authored);
        CHECK (physics.windDirection->value->getVec3 () == (authored ? glm::vec3 (-4, 5, 6) : glm::vec3 (.707f, .707f, 0)));
        CHECK (physics.windStrength->value->getFloat () == (authored ? 3.25f : 1.0f));
        for (const auto* field : { physics.gravityDirection.get (), physics.gravityStrength.get (),
                physics.windEnabled.get (), physics.windDirection.get (), physics.windStrength.get () }) {
            CHECK (field->value->getScriptSource ().has_value () == authored);
            if (authored) CHECK (field->value->getScriptSource ().value () == script);
        }
        if (authored) {
            CHECK (physics.gravityStrength->property == strength);
            strength->update (-2.0f, DynamicValue::UpdateSource::User);
            CHECK (physics.gravityStrength->value->getFloat () == -2.0f);
            CHECK (physics.windStrength->value->getFloat () == 3.25f);
        }
    }
}

TEST_CASE ("Image layer composite sampling clamps unless explicitly disabled", "[parser][image-composite]") {
    using namespace WallpaperEngine::Data::Model;
    Project project {};
    auto filesystem = std::make_unique<WallpaperEngine::FileSystem::Container> ();
    filesystem->getVFS ().add ("models/probe.json", R"({"material":"materials/probe.json"})");
    filesystem->getVFS ().add ("materials/probe.json", R"({"passes":[]})");
    project.assetLocator = std::make_unique<WallpaperEngine::Assets::AssetLocator> (std::move (filesystem));

    for (const int clamp : { -1, 0, 1 }) {
        CAPTURE (clamp);
        JSON layer = {{ "id", 1 }, { "name", "probe" }, { "image", "models/probe.json" }};
        if (clamp >= 0) layer["clampuvs"] = clamp != 0;
        const auto object = WallpaperEngine::Data::Parsers::ObjectParser::parse (layer, project);
        const auto* image = object->as<Image> ();
        REQUIRE (image != nullptr);
        CHECK (image->clampUVs == (clamp != 0));
    }
}

TEST_CASE ("Animation layers are enabled unless explicitly hidden", "[animation-layer-visibility][parser]") {
    using namespace WallpaperEngine::Data::Model;
    Project project {};
    auto filesystem = std::make_unique<WallpaperEngine::FileSystem::Container> ();
    filesystem->getVFS ().add ("models/probe.json", R"({"material":"materials/probe.json"})");
    filesystem->getVFS ().add ("materials/probe.json", R"({"passes":[]})");
    project.assetLocator = std::make_unique<WallpaperEngine::Assets::AssetLocator> (std::move (filesystem));
    for (const int visible : { -1, 0, 1 }) {
        INFO ("visible=" << visible);
        JSON layer = {{ "id", 10 }, { "name", "Idle" }, { "animation", 1 }};
        if (visible >= 0) layer["visible"] = visible != 0;
        const auto object = WallpaperEngine::Data::Parsers::ObjectParser::parse (JSON {
            { "id", 1 }, { "name", "probe" }, { "image", "models/probe.json" },
            { "animationlayers", JSON::array ({ layer }) },
        }, project);
        const auto* image = object->as<Image> ();
        REQUIRE (image != nullptr);
        REQUIRE (image->animationLayers.size () == 1);
        // Both native image and model layers construct the enabled bit in 14026c680.
        CHECK (image->animationLayers[0]->visible->value->getBool () == (visible != 0));
    }
}

TEST_CASE ("Direct slider links preserve authored effect visibility", "[user-property-binding]") {
    using namespace WallpaperEngine::Data::Model;
    Project project {};
    auto filesystem = std::make_unique<WallpaperEngine::FileSystem::Container> ();
    filesystem->getVFS ().add ("models/probe.json", R"({"material":"materials/probe.json"})");
    filesystem->getVFS ().add ("materials/probe.json", R"({"passes":[]})");
    filesystem->getVFS ().add ("effects/probe.json", R"({"passes":[]})");
    project.assetLocator = std::make_unique<WallpaperEngine::Assets::AssetLocator> (std::move (filesystem));
    const auto slider = PropertyParser::parse (JSON { { "type", "slider" }, { "value", 0.1f } }, "slider");
    const auto checkbox = PropertyParser::parse (JSON { { "type", "bool" }, { "value", true } }, "checkbox");
    project.properties.emplace ("slider", slider);
    project.properties.emplace ("checkbox", checkbox);

    const auto effect = [] (bool fallback, const char* user) {
        return JSON { { "file", "effects/probe.json" }, { "visible", { { "value", fallback }, { "user", user } } } };
    };
    auto scriptedEffect = effect (true, "slider");
    scriptedEffect["visible"]["script"] = "export function update(value) { return value; }";
    scriptedEffect["visible"]["scriptproperties"] = { { "strength", { { "value", 0.7f }, { "user", "slider" } } } };

    const auto object = WallpaperEngine::Data::Parsers::ObjectParser::parse (JSON {
        { "id", 1 }, { "name", "probe" }, { "image", "models/probe.json" },
        { "effects", JSON::array ({ scriptedEffect, effect (false, "slider"), effect (false, "checkbox") }) },
    }, project);
    const auto* image = object->as<Image> ();
    REQUIRE (image != nullptr);
    REQUIRE (image->effects.size () == 3);
    for (const float value : { 0.1f, 1.0f, -0.1f, 0.0f }) {
        CAPTURE (value);
        slider->update (value, DynamicValue::UpdateSource::User);
        CHECK (image->effects[0]->visible->value->getBool ());
        const auto& nested = image->effects[0]->visible->value->getProperties ().at ("strength");
        CHECK (nested->value->getFloat () == value);
        CHECK_FALSE (image->effects[1]->visible->value->getBool ());
    }
    CHECK (image->effects[2]->visible->value->getBool ());
    checkbox->update (false, DynamicValue::UpdateSource::User);
    CHECK_FALSE (image->effects[2]->visible->value->getBool ());
}
