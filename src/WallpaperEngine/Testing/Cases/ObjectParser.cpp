#include <catch2/catch_test_macros.hpp>

#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Data/Model/Wallpaper.h"
#include "WallpaperEngine/Data/Parsers/ObjectParser.h"

using WallpaperEngine::Data::JSON::JSON;
using WallpaperEngine::Data::Model::Project;
using WallpaperEngine::Data::Model::Text;
using WallpaperEngine::Data::Parsers::ObjectParser;

TEST_CASE ("Text objects accept vector, scalar and omitted padding") {
    JSON data = { { "id", 1 }, { "name", "Clock" }, { "text", "12:00" } };
    const Project project {};
    const auto padding = [&] {
	const auto object = ObjectParser::parse (data, project);
	REQUIRE (object != nullptr);
	return object->as<Text> ()->padding;
    };

    CHECK (padding () == glm::vec2 (0.0f));

    data["padding"] = 16;
    CHECK (padding () == glm::vec2 (16.0f, 16.0f));

    data["padding"] = "32.00000 8.00000";
    CHECK (padding () == glm::vec2 (32.0f, 8.0f));
}
