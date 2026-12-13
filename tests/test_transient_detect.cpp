// Standalone tests for the shared transient detection (Babel's exact-16 slicing).
// Morel's slicer behaviour is covered by tests/test_morel_slicer.cpp.
// Build & run:  c++ -std=c++11 -O2 -Wall -Isrc tests/test_transient_detect.cpp -o build/test_transient_detect && ./build/test_transient_detect
#include "dsp/TransientDetect.hpp"
#include <cstdio>
#include <cstdint>
#include <vector>
#include <cmath>

using namespace pbdsp;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); failures++; } } while (0)

static const float SRS[] = {44100.f, 48000.f, 96000.f, 192000.f};
static const int N = 16;

struct Lcg {
	uint32_t s = 12345u;
	float uniform() {
		s = s * 1664525u + 1013904223u;
		return (s >> 8) * (1.f / 16777216.f);
	}
};

// Decaying noise burst (tau 15 ms, 80 ms long) at time t with amplitude a.
static void addClick(std::vector<float>& buf, float sr, float t, float a, Lcg& rng) {
	int start = (int) (t * sr);
	int n = (int) (0.08f * sr);
	for (int i = 0; i < n && start + i < (int) buf.size(); i++)
		buf[start + i] += a * std::exp(-(i / sr) / 0.015f) * (rng.uniform() * 2.f - 1.f);
}

static bool ascending(const int* s, int n) {
	for (int i = 1; i < n; i++)
		if (s[i] <= s[i - 1])
			return false;
	return true;
}

static bool isEqualParts(const int* s, int length, int n) {
	for (int i = 0; i < n; i++)
		if (s[i] != (int) ((long long) length * i / n))
			return false;
	return true;
}

static void testSixteenClicks() {
	for (float sr : SRS) {
		Lcg rng;
		std::vector<float> buf((size_t) (4.2f * sr), 0.f);
		// Click 0 at 0.1 s, then every 0.25 s: 16 clicks, 15 of them after the file start.
		for (int k = 0; k < N; k++)
			addClick(buf, sr, 0.1f + 0.25f * k, 0.8f, rng);
		int st[N];
		bool tr = exactSliceStarts(buf.data(), nullptr, (int) buf.size(), sr, N, st);
		CHECK(tr, "16 clicks give transient slices (sr %.0f)", sr);
		CHECK(st[0] == 0, "slice 1 starts at 0");
		CHECK(ascending(st, N), "starts ascending (sr %.0f)", sr);
		// Slices 2..16 sit on clicks 1..15 (within 5 ms snap-back plus 1 ms attack).
		for (int k = 1; k < N; k++) {
			float t = st[k] / sr, want = 0.1f + 0.25f * k;
			CHECK(std::fabs(t - want) < 0.008f, "slice %d at %.4f s, expected %.4f s (sr %.0f)", k + 1, t, want, sr);
		}
	}
}

static void testKeepsStrongest() {
	float sr = 48000.f;
	Lcg rng;
	std::vector<float> buf((size_t) (6.f * sr), 0.f);
	// 24 clicks every 0.24 s; every third one (k % 3 == 2) is quiet. 16 loud ones, 8 quiet ones.
	std::vector<float> loudTimes;
	for (int k = 0; k < 24; k++) {
		float t = 0.05f + 0.24f * k;
		bool quiet = (k % 3 == 2);
		addClick(buf, sr, t, quiet ? 0.05f : 0.8f, rng);
		if (!quiet && k > 0)
			loudTimes.push_back(t);
	}
	int st[N];
	bool tr = exactSliceStarts(buf.data(), buf.data(), (int) buf.size(), sr, N, st);
	CHECK(tr, "transient slices");
	CHECK((int) loudTimes.size() == N - 1, "test setup: 15 loud clicks after the start, got %d", (int) loudTimes.size());
	for (int k = 1; k < N && k - 1 < (int) loudTimes.size(); k++)
		CHECK(std::fabs(st[k] / sr - loudTimes[k - 1]) < 0.008f, "slice %d on loud click %.3f s, got %.3f s", k + 1, loudTimes[k - 1], st[k] / sr);
}

static void testHitAtStart() {
	// The file starts right on a hit: slice 1 is that hit, slices 2..16 sit on the next 15 hits.
	float sr = 48000.f;
	Lcg rng;
	std::vector<float> buf((size_t) (4.1f * sr), 0.f);
	for (int k = 0; k < N; k++)
		addClick(buf, sr, 0.25f * k, 0.8f, rng);
	int st[N];
	CHECK(exactSliceStarts(buf.data(), nullptr, (int) buf.size(), sr, N, st), "hit at start: transient slices");
	for (int k = 1; k < N; k++)
		CHECK(std::fabs(st[k] / sr - 0.25f * k) < 0.008f, "hit at start: slice %d at %.4f s, expected %.4f s", k + 1, st[k] / sr, 0.25f * k);
}

