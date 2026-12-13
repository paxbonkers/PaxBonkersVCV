#include "plugin.hpp"
#include "dsp/BabelCard.hpp"
#include "dsp/BabelVoice.hpp"
#include "BabelLayout.hpp"
#include "dsp/WavFile.hpp"
#include "dsp/TransientDetect.hpp"
#include <map>
#include <memory>
#include <osdialog.h>
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

// Image decoding: own copy of stb_image (public domain / MIT), static so it cannot clash with Rack's copy.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#include "third_party/stb_image.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// BABEL: a 16-pad sampler whose pattern is a picture, read like a punch card.
// Stage 1 (see docs/modules/Babel-Signalvertrag.md): preset images with PREV/NEXT and SEL, read head
// (CLOCK, AXIS, DIR, INVERT), IMAGE on/off, CV for TUNE/DECAY/LEVEL, one sample per pad, POLY/MONO, stereo out,
// panel concept B, look "Korrekturbogen" (res/Babel.svg, positions in BabelLayout.hpp),
// TUNE, DECAY, LEVEL for all pads.
// Card, read head and hit rule: dsp/BabelCard.hpp. Playback: dsp/BabelVoice.hpp.

static const int MAX_SAMPLE_FRAMES = 2880000;   // 60 s at 48 kHz
static const float IMAGE_THRESHOLD = 0.5f;      // a pixel fires when it is darker than 50 % (THRESHOLD knob removed for now)

struct BabelPreset {
	std::string name;    // saved in the patch: file name without extension; own images "user:" + name
	std::string title;   // shown in the display: name without the "NN_" order prefix, "_" as spaces
	babel::Card card;
	bool user = false;   // own image (stored in the patch as its 16 x 16 grid)
};

// Two image banks (11.12., Philipp): "Presets" (the built-in images) and "Custom" (own images,
// stored in the patch). PREV/NEXT/SEL step through the active bank only. A list is never changed
// once published; switching banks or adding/removing own images publishes another one.
struct BabelImageList {
	std::vector<BabelPreset> items;
	int userCount() const {
		int n = 0;
		for (const BabelPreset& p : items)
			n += p.user ? 1 : 0;
		return n;
	}
};
struct BabelListHolder {
	std::shared_ptr<const BabelImageList> list;
};
static const int MAX_USER_IMAGES = 256;

static bool isImageFile(const std::string& path) {
	std::string ext = string::lowercase(system::getExtension(path));
	return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp";
}

// Loads a PNG/JPEG/BMP file into a card. UI thread only (file I/O).
static bool loadCardFromFile(const std::string& path, babel::Card& card) {
	int w = 0, h = 0, n = 0;
	unsigned char* data = stbi_load(path.c_str(), &w, &h, &n, 2);   // gray + alpha
	if (!data)
		return false;
	bool ok = babel::downscaleToCard(data, w, h, 2, card);
	stbi_image_free(data);
	return ok;
}

struct Babel : Module {
	enum ParamId {
		AXIS_PARAM,
		DIR_PARAM,
		INVERT_PARAM,
		VOICE_PARAM,
		THRESH_PARAM,   // removed from the panel for now (02.12.); ID kept, fixed threshold 50 %
		PREV_PARAM,
		NEXT_PARAM,
		ENUMS(PAD_PARAMS, babel::N),
		IMAGE_PARAM,
		TUNE_PARAM,     // all pads
		DECAY_PARAM,    // all pads
		LEVEL_PARAM,    // all pads
		PARAMS_LEN
	};
	enum InputId {
		CLOCK_INPUT,
		RESET_INPUT,
		THR_INPUT,      // removed from the panel for now (02.12.); ID kept
		SEL_INPUT,
		ENUMS(PAD_INPUTS, babel::N),
		AXIS_INPUT,
		DIR_INPUT,
		INVERT_INPUT,
		VOICE_INPUT,
		IMAGE_INPUT,
		TUNE_CV_INPUT,  // was V/OCT until 10.12.; same ID, same 1 V/oct scaling, so old cables keep working
		DECAY_CV_INPUT,
		LEVEL_CV_INPUT,
		INPUTS_LEN
	};
	enum OutputId {
		L_OUTPUT,
		R_OUTPUT,
		OUTPUTS_LEN
	};
	enum LightId {
		ENUMS(PAD_LIGHTS, babel::N),
		LIGHTS_LEN
	};

	// Images. The audio thread plays from `audioList`; a new list comes in through `incomingList`
	// (same hand-over as the samples), the old one goes to `retiredList` and the UI thread frees it.
	// UI and loader thread use `uiList`, the newest list, under listMutex.
	std::shared_ptr<const BabelImageList> presetList;   // built-in images, read once in the constructor
	std::mutex listMutex;
	std::shared_ptr<const BabelImageList> uiList;       // guarded by listMutex: the active bank's list
	std::shared_ptr<const BabelImageList> customList;   // guarded by listMutex: own images
	int bank = 0;                                        // guarded by listMutex: 0 Presets, 1 Custom
	int bankIndex[2] = {0, 0};                           // guarded by listMutex: position kept per bank
	std::atomic<BabelListHolder*> incomingList{nullptr};
	std::atomic<BabelListHolder*> retiredList{nullptr};
	BabelListHolder* audioList = nullptr;                // audio thread (set in the constructor)
	std::atomic<int> imageIndex{0};    // selected image (audio thread on PREV/NEXT, UI thread on patch load)
	int playIndex = 0;                 // image used for playing, taken over on the next clock
	int selIndex = -1;                 // image chosen by the SEL voltage (audio thread), -1 = none yet
	std::atomic<int> shownIndex{0};    // image shown in the display
	std::atomic<int> displayStep{-1};  // step last played, for the display (-1 = none yet)

	// Samples. Hand-over from the UI thread to the audio thread without locks:
	// UI posts into `incoming`; the audio thread takes it, puts the previous sample into `retired`
	// (only when that slot is empty) and the UI thread frees `retired`.
	std::atomic<babel::SampleData*> incoming[babel::N];
	std::atomic<babel::SampleData*> retired[babel::N];
	babel::SampleData* current[babel::N] = {};   // audio thread only

	// What each pad holds, for display, patch JSON and patch storage. Written by the loader thread,
	// read by the UI and by onSave(); always under padMutex. The audio thread never touches it.
	std::mutex padMutex;
	std::shared_ptr<babel::SampleBuffer> padBuf[babel::N];   // null = empty or missing
	std::string padPath[babel::N];               // original file
	std::string padName[babel::N];               // shown on the pad / in menus
	std::string padFile[babel::N];               // patch storage file of a missing sample (kept for the JSON)
	int padStart[babel::N] = {};                 // part of the file the pad plays
	int padEnd[babel::N] = {};                   // 0 = whole file
	std::atomic<bool> padLoading[babel::N];      // a load for this pad is queued or running
	bool sliceOnImport = false;                  // context menu: one file is sliced onto all 16 pads

	// Loader thread (11.12.): reading WAVs, transient slicing and patch restore never block the UI.
	// Jobs run in the order they were queued, so "load" and "clear" on one pad cannot overtake each other.
	struct PadEntry {
		std::string path;   // original file
		std::string file;   // copy in the patch storage directory, may be empty
		int start = 0, end = 0;
		bool used = false;
	};
	struct Job {
		enum Kind { LOAD, CLEAR, RESTORE, IMAGES } kind = LOAD;
		int pad = 0;                     // -1: no pad (IMAGES)
		std::vector<std::string> paths;  // IMAGES: files or folders
		std::string path;
		bool slice = false;
		std::vector<PadEntry> entries;   // RESTORE: one per pad
		std::string storageDir;          // RESTORE: where the copies are
	};
	std::mutex jobMutex;
	std::condition_variable jobCv;
	std::deque<Job> jobs;                // guarded by jobMutex
	bool workerStop = false;             // guarded by jobMutex
	bool added = false;                  // guarded by jobMutex: onAdd() has run
	bool restorePending = false;         // guarded by jobMutex: pads read before onAdd()
	std::vector<PadEntry> pendingEntries;
	std::thread worker;

