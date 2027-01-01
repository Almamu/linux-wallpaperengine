#include "PropertyAnimation.h"

#include <cmath>
#include <algorithm>

using namespace WallpaperEngine::Data::Model;

namespace {
float cubicBezier (const float p0, const float p1, const float p2, const float p3, const float t) {
    const float inverse = 1.0f - t;
    return inverse * inverse * inverse * p0 + 3.0f * inverse * inverse * t * p1 + 3.0f * inverse * t * t * p2
	+ t * t * t * p3;
}
}

double PropertyAnimation::elapsedFrame (const double time) const {
    if (timelineParent != nullptr) return timelineParent->elapsedFrame (time);
    // A play() from update must see the same finish tick as the markers.
    // Summing the steps again in double can restart a one-shot a tick early.
    // Model clips already advance their anchor to the current frame.
    if (playing && curveCursor.singleFromStart && anchorFrame == 0.0 && time == curveCursor.time) {
        if (curveCursor.seconds >= length / fps) return length;
        return static_cast<double> (curveCursor.seconds) * fps;
    }
    if (mode == "loop" && time == curveCursor.time && usesCurveCursor ()) {
        // Keep the sampled phase when a marker pauses playback or changes rate.
        return curveCursor.completedFrames + static_cast<double> (curveCursor.seconds) * fps;
    }
    return anchorFrame + (playing ? (time - anchorTime) * fps * rate : 0.0f);
}

float PropertyAnimation::frameAt (const double time) const {
    if (timelineParent != nullptr) return timelineParent->frameAt (time);
    double frame = elapsedFrame (time);
    if (length > 0.0f && (mode == "loop" || mode == "mirror")) {
	const double period = static_cast<double> (length) * (mode == "mirror" ? 2.0 : 1.0);
	frame = std::fmod (frame, period);
	if (frame < 0.0f) frame += period;
	if (mode == "mirror" && frame > length) frame = period - frame;
    } else if (length > 0.0f) {
	frame = std::clamp (frame, 0.0, static_cast<double> (length));
    }
    return static_cast<float> (frame);
}

bool PropertyAnimation::isPlaying (const double time) const {
    if (timelineParent != nullptr) return timelineParent->isPlaying (time);
    return playing && (mode != "single" || length <= 0.0f
	|| (rate < 0.0f ? elapsedFrame (time) > 0.0f : elapsedFrame (time) < length));
}

void PropertyAnimation::resetSingleEventClock () {
    curveCursor.singleFromStart = false;
    if (mode != "single" || events.empty ()) return;
    curveCursor = { .time = anchorTime,
        .singleFromStart = anchorFrame == 0.0 && rate == 1.0f && fps > 0.0f && length > 0.0f };
}

void PropertyAnimation::advanceCommandClock (const double time) {
    // Timer and input handlers can run before the scene advances the property.
    if (!modelClip && (mode == "loop" || curveCursor.singleFromStart)) advanceCurveClock (time);
}

void PropertyAnimation::play (const double time) {
    if (timelineParent != nullptr) { timelineParent->play (time); return; }
    if (mode == "single") advanceCommandClock (time);
    if (isPlaying (time)) return;

    // Keep the unfolded timeline when resuming the reverse half of a mirror.
    anchorFrame = elapsedFrame (time);
    if (mode == "single" && length > 0.0f
	&& (rate < 0.0f ? anchorFrame <= 0.0f : anchorFrame >= length)) {
	anchorFrame = rate < 0.0f ? length : 0.0f;
	previousEventFrame = anchorFrame - (rate < 0.0f ? -0.0001f : 0.0001f);
    }
    anchorTime = time;
    playing = true;
    resetSingleEventClock ();
}

void PropertyAnimation::pause (const double time) {
    if (timelineParent != nullptr) { timelineParent->pause (time); return; }
    advanceCommandClock (time);
    anchorFrame = elapsedFrame (time);
    anchorTime = time;
    playing = false;
}

void PropertyAnimation::stop (const double time) {
    if (timelineParent != nullptr) { timelineParent->stop (time); return; }
    setFrame (0.0f, time);
    playing = false;
}

void PropertyAnimation::setFrame (const float frame, const double time) {
    if (timelineParent != nullptr) { timelineParent->setFrame (frame, time); return; }
    if (!std::isfinite (frame)) return;
    anchorFrame = frame;
    anchorTime = time;
    previousEventFrame = frame - (rate < 0.0f ? -0.0001f : 0.0001f);
    resetSingleEventClock ();
}