static void testFewTransientsFallBack() {
	for (float sr : SRS) {
		Lcg rng;
		std::vector<float> buf((size_t) (2.f * sr), 0.f);
		for (int k = 0; k < 5; k++)
			addClick(buf, sr, 0.2f + 0.35f * k, 0.8f, rng);
		int st[N];
		bool tr = exactSliceStarts(buf.data(), nullptr, (int) buf.size(), sr, N, st);
		CHECK(!tr, "5 clicks fall back to equal parts (sr %.0f)", sr);
		CHECK(isEqualParts(st, (int) buf.size(), N), "16 equal parts (sr %.0f)", sr);
	}
}

static void testSteadyAndSilence() {
	float sr = 44100.f;
	std::vector<float> sine((size_t) sr);
	for (size_t i = 0; i < sine.size(); i++)
		sine[i] = 0.5f * std::sin(2.f * 3.14159265f * 220.f * i / sr);
	int st[N];
	CHECK(!exactSliceStarts(sine.data(), nullptr, (int) sine.size(), sr, N, st), "steady tone: equal parts");
	CHECK(isEqualParts(st, (int) sine.size(), N), "steady tone: 16 equal parts");

	std::vector<float> silence((size_t) sr, 0.f);
	CHECK(!exactSliceStarts(silence.data(), silence.data(), (int) silence.size(), sr, N, st), "silence: equal parts");
	CHECK(isEqualParts(st, (int) silence.size(), N), "silence: 16 equal parts");
}

static void testShortFile() {
	// Shorter than 16 x 40 ms: no room for 15 transients, always equal parts.
	float sr = 48000.f;
	Lcg rng;
	std::vector<float> buf((size_t) (0.3f * sr), 0.f);
	for (int k = 0; k < 12; k++)
		addClick(buf, sr, 0.02f * k, 0.8f, rng);
	int st[N];
	CHECK(!exactSliceStarts(buf.data(), nullptr, (int) buf.size(), sr, N, st), "short file: equal parts");
	CHECK(isEqualParts(st, (int) buf.size(), N), "short file: 16 equal parts");
	CHECK(ascending(st, N), "short file: starts ascending");
}

static void testDegenerate() {
	int st[N];
	for (int i = 0; i < N; i++)
		st[i] = -1;
	CHECK(!exactSliceStarts(nullptr, nullptr, 0, 48000.f, N, st), "empty input");
	for (int i = 0; i < N; i++)
		CHECK(st[i] == 0, "empty input: start %d is 0", i);

	std::vector<float> buf(4800, 0.1f);
	CHECK(!exactSliceStarts(buf.data(), nullptr, (int) buf.size(), 0.f, N, st), "sample rate 0");
	CHECK(!exactSliceStarts(buf.data(), nullptr, (int) buf.size(), std::nanf(""), N, st), "sample rate NaN");
	CHECK(!exactSliceStarts(buf.data(), nullptr, (int) buf.size(), 48000.f, 0, st), "n = 0");
	CHECK(!exactSliceStarts(buf.data(), nullptr, (int) buf.size(), 48000.f, N, nullptr), "starts null");

	int one[1] = {-1};
	CHECK(!exactSliceStarts(buf.data(), nullptr, (int) buf.size(), 48000.f, 1, one) && one[0] == 0, "n = 1: one slice from 0");
}

static void testNonFinite() {
	float sr = 48000.f;
	Lcg rng;
	std::vector<float> buf((size_t) (4.2f * sr), 0.f);
	for (int k = 0; k < N; k++)
		addClick(buf, sr, 0.1f + 0.25f * k, 0.8f, rng);
	buf[1000] = std::nanf("");
	buf[2000] = INFINITY;
	int st[N];
	exactSliceStarts(buf.data(), nullptr, (int) buf.size(), sr, N, st);
	CHECK(st[0] == 0 && ascending(st, N), "non-finite samples: still 16 valid slices");
	for (int i = 0; i < N; i++)
		CHECK(st[i] >= 0 && st[i] < (int) buf.size(), "start %d in range", i);
}

static void testKeepStrongestHelper() {
	std::vector<Transient> t = {{100, 1.f}, {200, 3.f}, {300, 2.f}, {400, 3.f}};
	keepStrongest(t, 2);
	CHECK(t.size() == 2 && t[0].pos == 200 && t[1].pos == 400, "two strongest, sorted by position");
	std::vector<Transient> u = {{100, 1.f}};
	keepStrongest(u, 5);
	CHECK(u.size() == 1, "fewer than n: unchanged");
	keepStrongest(u, -1);
	CHECK(u.empty(), "negative n: empty");
}

int main() {
	testSixteenClicks();
	testKeepsStrongest();
	testHitAtStart();
	testFewTransientsFallBack();
	testSteadyAndSilence();
	testShortFile();
	testDegenerate();
	testNonFinite();
	testKeepStrongestHelper();
	if (failures == 0)
		std::printf("All transient detection tests passed.\n");
	return failures == 0 ? 0 : 1;
}
