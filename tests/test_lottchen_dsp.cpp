// Standalone tests for the Lottchen DSP core (no Rack needed).
// Build & run:  c++ -std=c++11 -O2 -Isrc tests/test_lottchen_dsp.cpp -o build/test_lottchen_dsp && ./build/test_lottchen_dsp
#include "dsp/LottchenDsp.hpp"
#include <cstdio>
#include <cmath>
#include <vector>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); failures++; } } while (0)

using namespace lottchen;
static const float RATES[] = {44100.f, 48000.f, 96000.f, 192000.f};

// amplitude of harmonic h of a single table cycle (naive DFT)
static double harmonic(const float* tbl, int h) {
	double re = 0, im = 0;
	for (int i = 0; i < TABLE_LEN; i++) {
		double a = 2.0 * PI * h * i / TABLE_LEN;
		re += tbl[i] * std::cos(a);
		im -= tbl[i] * std::sin(a);
	}
	return 2.0 * std::sqrt(re * re + im * im) / TABLE_LEN;
}

static void testTables() {
	const Bank& b = bank();
	for (int t = 0; t < NUM_TABLES; t++) {
		// frame 0 is a sine (all energy in harmonic 1)
		const float* f0 = b.get(t, 0, 0);
		double h1 = harmonic(f0, 1), rest = 0;
		for (int h = 2; h <= 16; h++) rest += harmonic(f0, h);
		CHECK(h1 > 0.95 && rest < 0.01, "table %d frame 0 not a sine (h1 %.3f, rest %.4f)", t, h1, rest);
		// last frame is richer than frame 0
		const float* fl = b.get(t, NUM_FRAMES - 1, 0);
		double richL = 0;
		for (int h = 2; h <= 16; h++) richL += harmonic(fl, h);
		CHECK(richL > 0.1, "table %d last frame has no harmonics (%.3f)", t, richL);
		// peak normalised, no DC, finite
		for (int f = 0; f < NUM_FRAMES; f++) {
			const float* p = b.get(t, f, 0);
			double peak = 0, dc = 0;
			for (int i = 0; i < TABLE_LEN; i++) { peak = std::max(peak, (double)std::fabs(p[i])); dc += p[i]; }
			CHECK(std::fabs(peak - 1.0) < 1e-3, "table %d frame %d peak %.4f", t, f, peak);
			CHECK(std::fabs(dc / TABLE_LEN) < 1e-4, "table %d frame %d DC %.5f", t, f, dc / TABLE_LEN);
		}
		// band limit: level l has nothing above its harmonic limit
		for (int l = 1; l < NUM_LEVELS; l += 3) {
			const float* p = b.get(t, NUM_FRAMES - 1, l);
			int lim = Bank::harmonics(l);
			double above = 0;
			for (int h = lim + 1; h <= std::min(lim + 40, MAX_HARM - 1); h++) above += harmonic(p, h);
			CHECK(above < 1e-4, "table %d level %d leaks above harmonic %d (%.2e)", t, l, lim, above);
		}
	}
}

struct Runner {
	Engine e;
	Shared sh;
	ChannelParams cp[2];
	float sr;
	float trigV[2] = {0, 0}, accV[2] = {0, 0}, voctV[2] = {0, 0};
	explicit Runner(float s) : sr(s) {}
	Frame step() { Frame f; e.process(trigV, accV, voctV, cp, sh, sr, f); return f; }
	void hit(int c, int samples = 1) { trigV[c] = 10.f; for (int i = 0; i < samples; i++) step(); trigV[c] = 0.f; }
};

static void testSilenceAndDuckRest() {
	for (float sr : RATES) {
		Runner r(sr);
		for (int i = 0; i < 1000; i++) {
			Frame f = r.step();
			CHECK(f.sig[0] == 0.f && f.sig[1] == 0.f, "sound before trigger at %.0f", sr);
			CHECK(f.duck == 10.f, "duck not 10 V at rest (%.3f)", f.duck);
		}
	}
}

// frequency from positive zero crossings over a window
static float measureFreq(Runner& r, int c, float seconds) {
	int n = (int)(seconds * r.sr), crossings = 0;
	float last = r.step().sig[c]; int first = -1, lastIdx = -1;
	for (int i = 0; i < n; i++) {
		float s = r.step().sig[c];
		if (last <= 0.f && s > 0.f) { if (first < 0) first = i; lastIdx = i; crossings++; }
		last = s;
	}
	if (crossings < 3) return 0.f;
	return (crossings - 1) * r.sr / (float)(lastIdx - first);
}

