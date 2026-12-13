#pragma once
#include <cmath>
#include <vector>
#include <algorithm>

// Shared transient detection for Morel and Babel, unit-tested in tests/test_transient_detect.cpp
// (Morel's behaviour additionally in tests/test_morel_slicer.cpp).
// NOT real-time safe (uses std::vector): run it on a worker thread, never in process().

namespace pbdsp {

struct TransientConfig {
	float attackMs = 1.f;
	float releaseMs = 30.f;
	float hysteresisDb = 6.f;
	float minSliceMs = 40.f;
	float snapBackMs = 5.f;      // marker moves back to the nearest zero crossing within this time
	float strengthWindowMs = 10.f;
};

struct Transient {
	int pos;          // first sample of the slice that starts here
	float strength;   // envelope rise, used to rank candidates
};

inline int minSliceSamples(float sampleRate, const TransientConfig& cfg) {
	return std::max(1, (int) std::lround(cfg.minSliceMs * 0.001f * sampleRate));
}

// Mono sum (L + R, or 2 * L when right is null) and envelope follower. Returns the envelope peak.
// Non-finite samples count as 0.
inline float analysisEnvelope(const float* left, const float* right, int length, float sampleRate,
                              const TransientConfig& cfg, std::vector<float>& mono, std::vector<float>& env) {
	mono.assign(length > 0 ? length : 0, 0.f);
	env.assign(length > 0 ? length : 0, 0.f);
	if (length <= 0 || !(sampleRate > 0.f) || !left)
		return 0.f;
	for (int i = 0; i < length; i++) {
		float s = left[i] + (right ? right[i] : left[i]);
		mono[i] = std::isfinite(s) ? s : 0.f;
	}
	float a = std::exp(-1.f / (cfg.attackMs * 0.001f * sampleRate));
	float r = std::exp(-1.f / (cfg.releaseMs * 0.001f * sampleRate));
	float e = 0.f, peak = 0.f;
	for (int i = 0; i < length; i++) {
		float x = std::fabs(mono[i]);
		float c = x > e ? a : r;
		e = c * e + (1.f - c) * x;
		env[i] = e;
		peak = std::max(peak, e);
	}
	return peak;
}

// Slice-start candidates where the envelope crosses a threshold rangeDb below the peak
// (with hysteresis), snapped back to a zero crossing. Candidates closer than the minimum slice
// length to the start, the end or each other are dropped (of two close ones, the stronger stays).
// Result is sorted by position. Position 0 is never a candidate: slice 1 always starts there.
inline void findTransients(const std::vector<float>& mono, const std::vector<float>& env, int length,
                           float sampleRate, float peak, float rangeDb, const TransientConfig& cfg,
                           std::vector<Transient>& out) {
	out.clear();
	if (length <= 1 || !(sampleRate > 0.f) || (int) mono.size() < length || (int) env.size() < length)
		return;
	std::vector<Transient> cands;
	if (peak > 1e-9f) {
		float thr = peak * std::pow(10.f, -rangeDb / 20.f);
		float rearm = thr * std::pow(10.f, -cfg.hysteresisDb / 20.f);
		int snap = (int) std::lround(cfg.snapBackMs * 0.001f * sampleRate);
		int win = std::max(1, (int) std::lround(cfg.strengthWindowMs * 0.001f * sampleRate));
		bool armed = true;
		float floorEnv = 0.f;   // lowest envelope since re-arming
		for (int i = 1; i < length; i++) {
			if (!armed) {
				if (env[i] < rearm) {
					armed = true;
					floorEnv = env[i];
				}
				continue;
			}
			floorEnv = std::min(floorEnv, env[i]);
			if (env[i] >= thr && env[i - 1] < thr) {
				armed = false;
				float top = env[i];
				for (int k = i; k < std::min(length, i + win); k++)
					top = std::max(top, env[k]);
				int p = i;
				for (int k = i; k > std::max(0, i - snap); k--) {
					if ((mono[k - 1] <= 0.f && mono[k] > 0.f) || (mono[k - 1] >= 0.f && mono[k] < 0.f) || mono[k] == 0.f) {
						p = k;
						break;
					}
				}
				cands.push_back({p, top - floorEnv});
			}
		}
	}
	int minLen = minSliceSamples(sampleRate, cfg);
	for (const Transient& c : cands) {
		if (c.pos < minLen || c.pos > length - minLen)
			continue;
		if (!out.empty() && c.pos - out.back().pos < minLen) {
			if (c.strength > out.back().strength)
				out.back() = c;
			continue;
		}
		out.push_back(c);
	}
}

// Keeps the n strongest transients (ties: earlier one wins), result sorted by position again.
inline void keepStrongest(std::vector<Transient>& t, int n) {
	if (n < 0)
		n = 0;
	if ((int) t.size() <= n)
		return;
	std::stable_sort(t.begin(), t.end(), [](const Transient& x, const Transient& y) { return x.strength > y.strength; });
	t.resize(n);
	std::sort(t.begin(), t.end(), [](const Transient& x, const Transient& y) { return x.pos < y.pos; });
}

// n slices of (almost) equal length: starts[i] = length * i / n.
inline void equalSliceStarts(int length, int n, int* starts) {
	for (int i = 0; i < n; i++)
		starts[i] = (int) ((long long) (length > 0 ? length : 0) * i / n);
}

// Babel: always exactly n slices, slice 1 starts at 0.
// The threshold is lowered step by step (stepDb, from stepDb down to maxRangeDb below the peak)
// until at least n - 1 transients are found; of those the n - 1 strongest are kept.
// A more sensitive threshold does not always find more transients (with dense material the
// envelope may no longer fall below the re-arm level), so the least sensitive sufficient
// threshold is used. The first onset after quiet leading audio is not a separate slice:
// it belongs to slice 1, which starts at 0.
// If no threshold yields enough transients, the file is cut into n equal parts.
// starts must hold n entries. Returns true if the slices follow transients, false for equal parts.
inline bool exactSliceStarts(const float* left, const float* right, int length, float sampleRate, int n,
                             int* starts, float maxRangeDb = 60.f, float stepDb = 3.f,
                             const TransientConfig& cfg = TransientConfig()) {
	if (n <= 0 || !starts)
		return false;
	if (n == 1 || length <= 0 || !(sampleRate > 0.f) || !left || !(maxRangeDb > 0.f) || !(stepDb > 0.f)
	    || !std::isfinite(maxRangeDb) || !std::isfinite(stepDb)) {
		equalSliceStarts(length, n, starts);
		return false;
	}
	std::vector<float> mono, env;
	float peak = analysisEnvelope(left, right, length, sampleRate, cfg, mono, env);
	std::vector<Transient> t;
	int steps = (int) std::floor(maxRangeDb / stepDb + 1e-4f);
	for (int s = 1; s <= steps; s++) {
		float rangeDb = stepDb * s;
		findTransients(mono, env, length, sampleRate, peak, rangeDb, cfg, t);
		if (!t.empty()) {
			// Quiet lead-in: the first onset belongs to slice 1.
			float thr = peak * std::pow(10.f, -rangeDb / 20.f);
			bool quietBefore = true;
			for (int i = 0; i < t[0].pos && quietBefore; i++)
				quietBefore = env[i] < thr;
			if (quietBefore)
				t.erase(t.begin());
		}
		if ((int) t.size() >= n - 1) {
			keepStrongest(t, n - 1);
			starts[0] = 0;
			for (int i = 0; i < n - 1; i++)
				starts[i + 1] = t[i].pos;
			return true;
		}
	}
	equalSliceStarts(length, n, starts);
	return false;
}

} // namespace pbdsp