void PropertyAnimation::setRate (const float value, const double time) {
    if (timelineParent != nullptr) { timelineParent->setRate (value, time); return; }
    if (!std::isfinite (value)) return;
    advanceCommandClock (time);
    anchorFrame = elapsedFrame (time);
    anchorTime = time;
    rate = value;
    resetSingleEventClock ();
}

std::vector<PropertyAnimation::Event> PropertyAnimation::takeEvents (const double time) {
    std::vector<Event> result;
    const auto& clock = playbackClock ();
    if (!clock.playing) return result;
    double current = elapsedFrame (time);
    if (clock.curveCursor.singleFromStart && clock.curveCursor.time == time && current < clock.length) {
        // Interior markers trigger after leaving their frame. A half-open
        // upper bound keeps an exact landing pending across pause/resume.
        // Leave frame zero and the endpoint on the original inclusive clock.
        const float frame = std::min (clock.curveCursor.seconds * clock.fps, clock.length);
        current = std::nextafter (static_cast<double> (frame), 0.0);
    }
    const double previous = previousEventFrame;
    previousEventFrame = current;
    if (!std::isfinite (current) || !std::isfinite (previous) || current == previous) return result;
    const bool forward = current > previous;
    std::vector<std::pair<double, Event>> crossed;
    const auto append = [&] (const double position, const Event& event) {
	if (forward ? position > previous && position <= current : position < previous && position >= current) {
	    crossed.emplace_back (position, event);
	}
    };
    const bool repeats = clock.length > 0.0f && (clock.mode == "loop" || clock.mode == "mirror");
    const double period = static_cast<double> (clock.length) * (clock.mode == "mirror" ? 2.0 : 1.0);
    for (const auto& event : events) {
	if (event.frame < 0.0f || (clock.length > 0.0f && event.frame > clock.length)) continue;
	if (!repeats) {
	    append (event.frame, event);
	    continue;
	}
	const double last = std::floor (std::max (previous, current) / period);
	const double first = std::max (std::floor (static_cast<double> (std::min (previous, current)) / period), last - 1024.0);
	for (double cycle = first; cycle <= last; cycle++) {
	    // The tiny initial cursor offset includes frame zero, but must not
	    // synthesize an end event from an earlier cycle before playback began.
	    if (cycle < 0.0 && previous >= -0.0001f && current >= 0.0f) continue;
	    append (cycle * period + event.frame, event);
	    if (clock.mode == "mirror" && event.frame > 0.0f && event.frame < clock.length) {
		append (cycle * period + period - event.frame, event);
	    }
	}
    }
    std::stable_sort (crossed.begin (), crossed.end (), [forward] (const auto& left, const auto& right) {
	if (left.first == right.first) return forward ? left.second.frame > right.second.frame
	    : left.second.frame < right.second.frame;
	return forward ? left.first < right.first : left.first > right.first;
    });
    for (const auto& [position, event] : crossed) result.push_back (event);
    return result;
}

bool PropertyAnimation::usesCurveCursor () const {
    return (mode == "mirror" || mode == "loop" || mode == "single") && playing && fps > 0.0f && length > 0.0f
	&& rate == 1.0f && anchorTime == 0.0 && anchorFrame == 0.0;
}

void PropertyAnimation::advanceCurveClock (const double time) {
    if (timelineParent != nullptr) {
	timelineParent->advanceCurveClock (time);
	return;
    }
    // Linked properties and multiple names may share this clock in one tick.
    if (!playing || time <= curveCursor.time || (!curveCursor.singleFromStart && !usesCurveCursor ())) return;

    // Native advances a float seconds cursor, reflecting a mirror at
    // either end. Folding the absolute frame instead changes blend rounding.
    const float duration = length / fps;
    const float delta = static_cast<float> (time - curveCursor.time);
    curveCursor.time = time;
    if (mode == "single") {
	curveCursor.seconds = std::min (duration, curveCursor.seconds + delta);
	return;
    }
    if (mode == "loop") {
	curveCursor.seconds += delta;
        if (curveCursor.seconds >= duration) {
            // Count actual wraps, including multiple cycles crossed by a late tick.
            curveCursor.completedFrames += std::floor (static_cast<double> (curveCursor.seconds) / duration) * length;
            curveCursor.seconds = std::fmod (curveCursor.seconds, duration);
        }
	return;
    }
    if (delta >= duration) {
	// A late registration or long gap can span several turnarounds.
	curveCursor.reverse = std::fmod (elapsedFrame (time), 2.0 * length) >= length;
	curveCursor.seconds = frameAt (time) / fps;
	return;
    }
    curveCursor.seconds += curveCursor.reverse ? -delta : delta;
    if (curveCursor.reverse && curveCursor.seconds <= 0.0f) {
	curveCursor.seconds = -std::fmod (curveCursor.seconds, duration);
	curveCursor.reverse = false;
    } else if (!curveCursor.reverse && curveCursor.seconds >= duration) {
	curveCursor.seconds = duration - std::fmod (curveCursor.seconds, duration);
	curveCursor.reverse = true;
    }
}

