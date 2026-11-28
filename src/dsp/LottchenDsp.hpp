// Lottchen - two-channel wavetable kick, DSP core (no Rack dependency, testable standalone).
// Signal contract: docs/modules/Lottchen-Signalvertrag.md (project).
// The module adds the oversampled drive stage, accent level, LEVEL and the 5 V scaling.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <vector>
#include <complex>
#include <algorithm>

namespace lottchen {

static const double PI = 3.14159265358979323846;
static const int NUM_TABLES = 6;
static const int NUM_FRAMES = 16;
static const int TABLE_LEN = 2048;
static const int TABLE_MASK = TABLE_LEN - 1;
static const int MAX_HARM = TABLE_LEN / 2;   // 1024
static const int NUM_LEVELS = 11;            // level l keeps harmonics 1 .. (1024 >> l)
static const char* const TABLE_NAMES[NUM_TABLES] = {"Clean", "Drive", "Fold", "FM", "Thump", "Pulse"};

static const float ATTACK = 0.0005f;         // amp attack
static const float FADE = 0.002f;            // choke / retrigger fade-out
static const float CLICK_RISE = 0.0003f;
static const float CLICK_TAU = 0.003f;
static const float ACC_WINDOW = 0.001f;      // accent counts up to 1 ms after the trigger
static const float DUCK_ATTACK = 0.001f;
static const float F_MIN = 15.f, F_MAX = 400.f;

// ------------------------------------------------------------------ small helpers
inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
inline float dbToGain(float db) { return std::pow(10.f, db / 20.f); }
inline float levelGain(float db) { return db <= -59.9f ? 0.f : dbToGain(db); }
// Level-compensated soft saturation: full scale stays at about 1 for every gain.
inline float driveShape(float x, float g) {
	g = std::max(g, 1e-3f);
	return std::tanh(g * x) / std::tanh(g);
}

struct Rng {
	uint32_t s = 0x12345678u;
	void seed(uint32_t v) { s = v ? v : 0x12345678u; }
	uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
	float uniform() { return (next() >> 8) * (1.f / 16777216.f); }    // [0, 1)
	float bipolar() { return uniform() * 2.f - 1.f; }                 // [-1, 1)
};

// ------------------------------------------------------------------ wavetables
inline void fft(std::vector<std::complex<double> >& a, bool inverse) {
	const int n = (int)a.size();
	for (int i = 1, j = 0; i < n; i++) {
		int bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) std::swap(a[i], a[j]);
	}
	for (int len = 2; len <= n; len <<= 1) {
		double ang = 2.0 * PI / len * (inverse ? 1.0 : -1.0);
		std::complex<double> wl(std::cos(ang), std::sin(ang));
		for (int i = 0; i < n; i += len) {
			std::complex<double> w(1.0, 0.0);
			for (int j = 0; j < len / 2; j++) {
				std::complex<double> u = a[i + j], v = a[i + j + len / 2] * w;
				a[i + j] = u + v;
				a[i + j + len / 2] = u - v;
				w *= wl;
			}
		}
	}
	if (inverse)
		for (int i = 0; i < n; i++) a[i] /= (double)n;
}

// One cycle of table t at morph m (0 = frame 0 = sine, 1 = last frame), phi in [0, 2 pi).
inline double frameShape(int t, double m, double phi) {
	double s = std::sin(phi);
	switch (t) {
		case 0: {   // CLEAN: sine plus harmonics 2..6
			double y = s;
			for (int h = 2; h <= 6; h++) y += m * (0.6 / h) * std::sin(h * phi);
			return y;
		}
		case 1: {   // DRIVE: soft saturated sine
			double k = 1e-3 + 8.0 * m;
			return std::tanh(k * s) / std::tanh(k);
		}
		case 2: {   // FOLD: sine wavefolder
			double g = 1e-3 + 3.5 * PI / 2.0 * m;
			return std::sin(g * s) / std::sin(std::min(g, PI / 2.0));
		}
		case 3:     // FM: rising index
			return std::sin(phi + 4.0 * m * s);
		case 4: {   // THUMP: formant band around harmonic 5
			double y = s;
			for (int h = 3; h <= 8; h++) y += m * 0.7 * std::exp(-0.5 * (h - 5) * (h - 5)) * std::sin(h * phi + 0.3 * h);
			return y;
		}
		default: {  // PULSE: narrowing pulse (DC removed later)
			double w = 0.5 - 0.45 * m;
			double p = (phi < 2.0 * PI * w) ? 1.0 : -1.0;
			return (1.0 - m) * s + m * p;
		}
	}
}

