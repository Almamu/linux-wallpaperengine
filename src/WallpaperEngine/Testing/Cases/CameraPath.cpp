#include "WallpaperEngine/Data/Parsers/CameraPathParser.h"
#include "WallpaperEngine/Render/CameraPathPose.h"
#include "WallpaperEngine/Render/Depth.h"
#include "WallpaperEngine/Render/Wallpapers/CScene.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <random>
#include <vector>

using WallpaperEngine::Data::JSON::JSON;
using WallpaperEngine::Data::Model::CameraPath;
using WallpaperEngine::Data::Model::CameraTransform;
using WallpaperEngine::Data::Parsers::CameraPathParser;
using WallpaperEngine::Render::Wallpapers::CScene;
using namespace WallpaperEngine::Data::Model;

TEST_CASE ("Legacy camera paths interpolate timestamp transforms") {
    const JSON data = JSON::parse (R"json({
        "paths": [{
            "name": "legacy",
            "duration": 2.0,
            "transforms": [
                {"timestamp":0.0,"center":"0 0 0","eye":"0 0 2","up":"0 1 0","zoom":1.0},
                {"timestamp":2.0,"center":"2 4 6","eye":"4 6 8","up":"0 1 0","zoom":2.0}
            ]
        }]
    })json");

    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);
    CHECK (paths[0].duration == Catch::Approx (2.0f));

    const CameraTransform sampled = paths[0].evaluate (1.0f, {});
    CHECK (sampled.center.x == Catch::Approx (1.0f));
    CHECK (sampled.center.y == Catch::Approx (2.0f));
    CHECK (sampled.center.z == Catch::Approx (3.0f));
    CHECK (sampled.eye.x == Catch::Approx (2.0f));
    CHECK (sampled.zoom == Catch::Approx (1.5f));

    const CameraTransform quarter = paths[0].evaluate (0.5f, {});
    CHECK (quarter.center.x == Catch::Approx (0.40625f));
    CHECK (quarter.center.y == Catch::Approx (0.8125f));
    CHECK (quarter.center.z == Catch::Approx (1.21875f));
    CHECK (quarter.eye.x == Catch::Approx (0.8125f));
    CHECK (quarter.zoom == Catch::Approx (1.203125f));
}

TEST_CASE ("Legacy camera interpolation rounds both tangent contributions before the endpoint") {
    // The opening shot in 882248449. One ULP in the eye or target moves projected edges.
    CameraPathChannel channel;
    channel.keyframes = { { .time = 0.0f, .value = 7.782f }, { .time = 16.0f, .value = 8.842f } };
    CHECK (channel.evaluateLegacy (4.0f, 0.0f) == 0x1.ffd3f8p+2f);
    channel.keyframes = { { .time = 0.0f, .value = -0.333f }, { .time = 16.0f, .value = -2.518f } };
    CHECK (channel.evaluateLegacy (4.0f, 0.0f) == -0x1.8dbc68p-1f);
}

TEST_CASE ("Legacy camera paths honor disabled entries and synthesize timestamps") {
    const JSON data = JSON::parse (R"json({
        "paths": [
            {
                "name": "disabled path",
                "disabled": true,
                "duration": 6.0,
                "transforms": [{"center":"99 99 99"}]
            },
            {
                "name": "legacy",
                "visible": false,
                "duration": 6.0,
                "transforms": [
                    {"timestamp":0.0,"center":"0 0 0","eye":"0 0 2","up":"0 1 0","zoom":2.0},
                    {"disabled":true,"center":"99 99 99","zoom":99.0},
                    {"center":"4 0 0","eye":"4 0 2"},
                    {"center":"6 0 0","eye":"6 0 2"}
                ]
            }
        ]
    })json");

    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);
    CHECK (paths[0].duration == Catch::Approx (6.0f));
    REQUIRE (paths[0].center[0].keyframes.size () == 3);
    CHECK (paths[0].center[0].keyframes[0].time == Catch::Approx (0.0f));
    CHECK (paths[0].center[0].keyframes[1].time == Catch::Approx (4.0f));
    CHECK (paths[0].center[0].keyframes[2].time == Catch::Approx (6.0f));
    CHECK (paths[0].center[0].keyframes[1].value == Catch::Approx (4.0f));

    REQUIRE (paths[0].zoom.keyframes.size () == 3);
    CHECK (paths[0].zoom.keyframes[0].value == Catch::Approx (2.0f));
    CHECK (paths[0].zoom.keyframes[1].value == Catch::Approx (1.0f));
    CHECK (paths[0].zoom.keyframes[2].value == Catch::Approx (1.0f));
    CHECK (paths[0].up[1].keyframes[1].value == Catch::Approx (0.0f));
}

