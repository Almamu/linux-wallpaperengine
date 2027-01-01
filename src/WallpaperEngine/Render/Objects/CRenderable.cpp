#include "CRenderable.h"
#include "CImage.h"

#include "WallpaperEngine/Data/Model/DynamicValue.h"
#include "WallpaperEngine/Data/Model/Material.h"
#include "WallpaperEngine/Data/Model/Object.h"
#include "WallpaperEngine/Data/Parsers/MaterialParser.h"

#include <algorithm>
#include <cmath>

using namespace WallpaperEngine;
using namespace WallpaperEngine::Render::Objects;
using namespace WallpaperEngine::Render::Objects::Effects;
using namespace WallpaperEngine::Data::Parsers;
using namespace WallpaperEngine::Data::Builders;

CRenderable::CRenderable (Wallpapers::CScene& scene, const Object& object, const Material& material) :
    CObject (scene, object), Render::FBOProvider (&scene), m_material (material) { }

void CRenderable::detectTexture () { detectTexture (m_material); }

void CRenderable::detectTexture (const Material& material) {
    if (TextureMap* textures = &(*material.passes.begin ())->textures; !textures->empty ()) {
	std::string textureName = textures->begin ()->second;

	if (textureName.find ("_rt_") == 0 || textureName.find ("_alias_") == 0) {
	    // Renderables may shadow a scene target locally. Composition layers use this
	    // to make their stock composelayer material sample the isolated child surface
	    // instead of feeding the completed scene back through their effects.
	    this->m_texture = this->find (textureName);
	    if (this->m_texture == nullptr && textureName == "_rt_MipMappedFrameBuffer") {
		this->m_texture = this->getScene ().getMipMappedFramebuffer ();
	    }
	    if (const auto target = std::dynamic_pointer_cast<const CFBO> (this->m_texture);
		target && (textureName == target->getName () || !target->getName ().starts_with ("_rt_compositionLayer_"))) {
	    this->getScene ().retainRenderTarget (target);
	    }
	} else {
	    this->m_texture = this->getScene ().resolveTexture (textureName);
	}
    }
}

void CRenderable::setup () {
    CObject::setup ();

    // calculate full animation time (if any)
    this->m_animationTime = 0.0f;

    for (const auto& cur : this->getTexture ()->getFrames ()) {
	this->m_animationTime += cur->frametime;
    }

    this->m_textureAnimationPlayback = {};
    if (this->getObject ().is<Data::Model::Image> ()) {
	this->m_textureAnimationPlayback.clock = TextureAnimationPlayback::Clock::Scene;
    }
}

std::shared_ptr<const TextureProvider> CRenderable::getTexture () const { return this->m_texture; }

glm::mat4 CRenderable::resolveLayerModelMatrix () const { return this->resolveWorldMatrix (); }

double CRenderable::getAnimationTime () const { return this->m_animationTime; }

bool CRenderable::hasTextureAnimation () const {
    return this->m_texture != nullptr && this->m_texture->isAnimated () && !this->m_texture->getFrames ().empty ()
	&& this->m_animationTime > 0.0;
}

size_t CRenderable::getTextureAnimationFrameCount () const {
    return this->hasTextureAnimation () ? this->m_texture->getFrames ().size () : 0;
}

double CRenderable::getTextureAnimationDuration () const { return this->m_animationTime; }

float CRenderable::getTextureAnimationRate () const { return this->m_textureAnimationPlayback.rate; }

double CRenderable::getTextureAnimationRenderTime () const { return this->getScene ().getRenderTime (); }

namespace {
double wrapAnimationTime (const double time, const double duration) {
    if (duration <= 0.0) {
	return 0.0;
    }

    const double wrapped = std::fmod (time, duration);
    return wrapped < 0.0 ? wrapped + duration : wrapped;
}

double frameStartTime (const std::vector<FrameSharedPtr>& frames, const size_t frame) {
    double time = 0.0;
    for (size_t index = 0; index < frame; index++) {
	time += frames[index]->frametime;
    }
    return time;
}

size_t frameAtTime (const std::vector<FrameSharedPtr>& frames, double time) {
    for (size_t index = 0; index < frames.size (); index++) {
	time -= frames[index]->frametime;
	if (time <= 0.0) return index;
    }
    return frames.size ();
}
}

double CRenderable::getDriverTextureAnimationTime () const {
    return wrapAnimationTime (this->getTextureAnimationRenderTime (), this->m_animationTime);
}

void CRenderable::detachTextureAnimationClock () {
    auto& playback = this->m_textureAnimationPlayback;
    if (playback.clock == TextureAnimationPlayback::Clock::Detached) return;

    if (playback.clock == TextureAnimationPlayback::Clock::Scene) {
	playback.frame = playback.sceneFrame;
	playback.carry = static_cast<float> (playback.sceneCarry);
    } else {
	const auto& frames = this->m_texture->getFrames ();
	const double time = this->getDriverTextureAnimationTime ();
	playback.frame = std::min (frameAtTime (frames, time), frames.size () - 1);
	playback.carry = static_cast<float> (time - frameStartTime (frames, playback.frame));
    }
    playback.clock = TextureAnimationPlayback::Clock::Detached;
}

void CRenderable::setTextureAnimationRate (const float rate) {
    if (!std::isfinite (rate)) {
	return;
    }

    if (rate != 1.0f && this->hasTextureAnimation ()) {
	this->detachTextureAnimationClock ();
    }
    this->m_textureAnimationPlayback.rate = rate;
}

void CRenderable::playTextureAnimation () {
    if (!this->hasTextureAnimation () || this->m_textureAnimationPlayback.playing) {
	return;
    }

    this->m_textureAnimationPlayback.playing = true;
}

