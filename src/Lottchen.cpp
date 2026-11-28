// Lottchen - two-channel wavetable kick (Lotte = A, Luise = B) with choke, accent, drift and duck output.
// After Erich Kaestner's "Das doppelte Lottchen": two twins, built alike but different.
// Signal contract: docs/modules/Lottchen-Signalvertrag.md (project). Panel positions: LottchenLayout.hpp (generated).
#include "plugin.hpp"
#include "LottchenLayout.hpp"
#include "dsp/LottchenDsp.hpp"

namespace {

const int OS = 4;      // oversampling factor for the drive stage
const int OS_Q = 8;    // resampler quality
const float LEVEL_SMOOTH_SECONDS = 0.01f;
const float ACCENT_LEVEL = 1.4f;     // +3 dB
const float ACCENT_DRIVE_DB = 6.f;
const char* const CH_NAMES[2] = {"Lotte", "Luise"};

struct OversampledDrive {
	dsp::Upsampler<OS, OS_Q> up;
	dsp::Decimator<OS, OS_Q> down;
	void reset() {
		up.reset();
		down.reset();
	}
	float process(float x, float g) {
		float buf[OS];
		up.process(x, buf);
		for (int i = 0; i < OS; i++)
			buf[i] = lottchen::driveShape(buf[i], g);
		return down.process(buf);
	}
};

// Tune knob: Hz plus the nearest note name, e.g. "55.00 Hz (A1)".
struct TuneQuantity : ParamQuantity {
	std::string getDisplayValueString() override {
		std::string s = ParamQuantity::getDisplayValueString();
		float hz = getDisplayValue();
		if (!(hz > 0.f))
			return s;
		static const char* const NOTES[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
		int midi = (int)std::round(69.f + 12.f * std::log2(hz / 440.f));
		int n = ((midi % 12) + 12) % 12;
		int octave = (int)std::floor(midi / 12.f) - 1;
		return s + " (" + NOTES[n] + std::to_string(octave) + ")";
	}
};

}  // namespace

struct Lottchen : Module {
	enum ParamId {
		TABLE_PARAM,
		POS_END_PARAM,
		POS_TIME_PARAM,
		START_PARAM,
		PITCH_TIME_PARAM,
		CURVE_PARAM,
		SUB_PARAM,
		CLICK_PARAM,
		CLICK_TONE_PARAM,
		DRIVE_PARAM,
		DRIFT_PARAM,
		DUCK_REL_PARAM,
		CHOKE_PARAM,
		TUNE_A_PARAM,
		DECAY_A_PARAM,
		POS_A_PARAM,
		LEVEL_A_PARAM,
		TUNE_B_PARAM,
		DECAY_B_PARAM,
		POS_B_PARAM,
		LEVEL_B_PARAM,
		PARAMS_LEN
	};
	enum InputId {
		TRIG_A_INPUT,
		ACC_A_INPUT,
		VOCT_A_INPUT,
		TRIG_B_INPUT,
		ACC_B_INPUT,
		VOCT_B_INPUT,
		INPUTS_LEN
	};
	enum OutputId {
		OUT_A_OUTPUT,
		OUT_B_OUTPUT,
		MIX_OUTPUT,
		DUCK_OUTPUT,
		OUTPUTS_LEN
	};
	enum LightId {
		LIGHT_A,
		LIGHT_B,
		LIGHTS_LEN
	};

	// per-channel parameter / input ids (A, B)
	static constexpr int TUNE_IDS[2] = {TUNE_A_PARAM, TUNE_B_PARAM};
	static constexpr int DECAY_IDS[2] = {DECAY_A_PARAM, DECAY_B_PARAM};
	static constexpr int POS_IDS[2] = {POS_A_PARAM, POS_B_PARAM};
	static constexpr int LEVEL_IDS[2] = {LEVEL_A_PARAM, LEVEL_B_PARAM};
	static constexpr int TRIG_IDS[2] = {TRIG_A_INPUT, TRIG_B_INPUT};
	static constexpr int ACC_IDS[2] = {ACC_A_INPUT, ACC_B_INPUT};
	static constexpr int VOCT_IDS[2] = {VOCT_A_INPUT, VOCT_B_INPUT};
	static constexpr int OUT_IDS[2] = {OUT_A_OUTPUT, OUT_B_OUTPUT};