TEST_CASE ("Legacy camera paths keep their authored duration") {
    const JSON data = JSON::parse (R"json({
        "paths": [{
            "duration": 2.0,
            "transforms": [
                {"timestamp":0.0,"center":"0 0 0"},
                {"timestamp":4.0,"center":"4 0 0"}
            ]
        }]
    })json");

    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);
    CHECK (paths[0].duration == Catch::Approx (2.0f));
    CHECK (paths[0].center[0].keyframes.back ().time == Catch::Approx (4.0f));
}

TEST_CASE ("Random cameras retain visibility updates only in the opening pool", "[camera][random-queue]") {
    const auto source = [] (const std::string& flags) {
	JSON paths = JSON::array ();
	for (const char flag : flags) {
	    JSON path = JSON::parse (R"({"options":{"fps":30,"length":15}})");
	    if (flag != '.') path["visible"] = flag == 'T';
	    paths.push_back (path);
	}
	return CameraPathSource { .queueMode = "random", .paths = CameraPathParser::parse (JSON { { "paths", paths } }) };
    };

    // The player queues earlier visible paths when a visibility field is
    // present, even when it hides the final path. Missing fields do no work.
    CHECK (source ("...").initialRandomPool () == std::vector<std::size_t> { 0, 1, 2 });
    CHECK (source ("T..").initialRandomPool () == std::vector<std::size_t> { 0, 1, 2 });
    CHECK (source ("TTF").initialRandomPool () == std::vector<std::size_t> { 0, 1, 0, 1 });
    CHECK (source ("..T..").initialRandomPool () == std::vector<std::size_t> { 0, 1, 0, 1, 2, 3, 4 });
    auto camera = source ("TT");
    auto pool = camera.initialRandomPool ();
    REQUIRE (pool == std::vector<std::size_t> { 0, 0, 1 });
    const auto next = [] { return 1U; };
    CHECK (CScene::chooseCameraPathIndex (std::nullopt, 2, "random", pool, next) == 0);
    CHECK (CScene::chooseCameraPathIndex (0, 2, "random", pool, next) == 1);
    CHECK (CScene::chooseCameraPathIndex (1, 2, "random", pool, next) == 0);
    CHECK (pool.empty ());
    CHECK (CScene::chooseCameraPathIndex (0, 2, "random", pool, next) == 1);
    CHECK (pool == std::vector<std::size_t> { 0 });
    camera.queueMode = "sequential";
    CHECK (camera.initialRandomPool ().empty ());

    // Measured after 100 particle draws, before the first camera sample.
    camera = source (std::string (22, 'T'));
    pool = camera.initialRandomPool ();
    REQUIRE (pool.size () == 43);
    std::mt19937 stream (123456789U);
    stream.discard (100);
    CHECK (CScene::chooseCameraPathIndex (std::nullopt, camera.paths.size (), "random", pool,
	[&] { return stream (); }) == 7);
}