	babel::Reader reader;
	babel::PadPlayer players[babel::N];
	float flash[babel::N] = {};
	dsp::SchmittTrigger clockTrig, resetTrig, padInTrig[babel::N];
	dsp::SchmittTrigger axisTrig, dirTrig, invertTrig, voiceTrig, imageTrig;
	dsp::BooleanTrigger prevTrig, nextTrig, padTrig[babel::N];
	dsp::ClockDivider lightDivider;
	std::atomic<bool> resetRequested{false};

	// DECAY 0..1: 10 ms .. 2 s exponential time constant; 1 = off (the sample plays out).
	static float decaySeconds(float d) {
		if (!(d < 0.999f))
			return 0.f;
		return 0.01f * std::pow(200.f, clamp(d, 0.f, 1.f));
	}

	struct DecayQuantity : ParamQuantity {
		std::string getDisplayValueString() override {
			float t = decaySeconds(getValue());
			if (t <= 0.f)
				return "full";
			return t < 1.f ? string::f("%.0f ms", t * 1000.f) : string::f("%.2f s", t);
		}
	};

	struct PadQuantity : ParamQuantity {
		std::string getLabel() override {
			Babel* m = dynamic_cast<Babel*>(module);
			int p = paramId - PAD_PARAMS;
			std::string s = "Pad " + std::to_string(p + 1);
			if (m && p >= 0 && p < babel::N) {
				std::string n = m->padLabel(p);
				s += n.empty() ? " (empty)" : ": " + n;
				if (m->padLoading[p])
					s += " (loading)";
			}
			return s;
		}
	};

	Babel() {
		config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
		configSwitch(AXIS_PARAM, 0.f, 1.f, 0.f, "Axis", {"Columns are steps", "Rows are steps"});
		configSwitch(DIR_PARAM, 0.f, 2.f, 0.f, "Direction", {"Forward", "Reverse", "Ping-pong"});
		configSwitch(INVERT_PARAM, 0.f, 1.f, 0.f, "Invert", {"Dark fires", "Light fires"});
		configSwitch(VOICE_PARAM, 0.f, 1.f, 0.f, "Voices", {"Poly: all triggered pads sound together", "Mono: only the darkest pixel per step"});
		configParam(THRESH_PARAM, 0.f, 1.f, 0.5f, "Threshold", "%", 0.f, 100.f);
		configButton(PREV_PARAM, "Previous image");
		configButton(NEXT_PARAM, "Next image");
		for (int i = 0; i < babel::N; i++) {
			configParam<PadQuantity>(PAD_PARAMS + i, 0.f, 1.f, 0.f, "Pad " + std::to_string(i + 1));
			getParamQuantity(PAD_PARAMS + i)->randomizeEnabled = false;
			incoming[i].store(nullptr);
			retired[i].store(nullptr);
			padLoading[i].store(false);
		}
		configInput(CLOCK_INPUT, "Clock");
		configInput(RESET_INPUT, "Reset");   // no jack since 03.12. (V/OCT took its place); ID kept
		configInput(THR_INPUT, "Threshold CV (10 V = 100 %)");
		configInput(SEL_INPUT, "Image select (0 V first ... 10 V last image, taken on the next clock)");
		for (int i = 0; i < babel::N; i++)
			configInput(PAD_INPUTS + i, "Pad " + std::to_string(i + 1) + " trigger");
		configInput(AXIS_INPUT, "Axis toggle (trigger)");
		configInput(DIR_INPUT, "Direction step (trigger: Forward, Reverse, Ping-pong)");
		configInput(INVERT_INPUT, "Invert toggle (trigger)");
		configInput(VOICE_INPUT, "Voices toggle (trigger: Poly / Mono)");
		configSwitch(IMAGE_PARAM, 0.f, 1.f, 1.f, "Image triggers pads", {"Off: pads only by hand and their inputs", "On"});
		configParam(TUNE_PARAM, -24.f, 24.f, 0.f, "Tune (all pads)", " semitones");
		configParam<DecayQuantity>(DECAY_PARAM, 0.f, 1.f, 1.f, "Decay (all pads)");
		configParam(LEVEL_PARAM, 0.f, 1.f, 1.f, "Level (all pads)", " dB", -10.f, 20.f);
		configInput(IMAGE_INPUT, "Image on/off toggle (trigger)");
		configInput(TUNE_CV_INPUT, "Tune CV (1 V/oct, added to Tune, all pads)");
		configInput(DECAY_CV_INPUT, "Decay CV (10 V = full range, added to Decay, all pads)");
		configInput(LEVEL_CV_INPUT, "Level CV (10 V = full range, added to Level, all pads)");
		configOutput(L_OUTPUT, "Left");
		configOutput(R_OUTPUT, "Right");
		lightDivider.setDivision(32);
		reader.reset(babel::DIR_FWD);
		loadPresets();
		uiList = presetList;
		customList = std::make_shared<BabelImageList>();
		audioList = new BabelListHolder{presetList};
		worker = std::thread([this]() { workerLoop(); });
	}