struct Bank {
	std::vector<float> data;   // [table][frame][level][TABLE_LEN]
	Bank() { build(); }
	static int harmonics(int level) { return std::min(MAX_HARM - 1, MAX_HARM >> level); }
	const float* get(int t, int f, int l) const {
		return &data[(((size_t)t * NUM_FRAMES + f) * NUM_LEVELS + l) * TABLE_LEN];
	}
	void build() {
		data.assign((size_t)NUM_TABLES * NUM_FRAMES * NUM_LEVELS * TABLE_LEN, 0.f);
		std::vector<std::complex<double> > spec(TABLE_LEN), tmp(TABLE_LEN);
		for (int t = 0; t < NUM_TABLES; t++) {
			for (int f = 0; f < NUM_FRAMES; f++) {
				double m = (double)f / (NUM_FRAMES - 1);
				for (int i = 0; i < TABLE_LEN; i++)
					spec[i] = std::complex<double>(frameShape(t, m, 2.0 * PI * i / TABLE_LEN), 0.0);
				fft(spec, false);
				spec[0] = 0.0;                       // no DC
				spec[TABLE_LEN / 2] = 0.0;           // no Nyquist bin
				float peak = 0.f;
				for (int l = 0; l < NUM_LEVELS; l++) {
					int hmax = harmonics(l);
					for (int i = 0; i < TABLE_LEN; i++) {
						int h = i <= TABLE_LEN / 2 ? i : TABLE_LEN - i;
						tmp[i] = (h >= 1 && h <= hmax) ? spec[i] : std::complex<double>(0.0, 0.0);
					}
					fft(tmp, true);
					float* dst = &data[(((size_t)t * NUM_FRAMES + f) * NUM_LEVELS + l) * TABLE_LEN];
					for (int i = 0; i < TABLE_LEN; i++) {
						dst[i] = (float)tmp[i].real();
						if (l == 0) peak = std::max(peak, std::fabs(dst[i]));
					}
				}
				float norm = peak > 1e-9f ? 1.f / peak : 1.f;
				for (int l = 0; l < NUM_LEVELS; l++) {
					float* dst = &data[(((size_t)t * NUM_FRAMES + f) * NUM_LEVELS + l) * TABLE_LEN];
					for (int i = 0; i < TABLE_LEN; i++) dst[i] *= norm;
				}
			}
		}
	}
};

// Built once per plugin, shared read-only by every instance (thread-safe static init, C++11).
inline const Bank& bank() {
	static Bank b;
	return b;
}

inline float readTable(const float* tbl, float phase) {
	float x = phase * TABLE_LEN;
	int i = (int)x;
	float fr = x - i;
	i &= TABLE_MASK;
	float a = tbl[i], b = tbl[(i + 1) & TABLE_MASK];
	return a + fr * (b - a);
}

// Band-limited lookup: picks the octave levels whose harmonics all fit below Nyquist and
// crossfades between the two neighbours, so the brightness changes smoothly with pitch.
inline float lookup(const Bank& bk, int table, float pos, float phase, float freq, float sampleRate) {
	float hmax = 0.5f * sampleRate / std::max(freq, 1.f);
	float lf = std::log2((float)MAX_HARM / std::max(hmax, 1.f));
	int l;
	float x;
	if (lf <= 0.f) { l = 0; x = 0.f; }
	else {
		l = (int)std::ceil(lf);
		x = lf - (l - 1);
	}
	if (l >= NUM_LEVELS - 1) { l = NUM_LEVELS - 1; x = 0.f; }
	int l2 = std::min(l + 1, NUM_LEVELS - 1);
	float fp = clampf(pos, 0.f, 1.f) * (NUM_FRAMES - 1);
	int f0 = (int)fp;
	if (f0 > NUM_FRAMES - 1) f0 = NUM_FRAMES - 1;
	int f1 = std::min(f0 + 1, NUM_FRAMES - 1);
	float ff = fp - f0;
	table = std::max(0, std::min(table, NUM_TABLES - 1));
	float a0 = readTable(bk.get(table, f0, l), phase), a1 = readTable(bk.get(table, f1, l), phase);
	float va = a0 + ff * (a1 - a0);
	if (x <= 0.f) return va;
	float b0 = readTable(bk.get(table, f0, l2), phase), b1 = readTable(bk.get(table, f1, l2), phase);
	float vb = b0 + ff * (b1 - b0);
	return va + x * (vb - va);
}

