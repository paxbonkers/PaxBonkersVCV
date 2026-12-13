// Standalone tests for Babel's card, read head and hit rule (no Rack needed).
// Build & run:  c++ -std=c++11 -O2 -Wall -Isrc tests/test_babel_card.cpp -o build/test_babel_card && ./build/test_babel_card
#include "dsp/BabelCard.hpp"
#include <cstdio>
#include <vector>
#include <cstdlib>

using namespace babel;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); failures++; } } while (0)

static void testDownscale() {
	// 32 x 32 gray: left half black, right half white -> columns 0..7 black, 8..15 white.
	std::vector<uint8_t> img(32 * 32);
	for (int y = 0; y < 32; y++)
		for (int x = 0; x < 32; x++)
			img[y * 32 + x] = x < 16 ? 0 : 255;
	Card c;
	CHECK(downscaleToCard(img.data(), 32, 32, 1, c), "downscale ok");
	CHECK(c.g[5][7] == 0 && c.g[5][8] == 255, "halves: %d %d", c.g[5][7], c.g[5][8]);

	// Area average: 2 x 2 cells with one black pixel -> 191 (3 x 255 / 4 = 191.25).
	std::vector<uint8_t> chk(32 * 32, 255);
	for (int r = 0; r < 16; r++)
		for (int k = 0; k < 16; k++)
			chk[(2 * r) * 32 + 2 * k] = 0;
	downscaleToCard(chk.data(), 32, 32, 1, c);
	CHECK(c.g[3][3] == 191, "average of a 2x2 cell: %d", c.g[3][3]);

	// Alpha: transparent black counts as white, opaque black as black.
	std::vector<uint8_t> ga(16 * 16 * 2);
	for (int i = 0; i < 256; i++) {
		ga[2 * i] = 0;
		ga[2 * i + 1] = (i % 16) < 8 ? 255 : 0;
	}
	downscaleToCard(ga.data(), 16, 16, 2, c);
	CHECK(c.g[0][0] == 0 && c.g[0][15] == 255, "alpha composited on white: %d %d", c.g[0][0], c.g[0][15]);

	// 16 x 16 is taken 1:1, smaller images are enlarged.
	std::vector<uint8_t> id(256);
	for (int i = 0; i < 256; i++)
		id[i] = (uint8_t) i;
	downscaleToCard(id.data(), 16, 16, 1, c);
	CHECK(c.g[2][3] == 35 && c.g[15][15] == 255, "16x16 is 1:1");
	std::vector<uint8_t> tiny(4, 0);
	tiny[3] = 255;   // 2 x 2: bottom right white
	downscaleToCard(tiny.data(), 2, 2, 1, c);
	CHECK(c.g[0][0] == 0 && c.g[15][15] == 255 && c.g[7][7] == 0 && c.g[8][8] == 255, "2x2 enlarged");

	CHECK(!downscaleToCard(nullptr, 16, 16, 1, c), "null rejected");
	CHECK(!downscaleToCard(id.data(), 0, 16, 1, c), "zero width rejected");
	CHECK(!downscaleToCard(id.data(), 16, 16, 3, c), "3 channels rejected");
	CHECK(c.g[0][0] == 255, "rejected input leaves a white card");
}

static std::vector<int> run(Reader& rd, int dir, int n) {
	std::vector<int> v;
	for (int i = 0; i < n; i++)
		v.push_back(rd.step(dir));
	return v;
}

static void testReader() {
	Reader rd;
	rd.reset(DIR_FWD);
	std::vector<int> f = run(rd, DIR_FWD, 18);
	CHECK(f[0] == 0 && f[1] == 1 && f[15] == 15 && f[16] == 0 && f[17] == 1, "FWD 0..15 then wraps");

	rd.reset(DIR_REV);
	std::vector<int> r = run(rd, DIR_REV, 17);
	CHECK(r[0] == 15 && r[1] == 14 && r[15] == 0 && r[16] == 15, "REV starts at 15 and wraps");

	rd.reset(DIR_PING);
	std::vector<int> p = run(rd, DIR_PING, 61);
	bool ok = true;
	for (int i = 0; i < 61; i++) {
		int k = i % 30;
		int want = k <= 15 ? k : 30 - k;
		if (p[i] != want)
			ok = false;
	}
	CHECK(ok, "PING 0..15..1 without repeated ends, 30 steps per cycle");

	// Switching direction keeps the position.
	rd.reset(DIR_FWD);
	run(rd, DIR_FWD, 6);   // at 5
	CHECK(rd.step(DIR_REV) == 4, "switch FWD -> REV continues from the current step");

	// Reset: the next clock plays the start position again.
	rd.reset(DIR_FWD);
	run(rd, DIR_FWD, 3);
	rd.reset(DIR_FWD);
	CHECK(rd.step(DIR_FWD) == 0, "after reset the first clock plays step 1");
}

