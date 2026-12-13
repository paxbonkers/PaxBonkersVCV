#pragma once
#include <cstdint>
#include <cmath>

// Babel's punch card: a 16 x 16 grayscale image, the read head and the hit rule.
// Rack-independent and real-time safe (no allocation). Unit-tested in tests/test_babel_card.cpp.
// See docs/modules/Babel-Signalvertrag.md.

namespace babel {

static const int N = 16;   // image is N x N, there are N pads and N steps

// 0 = black (ink, triggers), 255 = white (paper).
struct Card {
	uint8_t g[N][N];   // [row][column]
	Card() {
		for (int r = 0; r < N; r++)
			for (int c = 0; c < N; c++)
				g[r][c] = 255;
	}
};

// Shrinks an image to the card by averaging all source pixels of each cell.
// src: w x h pixels with `channels` bytes each: 1 = gray, 2 = gray + alpha (composited on white).
// The aspect ratio is kept (11.12., Philipp: "einpassen"): the longer side fills the card, the
// image sits in the middle of a white square, so a wide picture leaves white rows above and below
// (they fire nothing). Cells at the image edge average image and white by area.
// Images smaller than 16 x 16 are enlarged (each cell takes the nearest source pixel).
inline bool downscaleToCard(const uint8_t* src, int w, int h, int channels, Card& out) {
	out = Card();
	if (!src || w <= 0 || h <= 0 || (channels != 1 && channels != 2))
		return false;
	const long long S = w > h ? w : h;   // side of the square the image is centred in
	const long long offX = (S - w) / 2, offY = (S - h) / 2;
	for (int r = 0; r < N; r++) {
		long long y0 = S * r / N;
		long long y1 = S * (r + 1) / N;
		if (y1 <= y0)
			y1 = y0 + 1;
		for (int c = 0; c < N; c++) {
			long long x0 = S * c / N;
			long long x1 = S * (c + 1) / N;
			if (x1 <= x0)
				x1 = x0 + 1;
			double sum = 0.0;
			long long inside = 0;
			for (long long sy = y0; sy < y1; sy++) {
				long long y = sy - offY;
				if (y < 0 || y >= h)
					continue;
				for (long long sx = x0; sx < x1; sx++) {
					long long x = sx - offX;
					if (x < 0 || x >= w)
						continue;
					const uint8_t* p = src + (y * w + x) * channels;
					double v = p[0];
					if (channels == 2) {
						double a = p[1] / 255.0;
						v = v * a + 255.0 * (1.0 - a);
					}
					sum += v;
					inside++;
				}
			}
			long long area = (y1 - y0) * (x1 - x0);
			double avg = (sum + 255.0 * (double) (area - inside)) / (double) area;   // outside the image: white
			out.g[r][c] = (uint8_t) std::lround(avg < 0.0 ? 0.0 : (avg > 255.0 ? 255.0 : avg));
		}
	}
	return true;
}

enum Axis { AXIS_COLS = 0, AXIS_ROWS = 1 };
enum Dir { DIR_FWD = 0, DIR_REV = 1, DIR_PING = 2 };

// Read head. The first clock after a reset plays the start position without moving.
// PING runs 0..15..1 without repeating the ends (30 steps per cycle).
struct Reader {
	int pos = 0;
	int pingDir = 1;
	bool fresh = true;

