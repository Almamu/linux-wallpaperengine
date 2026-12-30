#include "MdlAnimationParser.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <sstream>
#include <stdexcept>

#include <glm/gtc/matrix_inverse.hpp>

#include "WallpaperEngine/Assets/AssetLocator.h"
#include "WallpaperEngine/Data/JSON.h"
#include "WallpaperEngine/Data/Model/Project.h"
#include "WallpaperEngine/Maths.h"

using namespace WallpaperEngine::Data::Parsers;

namespace {
constexpr size_t SECTION_HEADER_SIZE = 9;

// MDLA bone keys round each half-angle function to float before the
// quaternion products. A one-bit error here can move a skinned edge.
glm::quat boneKeyRotation (const glm::vec3& euler) {
    const auto [sx, cx] = WallpaperEngine::Maths::rotationSinCos (euler.x * 0.5f);
    const auto [sy, cy] = WallpaperEngine::Maths::rotationSinCos (euler.y * 0.5f);
    const auto [sz, cz] = WallpaperEngine::Maths::rotationSinCos (euler.z * 0.5f);
    return glm::quat (
        cx * cy * cz + sx * sy * sz, sx * cy * cz - cx * sy * sz,
        cx * sy * cz + sx * cy * sz, cx * cy * sz - sx * sy * cz
    );
}

template <typename T> T readValue (const std::vector<char>& data, size_t& offset, const size_t end) {
    if (offset > end || sizeof (T) > end - offset || offset + sizeof (T) > data.size ()) {
	throw std::runtime_error ("animation data ends unexpectedly");
    }

    T value;
    std::memcpy (&value, data.data () + offset, sizeof (value));
    offset += sizeof (value);
    return value;
}

std::string readString (const std::vector<char>& data, size_t& offset, const size_t end) {
    if (offset >= end || end > data.size ()) {
	throw std::runtime_error ("animation data ends unexpectedly");
    }
    const auto begin = data.begin () + static_cast<ptrdiff_t> (offset);
    const auto limit = data.begin () + static_cast<ptrdiff_t> (end);
    const auto terminator = std::find (begin, limit, '\0');
    if (terminator == limit) {
	throw std::runtime_error ("animation string is not terminated");
    }

    std::string value (begin, terminator);
    offset = std::distance (data.begin (), terminator) + 1;
    return value;
}

/** Spring/rigid bone settings, following native 140265c30's key handling. */
std::optional<WallpaperEngine::Data::Model::MdlBoneSpring> parseSpring (const nlohmann::json& constraints) {
    const auto flag = [&] (const char* key) {
	const auto value = constraints.find (key);
	return value != constraints.end () && value->is_boolean () && value->get<bool> ();
    };
    const auto number = [&] (const char* key, const float fallback) {
	const auto value = constraints.find (key);
	return value != constraints.end () && value->is_number () ? value->get<float> () : fallback;
    };
    const auto vector = [&] (const char* key) {
	glm::vec3 result (0.0f);
	const auto value = constraints.find (key);
	// Missing trailing components stay zero, as with the native strtod walk.
	if (value != constraints.end () && value->is_string ())
	    std::istringstream (value->get<std::string> ()) >> result.x >> result.y >> result.z;
	return result;
    };
    // Axis switches only take effect when all three are authored booleans.
    const auto axes = [&] (const char* x, const char* y, const char* z) {
	for (const auto* key : { x, y, z }) {
	    const auto value = constraints.find (key);
	    if (value == constraints.end () || !value->is_boolean ()) return glm::bvec3 (true);
	}
	return glm::bvec3 (flag (x), flag (y), flag (z));
    };

    if (!(flag ("se") || flag ("re")) || !(flag ("r") || flag ("t"))) return std::nullopt;
    return WallpaperEngine::Data::Model::MdlBoneSpring {
	.rigid = flag ("re"),
	.rotation = flag ("r"),
	.translation = flag ("t"),
	.rotationStiffness = number ("rs", 0.0f),
	.rotationFriction = number ("rf", 0.0f),
	.rotationInertia = 1.0f - number ("ri", 0.0f) / 100.0f,
	.translationStiffness = number ("ts", 0.0f),
	.translationFriction = number ("tf", 0.0f),
	.translationInertia = 1.0f - number ("ti", 0.0f) / 100.0f,
	.gravity = flag ("ge"),
	.gravityDirection = vector ("gd"),
	.mass = number ("m", 1000.0f),
	.tip = vector ("tp"),
	.maxDistance = number ("tm", 0.0f),
	.limitTorque = flag ("lt"),
	.maxTorque = flag ("lt") ? number ("ltmax", 0.0f) : 0.0f,
	.limitAngles = flag ("la"),
	.minAngles = vector ("lamin"),
	.maxAngles = vector ("lamax"),
	.rotationAxes = axes ("rax", "ray", "raz"),
	.translationAxes = axes ("tax", "tay", "taz"),
    };
}

size_t findSection (const std::vector<char>& data, const char* marker, const size_t from) {
    const size_t markerLength = std::strlen (marker);
    for (size_t offset = from; offset + SECTION_HEADER_SIZE <= data.size (); offset++) {
	// memmem skips straight to the next marker; a byte-wise memcmp over multi-MB meshes
	// was a visible share of 3D scene load time
	const auto* hit = static_cast<const char*> (
	    memmem (data.data () + offset, data.size () - offset, marker, markerLength)
	);
	if (hit == nullptr) {
	    break;
	}
	offset = static_cast<size_t> (hit - data.data ());
	if (offset + SECTION_HEADER_SIZE <= data.size ()
	    && std::all_of (
		data.begin () + static_cast<ptrdiff_t> (offset + markerLength),
		data.begin () + static_cast<ptrdiff_t> (offset + SECTION_HEADER_SIZE - 1),
		[] (const char value) { return value >= '0' && value <= '9'; }
	    )
	    && data[offset + SECTION_HEADER_SIZE - 1] == '\0') {
	    return offset;
	}
    }
    return data.size ();
}

bool animationRecordFits (
    const std::vector<char>& data, const size_t recordOffset, const size_t sectionEnd, const size_t expectedBoneCount,
    const bool atMetadataBoundary = false
) {
    try {
	size_t offset = recordOffset;
	readValue<uint32_t> (data, offset, sectionEnd);
	readValue<uint32_t> (data, offset, sectionEnd);
	readString (data, offset, sectionEnd);
	const std::string mode = readString (data, offset, sectionEnd);
	// Some MDLA0006 clips serialize an empty mode; Wallpaper Engine treats it as loop.
	if (!mode.empty () && mode != "loop" && mode != "mirror" && mode != "single") {
	    return false;
	}
	const float fps = readValue<float> (data, offset, sectionEnd);
	if (!std::isnormal (fps) || fps <= 0.0f || fps > 1000.0f) {
	    return false;
	}
	const uint32_t frameCount = readValue<uint32_t> (data, offset, sectionEnd);
	const uint32_t flags = readValue<uint32_t> (data, offset, sectionEnd);
	const uint32_t boneCount = readValue<uint32_t> (data, offset, sectionEnd);
	// An inclusive source range can contain one pose and no intervals. Accept it at the
	// parsed metadata boundary while keeping the heuristic scan conservative.
	const bool singlePoseRange = atMetadataBoundary && (flags & 0x401) == 1 && boneCount == 0;
	if ((frameCount == 0 && !singlePoseRange) || (boneCount != 0 && boneCount != expectedBoneCount)) {
	    return false;
	}

	for (uint32_t bone = 0; bone < boneCount; bone++) {
	    readValue<uint32_t> (data, offset, sectionEnd);
	    const uint32_t frameBytes = readValue<uint32_t> (data, offset, sectionEnd);
	    if (frameBytes % (sizeof (float) * 9) != 0 || offset > sectionEnd || frameBytes > sectionEnd - offset) {
		return false;
	    }
	    offset += frameBytes;
	}
	return true;
    } catch (const std::exception&) {
	return false;
    }
}

bool isValidUtf8 (const std::string& value) {
    size_t offset = 0;
    while (offset < value.size ()) {
	const auto lead = static_cast<unsigned char> (value[offset]);
	if (lead < 0x80) {
	    if (lead < 0x20 && lead != '\t') {
		return false;
	    }
	    offset++;
	    continue;
	}

	size_t continuationCount = 0;
	uint32_t codepoint = 0;
	if ((lead & 0xe0) == 0xc0) {
	    continuationCount = 1;
	    codepoint = lead & 0x1f;
	} else if ((lead & 0xf0) == 0xe0) {
	    continuationCount = 2;
	    codepoint = lead & 0x0f;
	} else if ((lead & 0xf8) == 0xf0) {
	    continuationCount = 3;
	    codepoint = lead & 0x07;
	} else {
	    return false;
	}
	if (offset + continuationCount >= value.size ()) {
	    return false;
	}
	for (size_t continuation = 0; continuation < continuationCount; continuation++) {
	    const auto byte = static_cast<unsigned char> (value[offset + continuation + 1]);
	    if ((byte & 0xc0) != 0x80) {
		return false;
	    }
	    codepoint = (codepoint << 6) | (byte & 0x3f);
	}

	const uint32_t minimum
	    = continuationCount == 1 ? 0x80 : continuationCount == 2 ? 0x800 : 0x10000;
	if (codepoint < minimum || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
	    return false;
	}
	offset += continuationCount + 1;
    }
    return true;
}

std::optional<size_t> findNextAnimationRecord (
    const std::vector<char>& data, const size_t searchFrom, const size_t sectionEnd, const size_t expectedBoneCount
) {
    // Versioned event/track metadata has no length field and may be followed by
    // clips with an empty mode string. Find the first complete record instead of
    // relying on a textual mode marker.
    for (size_t candidate = searchFrom; candidate + sizeof (uint32_t) * 8 < sectionEnd; candidate++) {
	if (animationRecordFits (data, candidate, sectionEnd, expectedBoneCount)) {
	    size_t offset = candidate + sizeof (uint32_t) * 2;
	    const std::string name = readString (data, offset, sectionEnd);
	    if (isValidUtf8 (name)) {
		return candidate;
	    }
	}
    }
    return std::nullopt;
}

void parseControlChains (
    const std::vector<char>& data, size_t& offset, const size_t end, const std::string& version,
    MdlAnimationData& result
) {
    const auto boneIndex = [&] {
	const auto index = readValue<uint32_t> (data, offset, end);
	if (index >= result.bones.size ()) throw std::runtime_error ("invalid IK bone index");
	return index;
    };
    // Optional alternate reference transforms precede the scalar dependencies
    // and the baked IK lengths, reference directions and chain topology.
    if (readValue<uint8_t> (data, offset, end)) {
	for (auto& bone : result.bones) {
	    glm::mat4 reference;
	    for (int column = 0; column < 4; ++column)
		for (int row = 0; row < 4; ++row)
		    reference[column][row] = readValue<float> (data, offset, end);
	    bone.referenceLocal = reference;
	}
	for (auto& control : result.controls) {
	    glm::mat4 reference;
	    for (int column = 0; column < 4; ++column)
		for (int row = 0; row < 4; ++row)
		    reference[column][row] = readValue<float> (data, offset, end);
	    control.referenceWorld = reference;
	}
    }
    const auto dependencies = readValue<uint32_t> (data, offset, end);
    result.dependencyCount = dependencies;
    for (uint32_t row = 0; row < dependencies; ++row) {
        const auto destination = boneIndex ();
        MdlBoneDependency dependency;
        dependency.weight = readValue<uint32_t> (data, offset, end);
        dependency.source = boneIndex ();
        dependency.flags = version == "MDLS0004" ? readValue<uint32_t> (data, offset, end) : 0;
        if (dependency.weight >= dependencies) throw std::runtime_error ("invalid IK dependency weight index");
        if (dependency.flags & 2) {
            dependency.start = readValue<float> (data, offset, end);
            dependency.range = std::max (readValue<float> (data, offset, end), std::numeric_limits<float>::epsilon ());
        }
        if (!(result.bones[destination].type & 2)) {
            result.bones[destination].dependencies.push_back (dependency);
        } else {
            const auto control = std::find_if (result.controls.begin (), result.controls.end (), [&] (const auto& entry) {
                return entry.bone == destination && entry.type == 0;
            });
            if (control != result.controls.end ()) control->dependencies.push_back (dependency);
        }
    }
    const auto lengths = readValue<uint16_t> (data, offset, end);
    if (lengths > result.bones.size ()) throw std::runtime_error ("too many IK bone lengths");
    for (uint16_t bone = 0; bone < lengths; ++bone) {
	const auto length = readValue<float> (data, offset, end);
	if (!std::isfinite (length) || length < 0.0f) throw std::runtime_error ("invalid IK bone length");
	result.boneLengths.push_back (length);
    }
    result.boneDirections.resize (lengths);
    for (auto& directions : result.boneDirections) {
	const auto count = readValue<uint16_t> (data, offset, end);
	for (uint16_t index = 0; index < count; ++index) {
	    const auto child = boneIndex ();
	    glm::vec3 direction;
	    for (int component = 0; component < 3; ++component)
		direction[component] = readValue<float> (data, offset, end);
	    directions[child] = direction;
	}
    }
    const auto groups = readValue<uint16_t> (data, offset, end);
    for (uint16_t groupIndex = 0; groupIndex < groups; ++groupIndex) {
	MdlIkGroup group;
	group.root = boneIndex ();
	const auto controlDependencies = readValue<uint32_t> (data, offset, end);
	for (uint32_t index = 0; index < controlDependencies; ++index) {
	    const auto control = readValue<uint32_t> (data, offset, end);
	    if (control >= result.controls.size ()) throw std::runtime_error ("invalid IK control dependency");
	    if (!result.controls[control].dependencies.empty ()) group.controlDependencies.push_back (control);
	}
	const auto nodes = readValue<uint16_t> (data, offset, end);
	for (uint16_t nodeIndex = 0; nodeIndex < nodes; ++nodeIndex) {
	    MdlIkNode node;
	    node.root = boneIndex ();
	    const auto branches = readValue<uint16_t> (data, offset, end);
	    for (uint16_t branch = 0; branch < branches; ++branch) {
		const auto tip = boneIndex ();
		MdlIkChain chain;
		chain.flags = readValue<uint32_t> (data, offset, end);
		chain.maxLength = readValue<float> (data, offset, end);
		chain.minLength = readValue<float> (data, offset, end);
		const auto count = readValue<uint16_t> (data, offset, end);
		for (uint16_t index = 0; index < count; ++index) chain.bones.push_back (boneIndex ());
		if (chain.bones.empty () || chain.bones.front () != node.root || chain.bones.back () != tip)
		    throw std::runtime_error ("invalid IK chain endpoints");
		node.branches.push_back (std::move (chain));
	    }
	    group.nodes.push_back (std::move (node));
	}
	result.ikGroups.push_back (std::move (group));
    }
}

void parseSkeleton (
    const std::vector<char>& data, const size_t sectionOffset, const std::string& filename, MdlAnimationData& result
) {
    const std::string version (data.data () + sectionOffset, std::strlen ("MDLS0004"));
    const bool puppetControls = version == "MDLS0002" || version == "MDLS0003" || version == "MDLS0004";
    const bool nameBeforeTransform = puppetControls || version == "MDLS0003";
    const bool nameAfterTransform = version == "MDLS0001";
    if (!nameBeforeTransform && !nameAfterTransform) {
	throw std::runtime_error ("unsupported skeleton header " + version + " in " + filename);
    }

    size_t offset = sectionOffset + SECTION_HEADER_SIZE;
    const size_t sectionEnd = readValue<uint32_t> (data, offset, data.size ());
    if (sectionEnd < offset || sectionEnd > data.size ()) {
	throw std::runtime_error ("invalid skeleton section boundary in " + filename);
    }
    const uint32_t boneCount = readValue<uint32_t> (data, offset, sectionEnd);
    std::vector<glm::mat4> bindWorld;
    result.bones.reserve (boneCount);
    bindWorld.reserve (boneCount);

    for (uint32_t bone = 0; bone < boneCount; bone++) {
	std::string boneName;
	if (nameBeforeTransform) {
	    boneName = readString (data, offset, sectionEnd);
	} else {
	    readValue<uint8_t> (data, offset, sectionEnd);
	}
	const uint32_t boneType = readValue<uint32_t> (data, offset, sectionEnd);
	const auto parent = static_cast<int32_t> (readValue<uint32_t> (data, offset, sectionEnd));
	const uint32_t matrixBytes = readValue<uint32_t> (data, offset, sectionEnd);
	if (matrixBytes != sizeof (float) * 16) {
	    throw std::runtime_error ("unexpected bone transform size in " + filename);
	}
	if (parent >= static_cast<int32_t> (bone)) {
	    throw std::runtime_error ("bone parented to a later bone in " + filename);
	}

	glm::mat4 local;
	for (int column = 0; column < 4; column++) {
	    for (int row = 0; row < 4; row++) {
		local[column][row] = readValue<float> (data, offset, sectionEnd);
	    }
	}
	const glm::mat4 world = parent >= 0 ? bindWorld[parent] * local : local;
	bindWorld.push_back (world);
	result.bones.push_back (
	    {
		.name = std::move (boneName),
		.type = boneType,
		.parent = parent,
		.bindLocal = local,
		.inverseBindWorld = glm::inverse (world),
	    }
	);

	if (nameAfterTransform) {
	    result.bones.back ().name = readString (data, offset, sectionEnd);
	} else {
	    const auto metadata = readString (data, offset, sectionEnd);
	    const auto constraints = nlohmann::json::parse (metadata, nullptr, false);
	    if (constraints.is_object ()) {
		auto& parsed = result.bones.back ();
		const auto enabled = [&] (const char* key) {
		    const auto value = constraints.find (key);
		    return value != constraints.end () && value->is_boolean () && value->get<bool> ();
		};
		// Native shares physics fields: an active spring/rigid branch skips rope-only options.
		const bool physicsMetadata = (enabled ("se") || enabled ("re")) && (enabled ("r") || enabled ("t"));
		parsed.ikFollowEnd = !physicsMetadata && enabled ("ik") && enabled ("ikfe");
		parsed.ikAimToTarget = !physicsMetadata && enabled ("ik") && enabled ("ikr");
		const auto distance = constraints.find ("ikrd");
		if (parsed.ikAimToTarget && distance != constraints.end () && distance->is_number ())
		    parsed.ikAimDistance = std::max (distance->get<float> (), 1.0f);
		parsed.ikAngleLimits = enabled ("ikce");
		if (parsed.ikAngleLimits && !enabled ("ik") && !physicsMetadata) {
		    const auto minimum = constraints.find ("ikrminl");
		    const auto maximum = constraints.find ("ikrmaxl");
		    if (minimum != constraints.end () && minimum->is_number ())
			parsed.ikMinAngle = minimum->get<float> ();
		    if (maximum != constraints.end () && maximum->is_number ())
			parsed.ikMaxAngle = maximum->get<float> ();
		}
		parsed.spring = parseSpring (constraints);
		if (enabled ("ik")) {
		    const auto number = [&] (const char* key, const float fallback = 0.0f) {
			const auto value = constraints.find (key);
			return value != constraints.end () && value->is_number () ? value->get<float> () : fallback;
		    };
		    const float friction = number ("tf");
		    parsed.rope = MdlBoneRope {
			.gravity = enabled ("ge"), .mass = number ("m", 1000.0f),
			.friction = physicsMetadata ? friction : std::clamp ((friction / 100.0f) * (friction / 100.0f), 0.0f, 1.0f),
			.stretch = !physicsMetadata && enabled ("ikse"),
		    };
		}
	    }
	}
    }

    // The puppet revisions (2 and 4) add named controls after the bones. The
    // separate legacy MDLS0003 layout has a different tail. Their count
    // determines the extra MDLA pose streams; they are not ordinary bone tracks
    // or scalar blend channels (native loader FUN_140261880, 1402625da).
    if (puppetControls && offset < sectionEnd) {
	const auto controlCount = readValue<uint16_t> (data, offset, sectionEnd);
	for (uint16_t index = 0; index < controlCount; ++index) {
	    MdlBoneControl control;
	    control.name = readString (data, offset, sectionEnd);
	    control.bone = readValue<uint32_t> (data, offset, sectionEnd);
	    control.type = readValue<uint32_t> (data, offset, sectionEnd);
	    if (control.bone >= boneCount) {
		throw std::runtime_error ("control references a missing bone in " + filename);
	    }
	    for (int column = 0; column < 4; ++column) {
		for (int row = 0; row < 4; ++row) {
		    control.bindWorld[column][row] = readValue<float> (data, offset, sectionEnd);
		}
	    }
	    result.controls.push_back (std::move (control));
	}
	// A skeleton can carry reference transforms even without named controls.
	if (offset < sectionEnd) {
	    parseControlChains (data, offset, sectionEnd, version, result);
	}
	// MDLS puppet tails store one bone-local box per bone, followed by an
	// independent priority list (native 140263430 / 14026360d).
	if (offset < sectionEnd && readValue<uint8_t> (data, offset, sectionEnd)) {
	    result.hitBoxes.resize (boneCount);
	    for (auto& box : result.hitBoxes) {
		for (int component = 0; component < 3; ++component)
		    box.halfExtents[component] = readValue<float> (data, offset, sectionEnd);
		for (int column = 0; column < 4; ++column)
		    for (int row = 0; row < 4; ++row)
			box.local[column][row] = readValue<float> (data, offset, sectionEnd);
	    }
	}
	if (offset < sectionEnd && readValue<uint8_t> (data, offset, sectionEnd)) {
	    for (uint32_t bone = 0; bone < boneCount; ++bone)
		result.hitBoxOrder.push_back (std::min (readValue<uint32_t> (data, offset, sectionEnd), boneCount - 1));
	}
	if (version == "MDLS0004" && offset < sectionEnd && readValue<uint8_t> (data, offset, sectionEnd)) {
	    for (uint32_t bone = 0; bone < boneCount; ++bone)
		result.defaultDepths.push_back (readValue<int32_t> (data, offset, sectionEnd));
	}
    }
}

void parseAttachments (
    const std::vector<char>& data, const size_t sectionOffset, const std::string& filename, MdlAnimationData& result
) {
    const std::string version (data.data () + sectionOffset, std::strlen ("MDAT0001"));
    if (version != "MDAT0001") {
	throw std::runtime_error ("unsupported attachment header " + version + " in " + filename);
    }

    size_t offset = sectionOffset + SECTION_HEADER_SIZE;
    const size_t sectionEnd = readValue<uint32_t> (data, offset, data.size ());
    const uint16_t attachmentCount = readValue<uint16_t> (data, offset, sectionEnd);
    if (sectionEnd < offset || sectionEnd > data.size ()) {
	throw std::runtime_error ("invalid attachment section boundary in " + filename);
    }

    for (uint16_t index = 0; index < attachmentCount; index++) {
	MdlAttachment attachment;
	attachment.bone = readValue<uint16_t> (data, offset, sectionEnd);
	const std::string name = readString (data, offset, sectionEnd);
	if (attachment.bone >= result.bones.size ()) {
	    throw std::runtime_error ("attachment references a missing bone in " + filename);
	}
	for (int column = 0; column < 4; column++) {
	    for (int row = 0; row < 4; row++) {
		attachment.local[column][row] = readValue<float> (data, offset, sectionEnd);
	    }
	}
	result.attachments.insert_or_assign (name, attachment);
    }
    if (offset != sectionEnd) {
	throw std::runtime_error ("attachment records do not reach the next section in " + filename);
    }
}

/**
 * Reads the per-frame scalar tracks that follow a clip's bone tracks. They feed g_BlendMap
 * in the puppettexturechannels shader, which is how authored blinks fade a channelmap
 * overlay in and out; the bone tracks of such a clip are completely static.
 *
 * The record does not end with these tracks and not every clip carries them, so anything
 * that does not match the expected shape leaves the offset untouched for the record scan.
 */
bool readBlendTracks (
    const std::vector<char>& data, size_t& offset, const size_t sectionEnd, MdlAnimationClip& animation
) {
    constexpr uint32_t MAX_TRACKS = 64;
    const size_t start = offset;
    // one sample per frame plus the wrap-around sample that closes the loop
    const size_t expectedBytes = (static_cast<size_t> (animation.frameCount) + 1) * sizeof (float);

    try {
	const uint32_t trackCount = readValue<uint32_t> (data, offset, sectionEnd);
	if (trackCount > MAX_TRACKS) {
	    offset = start;
	    return false;
	}
	if (trackCount == 0) {
	    return true;
	}

	std::vector<std::vector<float>> tracks;
	tracks.reserve (trackCount);
	for (uint32_t track = 0; track < trackCount; track++) {
	    readValue<uint32_t> (data, offset, sectionEnd); // track type, only 0 observed
	    if (readValue<uint32_t> (data, offset, sectionEnd) != expectedBytes) {
		offset = start;
		return false;
	    }

	    auto& values = tracks.emplace_back (expectedBytes / sizeof (float));
	    for (auto& value : values) {
		value = readValue<float> (data, offset, sectionEnd);
	    }
	}

	animation.blendTracks = std::move (tracks);
	return true;
    } catch (const std::runtime_error&) {
	offset = start;
	return false;
    }
}

/**
 * The early per-bone scalar block stores opacity; MDLA0006 repeats this layout
 * after its morph tracks and bounds for depth.
 */
bool readBoneScalarTracks (
    const std::vector<char>& data, size_t& offset, const size_t sectionEnd, const MdlAnimationClip& animation,
    std::vector<std::vector<float>>* output = nullptr
) {
    const size_t start = offset;
    try {
	const bool present = readValue<uint8_t> (data, offset, sectionEnd) != 0;
	if (!present) {
	    return true;
	}

	const size_t expectedBytes = (static_cast<size_t> (animation.frameCount) + 1) * sizeof (float);
	std::vector<std::vector<float>> tracks;
	for (size_t bone = 0; bone < animation.boneFrames.size (); bone++) {
	    readValue<uint32_t> (data, offset, sectionEnd);
	    const uint32_t byteCount = readValue<uint32_t> (data, offset, sectionEnd);
	    if (byteCount != expectedBytes || byteCount > sectionEnd - offset) {
		offset = start;
		return false;
	    }
	    std::vector<float> values;
	    for (size_t sample = 0; sample < byteCount / sizeof (float); sample++) {
		const float value = readValue<float> (data, offset, sectionEnd);
		if (!std::isfinite (value)) {
		    offset = start;
		    return false;
		}
		if (output) values.push_back (value);
	    }
	    if (output) tracks.push_back (std::move (values));
	}
	if (output) *output = std::move (tracks);
	return true;
    } catch (const std::runtime_error&) {
	offset = start;
	return false;
    }
}

std::optional<size_t> readAnimationEvents (
    const std::vector<char>& data, size_t offset, const size_t recordEnd, const int version,
    const std::vector<MdlAnimationClip>& previousClips, MdlAnimationClip& animation
) {
    // Native MDLA loader: version-4 morph tracks, version-5 bounds, version-6
    // scalar tracks, optional clip range (flags bit 0), then timed JSON markers.
    // Consume complete records; never search sample bytes for event-looking JSON.
    try {
	if (version >= 4 && readValue<uint8_t> (data, offset, recordEnd) != 0) {
	    // Native 140264cec uses the MDLV submesh count, not the skeleton size.
	    // Section-only data cannot locate the following metadata without this header.
	    if (findSection (data, "MDLV", 0) != 0) return std::nullopt;
	    size_t headerOffset = SECTION_HEADER_SIZE + 2 * sizeof (uint32_t);
	    const auto submeshCount = readValue<uint32_t> (data, headerOffset, data.size ());
	    std::vector<std::vector<MdlMorphTrack>> morphTracks;
	    for (uint32_t submesh = 0; submesh < submeshCount; ++submesh) {
		morphTracks.emplace_back ();
		const auto flags = readValue<uint32_t> (data, offset, recordEnd);
		if ((flags & 1) == 0) continue;
		readValue<float> (data, offset, recordEnd);
		const auto targets = readValue<uint16_t> (data, offset, recordEnd);
		for (uint16_t target = 0; target < targets; ++target) {
		    MdlMorphTrack track;
		    track.target = readValue<uint16_t> (data, offset, recordEnd);
		    const auto bytes = readValue<uint32_t> (data, offset, recordEnd);
		    if (bytes != (static_cast<size_t> (animation.frameCount) + 1) * sizeof (float)
			|| bytes > recordEnd - offset) return std::nullopt;
		    track.frames.resize (static_cast<size_t> (animation.frameCount) + 1);
		    for (auto& value : track.frames) value = readValue<float> (data, offset, recordEnd);
		    morphTracks.back ().push_back (std::move (track));
		}
	    }
	    animation.morphTracks = std::move (morphTracks);
	}
	if (version >= 5) {
	    MdlAnimationBounds bounds;
	    for (int axis = 0; axis < 3; ++axis) bounds.minimum[axis] = readValue<float> (data, offset, recordEnd);
	    for (int axis = 0; axis < 3; ++axis) bounds.maximum[axis] = readValue<float> (data, offset, recordEnd);
	    animation.bounds = bounds;
	}
	if (version >= 6 && !readBoneScalarTracks (data, offset, recordEnd, animation, &animation.depthTracks)) return std::nullopt;
	if ((animation.flags & 1) != 0) {
	    const auto sourceIndex = readValue<uint16_t> (data, offset, recordEnd);
	    const auto firstFrame = readValue<uint32_t> (data, offset, recordEnd);
	    const auto lastFrame = readValue<uint32_t> (data, offset, recordEnd);
	    readValue<uint32_t> (data, offset, recordEnd);
	    readValue<uint32_t> (data, offset, recordEnd);
	    // Native 1402650c4 reads a source index and inclusive frame range. Bit
	    // 0x400 selects baked tracks; otherwise the clip samples its source.
	    // Octillery's Idle has no own tracks and references frames 96..134.
	    if ((animation.flags & 0x400) == 0 && sourceIndex < previousClips.size ()
		&& firstFrame <= lastFrame && lastFrame - firstFrame == animation.frameCount
		&& lastFrame <= previousClips[sourceIndex].frameCount) {
		const auto& source = previousClips[sourceIndex];
		const auto crop = [firstFrame, lastFrame] (auto tracks) {
		    for (auto& track : tracks) {
			if (track.empty ()) continue;
			track.resize (std::min (track.size (), static_cast<size_t> (lastFrame) + 1));
			track.erase (track.begin (), track.begin () + std::min (static_cast<size_t> (firstFrame), track.size () - 1));
		    }
		    return tracks;
		};
		animation.boneFrames = crop (source.boneFrames);
		animation.boneFlags = source.boneFlags;
		animation.controlFrames = crop (source.controlFrames);
		animation.controlFlags = source.controlFlags;
		animation.dependencyTracks = crop (source.dependencyTracks);
		animation.dependencyFlags = source.dependencyFlags;
		animation.blendTracks = crop (source.blendTracks);
		animation.opacityTracks = crop (source.opacityTracks);
		animation.depthTracks = crop (source.depthTracks);
		animation.morphTracks = source.morphTracks;
		for (auto& submesh : animation.morphTracks) {
		    for (auto& track : submesh) {
			if (track.frames.empty ()) continue;
			track.frames.resize (std::min (track.frames.size (), static_cast<size_t> (lastFrame) + 1));
			track.frames.erase (track.frames.begin (), track.frames.begin ()
			    + std::min (static_cast<size_t> (firstFrame), track.frames.size () - 1));
		    }
		}
	    }
	}
	const auto count = readValue<uint32_t> (data, offset, recordEnd);
	if (count > (recordEnd - offset) / 5) return std::nullopt;
	std::vector<PropertyAnimation::Event> events;
	for (uint32_t i = 0; i < count; ++i) {
	    const float time = readValue<float> (data, offset, recordEnd);
	    const auto payload = WallpaperEngine::Data::JSON::JSON::parse (
		readString (data, offset, recordEnd), nullptr, false
	    );
	    if (!std::isfinite (time) || !payload.is_object () || !payload.contains ("name")
		|| !payload["name"].is_string ()) continue;
	    const float frame = time * animation.fps;
	    if (frame < 0.0f || frame > static_cast<float> (animation.frameCount) + 0.001f) continue;
	    events.push_back ({ .frame = frame, .name = payload["name"].get<std::string> () });
	}
	if (offset == recordEnd) animation.events = std::move (events);
	return offset;
    } catch (const std::exception&) {
	// Keep usable bone data when a newer/unknown optional metadata encoding is present.
    }
    return std::nullopt;
}

void parseAnimations (
    const std::vector<char>& data, const size_t sectionOffset, const std::string& filename, MdlAnimationData& result
) {
    const std::string version (data.data () + sectionOffset, std::strlen ("MDLA0006"));
    if (version != "MDLA0001" && version != "MDLA0002" && version != "MDLA0003" && version != "MDLA0004"
	&& version != "MDLA0005" && version != "MDLA0006") {
	throw std::runtime_error ("unsupported animation header " + version + " in " + filename);
    }

    size_t offset = sectionOffset + SECTION_HEADER_SIZE;
    const size_t sectionEnd = readValue<uint32_t> (data, offset, data.size ());
    if (sectionEnd < offset || sectionEnd > data.size ()) {
	throw std::runtime_error ("invalid animation section boundary in " + filename);
    }
    const uint32_t animationCount = readValue<uint32_t> (data, offset, sectionEnd);

    for (uint32_t index = 0; index < animationCount; index++) {
	MdlAnimationClip animation;
	animation.id = readValue<uint32_t> (data, offset, sectionEnd);
	readValue<uint32_t> (data, offset, sectionEnd);
	animation.name = readString (data, offset, sectionEnd);
	animation.mode = readString (data, offset, sectionEnd);
	animation.fps = readValue<float> (data, offset, sectionEnd);
	animation.frameCount = readValue<uint32_t> (data, offset, sectionEnd);
	animation.flags = readValue<uint32_t> (data, offset, sectionEnd);
	const uint32_t boneCount = readValue<uint32_t> (data, offset, sectionEnd);
	if (boneCount != 0 && boneCount != result.bones.size ()) {
	    throw std::runtime_error ("animation bone count does not match the skeleton in " + filename);
	}

	animation.boneFrames.resize (boneCount);
	animation.boneFlags.resize (boneCount);
	for (uint32_t bone = 0; bone < boneCount; bone++) {
	    auto& flags = animation.boneFlags[bone];
	    flags = readValue<uint32_t> (data, offset, sectionEnd);
	    // Native masks solver-owned bones, except the bone that updates an IK group.
	    if ((result.bones[bone].type & 2) != 0
	        && std::none_of (result.ikGroups.begin (), result.ikGroups.end (),
	                         [bone] (const MdlIkGroup& group) { return group.root == bone; })) {
	        if ((flags & 1) == 0) flags |= 2;
	        flags |= 1;
	    }
	    const uint32_t frameBytes = readValue<uint32_t> (data, offset, sectionEnd);
	    constexpr uint32_t frameSize = sizeof (float) * 9;
	    if (frameBytes % frameSize != 0) {
		throw std::runtime_error ("unexpected animation frame size in " + filename);
	    }

	    auto& frames = animation.boneFrames[bone];
	    frames.resize (frameBytes / frameSize);
	    for (auto& frame : frames) {
		for (int component = 0; component < 3; component++) {
		    frame.translation[component] = readValue<float> (data, offset, sectionEnd);
		}
		glm::vec3 eulerRotation (0.0f);
		for (int component = 0; component < 3; component++) {
		    eulerRotation[component] = readValue<float> (data, offset, sectionEnd);
		}
		frame.rotation = boneKeyRotation (eulerRotation);
		for (int component = 0; component < 3; component++) {
		    frame.scale[component] = readValue<float> (data, offset, sectionEnd);
		}
	    }
	}

	if (version != "MDLA0001") {
	    animation.controlFrames.resize (result.controls.size ());
	    animation.controlFlags.resize (result.controls.size ());
	    for (size_t control = 0; control < result.controls.size (); ++control) {
		animation.controlFlags[control] = readValue<uint32_t> (data, offset, sectionEnd);
		const auto bytes = readValue<uint32_t> (data, offset, sectionEnd);
		if (bytes != (static_cast<size_t> (animation.frameCount) + 1) * 9 * sizeof (float)) {
		    throw std::runtime_error ("unexpected control pose track size in " + filename);
		}
		if (bytes > sectionEnd - offset) {
		    throw std::runtime_error ("control pose track ends unexpectedly in " + filename);
		}
		auto& frames = animation.controlFrames[control];
		frames.resize (static_cast<size_t> (animation.frameCount) + 1);
		for (auto& frame : frames) {
		    for (int component = 0; component < 3; ++component) {
			frame.translation[component] = readValue<float> (data, offset, sectionEnd);
		    }
		    glm::vec3 eulerRotation;
		    for (int component = 0; component < 3; ++component) {
			eulerRotation[component] = readValue<float> (data, offset, sectionEnd);
		    }
		    frame.rotation = glm::quat (eulerRotation);
		    for (int component = 0; component < 3; ++component) {
			frame.scale[component] = readValue<float> (data, offset, sectionEnd);
		    }
		}
	    }
	    // Native MDLA0002+ stores one scalar track per serialized MDLS
	    // dependency, without a leading count. The later blend channels differ.
	    animation.dependencyTracks.resize (result.dependencyCount);
	    animation.dependencyFlags.resize (result.dependencyCount);
	    for (uint32_t dependency = 0; dependency < result.dependencyCount; ++dependency) {
		animation.dependencyFlags[dependency] = readValue<uint32_t> (data, offset, sectionEnd);
		const auto bytes = readValue<uint32_t> (data, offset, sectionEnd);
		if (bytes != (static_cast<size_t> (animation.frameCount) + 1) * sizeof (float)) {
		    throw std::runtime_error ("unexpected dependency scalar track size in " + filename);
		}
		if (bytes > sectionEnd - offset) {
		    throw std::runtime_error ("dependency scalar track ends unexpectedly in " + filename);
		}
		auto& frames = animation.dependencyTracks[dependency];
		frames.resize (static_cast<size_t> (animation.frameCount) + 1);
		for (auto& value : frames) value = readValue<float> (data, offset, sectionEnd);
	    }
	}
	readBlendTracks (data, offset, sectionEnd, animation);
	if (version != "MDLA0001") {
	    readBoneScalarTracks (data, offset, sectionEnd, animation, &animation.opacityTracks);
	}

	size_t recordEnd = sectionEnd;
	if (index + 1 < animationCount) {
	    // Morph samples can resemble an event-only clip header. Consume the known
	    // versioned metadata first; scan only if that layout cannot reach a clip.
	    // A header-only probe avoids copying the existing bone/control frame data.
	    MdlAnimationClip metadata;
	    metadata.fps = animation.fps;
	    metadata.frameCount = animation.frameCount;
	    metadata.flags = animation.flags;
	    metadata.boneFrames.resize (animation.boneFrames.size ());
	    auto next = readAnimationEvents (data, offset, sectionEnd, version.back () - '0', {}, metadata);
	    if (!next || !animationRecordFits (data, *next, sectionEnd, result.bones.size (), true))
		next = findNextAnimationRecord (data, offset, sectionEnd, result.bones.size ());
	    if (!next.has_value ()) {
		throw std::runtime_error ("could not locate the next animation record in " + filename);
	    }
	    recordEnd = *next;
	}
	readAnimationEvents (data, offset, recordEnd, version.back () - '0', result.animations, animation);
	result.animations.push_back (std::move (animation));
	offset = recordEnd;
    }
}
} // namespace

MdlAnimationData MdlAnimationParser::load (const Project& project, const std::string& filename) {
    const auto stream = project.assetLocator->read (filename);
    const std::vector<char> data { std::istreambuf_iterator<char> (*stream), std::istreambuf_iterator<char> () };
    return parse (data, filename);
}

MdlAnimationData MdlAnimationParser::parse (const std::vector<char>& data, const std::string& filename) {
    MdlAnimationData result;
    const size_t skeletonOffset = findSection (data, "MDLS", 0);
    if (skeletonOffset == data.size ()) {
	return result;
    }

    parseSkeleton (data, skeletonOffset, filename, result);
    const size_t attachmentOffset = findSection (data, "MDAT", skeletonOffset + SECTION_HEADER_SIZE);
    if (attachmentOffset < data.size ()) {
	parseAttachments (data, attachmentOffset, filename, result);
    }
    const size_t animationOffset = findSection (data, "MDLA", skeletonOffset + SECTION_HEADER_SIZE);
    if (animationOffset < data.size ()) {
	parseAnimations (data, animationOffset, filename, result);
    }
    return result;
}
