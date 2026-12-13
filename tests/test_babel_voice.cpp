// Standalone tests for Babel's sample playback (no Rack needed).
// Build & run:  c++ -std=c++11 -O2 -Wall -Isrc tests/test_babel_voice.cpp -o build/test_babel_voice && ./build/test_babel_voice
#include "dsp/BabelVoice.hpp"
#include <cstdio>
#include <cmath>
#include <memory>
#include <algorithm>

using namespace babel;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); failures++; } } while (0)

static SampleData constant(int frames, float value, float sr) {
	std::shared_ptr<SampleBuffer> b = std::make_shared<SampleBuffer>();
	b->left.assign(frames, value);
	b->right.assign(frames, -value);
	b->sampleRate = sr;
	SampleData s;
	s.buf = b;
	s.start = 0;
	s.end = frames;
	return s;
}

static void testSlicePart() {
	// A buffer 0..999 (ramp); a part [400, 600) plays only those values.
	std::shared_ptr<SampleBuffer> b = std::make_shared<SampleBuffer>();
	for (int i = 0; i < 1000; i++) {
		b->left.push_back((float) i);
		b->right.push_back((float) -i);
	}
	b->sampleRate = 48000.f;
	SampleData part;
	part.buf = b;
	part.start = 400;
	part.end = 600;
	Voice v;
	v.start(&part, 1.f, 48000.f);
	float lo = 1e9f, hi = -1e9f;
	int n = 0;
	for (;;) {
		float l = 0.f, r = 0.f;
		if (!v.process(48000.f, l, r))
			break;
		if (n > 30 && n < 100) {   // between fade-in and end fade: values equal the ramp
			lo = std::min(lo, l);
			hi = std::max(hi, l);
		}
		n++;
	}
	CHECK(n == 199, "part plays its 200 frames (%d)", n);
	CHECK(lo >= 430.f && hi <= 500.f, "part reads only its own frames (%f..%f)", lo, hi);

	// Invalid part (beyond the buffer) does not start.
	SampleData bad = part;
	bad.end = 2000;
	v.start(&bad, 1.f, 48000.f);
	CHECK(!v.active, "part beyond the buffer does not start");

	// End fade: the last frames go to zero.
	SampleData c = constant(4800, 0.5f, 48000.f);
	v.start(&c, 1.f, 48000.f);
	float last = 1.f;
	for (;;) {
		float l = 0.f, r = 0.f;
		if (!v.process(48000.f, l, r))
			break;
		last = l;
	}
	CHECK(last < 0.01f, "end fade reaches zero (%f)", last);
}

static int countFrames(Voice& v, float engineRate) {
	int n = 0;
	float l = 0.f, r = 0.f;
	while (v.process(engineRate, l, r) && n < 10000000)
		n++;
	return n;
}

static void testLengthAndRate() {
	SampleData s = constant(48000, 0.5f, 48000.f);
	Voice v;
	v.start(&s, 1.f, 48000.f);
	int n = countFrames(v, 48000.f);
	CHECK(std::abs(n - 47999) <= 1, "same rate: plays the whole sample (%d frames)", n);

	v.start(&s, 1.f, 96000.f);
	n = countFrames(v, 96000.f);
	CHECK(std::abs(n - 95998) <= 2, "engine at 96 kHz: duration stays 1 s (%d frames)", n);

	SampleData s44 = constant(44100, 0.5f, 44100.f);
	v.start(&s44, 1.f, 48000.f);
	n = countFrames(v, 48000.f);
	CHECK(std::abs(n - 47999) <= 2, "44.1 kHz file at 48 kHz: duration stays 1 s (%d frames)", n);
}

static void testLevelAndFades() {
	SampleData s = constant(4800, 0.5f, 48000.f);
	Voice v;
	v.start(&s, 0.8f, 48000.f);
	float l = 0.f, r = 0.f, first = 0.f;
	for (int i = 0; i < 100; i++) {
		l = r = 0.f;
		v.process(48000.f, l, r);
		if (i == 0)
			first = l;
	}
	CHECK(first > 0.f && first < 0.02f, "fade-in starts near zero (%f)", first);
	CHECK(std::fabs(l - 0.4f) < 1e-5f && std::fabs(r + 0.4f) < 1e-5f, "full level = sample x velocity (%f %f)", l, r);

	// Release: fades to zero within 3 ms without a jump.
	v.release(48000.f);
	float prev = l;
	int n = 0;
	float maxStep = 0.f;
	while (true) {
		l = r = 0.f;
		if (!v.process(48000.f, l, r))
			break;
		maxStep = std::max(maxStep, std::fabs(l - prev));
		prev = l;
		n++;
	}
	CHECK(n >= 140 && n <= 145, "release takes 3 ms (%d frames)", n);
	CHECK(maxStep < 0.01f, "release has no jump (max step %f)", maxStep);
}