	~Babel() {
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			workerStop = true;
		}
		jobCv.notify_all();
		if (worker.joinable())
			worker.join();   // waits for a file being read at the moment
		for (int i = 0; i < babel::N; i++) {
			delete current[i];
			delete incoming[i].exchange(nullptr);
			delete retired[i].exchange(nullptr);
		}
		delete audioList;
		delete incomingList.exchange(nullptr);
		delete retiredList.exchange(nullptr);
	}

	void loadPresets() {
		std::shared_ptr<BabelImageList> l = std::make_shared<BabelImageList>();
		std::string dir = asset::plugin(pluginInstance, "res/Babel");
		std::vector<std::string> files;
		for (const std::string& f : system::getEntries(dir))
			if (isImageFile(f))
				files.push_back(f);
		std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) {
			return system::getFilename(a) < system::getFilename(b);
		});
		for (const std::string& f : files) {
			BabelPreset p;
			p.name = system::getStem(f);
			p.title = p.name;
			size_t us = p.title.find('_');
			if (us != std::string::npos && us > 0 && p.title.find_first_not_of("0123456789") == us)
				p.title = p.title.substr(us + 1);
			std::replace(p.title.begin(), p.title.end(), '_', ' ');
			if (loadCardFromFile(f, p.card))
				l->items.push_back(p);
			else
				WARN("Babel: cannot read image %s", f.c_str());
		}
		presetList = l;
	}

	// Audio thread: the list it plays from.
	int presetCount() const {
		return (int) audioList->list->items.size();
	}
	const babel::Card* card(int index) const {
		int n = presetCount();
		if (n == 0)
			return nullptr;
		return &audioList->list->items[(index % n + n) % n].card;
	}

	// UI / loader thread: the newest list.
	std::shared_ptr<const BabelImageList> images() {
		std::lock_guard<std::mutex> lock(listMutex);
		return uiList;
	}
	// Caller holds listMutex.
	void publishList(const std::shared_ptr<const BabelImageList>& l) {
		uiList = l;
		delete incomingList.exchange(new BabelListHolder{l});   // a list the audio thread never took
	}

	// Loader thread: decodes image files (folders: their images in name order) and appends them
	// as own images; the first new one is selected.
	void doAddImages(const std::vector<std::string>& paths) {
		std::vector<std::string> files;
		for (const std::string& p : paths) {
			if (system::isDirectory(p)) {
				std::vector<std::string> sub;
				for (const std::string& f : system::getEntries(p))
					if (isImageFile(f))
						sub.push_back(f);
				std::sort(sub.begin(), sub.end());
				files.insert(files.end(), sub.begin(), sub.end());
			}
			else {
				files.push_back(p);
			}
		}
		std::vector<BabelPreset> fresh;
		for (const std::string& f : files) {
			BabelPreset p;
			p.user = true;
			p.title = system::getStem(f);
			p.name = "user:" + p.title;
			if (loadCardFromFile(f, p.card)) {
				babel::binarize(p.card);   // own images: black or white only (11.12., Philipp)
				fresh.push_back(p);
			}
			else
				WARN("Babel: cannot read image %s", f.c_str());
		}
		if (fresh.empty())
			return;
		std::lock_guard<std::mutex> lock(listMutex);
		std::shared_ptr<BabelImageList> l = std::make_shared<BabelImageList>(*customList);
		int first = (int) l->items.size();
		int room = MAX_USER_IMAGES - first;
		if ((int) fresh.size() > room)
			WARN("Babel: at most %d own images, %d not added", MAX_USER_IMAGES, (int) fresh.size() - std::max(room, 0));
		for (int i = 0; i < (int) fresh.size() && i < room; i++)
			l->items.push_back(fresh[i]);
		if ((int) l->items.size() == first)
			return;
		customList = l;
		// show the new images: switch to Custom at the first new one
		bankIndex[bank] = imageIndex.load();
		bank = 1;
		publishList(customList);
		imageIndex = first;
	}

	// UI thread: switch the bank; each bank keeps its own position.
	void setBank(int b) {
		std::lock_guard<std::mutex> lock(listMutex);
		if (b == bank || b < 0 || b > 1)
			return;
		bankIndex[bank] = imageIndex.load();
		bank = b;
		publishList(b == 1 ? customList : presetList);
		imageIndex = bankIndex[b];
	}

	void bankInfo(int& b, int& presets, int& custom) {
		std::lock_guard<std::mutex> lock(listMutex);
		b = bank;
		presets = (int) presetList->items.size();
		custom = (int) customList->items.size();
	}

	// UI thread: queue image files or folders.
	void addImages(const std::vector<std::string>& paths) {
		Job job;
		job.kind = Job::IMAGES;
		job.pad = -1;
		job.paths = paths;
		enqueue(std::move(job));
	}

	// UI thread: removes own image i (checked by its name, in case the list changed meanwhile).
	// The selection stays on the same image where possible; an emptied Custom bank goes back to Presets.
	void removeUserImage(int i, const std::string& title) {
		std::lock_guard<std::mutex> lock(listMutex);
		int n = (int) customList->items.size();
		if (i < 0 || i >= n || customList->items[i].title != title)
			return;
		std::shared_ptr<BabelImageList> l = std::make_shared<BabelImageList>(*customList);
		l->items.erase(l->items.begin() + i);
		customList = l;
		int left = (int) l->items.size();
		int cur = bank == 1 ? imageIndex.load() : bankIndex[1];
		cur = ((cur % n) + n) % n;
		if (cur > i)
			cur--;
		cur = left > 0 ? std::min(cur, left - 1) : 0;
		bankIndex[1] = cur;
		if (bank == 1) {
			if (left == 0) {
				bank = 0;
				publishList(presetList);
				imageIndex = bankIndex[0];
			}
			else {
				publishList(customList);
				imageIndex = cur;
			}
		}
	}

	// UI thread: names of the own images (for the menu).
	std::vector<std::string> userTitles() {
		std::lock_guard<std::mutex> lock(listMutex);
		std::vector<std::string> t;
		for (const BabelPreset& p : customList->items)
			t.push_back(p.title);
		return t;
	}

	// UI thread: empties the Custom bank; if it was active, back to Presets.
	void removeUserImages() {
		std::lock_guard<std::mutex> lock(listMutex);
		customList = std::make_shared<BabelImageList>();
		bankIndex[1] = 0;
		if (bank == 1) {
			bank = 0;
			publishList(presetList);
			imageIndex = bankIndex[0];
		}
	}

	// UI thread: reads a WAV file. Returns null and sets err on failure.
	static std::shared_ptr<babel::SampleBuffer> readBuffer(const std::string& path, std::string& err) {
		long long fileSize = 0;
		FILE* f = std::fopen(path.c_str(), "rb");
		if (f) {
			std::fseek(f, 0, SEEK_END);
			fileSize = std::ftell(f);
			std::fclose(f);
		}
		if (fileSize <= 44) {
			err = "cannot open file";
			return nullptr;
		}
		int capacity = (int) std::min<long long>(fileSize, MAX_SAMPLE_FRAMES);
		std::vector<float> l((size_t) capacity), r((size_t) capacity);
		pbdsp::WavInfo info;
		if (!pbdsp::readWav(path, l.data(), r.data(), capacity, info) || info.frames <= 0) {
			err = info.error.empty() ? "cannot read file" : info.error;
			return nullptr;
		}
		std::shared_ptr<babel::SampleBuffer> b = std::make_shared<babel::SampleBuffer>();
		b->left.assign(l.begin(), l.begin() + info.frames);
		b->right.assign(r.begin(), r.begin() + info.frames);
		b->sampleRate = info.sampleRate;
		b->path = path;
		b->name = system::getFilename(path);
		if (info.truncated)
			WARN("Babel: %s is longer than 60 s and was shortened", path.c_str());
		return b;
	}

	// Loader thread: hands the part [start, end) of a buffer to pad p.
	void postPart(int p, const std::shared_ptr<babel::SampleBuffer>& b, int start, int end, const std::string& name) {
		int n = (int) b->left.size();
		start = clamp(start, 0, n);
		end = clamp(end, start, n);
		babel::SampleData* d = new babel::SampleData;
		d->buf = b;
		d->start = start;
		d->end = end;
		d->name = name;
		bool whole = (start == 0 && end == n);
		{
			std::lock_guard<std::mutex> lock(padMutex);
			padBuf[p] = b;
			padPath[p] = b->path;
			padName[p] = name;
			padFile[p].clear();
			padStart[p] = whole ? 0 : start;
			padEnd[p] = whole ? 0 : end;
		}
		delete incoming[p].exchange(d);   // a sample not yet taken by the audio thread is replaced
	}

	// Loader thread: empties pad p.
	void clearPad(int p) {
		{
			std::lock_guard<std::mutex> lock(padMutex);
			if (!padBuf[p] && padPath[p].empty())
				return;
			padBuf[p] = nullptr;
			padPath[p].clear();
			padName[p].clear();
			padFile[p].clear();
			padStart[p] = padEnd[p] = 0;
		}
		delete incoming[p].exchange(new babel::SampleData);
	}

	// Loader thread: reads a WAV. With slicing it is cut at its transients into 16 slices on pads
	// 1-16 (dsp/TransientDetect.hpp, fewer than 16 transients: 16 equal parts); otherwise it goes onto pad p.
	void doLoad(int p, const std::string& path, bool slice) {
		std::string err;
		std::shared_ptr<babel::SampleBuffer> b = readBuffer(path, err);
		if (!b) {
			WARN("Babel: pad %d: %s (%s)", p + 1, err.c_str(), path.c_str());
			return;
		}
		int n = (int) b->left.size();
		if (!slice) {
			postPart(p, b, 0, n, b->name);
			return;
		}
		int starts[babel::N];
		bool transients = pbdsp::exactSliceStarts(b->left.data(), b->right.data(), n, b->sampleRate, babel::N, starts);
		if (!transients)
			INFO("Babel: %s has fewer than 16 transients, cut into 16 equal parts", path.c_str());
		for (int i = 0; i < babel::N; i++) {
			int end = (i + 1 < babel::N) ? starts[i + 1] : n;
			postPart(i, b, starts[i], end, b->name + " " + std::to_string(i + 1) + "/16");
		}
	}

	// Loader thread: puts the pads of a patch back. Each sample comes from its copy in the patch
	// storage if there is one, otherwise from the original file; each source is read once.
	void doRestore(const std::vector<PadEntry>& entries, const std::string& dir) {
		std::map<std::string, std::shared_ptr<babel::SampleBuffer>> files;
		for (int i = 0; i < babel::N && i < (int) entries.size(); i++) {
			const PadEntry& e = entries[i];
			if (!e.used) {
				clearPad(i);
				continue;
			}
			std::string stored = (!e.file.empty() && !dir.empty()) ? system::join(dir, e.file) : "";
			bool fromStorage = !stored.empty() && system::isFile(stored);
			std::string src = fromStorage ? stored : e.path;
			std::shared_ptr<babel::SampleBuffer> b;
			std::string err = "file not found";
			std::map<std::string, std::shared_ptr<babel::SampleBuffer>>::iterator it = files.find(src);
			if (it != files.end()) {
				b = it->second;
			}
			else if (!src.empty()) {
				b = readBuffer(src, err);
				if (b && fromStorage) {
					// the copy stands in for the original: keep its name, remember the stored file
					std::lock_guard<std::mutex> lock(padMutex);
					if (!e.path.empty()) {
						b->path = e.path;
						b->name = system::getFilename(e.path);
					}
					b->storeName = e.file;
				}
				files[src] = b;
			}
			if (!b) {
				WARN("Babel: pad %d: %s (%s)", i + 1, err.c_str(), e.path.c_str());
				{
					std::lock_guard<std::mutex> lock(padMutex);
					padBuf[i] = nullptr;
					padPath[i] = e.path;   // keep the reference so the patch does not lose it
					padFile[i] = e.file;
					padName[i] = "missing: " + system::getFilename(e.path.empty() ? e.file : e.path);
					padStart[i] = e.start;
					padEnd[i] = e.end;
				}
				delete incoming[i].exchange(new babel::SampleData);
				continue;
			}
			int n = (int) b->left.size();
			bool slice = e.end > 0;
			if (!slice || e.end > n || e.start >= e.end) {
				if (slice)
					WARN("Babel: pad %d: slice outside %s, whole file used", i + 1, e.path.c_str());
				postPart(i, b, 0, n, b->name);
			}
			else {
				postPart(i, b, e.start, e.end, b->name + " " + std::to_string(e.start) + "-" + std::to_string(e.end));
			}
		}
	}

	void workerLoop() {
		for (;;) {
			Job job;
			{
				std::unique_lock<std::mutex> lock(jobMutex);
				jobCv.wait(lock, [this]() { return workerStop || !jobs.empty(); });
				if (workerStop)
					return;
				job = std::move(jobs.front());
				jobs.pop_front();
			}
			if (job.kind == Job::LOAD)
				doLoad(job.pad, job.path, job.slice);
			else if (job.kind == Job::CLEAR)
				clearPad(job.pad);
			else if (job.kind == Job::IMAGES)
				doAddImages(job.paths);
			else
				doRestore(job.entries, job.storageDir);
			for (int i = 0; i < babel::N; i++) {
				bool affected = (job.kind == Job::RESTORE) || (job.kind == Job::LOAD && job.slice) || i == job.pad;
				if (affected)
					padLoading[i] = false;
			}
		}
	}

	void enqueue(Job&& job) {
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			jobs.push_back(std::move(job));
		}
		jobCv.notify_one();
	}

	// UI thread: queue a WAV for pad p (with "Slice on import": for all pads). Errors go to the log.
	void loadSample(int p, const std::string& path) {
		if (p < 0 || p >= babel::N)
			return;
		Job job;
		job.kind = Job::LOAD;
		job.pad = p;
		job.path = path;
		job.slice = sliceOnImport;
		for (int i = 0; i < babel::N; i++)
			if (job.slice || i == p)
				padLoading[i] = true;
		enqueue(std::move(job));
	}

	// UI thread: queue emptying pad p.
	void clearSample(int p) {
		if (p < 0 || p >= babel::N)
			return;
		Job job;
		job.kind = Job::CLEAR;
		job.pad = p;
		enqueue(std::move(job));
	}

	std::string padLabel(int p) {
		std::lock_guard<std::mutex> lock(padMutex);
		return padName[p];
	}

	// --- Patch storage (11.12.): every sample a pad plays is copied into the patch, so a patch
	// keeps its sounds on another computer or after the original files moved. A copy is written
	// once per sample (float WAV, the frames BABEL holds) and kept while a pad uses it.

	void onAdd(const AddEvent& e) override {
		std::lock_guard<std::mutex> lock(jobMutex);
		added = true;
		if (restorePending) {
			restorePending = false;
			Job job;
			job.kind = Job::RESTORE;
			job.entries = pendingEntries;
			job.storageDir = getPatchStorageDirectory();
			pendingEntries.clear();
			jobs.push_back(std::move(job));
			jobCv.notify_one();
		}
	}

	void onSave(const SaveEvent& e) override {
		std::vector<std::shared_ptr<babel::SampleBuffer>> bufs;
		std::set<std::string> keep;
		{
			std::lock_guard<std::mutex> lock(padMutex);
			for (int i = 0; i < babel::N; i++) {
				if (padBuf[i] && std::find(bufs.begin(), bufs.end(), padBuf[i]) == bufs.end())
					bufs.push_back(padBuf[i]);
				if (!padFile[i].empty())
					keep.insert(padFile[i]);   // missing sample: keep a copy that may come back
			}
		}
		std::string dir = getPatchStorageDirectory();
		if (bufs.empty() && keep.empty() && !system::isDirectory(dir))
			return;
		dir = createPatchStorageDirectory();
		// pass 1: samples whose copy is already there
		std::vector<std::shared_ptr<babel::SampleBuffer>> toWrite;
		for (const std::shared_ptr<babel::SampleBuffer>& b : bufs) {
			std::string name;
			{
				std::lock_guard<std::mutex> lock(padMutex);
				name = b->storeName;
			}
			if (!name.empty() && system::isFile(system::join(dir, name)))
				keep.insert(name);
			else
				toWrite.push_back(b);
		}
		// pass 2: write the new ones under free names
		int k = 1;
		for (const std::shared_ptr<babel::SampleBuffer>& b : toWrite) {
			std::string name;
			do {
				char tmp[32];
				std::snprintf(tmp, sizeof(tmp), "sample_%02d.wav", k++);
				name = tmp;
			} while (keep.count(name) || system::isFile(system::join(dir, name)));   // never overwrite a copy
			std::string err;
			int n = (int) b->left.size();
			if (pbdsp::writeWavFloat(system::join(dir, name), b->left.data(), b->right.data(), n, b->sampleRate, err)) {
				std::lock_guard<std::mutex> lock(padMutex);
				b->storeName = name;
				keep.insert(name);
			}
			else {
				WARN("Babel: could not store %s in the patch: %s", b->name.c_str(), err.c_str());
			}
		}
		// copies no pad uses any more; never while samples are still being loaded (a patch restore
		// in progress would otherwise lose the files it is about to read)
		bool busy = false;
		{
			std::lock_guard<std::mutex> lock(jobMutex);
			busy = !jobs.empty() || restorePending;
		}
		for (int i = 0; i < babel::N; i++)
			busy = busy || padLoading[i];
		if (busy)
			return;
		for (const std::string& f : system::getEntries(dir)) {
			std::string fn = system::getFilename(f);
			if (fn.compare(0, 7, "sample_") == 0 && string::lowercase(system::getExtension(fn)) == ".wav" && !keep.count(fn))
				system::remove(f);
		}
	}

	// UI thread: frees samples the audio thread no longer uses.
	void freeRetired() {
		for (int i = 0; i < babel::N; i++)
			delete retired[i].exchange(nullptr);
		delete retiredList.exchange(nullptr);
	}

	void onReset(const ResetEvent& e) override {
		Module::onReset(e);
		resetRequested = true;
	}

	// The sound controls are read at each hit (knob plus CV, first channel of each CV input).
	float cvVolts(int input) {
		float v = inputs[input].getVoltage();
		return std::isfinite(v) ? v : 0.f;
	}
	// TUNE plus Tune CV (1 V = 12 semitones); sum limited to +-60 semitones.
	float tuneSemitones() {
		return clamp(params[TUNE_PARAM].getValue() + 12.f * cvVolts(TUNE_CV_INPUT), -60.f, 60.f);
	}
	// DECAY and LEVEL plus their CV (10 V = full knob travel), kept in 0..1.
	float decayAmount() {
		return clamp(params[DECAY_PARAM].getValue() + 0.1f * cvVolts(DECAY_CV_INPUT), 0.f, 1.f);
	}
	float levelAmount() {
		return clamp(params[LEVEL_PARAM].getValue() + 0.1f * cvVolts(LEVEL_CV_INPUT), 0.f, 1.f);
	}

	void triggerPad(int p, float velocity, bool mono, float sr) {
		if (mono) {
			for (int k = 0; k < babel::N; k++)
				if (k != p)
					players[k].choke(sr);
		}
		const babel::SampleData* s = current[p];
		if (s && s->frames() > 0)
			players[p].trigger(s, velocity * levelAmount(), sr, tuneSemitones(), decaySeconds(decayAmount()));
		flash[p] = std::max(flash[p], velocity);
	}

	void process(const ProcessArgs& args) override {
		const float sr = args.sampleRate;

		// Switch inputs: each trigger flips the switch (DIR steps to the next position).
		// They move the panel switch, so hand and input share one state.
		if (axisTrig.process(inputs[AXIS_INPUT].getVoltage(), 0.1f, 1.f))
			params[AXIS_PARAM].setValue(params[AXIS_PARAM].getValue() > 0.5f ? 0.f : 1.f);
		if (dirTrig.process(inputs[DIR_INPUT].getVoltage(), 0.1f, 1.f))
			params[DIR_PARAM].setValue((float) (((int) std::round(params[DIR_PARAM].getValue()) + 1) % 3));
		if (invertTrig.process(inputs[INVERT_INPUT].getVoltage(), 0.1f, 1.f))
			params[INVERT_PARAM].setValue(params[INVERT_PARAM].getValue() > 0.5f ? 0.f : 1.f);
		if (voiceTrig.process(inputs[VOICE_INPUT].getVoltage(), 0.1f, 1.f))
			params[VOICE_PARAM].setValue(params[VOICE_PARAM].getValue() > 0.5f ? 0.f : 1.f);
		if (imageTrig.process(inputs[IMAGE_INPUT].getVoltage(), 0.1f, 1.f))
			params[IMAGE_PARAM].setValue(params[IMAGE_PARAM].getValue() > 0.5f ? 0.f : 1.f);
		const bool imageOn = params[IMAGE_PARAM].getValue() > 0.5f;

		const int dir = (int) std::round(params[DIR_PARAM].getValue());
		const int axis = params[AXIS_PARAM].getValue() > 0.5f ? babel::AXIS_ROWS : babel::AXIS_COLS;
		const bool invert = params[INVERT_PARAM].getValue() > 0.5f;
		const bool mono = params[VOICE_PARAM].getValue() > 0.5f;

		// Take over newly loaded samples.
		for (int p = 0; p < babel::N; p++) {
			if (retired[p].load() != nullptr)
				continue;
			babel::SampleData* in = incoming[p].exchange(nullptr);
			if (in) {
				players[p].stopAll();   // the old data is about to be freed
				retired[p].store(current[p]);
				current[p] = in;
			}
		}

		// Take over a new image list.
		if (retiredList.load() == nullptr) {
			BabelListHolder* in = incomingList.exchange(nullptr);
			if (in) {
				retiredList.store(audioList);
				audioList = in;
			}
		}

		if (resetRequested.exchange(false)) {
			reader.reset(dir);
			displayStep = -1;
		}

		// Image selection
		int n = presetCount();
		if (n > 0) {
			int idx = imageIndex.load();
			if (prevTrig.process(params[PREV_PARAM].getValue() > 0.5f))
				imageIndex = ((idx - 1) % n + n) % n;
			if (nextTrig.process(params[NEXT_PARAM].getValue() > 0.5f))
				imageIndex = ((idx + 1) % n + n) % n;
		}

		if (resetTrig.process(inputs[RESET_INPUT].getVoltage(), 0.1f, 1.f)) {
			reader.reset(dir);
			displayStep = -1;
		}

		// SEL picks the image, PREV/NEXT then shift it as an offset.
		const bool selOn = inputs[SEL_INPUT].isConnected();
		if (!selOn)
			shownIndex = imageIndex.load();

		if (clockTrig.process(inputs[CLOCK_INPUT].getVoltage(), 0.1f, 1.f)) {
			if (selOn && n > 0) {
				selIndex = babel::selectIndex(inputs[SEL_INPUT].getVoltage(), n, selIndex);
				playIndex = ((selIndex + imageIndex.load()) % n + n) % n;
				shownIndex = playIndex;
			}
			else {
				playIndex = imageIndex.load();
			}
			int step = reader.step(dir);
			displayStep = step;
			// IMAGE off: the head keeps moving (so it stays in time), but the image fires nothing.
			const babel::Card* c = imageOn ? card(playIndex) : nullptr;
			if (c) {
				const float thr = IMAGE_THRESHOLD;
				float vel[babel::N];
				if (babel::computeHits(*c, axis, step, thr, invert, mono, vel) > 0) {
					for (int p = 0; p < babel::N; p++)
						if (vel[p] > 0.f)
							triggerPad(p, vel[p], mono, sr);
				}
			}
		}

		// Pads pressed by hand or triggered at their own input, independent of the image: full velocity
		for (int p = 0; p < babel::N; p++) {
			bool hand = padTrig[p].process(params[PAD_PARAMS + p].getValue() > 0.5f);
			bool jack = padInTrig[p].process(inputs[PAD_INPUTS + p].getVoltage(), 0.1f, 1.f);
			if (hand || jack)
				triggerPad(p, 1.f, mono, sr);
		}

		// Playback: WAV full scale 1.0 = 5 V, no limiting
		float l = 0.f, r = 0.f;
		for (int p = 0; p < babel::N; p++)
			players[p].process(sr, l, r);
		outputs[L_OUTPUT].setVoltage(5.f * l);
		outputs[R_OUTPUT].setVoltage(5.f * r);

		if (lightDivider.process()) {
			float dt = args.sampleTime * lightDivider.getDivision();
			float k = std::exp(-dt / 0.12f);
			for (int p = 0; p < babel::N; p++) {
				lights[PAD_LIGHTS + p].setBrightness(flash[p]);
				flash[p] *= k;
			}
		}
	}

	json_t* dataToJson() override {
		json_t* root = json_object();
		std::shared_ptr<const BabelImageList> custom;
		int b, presetIdx, customIdx;
		{
			std::lock_guard<std::mutex> lock(listMutex);
			custom = customList;
			b = bank;
			presetIdx = b == 0 ? imageIndex.load() : bankIndex[0];
			customIdx = b == 1 ? imageIndex.load() : bankIndex[1];
		}
		// "image": position in Presets (by file name), "customImage": position in Custom
		int np = (int) presetList->items.size();
		if (np > 0)
			json_object_set_new(root, "image", json_string(presetList->items[(presetIdx % np + np) % np].name.c_str()));
		json_object_set_new(root, "bank", json_string(b == 1 ? "custom" : "presets"));
		json_object_set_new(root, "customImage", json_integer(customIdx));
		// Own images: name and the 16 x 16 grid as 512 hex digits (row by row, 00 = black).
		json_t* user = json_array();
		for (const BabelPreset& p : custom->items) {
			std::string hex;
			hex.reserve(babel::N * babel::N * 2);
			static const char* H = "0123456789abcdef";
			for (int r = 0; r < babel::N; r++)
				for (int c = 0; c < babel::N; c++) {
					hex += H[p.card.g[r][c] >> 4];
					hex += H[p.card.g[r][c] & 15];
				}
			json_t* o = json_object();
			json_object_set_new(o, "name", json_string(p.title.c_str()));
			json_object_set_new(o, "grid", json_string(hex.c_str()));
			json_array_append_new(user, o);
		}
		json_object_set_new(root, "userImages", user);
		// Pads: null (empty) or {path, file, start, end}: original file, its copy in the patch storage
		// (empty until the patch is saved), and the slice in frames (end 0 = whole file).
		// Older patches have a plain path string or {path, start, end}; both are still read.
		json_t* pads = json_array();
		{
			std::lock_guard<std::mutex> lock(padMutex);
			for (int i = 0; i < babel::N; i++) {
				std::string file = padBuf[i] ? padBuf[i]->storeName : padFile[i];
				if (padPath[i].empty() && file.empty()) {
					json_array_append_new(pads, json_null());
					continue;
				}
				json_t* o = json_object();
				json_object_set_new(o, "path", json_string(padPath[i].c_str()));
				if (!file.empty())
					json_object_set_new(o, "file", json_string(file.c_str()));
				if (padEnd[i] > 0) {
					json_object_set_new(o, "start", json_integer(padStart[i]));
					json_object_set_new(o, "end", json_integer(padEnd[i]));
				}
				json_array_append_new(pads, o);
			}
		}
		json_object_set_new(root, "pads", pads);
		json_object_set_new(root, "sliceOnImport", json_boolean(sliceOnImport));
		return root;
	}

	void dataFromJson(json_t* root) override {
		{
			// own images come straight from the patch: no files involved
			std::shared_ptr<BabelImageList> l = std::make_shared<BabelImageList>();
			json_t* user = json_object_get(root, "userImages");
			for (int k = 0; json_is_array(user) && k < (int) json_array_size(user); k++) {
				json_t* o = json_array_get(user, k);
				json_t* nj = json_object_get(o, "name");
				json_t* gj = json_object_get(o, "grid");
				if (!json_is_string(nj) || !json_is_string(gj) || std::strlen(json_string_value(gj)) != babel::N * babel::N * 2)
					continue;
				const char* g = json_string_value(gj);
				BabelPreset p;
				p.user = true;
				p.title = json_string_value(nj);
				p.name = "user:" + p.title;
				bool ok = true;
				for (int i = 0; i < babel::N * babel::N && ok; i++) {
					int v = 0;
					for (int d = 0; d < 2; d++) {
						char ch = g[2 * i + d];
						int x = (ch >= '0' && ch <= '9') ? ch - '0' : (ch >= 'a' && ch <= 'f') ? ch - 'a' + 10 : (ch >= 'A' && ch <= 'F') ? ch - 'A' + 10 : -1;
						if (x < 0)
							ok = false;
						v = v * 16 + std::max(x, 0);
					}
					p.card.g[i / babel::N][i % babel::N] = (uint8_t) v;
				}
				if (ok && (int) l->items.size() < MAX_USER_IMAGES)
					l->items.push_back(p);
			}
			int presetIdx = 0;
			json_t* img = json_object_get(root, "image");
			if (json_is_string(img)) {
				std::string name = json_string_value(img);
				for (int i = 0; i < (int) presetList->items.size(); i++) {
					if (presetList->items[i].name == name) {
						presetIdx = i;
						break;
					}
				}
			}
			int customIdx = 0;
			json_t* ci = json_object_get(root, "customImage");
			if (json_is_integer(ci) && !l->items.empty())
				customIdx = clamp((int) json_integer_value(ci), 0, (int) l->items.size() - 1);
			json_t* bj = json_object_get(root, "bank");
			int b = (json_is_string(bj) && std::string(json_string_value(bj)) == "custom" && !l->items.empty()) ? 1 : 0;
			std::lock_guard<std::mutex> lock(listMutex);
			customList = l;
			bank = b;
			bankIndex[0] = presetIdx;
			bankIndex[1] = customIdx;
			publishList(b == 1 ? customList : presetList);
			imageIndex = bankIndex[b];
		}
		json_t* soi = json_object_get(root, "sliceOnImport");
		sliceOnImport = json_is_true(soi);
		json_t* pads = json_object_get(root, "pads");
		if (!json_is_array(pads))
			return;
		std::vector<PadEntry> entries(babel::N);
		for (int i = 0; i < babel::N && i < (int) json_array_size(pads); i++) {
			json_t* e = json_array_get(pads, i);
			PadEntry& pe = entries[i];
			if (json_is_string(e)) {
				pe.path = json_string_value(e);
			}
			else if (json_is_object(e)) {
				json_t* j = json_object_get(e, "path");
				if (json_is_string(j))
					pe.path = json_string_value(j);
				j = json_object_get(e, "file");
				if (json_is_string(j))
					pe.file = system::getFilename(json_string_value(j));   // never a path outside the storage
				pe.start = (int) json_integer_value(json_object_get(e, "start"));
				pe.end = (int) json_integer_value(json_object_get(e, "end"));
			}
			pe.used = !pe.path.empty() || !pe.file.empty();
		}
		for (int i = 0; i < babel::N; i++)
			if (entries[i].used)
				padLoading[i] = true;
		std::lock_guard<std::mutex> lock(jobMutex);
		if (added) {
			Job job;
			job.kind = Job::RESTORE;
			job.entries = entries;
			job.storageDir = getPatchStorageDirectory();
			jobs.push_back(std::move(job));
			jobCv.notify_one();
		}
		else {
			// patch load: the storage directory is known only after onAdd()
			pendingEntries = entries;
			restorePending = true;
		}
	}
};


