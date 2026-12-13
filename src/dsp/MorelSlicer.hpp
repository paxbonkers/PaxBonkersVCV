#pragma once
#include <cmath>
#include <vector>
#include <algorithm>
#include "TransientDetect.hpp"

// Level-based auto-slicing of Morel, unit-tested in tests/test_morel_slicer.cpp.
// See docs/modules/Morel-Signalvertrag.md, section "Auto-Slicing".
// The detection itself lives in TransientDetect.hpp (shared with Babel).
// NOT real-time safe (uses std::vector): run it on a worker thread, never in process().

namespace morel {

static const int MAX_SLICES = 32;
static const int FALLBACK_SLICES = 8;

struct SliceList {
	int count = 0;                 // number of slices, 0 = no recording
	int length = 0;                // recording length in samples
	int start[MAX_SLICES] = {};    // first sample of each slice, ascending, start[0] = 0
	float envPeak = 0.f;           // peak of the analysis envelope (L + R), for the threshold display

	int sliceStart(int i) const {
		return (i >= 0 && i < count) ? start[i] : 0;
	}
	// One past the last sample of slice i.
	int sliceEnd(int i) const {
		if (i < 0 || i >= count)
			return 0;
		return (i + 1 < count) ? start[i + 1] : length;
	}
};

struct SlicerConfig {
	float attackMs = 1.f;
	float releaseMs = 30.f;
	float rangeDb = 48.f;        // SENS 100 % = -48 dB below the peak
	float hysteresisDb = 6.f;
	float minSliceMs = 40.f;
	float snapBackMs = 5.f;      // marker moves back to the nearest zero crossing within this time
	float strengthWindowMs = 10.f;
};

inline pbdsp::TransientConfig toTransientConfig(const SlicerConfig& cfg) {
	pbdsp::TransientConfig t;
	t.attackMs = cfg.attackMs;
	t.releaseMs = cfg.releaseMs;
	t.hysteresisDb = cfg.hysteresisDb;
	t.minSliceMs = cfg.minSliceMs;
	t.snapBackMs = cfg.snapBackMs;
	t.strengthWindowMs = cfg.strengthWindowMs;
	return t;
}

// Splits the recording into 1..MAX_SLICES slices.
// left/right: recording (right may be null = mono), length in samples, sens 0..1.
inline void computeSlices(const float* left, const float* right, int length, float sampleRate, float sens,
                          SliceList& out, const SlicerConfig& cfg = SlicerConfig()) {
	out = SliceList();
	out.length = length > 0 ? length : 0;
	if (length <= 0 || !(sampleRate > 0.f))
		return;
	if (!std::isfinite(sens))
		sens = 0.5f;
	sens = std::min(1.f, std::max(0.f, sens));

	pbdsp::TransientConfig tcfg = toTransientConfig(cfg);
	std::vector<float> mono, env;
	float peak = pbdsp::analysisEnvelope(left, right, length, sampleRate, tcfg, mono, env);
	out.envPeak = peak;

	std::vector<pbdsp::Transient> kept;
	pbdsp::findTransients(mono, env, length, sampleRate, peak, cfg.rangeDb * sens, tcfg, kept);
	// At most MAX_SLICES slices (including the one at 0): keep the strongest candidates.
	pbdsp::keepStrongest(kept, MAX_SLICES - 1);

	if (kept.empty()) {
		// Fallback: equal slices (fewer if the recording is very short).
		int minLen = pbdsp::minSliceSamples(sampleRate, tcfg);
		int n = std::max(1, std::min(FALLBACK_SLICES, length / minLen));
		out.count = n;
		pbdsp::equalSliceStarts(length, n, out.start);
		return;
	}
	out.count = 1 + (int) kept.size();
	out.start[0] = 0;
	for (size_t i = 0; i < kept.size(); i++)
		out.start[i + 1] = kept[i].pos;
}

} // namespace morel