float PropertyAnimation::evaluateChannel (int channel, double time, float fallback) const {
    // The native property sampler blends whole-frame curve samples. Evaluating
    // the Bezier directly at fractional frames changes short authored loops.
    const auto& clock = playbackClock ();
    float lower, blend;
    if (clock.curveCursor.time == time && clock.usesCurveCursor ()) {
	// Avoid interpolating just short of the final key after clamping.
	if (clock.mode == "single" && clock.curveCursor.seconds >= clock.length / clock.fps)
	    return evaluateFrame (channel, clock.length, fallback);
	const float interval = 1.0f / clock.fps;
	lower = std::floor (clock.curveCursor.seconds / interval);
	blend = std::fmod (clock.curveCursor.seconds, interval) / interval;
    } else {
	const float frame = frameAt (time);
	lower = std::floor (frame);
	blend = frame - lower;
    }
    const float value = evaluateFrame (channel, lower, fallback);
    return blend == 0.0f ? value
	: value * (1.0f - blend) + evaluateFrame (channel, lower + 1.0f, fallback) * blend;
}

float PropertyAnimation::evaluateFrame (int channel, float frame, float fallback) const {
    const auto it = this->channels.find (channel);

    if (it == this->channels.end () || it->second.empty ()) {
	return fallback;
    }

    const auto sampleKey = [this, fallback] (const PropertyKeyframe& key) {
	return offsetKeysBeforeSampling ? key.value + fallback : key.value;
    };
    const auto& keyframes = it->second;
    if (frame <= keyframes.front ().frame) {
	return sampleKey (keyframes.front ());
    }
    if (frame >= keyframes.back ().frame) {
	return sampleKey (keyframes.back ());
    }

    for (size_t i = 1; i < keyframes.size (); i++) {
	const auto& previous = keyframes[i - 1];
	const auto& next = keyframes[i];

	if (frame >= next.frame) {
	    continue;
	}

	const float span = next.frame - previous.frame;
	if (span <= 0.0f) {
	    return sampleKey (next);
	}

	const float start = sampleKey (previous);
	const float end = sampleKey (next);
	// Disabled handles contribute zero offsets but still use the same numerical bake. Handle X
	// offsets scale with half this segment's length, independently of playback FPS.
	const glm::vec2 outgoing = previous.outgoing.enabled ? previous.outgoing.offset : glm::vec2 (0.0f);
	const glm::vec2 incoming = next.incoming.enabled ? next.incoming.offset : glm::vec2 (0.0f);
	const float time0 = previous.frame;
	const float time1 = previous.frame + outgoing.x * span * 0.5f;
	const float time2 = next.frame + incoming.x * span * 0.5f;
	const float time3 = next.frame;
	// The native bake divides integer frame indices before converting to
	// float (1401a9d4f), starting every interior sample at zero. Its stopping
	// threshold affects even the midpoint of a symmetric curve.
	float parameter = 0.0f;
	float step = 0.999f;
	for (int iteration = 0; iteration < 1000; iteration++) {
	    const float solved = cubicBezier (time0, time1, time2, time3, parameter);
	    if (std::fabs (solved - frame) < 0.01) break;
	    step *= 0.5f;
	    const float updated = parameter + (solved <= frame ? step : -step);
	    if (updated == parameter) break;
	    parameter = updated;
	}

	return cubicBezier (start, start + outgoing.y, end + incoming.y, end, parameter);
    }

    return sampleKey (keyframes.back ());
}

float PropertyAnimation::evaluateFloat (const float base, const double time) const {
    const float value = this->evaluateChannel (0, time, this->relative ? 0.0f : base);
    return this->relative ? base + value : value;
}

glm::vec3 PropertyAnimation::evaluateVec3 (const glm::vec3& base, double time) const {
    glm::vec3 result = base;

    for (int channel = 0; channel < 3; channel++) {
        if (offsetKeysBeforeSampling) {
            const auto it = channels.find (channel);
            if (it != channels.end () && !it->second.empty ())
                result[channel] = evaluateChannel (channel, time, base[channel]);
            continue;
        }
        const float fallback = this->relative ? 0.0f : result [channel];
        const float value = this->evaluateChannel (channel, time, fallback);

        result [channel] = this->relative ? result [channel] + value : value;
    }

    return result;
}
