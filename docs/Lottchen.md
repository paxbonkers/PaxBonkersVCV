# Lottchen

<p align="center">
  <img src="images/Lottchen-panel.png" alt="Lottchen module panel" width="327">
</p>

Lottchen is a kick module with two channels that share one sound core. Lotte plays the straight four-on-the-floor kick, Luise the second kick that falls between the beats. The name comes from Erich Kästner's *Das doppelte Lottchen* (1949), the story of two twins who look alike but are not the same.

## Concept

Each kick is a wavetable oscillator with a pitch envelope, a phase-locked sine underneath and a short click on top. A second envelope moves the wavetable position during every hit, so the attack starts bright and the tail ends close to a sine.

Lotte and Luise share the wavetable, the pitch envelope, sub, click, drive and drift. Each channel has its own trigger, accent and V/oct input, and its own tune, decay, start position and level.

## Getting started

1. Patch a clock or sequencer gate to Lotte TRIG and a second, offset rhythm to Luise TRIG.
2. Take MIX to your mixer, or use the two OUT jacks separately.
3. Set TUNE for each channel. The tooltip shows the frequency and the nearest note.
4. Turn up POS for a brighter attack, and set DECAY for the length of each kick.

## Operation

### Core (both channels)

| Control | Function |
|---|---|
| TABLE | Wavetable: Clean, Drive, Fold, FM, Thump or Pulse. Frame 0 of every table is a sine. |
| POS END | Position the wavetable moves to during a hit (0 % is the sine). |
| POS TIME | How fast the position moves from POS to POS END. |
| SUB | Level of a pure sine that runs phase-locked with the wavetable. |
| CLICK / TONE | Level and filter frequency of the noise click at the start of each hit. |
| START | How far above the target note the pitch starts, in octaves. |
| P.TIME | How fast the pitch falls to the target note. |
| CURVE | Shape of the pitch fall, from exponential to linear. |
| DRIVE | Soft saturation after body and click, oversampled. |
| DRIFT | Small random changes to pitch, decay and position on every hit. |

### Channels (Lotte and Luise)

| Control | Function |
|---|---|
| TUNE | Target note of the kick, 20 to 200 Hz. |
| DECAY | Time to fall to −60 dB. |
| POS | Wavetable position at the start of a hit. |
| LEVEL | Output level of the channel. |
| TRIG | Starts a hit. |
| ACC | Accent. A high signal at the trigger, or up to 1 ms after it, makes the hit louder, adds drive and adds click. |
| V/OCT | Transposes the target note. It is read when the trigger arrives, so a change during a hit waits for the next one. |

### Global

| Control / jack | Function |
|---|---|
| CHOKE / FREE | In CHOKE, a hit on one channel fades out the other within 2 ms. In FREE, both ring on their own. |
| DUCK REL | How fast the duck signal recovers. |
| DUCK | Sits at 10 V, drops to 0 V on every Lotte hit and comes back at the speed set by DUCK REL. Patch it to a VCA to make other parts pump. |
| MIX | Lotte plus Luise. |

The lamps next to *lotte* and *luise* follow the level of each channel.

## Technical specifications

- Mono per channel. Only channel 0 of each input is read.
- Triggers switch high at 1 V and low at 0.1 V. Accent counts as high from 1 V.
- V/oct is 1 V per octave and is added to TUNE. The target note is limited to 15 to 400 Hz.
- Wavetables: 6 tables with 16 frames of 2048 samples each, band-limited per octave and built once when the plugin loads.
- A normal hit peaks at about ±5 V, an accented hit higher. The outputs are not clipped. MIX is the plain sum and can go above ±10 V in FREE mode.

## Patch ideas

- Two against four: Lotte on every quarter note, Luise on a Euclidean rhythm with 3 of 8 steps. Leave CHOKE on so the low end stays clean.
- Pumping pads: patch DUCK to the CV input of a VCA in front of a pad or bass, and set DUCK REL to about the length of a beat.
- Bass line from the kick: a sequencer into Luise V/OCT, a short DECAY and little SUB.

## Known limits

- When the module is bypassed, Rack sets all outputs to 0 V. A VCA controlled by DUCK then goes silent instead of open.
- The defaults are starting values and are still being tuned by ear.
