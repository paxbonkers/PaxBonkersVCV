# PaxBonkers – VCV Rack plugins

Modules for [VCV Rack 2](https://vcvrack.com) by [pax.bonkers](https://www.instagram.com/pax.bonkers/). All modules are open source. In Rack you find them in the Library under the brand *pax.bonkers*.

Each module has its own manual in [`docs/`](docs/) with the concept, the operation and the technical specifications.

| Module | Description | Size | Manual |
|---|---|---|---|
| [Babel](#babel) | A 16-pad sampler that reads a picture like a punch card: columns are steps, rows are pads, every black pixel fires its pad. 633 preset glyphs and your own images. | 26 HP | [docs/Babel.md](docs/Babel.md) |
| [Lottchen](#lottchen) | Two wavetable kicks, Lotte and Luise, from one sound core: a straight kick and one that falls between the beats, with choke, accent, drift and a duck output. | 18 HP | [docs/Lottchen.md](docs/Lottchen.md) |
| [Parzen FX](#parzen-fx) | Drive, distortion and bit crusher in one module, in series or switched lane by lane with a trigger, with a scope in the cable colours. | 16 HP | [docs/ParzenFX.md](docs/ParzenFX.md) |
| [Morel](#morel) | Records a moment, slices it by level and plays the slices from an 8-step sequencer, as hits or as grains. | 24 HP | [docs/Morel.md](docs/Morel.md) |
| [Zenon](#zenon) | Polymetric percussion: two 8-step tracks with their own length and destination drive a two-oscillator percussion voice. | 36 HP | [docs/Zenon.md](docs/Zenon.md) |
| [Lillebror](#lillebror) | Three drum voices (kick, snare, hi-hat) with wave morph and accent-shaped timbre. The little brother of Grids. | 16 HP | [docs/Lillebror.md](docs/Lillebror.md) |
| [Escarpo](#escarpo) | Clock swing, drift and burst. Delays and ratchets clock pulses by a CV-modulated fraction of the period. | 8 HP | [docs/Escarpo.md](docs/Escarpo.md) |

## Babel

<p align="center">
  <img src="docs/images/Babel-panel.png" alt="Babel module panel" width="390">
</p>

A sampler with 16 pads whose pattern is a picture. Babel reads a 16 x 16 image like a punch card: a read head moves one column per clock, and every black pixel fires the pad of its row. Read by rows or columns, forwards, backwards or ping-pong, or inverted. Choose from 633 glyphs of GNU Unifont (letters, music notation, I Ching hexagrams, chess, arrows and more) or drop your own images on the card. Load a sample per pad, or let Babel slice a loop at its hits onto all 16 pads. Samples and own images are stored in the patch. The name refers to the Tower of Babel: the module translates pictures into rhythm.

[Read the Babel manual](docs/Babel.md)

## Lottchen

<p align="center">
  <img src="docs/images/Lottchen-panel.png" alt="Lottchen module panel" width="327">
</p>

Two kicks from one sound core. Lotte plays the straight four-on-the-floor, Luise the second kick that falls between the beats. Each kick is a wavetable oscillator whose position moves during the hit, so the attack is bright and the tail ends close to a sine, with a phase-locked sub sine and a click on top. CHOKE keeps the two from fighting in the low end, and the DUCK output makes other parts pump on every Lotte hit. The name comes from Erich Kästner's *Das doppelte Lottchen*, about twins who look alike but are not the same.

[Read the Lottchen manual](docs/Lottchen.md)

## Parzen FX

<p align="center">
  <img src="docs/images/ParzenFX-panel.png" alt="Parzen FX module panel" width="290">
</p>

Three effects that look like three old outboard devices in one rack: DRIVE (soft saturation), DIST (hard clipping to wavefolding) and CRUSH (bit and sample-rate reduction). In SIM mode they run in series; in SEQ mode one lane is active at a time and every trigger hands the signal on to the next one, with click-free crossfades. A scope window draws both outputs in the colours of their cables. Named after the Parcae, who spin, measure and cut the thread of life.

[Read the Parzen FX manual](docs/ParzenFX.md)

## Morel

<p align="center">
  <img src="docs/images/Morel-panel.png" alt="Morel module panel" width="435">
</p>

A slice sampler after Bioy Casares' novel *The Invention of Morel*. It records a moment of stereo audio, cuts it into slices by level and plays them from an 8-step sequencer, as hits (CUT) or as a granular texture (GRAIN). Recording modes include RETRO, which keeps the last bars after they have happened. Recordings are saved with the patch, and WAV files can be loaded.

[Read the Morel manual](docs/Morel.md)

## Zenon

<p align="center">
  <img src="docs/images/Zenon-panel.png" alt="Zenon module panel" width="640">
</p>

A percussion synthesizer with a built-in step sequencer, named after Zeno's paradox of Achilles and the tortoise. Two 8-step tracks run on top of each other, each with its own length and destination, so a 5-step pitch line against a 7-step filter line repeats only after 35 steps. Every step triggers a voice with two oscillators, noise, a filter and three decay envelopes.

[Read the Zenon manual](docs/Zenon.md)

## Lillebror

<p align="center">
  <img src="docs/images/Lillebror.png" alt="Lillebror module panel" width="300">
</p>

Three drum voices for the six outputs of Mutable Instruments Grids (Topograph in Rack): kick, snare and hi-hat, each with a waveform morph and accents that change the character of a hit as well as its level. *Lillebror* is Swedish for "little brother".

[Read the Lillebror manual](docs/Lillebror.md)

## Escarpo

<p align="center">
  <img src="docs/images/Escarpo.png" alt="Escarpo module panel" width="145">
</p>

Delays every clock pulse by a fraction of the measured period and can turn each pulse into a burst. With an LFO or random CV on the delay, the clock drifts, breathes and swings against the original. Named after Fragonard's painting *L'Escarpolette*.

[Read the Escarpo manual](docs/Escarpo.md)

## Building

Requires the [VCV Rack SDK](https://vcvrack.com/manual/PluginDevelopmentTutorial) 2.x. All modules are built into one plugin.

```sh
export RACK_DIR=/path/to/Rack-SDK   # defaults to ../Rack-SDK
make
make install
```

Restart Rack afterwards.

Source layout: one `src/<Module>.cpp` per module, Rack-independent DSP in `src/dsp/`, panels in `res/`, tests in `tests/`, manuals in `docs/`.

Unit tests (no Rack needed):

```sh
mkdir -p build
c++ -std=c++11 -Isrc tests/test_swingcore.cpp -o build/test_swingcore && ./build/test_swingcore
c++ -std=c++11 -O2 -Isrc tests/test_lillebror.cpp -o build/test_lillebror && ./build/test_lillebror
c++ -std=c++11 -O2 -Isrc tests/test_zenon_sequencer.cpp -o build/test_zenon_sequencer && ./build/test_zenon_sequencer
c++ -std=c++11 -O2 -Isrc tests/test_zenon_voice.cpp -o build/test_zenon_voice && ./build/test_zenon_voice
for t in sequencer slicer player grain recorder; do c++ -std=c++11 -O2 -Isrc tests/test_morel_$t.cpp -o build/test_morel_$t && ./build/test_morel_$t; done
c++ -std=c++11 -O2 -Isrc tests/test_wav_file.cpp -o build/test_wav_file && ./build/test_wav_file build   # needs a writable temp folder
c++ -std=c++11 -O2 -Isrc tests/test_transient_detect.cpp -o build/test_transient_detect && ./build/test_transient_detect
for t in card voice; do c++ -std=c++11 -O2 -Isrc tests/test_babel_$t.cpp -o build/test_babel_$t && ./build/test_babel_$t; done
c++ -std=c++11 -O2 -Isrc tests/test_parzen_dsp.cpp -o build/test_parzen_dsp && ./build/test_parzen_dsp
c++ -std=c++11 -O2 -Isrc tests/test_lottchen_dsp.cpp -o build/test_lottchen_dsp && ./build/test_lottchen_dsp
```

## License

Source code and panels: © [pax.bonkers](https://www.instagram.com/pax.bonkers/), licensed under the [GNU General Public License v3.0 or later](LICENSE).

The Lillebror panel lettering uses outlines of the font Asimovian by Carolina Short (© The Asimovian Project Authors, SIL Open Font License 1.1, see [res/Asimovian-OFL.txt](res/Asimovian-OFL.txt)).

The Morel panel lettering uses outlines of the fonts Inter (© The Inter Project Authors, see [res/Inter-OFL.txt](res/Inter-OFL.txt)) and Barlow Condensed (© The Barlow Project Authors, see [res/BarlowCondensed-OFL.txt](res/BarlowCondensed-OFL.txt)), both under the SIL Open Font License 1.1. The Morel display uses the font Share Tech Mono that ships with VCV Rack; it is loaded from the Rack installation.

The Lottchen panel lettering uses outlines of the fonts Vampiro One (© Sorkin Type Co, Reserved Font Name "Vampiro", see [res/VampiroOne-OFL.txt](res/VampiroOne-OFL.txt)) and Barlow Condensed (© The Barlow Project Authors, see [res/BarlowCondensed-OFL.txt](res/BarlowCondensed-OFL.txt)), both under the SIL Open Font License 1.1.

The Parzen FX panel lettering uses outlines of the font Inter (© The Inter Project Authors, SIL Open Font License 1.1, see [res/Inter-OFL.txt](res/Inter-OFL.txt)). Its knobs and mode switch are drawn by this project (res/ParzenKnob*.svg, res/ParzenToggle_*.svg). The scope text uses the font Share Tech Mono that ships with VCV Rack; it is loaded from the Rack installation.

The Babel panel lettering uses outlines of the font Instrument Sans (© The Instrument Sans Project Authors, SIL Open Font License 1.1, see [res/InstrumentSans-OFL.txt](res/InstrumentSans-OFL.txt)); the module draws its display text and pad numbers with a static instance of the same font, shipped as res/fonts/InstrumentSans-SemiBoldCond.ttf. The 633 preset images in res/Babel/ are glyphs of GNU Unifont (Roman Czyborra, Paul Hardy and contributors, https://unifoundry.com/unifont/), rendered pixel for pixel at their native 16 x 16 size: fullwidth letters, digits and punctuation, music notation, I Ching hexagrams and Tai Xuan Jing tetragrams, chess, symbols, dingbats, arrows and technical signs. GNU Unifont is dual-licensed under the SIL Open Font License 1.1 and the GNU GPL 2+ with the GNU font embedding exception.

Babel decodes images with stb_image by Sean Barrett (src/third_party/stb_image.h, public domain or MIT, at your choice).

Knobs, jacks, buttons, screws and lights are drawn by VCV Rack's built-in Component Library (© VCV, CC BY-NC 4.0). Their graphics are loaded from the Rack installation and are not part of this repository.

Mutable Instruments and Grids are names of their respective owners. Lillebror is an independent project and contains no code from Grids.