	static int startPos(int dir) {
		return dir == DIR_REV ? N - 1 : 0;
	}
	void reset(int dir) {
		pos = startPos(dir);
		pingDir = (dir == DIR_REV) ? -1 : 1;
		fresh = true;
	}
	// Advances by one clock and returns the step to play.
	int step(int dir) {
		if (fresh) {
			fresh = false;
			return pos;
		}
		if (dir == DIR_REV) {
			pos = (pos + N - 1) % N;
		}
		else if (dir == DIR_PING) {
			int nx = pos + pingDir;
			if (nx > N - 1) {
				pingDir = -1;
				nx = N - 2;
			}
			else if (nx < 0) {
				pingDir = 1;
				nx = 1;
			}
			pos = nx;
		}
		else {
			pos = (pos + 1) % N;
		}
		return pos;
	}
};

// Darkness 0..1 of a pixel; with invert, brightness.
inline float darkness(uint8_t g, bool invert) {
	float v = g / 255.f;
	return invert ? v : 1.f - v;
}

// The pixel that belongs to pad p on the given step.
// COLS: the step is a column, pad p reads row p. ROWS: the step is a row, pad p reads column p.
inline uint8_t pixelFor(const Card& card, int axis, int step, int pad) {
	return axis == AXIS_ROWS ? card.g[step][pad] : card.g[pad][step];
}

// Hits of one step. vel[p] > 0 means pad p fires with that velocity (= darkness, 0..1].
// A pixel fires when its darkness is above the threshold (0..1). MONO keeps only the darkest
// pixel; a tie goes to the lower pad number. Returns the number of hits.
inline int computeHits(const Card& card, int axis, int step, float threshold, bool invert, bool mono, float vel[N]) {
	if (!std::isfinite(threshold))
		threshold = 0.5f;
	threshold = threshold < 0.f ? 0.f : (threshold > 1.f ? 1.f : threshold);
	if (step < 0 || step >= N)
		step = 0;
	int hits = 0;
	int best = -1;
	float bestD = -1.f;
	for (int p = 0; p < N; p++) {
		float d = darkness(pixelFor(card, axis, step, p), invert);
		if (d > threshold) {
			vel[p] = d;
			hits++;
			if (d > bestD) {
				bestD = d;
				best = p;
			}
		}
		else {
			vel[p] = 0.f;
		}
	}
	if (mono && hits > 1) {
		for (int p = 0; p < N; p++)
			if (p != best)
				vel[p] = 0.f;
		hits = 1;
	}
	return hits;
}

// SEL input: 0..10 V spread over n images in equal ranges (0 V = first, 10 V = last),
// clamped outside. Hysteresis: a new image is taken only when the voltage leaves the current
// image's range by more than `hysteresis` (fraction of one range). Non-finite voltages keep `current`.
inline int selectIndex(float volts, int n, int current, float hysteresis = 0.1f) {
	if (n <= 1)
		return 0;
	if (current < 0 || current >= n)
		current = -1;   // no valid previous choice: no hysteresis
	if (!std::isfinite(volts))
		return current < 0 ? 0 : current;
	float v = volts < 0.f ? 0.f : (volts > 10.f ? 10.f : volts);
	float pos = v / 10.f * n;   // 0..n
	int raw = (int) pos;
	if (raw > n - 1)
		raw = n - 1;
	if (current < 0 || raw == current)
		return raw;
	if (pos > current - hysteresis && pos < current + 1 + hysteresis)
		return current;
	return raw;
}

// Own images (11.12., Philipp): only black or white, no grey. The cut is chosen per image with
// Otsu's method on the 256 cells (the split that separates dark and light best), so a pale or a dark
// photo still keeps its shape. A flat image (one grey everywhere) goes black below 128, else white.
// Returns the threshold used: cells below it become black.
inline int binarize(Card& card) {
	int hist[256] = {};
	for (int r = 0; r < N; r++)
		for (int c = 0; c < N; c++)
			hist[card.g[r][c]]++;
	const int total = N * N;
	long long sumAll = 0;
	for (int v = 0; v < 256; v++)
		sumAll += (long long) v * hist[v];
	long long sumBelow = 0;
	int countBelow = 0;
	double best = -1.0;
	int thr = -1;
	for (int t = 1; t < 256; t++) {   // class "below" = values < t
		countBelow += hist[t - 1];
		sumBelow += (long long) (t - 1) * hist[t - 1];
		int countAbove = total - countBelow;
		if (countBelow == 0 || countAbove == 0)
			continue;
		double mb = (double) sumBelow / countBelow;
		double ma = (double) (sumAll - sumBelow) / countAbove;
		double between = (double) countBelow * countAbove * (mb - ma) * (mb - ma);
		if (between > best) {
			best = between;
			thr = t;
		}
	}
	if (thr < 0)
		thr = 128;   // flat image
	for (int r = 0; r < N; r++)
		for (int c = 0; c < N; c++)
			card.g[r][c] = card.g[r][c] < thr ? 0 : 255;
	return thr;
}

} // namespace babel