// ---------------------------------------------------------------- Widgets
// Positions: BabelLayout.hpp, generated from tools/babel_layouts.py (concept B) together with res/Babel.svg.

// Earlier look "Korrekturbogen" (03.12.) is kept in tools/babel_themes.py.
// Look "Neon" (11.12., Philipp): black panel, holes glow acid green, read head and hits in fluo orange
static const NVGcolor BABEL_ACCENT = nvgRGB(0xff, 0x5b, 0x1f);
static const NVGcolor BABEL_HOLE_ON = nvgRGB(0xc8, 0xff, 0x3d);
static const NVGcolor BABEL_HOLE_FAINT = nvgRGB(0x3d, 0x4a, 0x1c);   // ink below the threshold
static const NVGcolor BABEL_HOLE_OFF = nvgRGB(0x1b, 0x1d, 0x18);
static const NVGcolor BABEL_CARD_TEXT = nvgRGB(0x8f, 0x9a, 0x7a);
static const NVGcolor BABEL_PAD = nvgRGB(0x23, 0x23, 0x23);
static const NVGcolor BABEL_PAD_EMPTY = nvgRGB(0x1a, 0x1a, 0x1a);
static const NVGcolor BABEL_PAD_LINE = nvgRGB(0x4a, 0x4a, 0x4a);
static const NVGcolor BABEL_PAD_NUM = nvgRGB(0xd8, 0xd8, 0xd4);
static const NVGcolor BABEL_PAD_NUM_EMPTY = nvgRGB(0x5e, 0x5e, 0x5a);