	lottchen::Engine engine;
	OversampledDrive drive[2];
	float levelGain[2] = {1.f, 1.f};

	Lottchen() {
		config(PARAMS_LEN, INPUTS_LEN, OUTPUTS_LEN, LIGHTS_LEN);
		// Displayed value = multiplier * base^value (Rack's exponential display).
		configSwitch(TABLE_PARAM, 0.f, lottchen::NUM_TABLES - 1, 1.f, "Wavetable",
		             {"Clean", "Drive", "Fold", "FM", "Thump", "Pulse"});
		configParam(POS_END_PARAM, 0.f, 1.f, 0.f, "Position end (0 % = sine)", "%", 0.f, 100.f);
		configParam(POS_TIME_PARAM, 0.f, 1.f, std::log(15.f) / std::log(150.f), "Position time", " ms", 150.f, 2.f);
		configParam(START_PARAM, 0.f, 5.f, 2.5f, "Pitch start above the target note", " oct");
		configParam(PITCH_TIME_PARAM, 0.f, 1.f, std::log(12.5f) / std::log(100.f), "Pitch time", " ms", 100.f, 2.f);
		configParam(CURVE_PARAM, 0.f, 1.f, 0.f, "Pitch curve (exponential to linear)", "%", 0.f, 100.f);
		configParam(SUB_PARAM, 0.f, 1.f, 0.3f, "Sub (phase-locked sine)", "%", 0.f, 100.f);
		configParam(CLICK_PARAM, 0.f, 1.f, 0.4f, "Click", "%", 0.f, 100.f);
		configParam(CLICK_TONE_PARAM, 0.f, 1.f, std::log10(4.f), "Click tone", " Hz", 10.f, 1000.f);
		configParam(DRIVE_PARAM, 0.f, 24.f, 6.f, "Drive", " dB");
		configParam(DRIFT_PARAM, 0.f, 1.f, 0.f, "Drift (random variation per hit)", "%", 0.f, 100.f);
		configParam(DUCK_REL_PARAM, 0.f, 1.f, std::log(10.f) / std::log(40.f), "Duck release", " ms", 40.f, 20.f);
		configSwitch(CHOKE_PARAM, 0.f, 1.f, 1.f, "Choke", {"Free: Lotte and Luise ring independently", "Choke: each hit cuts the other channel"});
		const float tuneDefault[2] = {std::log10(55.f / 20.f), std::log10(65.406f / 20.f)};
		const float decayDefault[2] = {std::log(350.f / 30.f) / std::log(50.f), std::log(180.f / 30.f) / std::log(50.f)};
		const float posDefault[2] = {0.7f, 0.5f};
		for (int c = 0; c < 2; c++) {
			std::string n = CH_NAMES[c];
			configParam<TuneQuantity>(TUNE_IDS[c], 0.f, 1.f, tuneDefault[c], n + " tune (target note)", " Hz", 10.f, 20.f);
			configParam(DECAY_IDS[c], 0.f, 1.f, decayDefault[c], n + " decay", " ms", 50.f, 30.f);
			configParam(POS_IDS[c], 0.f, 1.f, posDefault[c], n + " position (attack brightness)", "%", 0.f, 100.f);
			configParam(LEVEL_IDS[c], -60.f, 6.f, 0.f, n + " level", " dB");
			configInput(TRIG_IDS[c], n + " trigger");
			configInput(ACC_IDS[c], n + " accent");
			configInput(VOCT_IDS[c], n + " V/oct (sampled on the trigger)");
			configOutput(OUT_IDS[c], n);
		}
		configOutput(MIX_OUTPUT, "Mix (Lotte + Luise)");
		configOutput(DUCK_OUTPUT, "Duck (10 V at rest, dips on every Lotte hit)");
		configLight(LIGHT_A, "Lotte");
		configLight(LIGHT_B, "Luise");
		(void)lottchen::bank();   // build the shared wavetables now, not on the audio thread
	}

