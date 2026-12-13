# Babel

<p align="center">
  <img src="images/Babel-panel.png" alt="Babel module panel" width="390">
</p>

Babel is a sampler with 16 pads whose pattern is a picture. A 16 x 16 image is read like a punch card: the columns are the steps, the rows are the pads, and every black pixel fires its pad. The name refers to the Tower of Babel and the confusion of tongues: the module translates between pictures and sound.

## Concept

A read head moves one column further on every clock pulse. In the column it stands on, each black pixel triggers the pad of its row: row 1 is pad 1 (top left), row 16 is pad 16 (bottom right). A picture becomes a 16-step pattern for 16 sounds, and changing the picture changes the pattern.

The images come in two banks. **Presets** holds 633 glyphs of the font GNU Unifont, drawn natively at 16 x 16 pixels: letters, digits and punctuation, music notation, I Ching hexagrams, chess pieces, symbols, dingbats, arrows and technical signs. **Custom** holds your own images, which you drop onto the card.

## Getting started

1. Load a WAV onto a pad: drop it on the pad or use the pad's context menu.
   For a drum loop, turn on *Slice on import* in the module's context menu first: the loop is cut at its hits into 16 slices on pads 1 to 16.
2. Patch a clock to CLOCK and take L and R to your mixer.
3. Step through the images with PREV and NEXT. The display shows the number and name of the image and the red read head.
4. Change how the image is read with AXIS, DIR and INV.

## Operation

### Image

| Control | Function |
|---|---|
| Card | Shows the image, the read head and an info line: image number and name on the left, reading mode on the right. In the Custom bank the number starts with *C*. Drop image files or a folder here to add them to the Custom bank. |
| PREV / NEXT | Previous and next image of the active bank. The new image starts on the next clock. |
| SEL | Picks the image by voltage: 0 V is the first, 10 V the last image of the active bank, taken on the next clock. With SEL patched, PREV and NEXT shift the choice by whole images; the display then shows *SEL+n*. |

### Reading

| Control / jack | Function |
|---|---|
| AXIS | COLS: columns are steps and rows are pads. ROWS: rows are steps and columns are pads. |
| DIR | Forward, reverse or ping-pong. |
| INV | Inverted, white pixels fire instead of black ones. |
| VOICE | POLY: all pads of a step sound together. MONO: one pad at a time. Only the first black pixel of a step plays (the lowest pad number), and every hit cuts off the other pads. |
| IMAGE | Off: the read head keeps moving in time, but the image fires nothing. The pads still play by hand and from their inputs. |
| Inputs below the switches | A trigger flips the switch above (DIR steps to the next position). Hand and input share one state. |
| CLOCK | Every pulse moves the read head one step. The first pulse after loading plays step 1 (16 in reverse). |

### Pads

| Control / jack | Function |
|---|---|
| Pads 1 to 16 | Click to play a pad at full level. A pad flashes when it fires. Its number turns orange while a sample is loading. |
| TRIG 1 to 16 | Trigger inputs for the pads, independent of the image. |
| Pad context menu | *Load sample…* (or *Load sample, slice onto all pads…* with Slice on import), *Clear sample*. You can also drop a WAV on the pad. |

### Sound (all pads)

| Control / jack | Function |
|---|---|
| TUNE | ±24 semitones. |
| DECAY | Fade-out of each hit, from 10 ms to 2 s. Fully clockwise, the sample plays out. |
| LEVEL | Output level. |
| CV (left of each knob) | Added to the knob. Tune CV: 1 V per octave. Decay CV and Level CV: 10 V is the full knob range. All three are read when a pad fires, so a change during a hit waits for the next one. |
| L / R | Stereo output. Mono files play on both sides. |

### Module context menu

| Item | Function |
|---|---|
| Slice on import | On: a loaded WAV is cut at its transients into exactly 16 slices on pads 1 to 16. A file with fewer clear hits is cut into 16 equal parts. If the file starts with silence, the first hit belongs to slice 1. |
| Image bank | Presets or Custom. Each bank keeps its own position. |
| Add image… / Add image folder… | Adds PNG, JPEG or BMP files to the Custom bank and switches to it. A folder adds all its images in name order. |
| Remove this image / Remove image › / Remove all own images | Removes the image on the card, one image from the list, or all own images. An empty Custom bank switches back to Presets. |

## Own images

Babel turns every image into a 16 x 16 card. The longer side of the picture fills the card and the whole picture stays visible. A landscape picture leaves white rows above and below, a portrait picture white columns at the sides. White fires nothing.

Then the picture is cut into pure black and white. The cut is chosen for each picture so that it separates the dark and the light parts best, so a pale or a dark photo still keeps its shape. If most of the card turns black and plays almost every pad, try INV.

Own images are stored in the patch as finished 16 x 16 cards. The original files are not needed afterwards. A Custom bank holds up to 256 images.

## Samples in the patch

When you save the patch, Babel copies every sample a pad plays into the patch (as 32-bit float WAV, slices of one file share one copy). A patch opened on another computer, or after the original files have moved, still has its sounds. If neither the copy nor the original can be found, the pad stays silent and shows *missing*.

Samples are loaded in the background. The interface and the audio do not wait for files.

## Technical specifications

- Triggers and clock switch high at 1 V and low at 0.1 V.
- Mono cables. Only channel 0 of each input is read.
- WAV files with 8, 16, 24 or 32-bit integer or 32 or 64-bit float samples, mono or stereo. At most 60 s at 48 kHz (2,880,000 frames); longer files are shortened. A different sample rate is compensated by the playback speed.
- A sample at full scale plays at ±5 V. The outputs are not clipped.
- Each pad has one voice. A new hit fades the previous one out within 3 ms. Every hit fades in over 0.5 ms and out over 2 ms before the end of the sample or slice.
- A pixel fires when it is darker than 50 %. The preset images and own images are black and white.

## Patch ideas

- Typewriter: SEL from a slow sequencer that spells a word. Every letter is a pattern.
- Morphing loop: slice a drum loop onto the pads, then step through the I Ching hexagrams. They are rhythms of long and broken lines.
- Melody from a picture: load 16 notes of a scale onto the pads and use music notation or arrow images with AXIS on COLS.
- Variation per hit: a random source into Decay CV and Level CV, so each hit sounds a little different.

## Known limits

- In the Presets bank, SEL steps through 633 images, about 16 mV per image. Single images are hard to reach by voltage; the Custom bank with few images is better for that.
- There is no reset input. The read head starts at the first step after loading the patch or *Initialize*.
- When the module is bypassed, the outputs are silent.