static std::shared_ptr<window::Font> babelFont() {
	// Instrument Sans SemiBold, narrow (SIL OFL, res/InstrumentSans-OFL.txt), the panel's label face
	std::shared_ptr<window::Font> font = APP->window->loadFont(asset::plugin(pluginInstance, "res/fonts/InstrumentSans-SemiBoldCond.ttf"));
	if (!font || font->handle < 0)
		font = APP->window->uiFont;
	return font;
}

// The punch card: 16 x 16 holes on the dark card of the panel, read head, info line.
// Holes that fire are light (the brighter, the darker the pixel), ink below the threshold is faint.
struct BabelDisplay : widget::Widget {
	Babel* module = nullptr;

	// Drop image files or folders on the card: they become own images (loaded in the background).
	void onPathDrop(const PathDropEvent& e) override {
		if (!module || e.paths.empty())
			return;
		module->addImages(e.paths);
		e.consume(this);
	}

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer != 1) {
			Widget::drawLayer(args, layer);
			return;
		}
		NVGcontext* vg = args.vg;
		const float cell = mm2px(BabelLayout::CELL);
		std::shared_ptr<const BabelImageList> list = module ? module->images() : nullptr;
		const babel::Card* c = nullptr;
		if (list && !list->items.empty()) {
			int ni = (int) list->items.size();
			c = &list->items[((module->shownIndex.load() % ni) + ni) % ni].card;
		}
		const float thr = IMAGE_THRESHOLD;
		const bool invert = module && module->params[Babel::INVERT_PARAM].getValue() > 0.5f;
		const bool imageOn = !module || module->params[Babel::IMAGE_PARAM].getValue() > 0.5f;
		const float inset = cell * 0.12f;
		for (int r = 0; r < babel::N; r++) {
			for (int k = 0; k < babel::N; k++) {
				uint8_t g = c ? c->g[r][k] : ((!module && (r + k) % 5 == 0) ? 0 : 255);   // empty bank: blank card
				float d = babel::darkness(g, invert);
				NVGcolor col;
				if (d > thr && imageOn)
					col = nvgTransRGBAf(BABEL_HOLE_ON, 0.35f + 0.65f * d);
				else if (d > 0.02f)
					col = BABEL_HOLE_FAINT;
				else
					col = BABEL_HOLE_OFF;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, k * cell + inset, r * cell + inset, cell - 2 * inset, cell - 2 * inset, cell * 0.15f);   // rounded pixels
				nvgFillColor(vg, col);
				nvgFill(vg);
			}
		}
		// Read head
		int step = module ? module->displayStep.load() : -1;
		if (step >= 0 && step < babel::N) {
			bool rows = module->params[Babel::AXIS_PARAM].getValue() > 0.5f;
			nvgBeginPath(vg);
			if (rows)
				nvgRect(vg, 0.4f, step * cell + 0.4f, 16 * cell - 0.8f, cell - 0.8f);
			else
				nvgRect(vg, step * cell + 0.4f, 0.4f, cell - 0.8f, 16 * cell - 0.8f);
			nvgStrokeColor(vg, BABEL_ACCENT);
			nvgStrokeWidth(vg, 1.3f);
			nvgStroke(vg);
		}
		// Info line inside the card: image name (left), mode (right)
		std::shared_ptr<window::Font> font = babelFont();
		if (font && font->handle >= 0) {
			std::string name = "1/633  A";
			std::string mode = "COLS  FWD  POLY";
			if (module) {
				int n = list ? (int) list->items.size() : 0;
				int b, np, nc;
				module->bankInfo(b, np, nc);
				std::string pre = b == 1 ? "C  " : "";   // Custom bank
				name = b == 1 ? "C  no images: drop some here" : "--";
				if (n > 0) {
					int idx = ((module->shownIndex.load() % n) + n) % n;
					name = pre + std::to_string(idx + 1) + "/" + std::to_string(n) + "  " + list->items[idx].title;
					int off = ((module->imageIndex.load() % n) + n) % n;
					if (module->inputs[Babel::SEL_INPUT].isConnected() && off != 0)
						name += "  SEL+" + std::to_string(off);
				}
				static const char* DIRS[] = {"FWD", "REV", "PING"};
				int dir = clamp((int) std::round(module->params[Babel::DIR_PARAM].getValue()), 0, 2);
				mode = std::string(module->params[Babel::AXIS_PARAM].getValue() > 0.5f ? "ROWS" : "COLS") + "  " + DIRS[dir] + "  " +
					(module->params[Babel::VOICE_PARAM].getValue() > 0.5f ? "MONO" : "POLY") +
					(invert ? "  INV" : "") + (imageOn ? "" : "  IMG OFF");
			}
			float y = mm2px(BabelLayout::FOOTER_BASELINE - BabelLayout::IMAGE_POS.y);
			nvgFontFaceId(vg, font->handle);
			nvgFontSize(vg, 8.5f);
			// Long image names are cut with an ellipsis so they never run into the mode text
			float avail = 16 * cell - 2.f - nvgTextBounds(vg, 0.f, 0.f, mode.c_str(), NULL, NULL) - 5.f;
			if (nvgTextBounds(vg, 0.f, 0.f, name.c_str(), NULL, NULL) > avail) {
				const std::string ell = "\xE2\x80\xA6";
				while (name.size() > 1 && nvgTextBounds(vg, 0.f, 0.f, (name + ell).c_str(), NULL, NULL) > avail)
					name.pop_back();
				while (!name.empty() && name.back() == ' ')
					name.pop_back();
				name += ell;
			}
			nvgFillColor(vg, BABEL_CARD_TEXT);
			nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
			nvgText(vg, 1.f, y, name.c_str(), NULL);
			nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_BASELINE);
			nvgText(vg, 16 * cell - 1.f, y, mode.c_str(), NULL);
		}
		Widget::drawLayer(args, layer);
	}
};

