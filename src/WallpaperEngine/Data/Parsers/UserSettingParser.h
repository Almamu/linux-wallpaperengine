#pragma once

#include "DynamicValueParser.h"

namespace WallpaperEngine::Data::Parsers {
using json = WallpaperEngine::Data::JSON::JSON;
using namespace WallpaperEngine::Data::Model;

class UserSettingParser {
public:
    static UserSettingUniquePtr parse (const json& data, const Properties& properties, StringValueMode mode = StringValueMode::Infer);
};
} // namespace WallpaperEngine::Data::Parsers