// ------------------------------------------------------------------ voice
struct Biquad {
	float b0 = 0, b2 = 0, a1 = 0, a2 = 0;   // band-pass, b1 = 0
	float z1 = 0, z2 = 0;
	void setBandpass(float f, float q, float sampleRate) {
		f = clampf(f, 20.f, 0.45f * sampleRate);
		float w = 2.f * (float)PI * f / sampleRate;
		float alpha = std::sin(w) / (2.f * q);
		float a0 = 1.f + alpha;
		b0 = alpha / a0;
		b2 = -alpha / a0;
		a1 = -2.f * std::cos(w) / a0;
		a2 = (1.f - alpha) / a0;
	}
	float process(float x) {   // transposed direct form II
		float y = b0 * x + z1;
		z1 = -a1 * y + z2;
		z2 = b2 * x - a2 * y;
		return y;
	}
	void reset() { z1 = z2 = 0.f; }
};

struct Voice {
	bool active = false;
	double phase = 0.0;
	float t = 0.f;
	float pitchEnv = 1.f, posEnv = 1.f, ampDec = 1.f, clickDec = 1.f;
	float fEnd = 55.f, decayFactor = 1.f, posStart = 0.7f;
	bool accent = false;
	bool fading = false;
	float fade = 1.f, fadeStep = 0.f;
	bool impulse = false;
	float amp = 0.f;           // last amp envelope value (for the lamp)
	Biquad bp;
	Rng rng;
	void startFade(float sampleRate) {
		if (!active || fading) return;
		fading = true;
		fadeStep = 1.f / std::max(1.f, FADE * sampleRate);
	}
};

struct Shared {
	int table = 1;
	float posEnd = 0.f, posTime = 0.03f;
	float start = 2.5f, pitchTime = 0.025f, curve = 0.f;
	float sub = 0.3f, click = 0.4f, tone = 4000.f;
	float drift = 0.f, duckRel = 0.2f;
	bool choke = true;
};

struct ChannelParams {
	float tune = 55.f;     // Hz
	float decay = 0.35f;   // s to -60 dB
	float pos = 0.7f;      // start position 0..1
};

struct Frame {
	float sig[2] = {0.f, 0.f};      // pre-drive channel signal (1.0 = 5 V)
	bool accent[2] = {false, false};
	float light[2] = {0.f, 0.f};
	float duck = 10.f;              // volts
};

struct Schmitt {
	bool high = false;
	bool process(float v) {
		if (!high && v >= 1.f) { high = true; return true; }
		if (high && v <= 0.1f) high = false;
		return false;
	}
};

struct Engine {
	Voice voices[2][2];
	int cur[2] = {0, 0};
	Schmitt trig[2];
	float accTimer[2] = {0.f, 0.f};
	float duck = 0.f;
	bool duckRising = false;
	Rng rng;
	uint32_t seedValue = 0x9e3779b9u;

	Engine() { reset(); }

	void reset() {
		for (int c = 0; c < 2; c++) {
			for (int s = 0; s < 2; s++) voices[c][s] = Voice();
			cur[c] = 0;
			trig[c] = Schmitt();
			accTimer[c] = 0.f;
		}
		duck = 0.f;
		duckRising = false;
		rng.seed(seedValue);
	}

	void resetChannel(int c) {
		for (int s = 0; s < 2; s++) voices[c][s] = Voice();
		accTimer[c] = 0.f;
	}

	void setAccent(Voice& v) { v.accent = true; }

	void start(int c, float voct, const ChannelParams& cp, const Shared& sh, float sampleRate) {
		Voice& old = voices[c][cur[c]];
		if (old.active) old.startFade(sampleRate);
		cur[c] ^= 1;
		Voice& v = voices[c][cur[c]];
		uint32_t vseed = rng.next();
		v = Voice();
		v.rng.seed(vseed);
		v.active = true;
		if (!std::isfinite(voct)) voct = 0.f;
		float dp = 0.f, dd = 0.f, dpos = 0.f;
		if (sh.drift > 0.f) {
			dp = rng.bipolar() * sh.drift * (0.30f / 12.f);   // +-30 cent
			dd = rng.bipolar() * sh.drift * 0.10f;            // +-10 %
			dpos = rng.bipolar() * sh.drift * 0.10f;          // +-10 points
		}
		v.fEnd = clampf(cp.tune * std::pow(2.f, voct + dp), F_MIN, F_MAX);
		v.decayFactor = 1.f + dd;
		v.posStart = clampf(cp.pos + dpos, 0.f, 1.f);
		v.impulse = true;
		v.bp.setBandpass(sh.tone, 1.f, sampleRate);
	}