// A pad: momentary button, lit when it fires. Drop a WAV on it or use its context menu.
struct BabelPad : app::Switch {
	Babel* babelModule = nullptr;
	int pad = 0;

	BabelPad() {
		momentary = true;
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		bool loaded = babelModule && !babelModule->padLabel(pad).empty();
		bool loading = babelModule && babelModule->padLoading[pad];
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 3.5f);
		nvgFillColor(vg, loaded ? BABEL_PAD : BABEL_PAD_EMPTY);
		nvgFill(vg);
		nvgStrokeColor(vg, BABEL_PAD_LINE);
		nvgStrokeWidth(vg, 0.9f);
		nvgStroke(vg);
		std::shared_ptr<window::Font> font = babelFont();
		if (font && font->handle >= 0) {
			nvgFontFaceId(vg, font->handle);
			nvgFontSize(vg, 8.f);
			nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			nvgFillColor(vg, loading ? BABEL_ACCENT : (loaded ? BABEL_PAD_NUM : BABEL_PAD_NUM_EMPTY));
			nvgText(vg, box.size.x / 2, box.size.y / 2, std::to_string(pad + 1).c_str(), NULL);
		}
		ParamWidget::draw(args);
	}

	void drawLayer(const DrawArgs& args, int layer) override {
		if (layer == 1 && babelModule) {
			float b = babelModule->lights[Babel::PAD_LIGHTS + pad].getBrightness();
			if (b > 0.01f) {
				nvgBeginPath(args.vg);
				nvgRoundedRect(args.vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 3.5f);
				nvgFillColor(args.vg, nvgTransRGBAf(BABEL_ACCENT, clamp(b, 0.f, 1.f) * 0.85f));
				nvgFill(args.vg);
			}
		}
		ParamWidget::drawLayer(args, layer);
	}

	void onPathDrop(const PathDropEvent& e) override {
		if (!babelModule || e.paths.empty())
			return;
		babelModule->loadSample(pad, e.paths[0]);
		e.consume(this);
	}

	void appendContextMenu(ui::Menu* menu) override {
		if (!babelModule)
			return;
		Babel* m = babelModule;
		int p = pad;
		menu->addChild(new MenuSeparator);
		std::string label = m->padLabel(p);
		menu->addChild(createMenuLabel(m->padLoading[p] ? "Loading..." : (label.empty() ? "No sample" : label)));
		menu->addChild(createMenuItem(m->sliceOnImport ? "Load sample, slice onto all pads..." : "Load sample...", "", [=]() {
			osdialog_filters* filters = osdialog_filters_parse("WAV:wav,WAV");
			char* path = osdialog_file(OSDIALOG_OPEN, NULL, NULL, filters);
			osdialog_filters_free(filters);
			if (!path)
				return;
			std::string s = path;
			std::free(path);
			m->loadSample(p, s);
		}));
		menu->addChild(createMenuItem("Clear sample", "", [=]() { m->clearSample(p); }, label.empty()));
	}
};