static void testHits() {
	Card c;   // white
	c.g[2][5] = 0;     // black: row 2, column 5
	c.g[9][5] = 128;   // mid gray: row 9, column 5
	c.g[4][5] = 0;     // black: row 4, column 5
	float v[N];

	int h = computeHits(c, AXIS_COLS, 5, 0.3f, false, false, v);
	CHECK(h == 3 && v[2] == 1.f && v[4] == 1.f && v[9] > 0.49f && v[9] < 0.5f, "COLS: pads 2, 4, 9 on column 5 (h %d)", h);
	CHECK(v[0] == 0.f && v[5] == 0.f, "white pixels do not fire");

	h = computeHits(c, AXIS_COLS, 5, 0.6f, false, false, v);
	CHECK(h == 2 && v[9] == 0.f, "threshold 60 %% drops the mid gray");

	h = computeHits(c, AXIS_COLS, 5, 1.f, false, false, v);
	CHECK(h == 0, "threshold 100 %% silences everything");

	h = computeHits(c, AXIS_COLS, 5, 0.3f, false, true, v);
	CHECK(h == 1 && v[2] == 1.f && v[4] == 0.f, "MONO: darkest wins, tie to the lower pad");

	h = computeHits(c, AXIS_ROWS, 2, 0.3f, false, false, v);
	CHECK(h == 1 && v[5] == 1.f, "ROWS: row 2 fires pad 5");

	h = computeHits(c, AXIS_COLS, 5, 0.3f, true, false, v);
	CHECK(h == 14 && v[2] == 0.f && v[0] == 1.f, "INVERT: white fires, black is silent (h %d)", h);

	h = computeHits(c, AXIS_COLS, 5, 0.f, false, false, v);
	CHECK(h == 3, "threshold 0: only non-white pixels fire");

	h = computeHits(c, AXIS_COLS, 99, 0.3f, false, false, v);
	CHECK(h == 0, "out-of-range step is clamped to step 0 (empty column)");
	h = computeHits(c, AXIS_COLS, 5, 0.f / 0.f, false, false, v);
	CHECK(h == 2 && v[9] == 0.f, "NaN threshold falls back to 50 %% (mid gray 128 stays just below)");
}

static void testSelect() {
	// 26 images: each takes 10/26 V = 0.3846 V.
	CHECK(selectIndex(0.f, 26, -1) == 0, "0 V = first image");
	CHECK(selectIndex(10.f, 26, -1) == 25, "10 V = last image");
	CHECK(selectIndex(-3.f, 26, -1) == 0 && selectIndex(12.f, 26, -1) == 25, "clamped outside 0..10 V");
	CHECK(selectIndex(5.f, 26, -1) == 13, "5 V = image 14 (index 13)");
	// Equal ranges: first and last image get the same width as the others.
	int first = 0, last = 0;
	for (int i = 0; i <= 10000; i++) {
		int k = selectIndex(i / 1000.f, 26, -1);
		if (k == 0) first++;
		if (k == 25) last++;
	}
	CHECK(std::abs(first - last) <= 2 && first > 370 && first < 400, "equal ranges at the ends (%d, %d)", first, last);
	// Hysteresis: from index 13 (5.0..5.385 V) the voltage must go 10 %% of a range past the border.
	float w = 10.f / 26.f;
	CHECK(selectIndex(13 * w - 0.05f * w, 26, 13) == 13, "just below the border keeps the image");
	CHECK(selectIndex(13 * w - 0.2f * w, 26, 13) == 12, "clearly below switches");
	CHECK(selectIndex(14 * w + 0.05f * w, 26, 13) == 13, "just above the border keeps the image");
	CHECK(selectIndex(14 * w + 0.2f * w, 26, 13) == 14, "clearly above switches");
	CHECK(selectIndex(0.f / 0.f, 26, 7) == 7 && selectIndex(0.f / 0.f, 26, -1) == 0, "NaN keeps the current image");
	CHECK(selectIndex(7.f, 1, 0) == 0 && selectIndex(7.f, 0, 0) == 0, "one or no image: index 0");
	CHECK(selectIndex(5.f, 26, 99) == 13, "invalid current is ignored");
}