static void testRetriggerAndChoke() {
	SampleData s = constant(48000, 0.5f, 48000.f);
	PadPlayer p;
	p.trigger(&s, 1.f, 48000.f);
	float l = 0.f, r = 0.f;
	for (int i = 0; i < 1000; i++) {
		l = r = 0.f;
		p.process(48000.f, l, r);
	}
	// Retrigger: the old voice fades out (3 ms) while the new one fades in (0.5 ms).
	// They overlap briefly (like a struck drum hit again), but without gaps or jumps.
	p.trigger(&s, 1.f, 48000.f);
	float minL = 10.f, maxL = -10.f, prev = l, maxStep = 0.f;
	for (int i = 0; i < 200; i++) {
		l = r = 0.f;
		p.process(48000.f, l, r);
		minL = std::min(minL, l);
		maxL = std::max(maxL, l);
		maxStep = std::max(maxStep, std::fabs(l - prev));
		prev = l;
	}
	CHECK(minL > 0.45f && maxL < 1.f, "retrigger: no gap, overlap below double level (%f..%f)", minL, maxL);
	CHECK(maxStep < 0.03f, "retrigger: no jump (max step %f)", maxStep);

	p.choke(48000.f);
	int n = 0;
	while (p.active() && n < 100000) {
		l = r = 0.f;
		p.process(48000.f, l, r);
		n++;
	}
	CHECK(n <= 146, "choke ends within 3 ms (%d frames)", n);

	p.trigger(&s, 1.f, 48000.f);
	p.stopAll();
	CHECK(!p.active(), "stopAll stops at once");
}

static void testEdgeCases() {
	Voice v;
	v.start(nullptr, 1.f, 48000.f);
	CHECK(!v.active, "null sample does not start");
	SampleData empty;
	v.start(&empty, 1.f, 48000.f);
	CHECK(!v.active, "sample without buffer does not start");
	SampleData zero = constant(0, 0.f, 48000.f);
	v.start(&zero, 1.f, 48000.f);
	CHECK(!v.active, "empty sample does not start");
	SampleData s = constant(100, 0.5f, 48000.f);
	v.start(&s, 1.f, 0.f);
	CHECK(!v.active, "engine rate 0 does not start");
	v.start(&s, 0.f / 0.f, 48000.f);
	float l = 0.f, r = 0.f;
	v.process(48000.f, l, r);
	CHECK(std::isfinite(l) && l == 0.f, "NaN velocity plays silently");
}

static void testTuneAndDecay() {
	SampleData s = constant(48000, 0.5f, 48000.f);
	Voice v;
	v.start(&s, 1.f, 48000.f, 12.f);
	int n = countFrames(v, 48000.f);
	CHECK(std::abs(n - 24000) <= 2, "+12 semitones halves the duration (%d frames)", n);
	v.start(&s, 1.f, 48000.f, -12.f);
	n = countFrames(v, 48000.f);
	CHECK(std::abs(n - 95998) <= 3, "-12 semitones doubles the duration (%d frames)", n);

	// Decay 50 ms: after 50 ms the level is about 1/e, the voice ends at -60 dB (~345 ms).
	v.start(&s, 1.f, 48000.f, 0.f, 0.05f);
	float l = 0.f, r = 0.f;
	for (int i = 0; i < 2400; i++) {
		l = r = 0.f;
		v.process(48000.f, l, r);
	}
	CHECK(std::fabs(l - 0.5f * std::exp(-1.f)) < 0.01f, "decay 50 ms: level after 50 ms (%f)", l);
	n = 2400 + countFrames(v, 48000.f);
	CHECK(n > 16000 && n < 17200, "decay ends at -60 dB (%d frames)", n);

	v.start(&s, 1.f, 48000.f, 0.f / 0.f, 0.f / 0.f);
	n = countFrames(v, 48000.f);
	CHECK(std::abs(n - 47999) <= 1, "NaN tune and decay fall back to neutral (%d frames)", n);
}

int main() {
	testTuneAndDecay();
	testSlicePart();
	testLengthAndRate();
	testLevelAndFades();
	testRetriggerAndChoke();
	testEdgeCases();
	if (failures == 0)
		std::printf("All Babel voice tests passed.\n");
	return failures == 0 ? 0 : 1;
}