static void testPitch() {
	for (float sr : RATES) {
		Runner r(sr);
		r.sh.click = 0.f; r.sh.sub = 1.f; r.sh.drift = 0.f;
		r.cp[0].decay = 1.5f; r.cp[0].tune = 55.f;
		r.voctV[0] = 1.f;                       // +1 oct -> 110 Hz
		r.hit(0);
		for (int i = 0; i < (int)(0.3f * sr); i++) r.step();   // let the pitch envelope settle
		float f = measureFreq(r, 0, 0.2f);
		CHECK(std::fabs(f - 110.f) < 0.5f, "pitch %.2f Hz instead of 110 at %.0f", f, sr);
	}
	// V/OCT is sampled on the trigger
	Runner r(48000.f);
	r.sh.click = 0.f; r.sh.sub = 1.f; r.cp[0].decay = 1.5f; r.cp[0].tune = 55.f;
	r.hit(0);
	r.voctV[0] = 2.f;
	for (int i = 0; i < 14400; i++) r.step();
	float f = measureFreq(r, 0, 0.2f);
	CHECK(std::fabs(f - 55.f) < 0.3f, "V/OCT change during a hit changed the pitch (%.2f)", f);
}

static void testSubAndTable() {
	Runner r(48000.f);
	r.sh.click = 0.f; r.sh.start = 0.f; r.sh.sub = 1.f; r.cp[0].decay = 1.5f;
	r.hit(0);
	// SUB 100 %: pure sine, peak close to the envelope
	float peak = 0;
	for (int i = 0; i < 4800; i++) peak = std::max(peak, std::fabs(r.step().sig[0]));
	CHECK(peak > 0.8f && peak <= 1.0001f, "SUB 100 %% peak %.3f", peak);
}

static float timeToBelow(Runner& r, int c, float level, float maxSeconds) {
	int n = (int)(maxSeconds * r.sr);
	// envelope via lamp value
	for (int i = 0; i < n; i++) {
		Frame f = r.step();
		if (i > (int)(0.002f * r.sr) && f.light[c] < level) return i / r.sr;
	}
	return maxSeconds;
}

static void testDecay() {
	for (float sr : RATES) {
		Runner r(sr);
		r.cp[0].decay = 0.3f;
		r.hit(0);
		float t = timeToBelow(r, 0, 0.001f, 1.f);
		CHECK(std::fabs(t - 0.3f) < 0.03f, "decay to -60 dB took %.3f s instead of 0.3 at %.0f", t, sr);
	}
}

static void testChokeAndFree() {
	for (float sr : RATES) {
		Runner r(sr);
		r.sh.choke = true; r.cp[0].decay = 1.f;
		r.hit(0);
		for (int i = 0; i < (int)(0.05f * sr); i++) r.step();
		r.hit(1);
		int fadeN = (int)(FADE * sr) + 4;
		float maxStep = 0, last = r.step().sig[0];
		for (int i = 0; i < fadeN; i++) { float s = r.step().sig[0]; maxStep = std::max(maxStep, std::fabs(s - last)); last = s; }
		CHECK(r.step().light[0] == 0.f, "CHOKE: Lotte still sounding after the fade at %.0f", sr);
		CHECK(maxStep < 0.2f, "CHOKE: jump %.3f during the fade at %.0f", maxStep, sr);

		Runner q(sr);
		q.sh.choke = false; q.cp[0].decay = 1.f;
		q.hit(0);
		for (int i = 0; i < (int)(0.05f * sr); i++) q.step();
		q.hit(1);
		for (int i = 0; i < (int)(0.01f * sr); i++) q.step();
		CHECK(q.step().light[0] > 0.1f, "FREE: Lotte was cut by Luise at %.0f", sr);
	}
	// simultaneous triggers with CHOKE: both sound
	Runner r(48000.f);
	r.sh.choke = true;
	r.trigV[0] = r.trigV[1] = 10.f; r.step(); r.trigV[0] = r.trigV[1] = 0.f;
	for (int i = 0; i < 480; i++) r.step();
	Frame f = r.step();
	CHECK(f.light[0] > 0.1f && f.light[1] > 0.1f, "simultaneous triggers: %.2f / %.2f", f.light[0], f.light[1]);
}

static void testRetrigger() {
	Runner r(48000.f);
	r.sh.click = 0.f; r.cp[0].decay = 1.f;
	r.hit(0);
	for (int i = 0; i < 2400; i++) r.step();
	float last = r.step().sig[0], maxStep = 0;
	r.trigV[0] = 10.f;
	for (int i = 0; i < 480; i++) { float s = r.step().sig[0]; maxStep = std::max(maxStep, std::fabs(s - last)); last = s; r.trigV[0] = 0.f; }
	CHECK(maxStep < 0.35f, "retrigger jump %.3f", maxStep);
}