TEST_CASE ("Modern camera curves use frame rate and Bezier handles") {
    const JSON data = JSON::parse (R"json({
        "paths": [{
            "name": "curve",
            "visible": true,
            "options": {"fps":10.0,"length":10,"mode":"single"},
            "center": {"c0":[
                {"frame":0,"value":0,"front":{"enabled":true,"x":0.3333333,"y":0}},
                {"frame":10,"value":1,"back":{"enabled":true,"x":-0.3333333,"y":0}}
            ]},
            "eye": {}, "up": {},
            "fov":[{"frame":0,"value":40},{"frame":10,"value":60}],
            "zoom":null
        }]
    })json");

    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);
    CHECK (paths[0].duration == Catch::Approx (1.0f));
    CHECK (paths[0].lengthFrames == 10);
    CHECK (paths[0].secondsPerFrame == Catch::Approx (0.1f));
    CHECK (paths[0].flags == CameraPathSingle);
    CHECK_FALSE (paths[0].legacy);

    // Measured baked values. The search stops within 0.01 of the target
    // frame, so even a symmetric segment can stop just short of its midpoint.
    CHECK (paths[0].center[0].evaluateFrame (5, 0.0f) == 0.499249995f);
    CHECK (paths[0].fov.evaluateFrame (5, 0.0f) == 49.9849968f);
    CHECK (paths[0].fov.evaluateFrame (2, 0.0f) == 43.9921799f);

    CameraTransform fallback;
    fallback.center = { 9.0f, 8.0f, 7.0f };
    fallback.fov = 50.0f;
    const CameraTransform sampled = paths[0].evaluate (0.0f, fallback);
    CHECK (sampled.center.x == Catch::Approx (0.0f).margin (0.0001f));
    // channels the path does not author fall back to the camera's own transform
    CHECK (sampled.center.y == Catch::Approx (8.0f));
    CHECK (sampled.fov == Catch::Approx (40.0f));
    CHECK (sampled.zoom == Catch::Approx (1.0f));
}

TEST_CASE ("Camera path handle search matches sampled poses between whole frames", "[camera][curve-search]") {
    const JSON data = JSON::parse (R"json({
        "paths": [{
            "options": {"fps":30,"length":300,"mode":"single"},
            "eye": {"c0":[
                {"frame":0,"value":1.45951,"front":{"enabled":true,"x":1,"y":0}},
                {"frame":300,"value":-2.76954,"back":{"enabled":true,"x":-1,"y":0}}
            ]}
        }]
    })json");
    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);

    // Stock eye positions before orientation or projection, sampled at the
    // player clock. A fractional initial guess changes the baked frames.
    CHECK (paths[0].evaluate (0.03410000354f, {}).eye.x == 1.459442854f);
    CHECK (paths[0].evaluate (0.06810000539f, {}).eye.x == 1.459245682f);
    CHECK (paths[0].evaluate (0.13610000908f, {}).eye.x == 1.458449364f);
}

TEST_CASE ("Modern camera paths preserve the sampled up vector before orientation", "[camera][path-pose]") {
    CameraPath path;
    path.lengthFrames = 300;
    auto& keys = path.up[1].keyframes;
    keys = { { .frame = 0, .value = 1.0f }, { .frame = 300, .value = 1.0f } };
    keys.front ().outgoing.offset.x = 1.0f;
    keys.back ().incoming.offset.x = -1.0f;

    // Measured at the second and fourth presentations, before the camera layer builds its view.
    CHECK (path.evaluate (0.03410000354f, {}).up.y == 0x1.fffffep-1f);
    CHECK (path.evaluate (0.10210000724f, {}).up.y == 0x1.000002p+0f);

    keys = { { .value = 2.0f } };
    path.legacy = true;
    CHECK (path.evaluate (0.0f, {}).up.y == 1.0f);

    keys.front ().value = 0.0f;
    const CameraTransform fallback { .up = { 0.0f, 3.0f, 0.0f } };
    CHECK (path.evaluate (0.0f, fallback).up == fallback.up);
    path.legacy = false;
    CHECK (path.evaluate (0.0f, fallback).up == fallback.up);
}

TEST_CASE ("Modern camera paths render through the camera layer axes", "[camera][path-pose]") {
    using namespace WallpaperEngine::Render;
    // Captured path channels and projected basis from the same perspective draw.
    const CameraTransform sample {
        .center = { 1.868163705f, 1.172287941f, 1.522680759f },
        .eye = { 1.459245682f, 0.509240031f, -3.416285992f },
    };
    CameraPath path;
    const auto pose = cameraPathPose (path, 0.0f, sample);
    const auto projection = reverseCameraPerspective (glm::radians (pose.fov), 640.0f / 360.0f, 0.1f, 10000.0f);
    const auto vp = projection * glm::lookAt (pose.eye, pose.center, pose.up);
    CHECK (pose.eye == sample.eye);
    CHECK (glm::length (pose.center - pose.eye) == Catch::Approx (1.0f));
    CHECK (vp[1][0] == Catch::Approx (-1.0785028e-7f).margin (1e-11f));
    CHECK (vp[2][1] == Catch::Approx (-0.28341120f).margin (1e-6f));

    path.legacy = true;
    const auto legacy = cameraPathPose (path, 0.0f, sample);
    CHECK (legacy.center == sample.center);
    CHECK (legacy.up == sample.up);
}