struct BabelWidget : ModuleWidget {
	Babel* babelModule = nullptr;

	BabelWidget(Babel* module) {
		babelModule = module;
		setModule(module);
		setPanel(createPanel(asset::plugin(pluginInstance, "res/Babel.svg")));
		namespace L = BabelLayout;

		addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewSilver>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ScrewSilver>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		BabelDisplay* display = createWidget<BabelDisplay>(mm2px(L::IMAGE_POS));
		display->box.size = mm2px(Vec(16 * L::CELL, L::FOOTER_BASELINE - L::IMAGE_POS.y + 1.5f));
		display->module = module;
		addChild(display);

		for (int i = 0; i < babel::N; i++) {
			BabelPad* pad = createParamCentered<BabelPad>(mm2px(L::PAD[i]), module, Babel::PAD_PARAMS + i);
			pad->box.size = mm2px(Vec(L::PAD_SIZE, L::PAD_SIZE));
			pad->box.pos = mm2px(L::PAD[i]).minus(pad->box.size.div(2));
			pad->babelModule = module;
			pad->pad = i;
			addParam(pad);
			addInput(createInputCentered<PJ301MPort>(mm2px(L::PAD_IN[i]), module, Babel::PAD_INPUTS + i));
		}

		addParam(createParamCentered<TL1105>(mm2px(L::PREV), module, Babel::PREV_PARAM));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::SEL_IN), module, Babel::SEL_INPUT));
		addParam(createParamCentered<TL1105>(mm2px(L::NEXT), module, Babel::NEXT_PARAM));

		addParam(createParamCentered<CKSS>(mm2px(L::AXIS), module, Babel::AXIS_PARAM));
		addParam(createParamCentered<CKSSThree>(mm2px(L::DIR), module, Babel::DIR_PARAM));
		addParam(createParamCentered<CKSS>(mm2px(L::INV), module, Babel::INVERT_PARAM));
		addParam(createParamCentered<CKSS>(mm2px(L::VOICE), module, Babel::VOICE_PARAM));
		addParam(createParamCentered<CKSS>(mm2px(L::IMAGE), module, Babel::IMAGE_PARAM));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::AXIS_IN), module, Babel::AXIS_INPUT));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::DIR_IN), module, Babel::DIR_INPUT));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::INV_IN), module, Babel::INVERT_INPUT));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::VOICE_IN), module, Babel::VOICE_INPUT));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::IMAGE_IN), module, Babel::IMAGE_INPUT));

		addInput(createInputCentered<PJ301MPort>(mm2px(L::CLOCK), module, Babel::CLOCK_INPUT));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::TUNE_CV), module, Babel::TUNE_CV_INPUT));
		addParam(createParamCentered<RoundBlackKnob>(mm2px(L::TUNE), module, Babel::TUNE_PARAM));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::DECAY_CV), module, Babel::DECAY_CV_INPUT));
		addParam(createParamCentered<RoundBlackKnob>(mm2px(L::DECAY), module, Babel::DECAY_PARAM));
		addInput(createInputCentered<PJ301MPort>(mm2px(L::LEVEL_CV), module, Babel::LEVEL_CV_INPUT));
		addParam(createParamCentered<RoundBlackKnob>(mm2px(L::LEVEL), module, Babel::LEVEL_PARAM));
		addOutput(createOutputCentered<PJ301MPort>(mm2px(L::OUT_L), module, Babel::L_OUTPUT));
		addOutput(createOutputCentered<PJ301MPort>(mm2px(L::OUT_R), module, Babel::R_OUTPUT));
	}

	void step() override {
		if (babelModule)
			babelModule->freeRetired();
		ModuleWidget::step();
	}

	void appendContextMenu(Menu* menu) override {
		Babel* m = babelModule;
		if (!m)
			return;
		menu->addChild(new MenuSeparator);
		menu->addChild(createBoolPtrMenuItem("Slice on import", "", &m->sliceOnImport));
		menu->addChild(createMenuLabel("On: a loaded WAV is cut at its transients onto pads 1-16"));

		menu->addChild(new MenuSeparator);
		int b, np, nc;
		m->bankInfo(b, np, nc);
		menu->addChild(createMenuLabel("Image bank"));
		menu->addChild(createCheckMenuItem("Presets", std::to_string(np), [=]() { int bb, x, y; m->bankInfo(bb, x, y); return bb == 0; }, [=]() { m->setBank(0); }));
		menu->addChild(createCheckMenuItem("Custom", std::to_string(nc), [=]() { int bb, x, y; m->bankInfo(bb, x, y); return bb == 1; }, [=]() { m->setBank(1); }));
		menu->addChild(createMenuLabel("Custom: own images, stored in the patch (also: drop files or a folder on the card)"));
		menu->addChild(createMenuItem("Add image...", "", [=]() {
			osdialog_filters* filters = osdialog_filters_parse("Image:png,jpg,jpeg,bmp");
			char* path = osdialog_file(OSDIALOG_OPEN, NULL, NULL, filters);
			osdialog_filters_free(filters);
			if (!path)
				return;
			std::vector<std::string> paths = {path};
			std::free(path);
			m->addImages(paths);
		}));
		menu->addChild(createMenuItem("Add image folder...", "", [=]() {
			char* path = osdialog_file(OSDIALOG_OPEN_DIR, NULL, NULL, NULL);
			if (!path)
				return;
			std::vector<std::string> paths = {path};
			std::free(path);
			m->addImages(paths);
		}));
		if (b == 1 && nc > 0) {
			// the image shown in the display
			std::vector<std::string> titles = m->userTitles();
			int cur = ((m->shownIndex.load() % nc) + nc) % nc;
			if (cur < (int) titles.size()) {
				std::string t = titles[cur];
				menu->addChild(createMenuItem("Remove this image", t, [=]() { m->removeUserImage(cur, t); }));
			}
		}
		menu->addChild(createSubmenuItem("Remove image", "", [=](Menu* sub) {
			std::vector<std::string> titles = m->userTitles();
			for (int i = 0; i < (int) titles.size(); i++) {
				std::string t = titles[i];
				sub->addChild(createMenuItem(std::to_string(i + 1) + "  " + t, "", [=]() { m->removeUserImage(i, t); }));
			}
		}, nc == 0));
		menu->addChild(createMenuItem("Remove all own images", nc > 0 ? std::to_string(nc) : "", [=]() { m->removeUserImages(); }, nc == 0));
	}
};


Model* modelBabel = createModel<Babel, BabelWidget>("Babel");
