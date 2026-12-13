#pragma once
#include <vector>
#include <memory>
#include <string>
#include <cmath>

// Sample playback for Babel's pads. Rack-independent; process() is real-time safe.
// Unit-tested in tests/test_babel_voice.cpp.

namespace babel {

// A loaded audio file, -1..+1 full scale. Created on the UI thread; shared by all pads that
// play a part of it (slices). Only the UI thread releases references, so it is also freed there.
struct SampleBuffer {
	std::vector<float> left, right;
	float sampleRate = 44100.f;
	std::string path;   // original file
	std::string name;   // file name for display
	std::string storeName;   // copy in the patch storage ("sample_01.wav"), empty until stored;
	                         // set and read under the module's pad lock, not by the audio thread
};

// What one pad plays: the frames [start, end) of a buffer. Created and freed on the UI thread
// only; the audio thread just reads it.
struct SampleData {
	std::shared_ptr<const SampleBuffer> buf;
	int start = 0;
	int end = 0;
	std::string name;   // for display, e.g. "loop.wav 3/16"
	int frames() const {
		return buf ? end - start : 0;
	}
};

struct Voice {
	const SampleData* s = nullptr;
	double pos = 0.0;
	float gain = 0.f;
	float fade = 0.f;       // envelope 0..1
	float fadeStep = 0.f;   // per sample, > 0 fading in, < 0 fading out
	float pitch = 1.f;      // playback rate factor from TUNE (2^(semitones/12))
	float env = 1.f;        // DECAY envelope
	float decayCoef = 1.f;  // per sample, 1 = no decay
	bool active = false;

	// d points to the first frame of the part, n frames; reads stay inside the part.
	static float hermite(const float* d, int n, double pos) {
		int i = (int) pos;
		float t = (float) (pos - i);
		float xm1 = d[i > 0 ? i - 1 : 0];
		float x0 = d[i];
		float x1 = d[i + 1 < n ? i + 1 : n - 1];
		float x2 = d[i + 2 < n ? i + 2 : n - 1];
		float c1 = 0.5f * (x1 - xm1);
		float c2 = xm1 - 2.5f * x0 + 2.f * x1 - 0.5f * x2;
		float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
		return ((c3 * t + c2) * t + c1) * t + x0;
	}

	// Starts from the beginning with a short fade-in (0.5 ms).
	// semitones: TUNE. decaySec: time constant of an exponential fade, 0 = play the sample out.
	void start(const SampleData* sample, float velocity, float engineRate, float semitones = 0.f, float decaySec = 0.f) {
		if (!sample || sample->frames() <= 0 || !(engineRate > 0.f) || sample->start < 0
		    || sample->end > (int) sample->buf->left.size() || sample->end > (int) sample->buf->right.size()) {
			active = false;
			return;
		}
		s = sample;
		pos = 0.0;
		gain = std::isfinite(velocity) ? velocity : 0.f;
		fade = 0.f;
		fadeStep = 1.f / (0.0005f * engineRate);
		pitch = std::isfinite(semitones) ? std::pow(2.f, semitones / 12.f) : 1.f;
		env = 1.f;
		decayCoef = (decaySec > 0.f && std::isfinite(decaySec)) ? std::exp(-1.f / (decaySec * engineRate)) : 1.f;
		active = true;
	}
	// Fades out in 3 ms.
	void release(float engineRate) {
		if (active && engineRate > 0.f)
			fadeStep = -1.f / (0.003f * engineRate);
	}
	// Adds one output frame to l/r. Returns false once the voice has ended.
	bool process(float engineRate, float& l, float& r) {
		if (!active)
			return false;
		int n = s->frames();
		if (pos >= n - 1 || !(engineRate > 0.f)) {
			active = false;
			return false;
		}
		fade += fadeStep;
		if (fade >= 1.f) {
			fade = 1.f;
			if (fadeStep > 0.f)
				fadeStep = 0.f;
		}
		if (fade <= 0.f) {
			active = false;
			return false;
		}
		env *= decayCoef;
		if (env < 0.001f) {   // -60 dB: the decay has ended
			active = false;
			return false;
		}
		// 2 ms fade-out towards the end of the part, so a cut in the middle of a wave does not click
		const SampleBuffer& b = *s->buf;
		float remaining = (float) ((n - 1) - pos);
		float endFade = remaining / (0.002f * b.sampleRate);
		if (endFade > 1.f)
			endFade = 1.f;
		float g = gain * fade * endFade * env;
		l += g * hermite(b.left.data() + s->start, n, pos);
		r += g * hermite(b.right.data() + s->start, n, pos);
		pos += b.sampleRate / engineRate * pitch;
		return true;
	}
};

// One pad: the current voice plus one voice that fades out after a retrigger or choke.
struct PadPlayer {
	Voice cur, old;

	void trigger(const SampleData* sample, float velocity, float engineRate, float semitones = 0.f, float decaySec = 0.f) {
		if (cur.active) {
			old = cur;
			old.release(engineRate);
		}
		cur.start(sample, velocity, engineRate, semitones, decaySec);
	}
	void choke(float engineRate) {
		if (cur.active) {
			old = cur;
			old.release(engineRate);
			cur.active = false;
		}
	}
	// Hard stop, used when the sample is replaced (the old data is about to be freed).
	void stopAll() {
		cur.active = false;
		old.active = false;
	}
	bool active() const {
		return cur.active || old.active;
	}
	void process(float engineRate, float& l, float& r) {
		old.process(engineRate, l, r);
		cur.process(engineRate, l, r);
	}
};

} // namespace babel