TEST_CASE ("Modern camera axes round each trigonometric factor before composition", "[camera][path-pose]") {
    using namespace WallpaperEngine::Render;
    // The measured yaw is near a rounding boundary. Check the depth axis
    // independently of FOV and clipping-plane arithmetic.
    const CameraTransform sample {
        .center = { -1.262689233f, 1.137687683f, 2.331403732f },
        .eye = { -2.756424189f, 0.509239972f, -2.398327112f },
    };
    const auto pose = cameraPathPose (CameraPath {}, 0.0f, sample);
    const auto view = glm::lookAt (pose.eye, pose.center, pose.up);
    CHECK (-view[0][2] == 0.2987675964832306f);
    CHECK (-view[1][2] == 0.12569822371006012f);
    CHECK (-view[2][2] == 0.9460116624832153f);
    CHECK (-view[3][2] == 3.028365135192871f);
}

TEST_CASE ("Modern camera paths rotate through the reduced angle at the octant boundary", "[camera][path-pose]") {
    using namespace WallpaperEngine::Render;
    const CameraTransform sample {
        .center = { 0.1657408476f, 6.41257f, 6.51580286f },
        .eye = { 1.721268535f, 9.955086708f, 9.594252586f },
        .up = { 0.0f, 1.000000119f, 0.0f },
    };
    const auto pose = cameraPathPose (CameraPath {}, 0.0f, sample);
    CHECK (pose.up.y == 0.6976001263f);
}

TEST_CASE ("Modern camera paths reuse the rounded Z rotation when extracting X", "[camera][path-pose]") {
    using namespace WallpaperEngine::Render;
    const CameraTransform sample {
        .center = { 0.9493643045f, 1.005304575f, -1.56840229f },
        .eye = { -1.009733677f, 0.488252759f, 1.270476103f },
        .up = { -0.0277550593f, 0.9831611514f, -0.1488957405f },
    };
    const auto pose = cameraPathPose (CameraPath {}, 0.0f, sample);
    CHECK (pose.up.z == 0.05786439404f);
}

TEST_CASE ("Authored handles ease the value away from a straight line") {
    // One real channel out of Pokemon Deep Sea Dive 3562141459's
    // scripts/camera_paths_2233.json: two keyframes, auto tangents, zero y
    // offsets. The shot travels in a straight line but must not travel at a
    // constant rate, which is the whole point of the handles.
    const JSON data = JSON::parse (R"json({
        "paths": [{
            "options": {"fps":30.0,"length":300,"mode":"single"},
            "center": {"c0":[
                {"frame":0,"value":3.35324,
                 "back":{"enabled":true,"x":-1,"y":-0.0},"front":{"enabled":true,"x":0.50166667,"y":0}},
                {"frame":300,"value":2.38255,
                 "back":{"enabled":true,"x":-0.50166667,"y":-0.0},"front":{"enabled":true,"x":1,"y":0}}
            ]}
        }]
    })json");

    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);
    CHECK (paths[0].duration == Catch::Approx (10.0f));

    const auto& channel = paths[0].center[0];
    REQUIRE (channel.keyframes.size () == 2);
    CHECK (channel.keyframes[1].frame == 300);

    CHECK (channel.evaluateFrame (0, 0.0f) == Catch::Approx (3.35324f).margin (0.001f));
    CHECK (channel.evaluateFrame (300, 0.0f) == Catch::Approx (2.38255f).margin (0.001f));
    // symmetric handles still cross the midpoint on time
    CHECK (channel.evaluateFrame (150, 0.0f) == Catch::Approx (2.86789f).margin (0.002f));
    // ...but the quarter points lag the straight line by ~6.8% of the range
    CHECK (channel.evaluateFrame (75, 0.0f) == Catch::Approx (3.17650f).margin (0.002f));
    CHECK (channel.evaluateFrame (225, 0.0f) == Catch::Approx (2.55929f).margin (0.002f));

    // and the same easing has to survive the seconds-to-frame sampling
    CameraTransform fallback;
    const CameraTransform quarter = paths[0].evaluate (2.5f, fallback);
    CHECK (quarter.center.x == Catch::Approx (3.17650f).margin (0.01f));
}