void CRenderable::pauseTextureAnimation () {
    if (!this->hasTextureAnimation () || !this->isTextureAnimationPlaying ()) {
	return;
    }

    this->detachTextureAnimationClock ();
    this->m_textureAnimationPlayback.playing = false;
}

void CRenderable::stopTextureAnimation () {
    if (!this->hasTextureAnimation ()) {
	return;
    }

    this->m_textureAnimationPlayback.frame = 0;
    this->m_textureAnimationPlayback.carry = 0.0f;
    this->m_textureAnimationPlayback.clock = TextureAnimationPlayback::Clock::Detached;
    this->m_textureAnimationPlayback.playing = false;
}

bool CRenderable::isTextureAnimationPlaying () const {
    return this->hasTextureAnimation () && this->m_textureAnimationPlayback.playing;
}

size_t CRenderable::getTextureAnimationFrame () const {
    if (!this->hasTextureAnimation ()) {
	return 0;
    }

    const auto& playback = this->m_textureAnimationPlayback;
    if (playback.clock == TextureAnimationPlayback::Clock::Scene) return playback.sceneFrame;
    if (playback.clock == TextureAnimationPlayback::Clock::Detached) return playback.frame;
    const auto& frames = this->m_texture->getFrames ();
    return std::min (frameAtTime (frames, this->getDriverTextureAnimationTime ()), frames.size () - 1);
}

void CRenderable::setTextureAnimationFrame (const size_t requestedFrame) {
    if (!this->hasTextureAnimation ()) {
	return;
    }

    const auto& frames = this->m_texture->getFrames ();
    const size_t frame = std::min (requestedFrame, frames.size () - 1);
    this->m_textureAnimationPlayback.frame = frame;
    this->m_textureAnimationPlayback.carry = 0.0f;
    this->m_textureAnimationPlayback.clock = TextureAnimationPlayback::Clock::Detached;
}

void CRenderable::joinTextureAnimation () {
    if (!this->hasTextureAnimation ()) {
	return;
    }

    this->m_textureAnimationPlayback.clock = TextureAnimationPlayback::Clock::Driver;
    this->m_textureAnimationPlayback.playing = true;
}

size_t CRenderable::getTextureAnimationFrame (const std::shared_ptr<const TextureProvider>& texture) const {
    if (texture.get () == this->m_texture.get ()) {
	return this->getTextureAnimationFrame ();
    }

    const auto& frames = texture->getFrames ();
    double duration = 0.0;
    for (const auto& frame : frames) {
	duration += frame->frametime;
    }
    return frameAtTime (frames, wrapAnimationTime (this->getTextureAnimationRenderTime (), duration));
}

std::optional<std::chrono::milliseconds> CRenderable::getTextureAnimationRefreshDelay () const {
    if (!this->hasTextureAnimation () || !this->m_texture->isReady ()) return std::nullopt;

    const auto& frames = this->m_texture->getFrames ();
    const auto& playback = this->m_textureAnimationPlayback;
    const float remaining = frames[playback.sceneFrame]->frametime - static_cast<float> (playback.sceneCarry);
    // Native clamps the automatic slot's remainder and truncates to whole
    // milliseconds. The Linux scene clock uses unit playback speed.
    const float seconds = std::clamp (remaining, 0.0f, 0.25f);
    return std::chrono::milliseconds (std::isfinite (seconds) ? static_cast<int> (seconds * 1000.0f) : 0);
}

void CRenderable::TextureAnimationPlayback::advanceDetached (
    const std::vector<FrameSharedPtr>& frames, const float deltaTime
) {
    if (!playing) return;

    // The native clock rounds the scaled interval before adding it to the carry.
    const volatile float roundedStep = deltaTime * rate;
    const float step = roundedStep;
    if (step == 0.0f) return;

    carry += step;
    const float duration = frames[frame]->frametime;
    if (step > 0.0f && carry >= duration) {
	frame = (frame + 1) % frames.size ();
	carry = std::min (carry - duration, frames[frame]->frametime);
    } else if (step < 0.0f && carry <= 0.0f) {
	frame = frame == 0 ? frames.size () - 1 : frame - 1;
	carry = std::max (carry + frames[frame]->frametime, 0.0f);
    }
}

void CRenderable::advanceDetachedTextureAnimation (const float deltaTime) {
    auto& playback = this->m_textureAnimationPlayback;
    if (playback.clock == TextureAnimationPlayback::Clock::Detached && this->hasTextureAnimation ()) {
	playback.advanceDetached (this->m_texture->getFrames (), deltaTime);
    }
}

void CRenderable::advanceTextureAnimation (const float deltaTime) {
    auto& playback = this->m_textureAnimationPlayback;
    if (playback.clock != TextureAnimationPlayback::Clock::Scene || !this->hasTextureAnimation ()) return;

    const auto& frames = this->m_texture->getFrames ();
    if (!this->getObject ().as<Data::Model::Image> ()->visible->value->getBool () || !this->isVisibleThroughParents ()) {
	// Hidden layers can still supply animated composites to other materials.
	const auto* image = dynamic_cast<const CImage*> (this);
	if (!image || !image->hasRetainedComposite ()) return;
    }

    const double duration = std::max (0.0f, frames[playback.sceneFrame]->frametime);
    playback.sceneCarry += deltaTime;
    if (playback.sceneCarry >= duration) {
	playback.sceneFrame = (playback.sceneFrame + 1) % frames.size ();
	// Carry can fill the next slot, but only one boundary is crossed per update.
	const double nextDuration = std::max (0.0f, frames[playback.sceneFrame]->frametime);
	playback.sceneCarry = std::min (playback.sceneCarry - duration, nextDuration);
    }
}