	// One sample. trigV / accV / voctV are input voltages.
	void process(const float trigV[2], const float accV[2], const float voctV[2],
	             const ChannelParams cp[2], const Shared& sh, float sampleRate, Frame& out) {
		const float dt = 1.f / sampleRate;
		bool fired[2];
		for (int c = 0; c < 2; c++) {
			float tv = std::isfinite(trigV[c]) ? trigV[c] : 0.f;
			fired[c] = trig[c].process(tv);
		}
		for (int c = 0; c < 2; c++) {
			if (!fired[c]) continue;
			start(c, voctV[c], cp[c], sh, sampleRate);
			accTimer[c] = ACC_WINDOW;
			if (sh.choke && !fired[1 - c]) {
				voices[1 - c][cur[1 - c]].startFade(sampleRate);
			}
			if (c == 0) duckRising = true;
		}
		// accent: high at the trigger or within 1 ms after it
		for (int c = 0; c < 2; c++) {
			if (accTimer[c] > 0.f) {
				float av = std::isfinite(accV[c]) ? accV[c] : 0.f;
				if (av >= 1.f) setAccent(voices[c][cur[c]]);
				accTimer[c] -= dt;
			}
		}

		// shared coefficients
		const float kp = std::exp(-dt / std::max(sh.pitchTime, 1e-4f));
		const float kpos = std::exp(-dt / std::max(sh.posTime, 1e-4f));
		const float kclick = std::exp(-dt / CLICK_TAU);
		const float noiseScale = std::sqrt(sampleRate / 48000.f);
		const float impAmp = 2.f * sampleRate / 48000.f;
		const Bank& bk = bank();

		for (int c = 0; c < 2; c++) {
			float sum = 0.f, light = 0.f;
			for (int s = 0; s < 2; s++) {
				Voice& v = voices[c][s];
				if (!v.active) continue;
				v.t += dt;
				// pitch
				v.pitchEnv *= kp;
				float eLin = std::max(0.f, 1.f - v.t / (3.f * std::max(sh.pitchTime, 1e-4f)));
				float e = (1.f - sh.curve) * v.pitchEnv + sh.curve * eLin;
				float f = v.fEnd * std::exp2(sh.start * e);
				f = std::min(f, 0.45f * sampleRate);
				// position
				v.posEnv *= kpos;
				float pos = clampf(sh.posEnd + (v.posStart - sh.posEnd) * v.posEnv, 0.f, 1.f);
				// oscillator: wavetable + phase-locked sine
				float ph = (float)v.phase;
				float wt = lookup(bk, sh.table, pos, ph, f, sampleRate);
				float sn = std::sin(2.f * (float)PI * ph);
				float body = (1.f - sh.sub) * wt + sh.sub * sn;
				v.phase += (double)f * dt;
				v.phase -= std::floor(v.phase);
				// click
				float click = 0.f;
				float ce;
				if (v.t < CLICK_RISE) ce = v.t / CLICK_RISE;
				else { v.clickDec *= kclick; ce = v.clickDec; }
				if (ce > 1e-4f && sh.click > 0.f) {
					float x = v.rng.bipolar() * noiseScale;
					if (v.impulse) { x += impAmp; v.impulse = false; }
					click = v.bp.process(x) * ce * sh.click * (v.accent ? 1.5f : 1.f);
				}
				// amp
				float a;
				if (v.t < ATTACK) a = v.t / ATTACK;
				else {
					float decay = std::max(0.005f, cp[c].decay * v.decayFactor);
					v.ampDec *= std::exp(-6.9077553f * dt / decay);   // -60 dB at DECAY
					a = v.ampDec;
				}
				if (v.fading) {
					v.fade -= v.fadeStep;
					if (v.fade <= 0.f) { v.active = false; v.fade = 0.f; }
				}
				v.amp = a * v.fade;
				sum += (body + click) * v.amp;
				light = std::max(light, v.amp);
				if (v.t > ATTACK && v.ampDec < 1e-5f) v.active = false;
			}
			out.sig[c] = sum;
			out.light[c] = light;
			out.accent[c] = voices[c][cur[c]].active && voices[c][cur[c]].accent;
		}

		// duck (follows Lotte only)
		if (duckRising) {
			duck += dt / DUCK_ATTACK;
			if (duck >= 1.f) { duck = 1.f; duckRising = false; }
		}
		else {
			duck *= std::exp(-4.6051702f * dt / std::max(sh.duckRel, 1e-3f));   // to 1 % within DUCK REL
		}
		out.duck = 10.f * (1.f - duck);
	}
};

}  // namespace lottchen