TEST_CASE ("Step keyframes hold the previous value for their whole segment") {
    const JSON data = JSON::parse (R"json({
        "paths": [{
            "options": {"fps":10.0,"length":10},
            "center": {"c0":[
                {"frame":0,"value":0},
                {"frame":5,"value":1,"step":true,"front":{"enabled":true,"x":1,"y":5}},
                {"frame":10,"value":2}
            ]}
        }]
    })json");

    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);
    const auto& channel = paths[0].center[0];
    // a step keyframe drops its handles entirely
    CHECK (channel.keyframes[1].step);
    CHECK (channel.keyframes[1].outgoing.offset.x == Catch::Approx (0.0f));

    CHECK (channel.evaluateFrame (1, 0.0f) == Catch::Approx (0.0f));
    CHECK (channel.evaluateFrame (4, 0.0f) == Catch::Approx (0.0f));
    CHECK (channel.evaluateFrame (5, 0.0f) == Catch::Approx (1.0f));
    CHECK (channel.evaluateFrame (7, 0.0f) == Catch::Approx (1.4f).margin (0.001f));
}

TEST_CASE ("wraploop closes a curve back onto its first value") {
    const JSON data = JSON::parse (R"json({
        "paths": [{
            "options": {"fps":10.0,"length":10,"wraploop":true},
            "center": {"c0":[
                {"frame":0,"value":3,"front":{"enabled":true,"x":0.5,"y":0.25}},
                {"frame":4,"value":7}
            ]}
        }]
    })json");

    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);
    CHECK ((paths[0].flags & CameraPathWrapLoop) != 0);

    const auto& channel = paths[0].center[0];
    REQUIRE (channel.keyframes.size () == 3);
    CHECK (channel.keyframes[2].frame == 10);
    CHECK (channel.keyframes[2].value == Catch::Approx (3.0f));
    // the closing handle mirrors the opening one so the seam stays smooth
    CHECK (channel.keyframes[2].incoming.enabled);
    CHECK (channel.keyframes[2].incoming.offset.x == Catch::Approx (-0.5f));
    CHECK (channel.keyframes[2].incoming.offset.y == Catch::Approx (-0.25f));
}

TEST_CASE ("Camera curve keyframes that do not advance are dropped") {
    const JSON data = JSON::parse (R"json({
        "paths": [{
            "options": {"fps":10.0,"length":10,"mode":"mirror","startpaused":true,"random":true},
            "center": {"c0":[
                {"frame":0,"value":0},
                {"frame":6,"value":6},
                {"frame":3,"value":99},
                {"frame":6,"value":99},
                {"frame":9,"value":9}
            ]}
        }]
    })json");

    const auto paths = CameraPathParser::parse (data);
    REQUIRE (paths.size () == 1);
    CHECK (paths[0].flags == (CameraPathMirror | CameraPathStartPaused | CameraPathRandom));

    const auto& channel = paths[0].center[0];
    REQUIRE (channel.keyframes.size () == 3);
    CHECK (channel.keyframes[0].frame == 0);
    CHECK (channel.keyframes[1].frame == 6);
    CHECK (channel.keyframes[2].frame == 9);
}