static void testBinarize() {
	// Pale photo: everything between 150 and 230, a darker shape at 150..170. The cut lands between
	// the two groups, so the shape stays black and the rest white (a fixed 50 % cut would give all white).
	Card c;
	for (int r = 0; r < N; r++)
		for (int k = 0; k < N; k++)
			c.g[r][k] = (uint8_t) ((r >= 4 && r < 12 && k >= 4 && k < 12) ? 150 + (r + k) % 20 : 210 + (r * k) % 20);
	int thr = binarize(c);
	CHECK(thr >= 170 && thr <= 210, "threshold between the groups: %d", thr);   // shape 150..169, ground 210..229
	CHECK(c.g[8][8] == 0 && c.g[0][0] == 255, "shape black, ground white: %d %d", c.g[8][8], c.g[0][0]);
	int other = 0;
	for (int r = 0; r < N; r++)
		for (int k = 0; k < N; k++)
			other += (c.g[r][k] != 0 && c.g[r][k] != 255) ? 1 : 0;
	CHECK(other == 0, "only black and white (%d other)", other);

	// Flat images: one grey everywhere.
	Card d;
	for (int r = 0; r < N; r++)
		for (int k = 0; k < N; k++)
			d.g[r][k] = 100;
	binarize(d);
	CHECK(d.g[3][3] == 0, "flat dark grey -> black: %d", d.g[3][3]);
	Card e;   // default: all white
	binarize(e);
	CHECK(e.g[3][3] == 255, "flat white stays white: %d", e.g[3][3]);

	// Already black and white: unchanged.
	Card f;
	f.g[2][5] = 0;
	f.g[9][1] = 0;
	binarize(f);
	CHECK(f.g[2][5] == 0 && f.g[9][1] == 0 && f.g[0][0] == 255, "binary image unchanged");
}

static void testAspect() {
	// 32 x 16 all black (wide): fits the width, centred: rows 0-3 and 12-15 white, rows 4-11 black.
	std::vector<uint8_t> wide(32 * 16, 0);
	Card c;
	CHECK(downscaleToCard(wide.data(), 32, 16, 1, c), "wide ok");
	CHECK(c.g[3][5] == 255 && c.g[4][5] == 0 && c.g[11][5] == 0 && c.g[12][5] == 255,
	      "wide letterbox: %d %d %d %d", c.g[3][5], c.g[4][5], c.g[11][5], c.g[12][5]);
	// 16 x 32 (tall), left half black: columns 4-7 black, 8-11 white, 0-3 and 12-15 white margin.
	std::vector<uint8_t> tall(16 * 32);
	for (int y = 0; y < 32; y++)
		for (int x = 0; x < 16; x++)
			tall[y * 16 + x] = x < 8 ? 0 : 255;
	CHECK(downscaleToCard(tall.data(), 16, 32, 1, c), "tall ok");
	CHECK(c.g[7][3] == 255 && c.g[7][4] == 0 && c.g[7][7] == 0 && c.g[7][8] == 255 && c.g[7][12] == 255,
	      "tall pillarbox: %d %d %d %d %d", c.g[7][3], c.g[7][4], c.g[7][7], c.g[7][8], c.g[7][12]);
	// A circle stays round: a black disc in a 300 x 100 image covers as many rows as columns.
	std::vector<uint8_t> disc(300 * 100, 255);
	for (int y = 0; y < 100; y++)
		for (int x = 0; x < 300; x++)
			if ((x - 150) * (x - 150) + (y - 50) * (y - 50) < 40 * 40)
				disc[y * 300 + x] = 0;
	CHECK(downscaleToCard(disc.data(), 300, 100, 1, c), "disc ok");
	int rows = 0, cols = 0;
	for (int i = 0; i < N; i++) {
		bool rr = false, cc = false;
		for (int k = 0; k < N; k++) {
			rr = rr || c.g[i][k] < 128;
			cc = cc || c.g[k][i] < 128;
		}
		rows += rr ? 1 : 0;
		cols += cc ? 1 : 0;
	}
	CHECK(rows == cols && rows >= 3, "disc keeps its shape: %d rows, %d columns", rows, cols);
	// odd sizes and a 1 x 1 image do not crash and give a full card
	std::vector<uint8_t> one(1, 0);
	CHECK(downscaleToCard(one.data(), 1, 1, 1, c) && c.g[0][0] == 0 && c.g[15][15] == 0, "1 x 1 enlarged");
	std::vector<uint8_t> odd(37 * 5, 0);
	CHECK(downscaleToCard(odd.data(), 37, 5, 1, c), "37 x 5 ok");
}

int main() {
	testAspect();
	testBinarize();
	testSelect();
	testDownscale();
	testReader();
	testHits();
	if (failures == 0)
		std::printf("All Babel card tests passed.\n");
	return failures == 0 ? 0 : 1;
}