static void testAccent() {
	for (float sr : RATES) {
		Runner on(sr), late(sr), tooLate(sr);
		on.accV[0] = 5.f; on.hit(0);
		CHECK(on.step().accent[0], "accent at the trigger not detected at %.0f", sr);
		late.trigV[0] = 10.f; late.step(); late.trigV[0] = 0.f;
		for (int i = 0; i < (int)(0.0005f * sr); i++) late.step();
		late.accV[0] = 5.f;
		CHECK(late.step().accent[0], "accent 0.5 ms late not counted at %.0f", sr);
		tooLate.trigV[0] = 10.f; tooLate.step(); tooLate.trigV[0] = 0.f;
		for (int i = 0; i < (int)(0.005f * sr); i++) tooLate.step();
		tooLate.accV[0] = 5.f;
		CHECK(!tooLate.step().accent[0], "accent 5 ms late was counted at %.0f", sr);
	}
}

static void testDrift() {
	Runner a(48000.f), b(48000.f);
	a.sh.drift = b.sh.drift = 0.f;
	a.hit(0); b.hit(0);
	bool same = true;
	for (int i = 0; i < 4800; i++) if (a.step().sig[0] != b.step().sig[0]) same = false;
	CHECK(same, "DRIFT 0: two hits differ");
	Runner c(48000.f);
	c.sh.drift = 1.f; c.sh.click = 0.f; c.sh.sub = 1.f; c.cp[0].decay = 1.5f;
	for (int k = 0; k < 20; k++) {
		c.hit(0);
		float fe = c.e.voices[0][c.e.cur[0]].fEnd;
		CHECK(fe > 55.f * std::pow(2.f, -0.3f / 12.f) - 0.01f && fe < 55.f * std::pow(2.f, 0.3f / 12.f) + 0.01f, "DRIFT pitch out of range %.3f", fe);
		for (int i = 0; i < 200; i++) c.step();
	}
}

static void testDuck() {
	Runner r(48000.f);
	r.sh.duckRel = 0.2f;
	r.hit(1);                                    // Luise does not duck
	for (int i = 0; i < 480; i++) CHECK(r.step().duck == 10.f, "Luise moved DUCK");
	r.hit(0);
	float lowest = 10.f;
	for (int i = 0; i < 480; i++) lowest = std::min(lowest, r.step().duck);
	CHECK(lowest < 0.1f, "DUCK did not dip (%.2f)", lowest);
	for (int i = 0; i < (int)(0.2f * 48000); i++) r.step();
	CHECK(r.step().duck > 9.85f, "DUCK not recovered after DUCK REL");
}

static void testExtremes() {
	for (float sr : RATES) {
		for (int t = 0; t < NUM_TABLES; t++) {
			Runner r(sr);
			r.sh.table = t; r.sh.start = 5.f; r.sh.pitchTime = 0.2f; r.sh.curve = 1.f; r.sh.sub = 0.f;
			r.sh.click = 1.f; r.sh.tone = 10000.f; r.sh.posEnd = 1.f; r.sh.posTime = 0.3f; r.sh.drift = 1.f;
			r.cp[0].tune = 200.f; r.cp[0].pos = 1.f; r.cp[0].decay = 0.03f;
			r.accV[0] = 10.f; r.voctV[0] = 10.f;
			r.hit(0);
			float peak = 0; bool finite = true;
			for (int i = 0; i < (int)(0.1f * sr); i++) {
				Frame f = r.step();
				if (!std::isfinite(f.sig[0])) finite = false;
				peak = std::max(peak, std::fabs(f.sig[0]));
				float x = driveShape(f.sig[0], dbToGain(30.f));
				if (!std::isfinite(x)) finite = false;
			}
			CHECK(finite, "non-finite output table %d at %.0f", t, sr);
			CHECK(peak < 3.f, "peak %.2f table %d at %.0f", peak, t, sr);
		}
	}
	// NaN on inputs is ignored
	Runner r(48000.f);
	r.voctV[0] = NAN; r.accV[0] = NAN;
	r.hit(0);
	bool finite = true;
	for (int i = 0; i < 4800; i++) if (!std::isfinite(r.step().sig[0])) finite = false;
	CHECK(finite, "NaN input produced NaN output");
}

static void testDrive() {
	for (float db = 0.f; db <= 30.f; db += 6.f) {
		float y = driveShape(1.f, dbToGain(db));
		CHECK(std::fabs(y - 1.f) < 1e-4f, "drive %.0f dB full scale -> %.4f", db, y);
		CHECK(std::fabs(driveShape(-1.f, dbToGain(db)) + y) < 1e-6f, "drive not symmetric");
	}
	CHECK(levelGain(-60.f) == 0.f && std::fabs(levelGain(0.f) - 1.f) < 1e-6f, "level gain");
}

int main() {
	testTables();
	testSilenceAndDuckRest();
	testPitch();
	testSubAndTable();
	testDecay();
	testChokeAndFree();
	testRetrigger();
	testAccent();
	testDrift();
	testDuck();
	testExtremes();
	testDrive();
	if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
	std::printf("all Lottchen DSP tests passed\n");
	return 0;
}