TEST_CASE ("Camera path playback modes follow the authored options") {
    CameraPath path;
    path.duration = 2.0f;

    SECTION ("loop wraps and never reports back") {
	const auto wrapped = CScene::advanceCameraPath (path, { 1.5f, 0 }, 1.0f);
	CHECK (wrapped.elapsed == Catch::Approx (0.5f));
	CHECK (wrapped.state == 0);
    }

    SECTION ("single stops at the end and hands the queue on") {
	path.flags = CameraPathSingle;
	const auto finished = CScene::advanceCameraPath (path, { 1.5f, 0 }, 1.0f);
	CHECK (finished.elapsed == Catch::Approx (2.0f));
	CHECK ((finished.state & CameraPathFinished) != 0);
	// a finished shot stays put until the queue moves it along
	CHECK (CScene::advanceCameraPath (path, finished, 1.0f).elapsed == Catch::Approx (2.0f));
    }

    SECTION ("mirror turns around at both ends") {
	path.flags = CameraPathMirror;
	const auto reversed = CScene::advanceCameraPath (path, { 1.5f, 0 }, 1.0f);
	CHECK (reversed.elapsed == Catch::Approx (1.5f));
	CHECK ((reversed.state & CameraPathReversed) != 0);
	// now running backwards
	const auto backwards = CScene::advanceCameraPath (path, reversed, 1.0f);
	CHECK (backwards.elapsed == Catch::Approx (0.5f));
	const auto forwards = CScene::advanceCameraPath (path, backwards, 1.0f);
	CHECK (forwards.elapsed == Catch::Approx (0.5f));
	CHECK ((forwards.state & CameraPathReversed) == 0);
    }

    SECTION ("startpaused never advances") {
	path.flags = CameraPathStartPaused;
	CHECK (CScene::advanceCameraPath (path, { 0.0f, 0 }, 1.0f).elapsed == Catch::Approx (0.0f));
    }
}

TEST_CASE ("Legacy camera shots hand the queue on after their last reached transform") {
    const auto shot = [] (const float duration, const std::vector<float>& times) {
	CameraPath path;
	path.legacy = true;
	path.duration = duration;
	for (const float time : times) path.center[0].keyframes.push_back ({ .time = time });
	return path;
    };
    const auto finished = [] (const CScene::CameraPathPlayback& playback) {
	return (playback.state & CameraPathFinished) != 0;
    };

    SECTION ("a shot ends strictly after its final transform") {
	const CameraPath path = shot (2.0f, { 0.0f, 2.0f });
	CHECK_FALSE (finished (CScene::advanceCameraPath (path, { 1.5f, 0 }, 0.25f)));
	CHECK_FALSE (finished (CScene::advanceCameraPath (path, { 1.5f, 0 }, 0.5f)));
	CHECK (finished (CScene::advanceCameraPath (path, { 2.0f, 0 }, 0.25f)));
    }

    SECTION ("a final transform after the duration keeps the shot running") {
	// Hatsune Miku 3D (882248449) shot 07: duration 4, transforms at 0 and 5.
	const CameraPath path = shot (4.0f, { 0.0f, 5.0f });
	CHECK_FALSE (finished (CScene::advanceCameraPath (path, { 4.5f, 0 }, 0.25f)));
	CHECK (finished (CScene::advanceCameraPath (path, { 5.0f, 0 }, 0.25f)));
    }

    SECTION ("an intermediate transform only moves to the next segment") {
	const CameraPath path = shot (2.0f, { 0.0f, 1.0f, 2.0f });
	const auto second = CScene::advanceCameraPath (path, { 1.0f, 0 }, 0.25f);
	CHECK_FALSE (finished (second));
	CHECK (second.elapsed == Catch::Approx (1.25f));
	CHECK_FALSE (finished (CScene::advanceCameraPath (path, second, 0.5f)));
	CHECK (finished (CScene::advanceCameraPath (path, second, 1.0f)));
    }

    SECTION ("a final transform before the duration holds until duration minus its time") {
	const CameraPath path = shot (10.0f, { 0.0f, 3.0f });
	const auto held = CScene::advanceCameraPath (path, { 3.0f, 0 }, 0.5f);
	CHECK_FALSE (finished (held));
	CHECK_FALSE (finished (CScene::advanceCameraPath (path, held, 3.5f)));
	CHECK (finished (CScene::advanceCameraPath (path, held, 3.75f)));
    }

    SECTION ("a single transform holds for the duration") {
	const CameraPath path = shot (3.0f, { 0.0f });
	CHECK_FALSE (finished (CScene::advanceCameraPath (path, { 2.0f, 0 }, 1.0f)));
	CHECK (finished (CScene::advanceCameraPath (path, { 3.0f, 0 }, 0.25f)));
    }
}