	void onReset(const ResetEvent& e) override {
		Module::onReset(e);
		engine.reset();
		for (int c = 0; c < 2; c++) {
			drive[c].reset();
			levelGain[c] = lottchen::levelGain(params[LEVEL_IDS[c]].getValue());
		}
	}

	void process(const ProcessArgs& args) override {
		const float sr = args.sampleRate;

		lottchen::Shared sh;
		sh.table = (int)std::round(params[TABLE_PARAM].getValue());
		sh.posEnd = params[POS_END_PARAM].getValue();
		sh.posTime = 0.002f * std::pow(150.f, params[POS_TIME_PARAM].getValue());
		sh.start = params[START_PARAM].getValue();
		sh.pitchTime = 0.002f * std::pow(100.f, params[PITCH_TIME_PARAM].getValue());
		sh.curve = params[CURVE_PARAM].getValue();
		sh.sub = params[SUB_PARAM].getValue();
		sh.click = params[CLICK_PARAM].getValue();
		sh.tone = 1000.f * std::pow(10.f, params[CLICK_TONE_PARAM].getValue());
		sh.drift = params[DRIFT_PARAM].getValue();
		sh.duckRel = 0.02f * std::pow(40.f, params[DUCK_REL_PARAM].getValue());
		sh.choke = params[CHOKE_PARAM].getValue() > 0.5f;

		lottchen::ChannelParams cp[2];
		float trigV[2], accV[2], voctV[2];
		for (int c = 0; c < 2; c++) {
			cp[c].tune = 20.f * std::pow(10.f, params[TUNE_IDS[c]].getValue());
			cp[c].decay = 0.03f * std::pow(50.f, params[DECAY_IDS[c]].getValue());
			cp[c].pos = params[POS_IDS[c]].getValue();
			trigV[c] = inputs[TRIG_IDS[c]].getVoltage();
			accV[c] = inputs[ACC_IDS[c]].getVoltage();
			voctV[c] = inputs[VOCT_IDS[c]].getVoltage();
		}

		lottchen::Frame f;
		engine.process(trigV, accV, voctV, cp, sh, sr, f);

		const float driveDb = params[DRIVE_PARAM].getValue();
		const float a = clamp(args.sampleTime / LEVEL_SMOOTH_SECONDS, 0.f, 1.f);
		float y[2];
		for (int c = 0; c < 2; c++) {
			float g = lottchen::dbToGain(driveDb + (f.accent[c] ? ACCENT_DRIVE_DB : 0.f));
			float v = drive[c].process(f.sig[c], g) * (f.accent[c] ? ACCENT_LEVEL : 1.f);
			levelGain[c] += a * (lottchen::levelGain(params[LEVEL_IDS[c]].getValue()) - levelGain[c]);
			v *= levelGain[c];
			if (!std::isfinite(v)) {
				engine.resetChannel(c);
				drive[c].reset();
				v = 0.f;
			}
			y[c] = v * 5.f;
			outputs[OUT_IDS[c]].setVoltage(y[c]);
			lights[LIGHT_A + c].setBrightness(f.light[c]);
		}
		outputs[MIX_OUTPUT].setVoltage(y[0] + y[1]);
		outputs[DUCK_OUTPUT].setVoltage(f.duck);
	}
};

constexpr int Lottchen::TUNE_IDS[2];
constexpr int Lottchen::DECAY_IDS[2];
constexpr int Lottchen::POS_IDS[2];
constexpr int Lottchen::LEVEL_IDS[2];
constexpr int Lottchen::TRIG_IDS[2];
constexpr int Lottchen::ACC_IDS[2];
constexpr int Lottchen::VOCT_IDS[2];
constexpr int Lottchen::OUT_IDS[2];

// Channel lamps in the channel colours: Lotte red, Luise yellow.
struct LotteLight : GrayModuleLightWidget {
	LotteLight() { addBaseColor(nvgRGB(0xe5, 0x48, 0x4d)); }
};
struct LuiseLight : GrayModuleLightWidget {
	LuiseLight() { addBaseColor(nvgRGB(0xe8, 0xc5, 0x47)); }
};

struct LottchenWidget : ModuleWidget {
	LottchenWidget(Lottchen* module) {
		setModule(module);
		setPanel(createPanel(asset::plugin(pluginInstance, "res/Lottchen.svg")));

		addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ScrewBlack>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ScrewBlack>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		using namespace lottchenlayout;
		// core
		addParam(createParamCentered<RoundSmallBlackKnob>(TABLE_PARAM, module, Lottchen::TABLE_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(POS_END_PARAM, module, Lottchen::POS_END_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(POS_TIME_PARAM, module, Lottchen::POS_TIME_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(SUB_PARAM, module, Lottchen::SUB_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(CLICK_PARAM, module, Lottchen::CLICK_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(CLICK_TONE_PARAM, module, Lottchen::CLICK_TONE_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(START_PARAM, module, Lottchen::START_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(PITCH_TIME_PARAM, module, Lottchen::PITCH_TIME_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(CURVE_PARAM, module, Lottchen::CURVE_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(DRIVE_PARAM, module, Lottchen::DRIVE_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(DRIFT_PARAM, module, Lottchen::DRIFT_PARAM));

		// Lotte (A)
		addChild(createLightCentered<SmallLight<LotteLight>>(LIGHT_A, module, Lottchen::LIGHT_A));
		addParam(createParamCentered<RoundSmallBlackKnob>(DECAY_A_PARAM, module, Lottchen::DECAY_A_PARAM));
		addParam(createParamCentered<RoundLargeBlackKnob>(TUNE_A_PARAM, module, Lottchen::TUNE_A_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(POS_A_PARAM, module, Lottchen::POS_A_PARAM));
		addInput(createInputCentered<PJ301MPort>(TRIG_A_INPUT, module, Lottchen::TRIG_A_INPUT));
		addInput(createInputCentered<PJ301MPort>(ACC_A_INPUT, module, Lottchen::ACC_A_INPUT));
		addInput(createInputCentered<PJ301MPort>(VOCT_A_INPUT, module, Lottchen::VOCT_A_INPUT));
		addOutput(createOutputCentered<PJ301MPort>(OUT_A_OUTPUT, module, Lottchen::OUT_A_OUTPUT));
		addParam(createParamCentered<RoundSmallBlackKnob>(LEVEL_A_PARAM, module, Lottchen::LEVEL_A_PARAM));
		addParam(createParamCentered<CKSS>(CHOKE_PARAM, module, Lottchen::CHOKE_PARAM));

		// Luise (B)
		addChild(createLightCentered<SmallLight<LuiseLight>>(LIGHT_B, module, Lottchen::LIGHT_B));
		addParam(createParamCentered<RoundSmallBlackKnob>(DECAY_B_PARAM, module, Lottchen::DECAY_B_PARAM));
		addParam(createParamCentered<RoundLargeBlackKnob>(TUNE_B_PARAM, module, Lottchen::TUNE_B_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(POS_B_PARAM, module, Lottchen::POS_B_PARAM));
		addInput(createInputCentered<PJ301MPort>(TRIG_B_INPUT, module, Lottchen::TRIG_B_INPUT));
		addInput(createInputCentered<PJ301MPort>(ACC_B_INPUT, module, Lottchen::ACC_B_INPUT));
		addInput(createInputCentered<PJ301MPort>(VOCT_B_INPUT, module, Lottchen::VOCT_B_INPUT));
		addParam(createParamCentered<RoundSmallBlackKnob>(DUCK_REL_PARAM, module, Lottchen::DUCK_REL_PARAM));
		addParam(createParamCentered<RoundSmallBlackKnob>(LEVEL_B_PARAM, module, Lottchen::LEVEL_B_PARAM));
		addOutput(createOutputCentered<PJ301MPort>(OUT_B_OUTPUT, module, Lottchen::OUT_B_OUTPUT));

		// output strip
		addOutput(createOutputCentered<PJ301MPort>(DUCK_OUTPUT, module, Lottchen::DUCK_OUTPUT));
		addOutput(createOutputCentered<PJ301MPort>(MIX_OUTPUT, module, Lottchen::MIX_OUTPUT));
	}
};

Model* modelLottchen = createModel<Lottchen, LottchenWidget>("Lottchen");
