# Terrarium

A granular micro-loop effect pedal for Akai MPC standalone hardware (an insert effect, VST2, built with the MPC
Plugin SDK). Its panel follows the layout of a well-known granular looper pedal (the Hologram Microcosm): two rows
of four knobs with second functions under SHIFT, a preset selector among four families of effects, four variation
lights, a phrase looper and three footswitches. The DSP, the drawings and the emblem are original; no maker's
name or logo is on the panel.

![The panel](preview/01_panel.png)

## The effects

Eleven effects in four families, four variations (A–D) each. ACTIVITY gives more or less of what an effect does,
REPEATS how long it goes on.

| Family | Effect | What it does | A | B | C | D |
|---|---|---|---|---|---|---|
| MICRO LOOP | MOSAIC | layers of short loops at several speeds (ACTIVITY: how many) | normal and double speed | normal and half speed | all double speed | half, normal, double and quadruple |
| | SEQ | recent slices shuffled into new rhythms | random filters (ACTIVITY) | normal / half speed, a pad under it at the top of ACTIVITY | overlapping layers with filter sweeps | layers and bit crushing, a crushed sub octave at the top |
| | GLIDE | overlapping loops gliding in pitch (ACTIVITY: the rate; SHAPE: the glide's pattern) | half to normal | double to half | normal to double | both ways at once |
| GRANULES | HAZE | clouds of grains (ACTIVITY: density and spread) | stretched, diffused | many random grains | normal and double speed grains | normal and half speed grains |
| | TUNNEL | drones from cyclic micro loops of each attack (REPEATS: how long they ring) | the loop shrinks and stretches | sub octave, filter sweeps | resonant band-pass filters | the attacks shrink the loop |
| | STRUM | chains of the recent attacks (ACTIVITY: density) | the last note again and again | many copies of it, phasing | cascades of the recent notes | the same with double speed grains |
| GLITCH | BLOCKS | rearranged pieces and bursts on the attacks (ACTIVITY: variation) | rearranged, runs of recent notes | rearranged and pitch shifted | filtered, overlapping, softer | pitch shifted and crushed |
| | INTERRUPT | the dry sound interrupted by bursts (REPEATS: how often); at MIX 100% it really cuts in | rearranged pieces | pitch shifted pieces | filter sweeps and echoes | crushing, reversing, drastic speeds |
| | ARP | the recent attacks played as an arpeggio (ACTIVITY: its steps) | plain | several speeds: a pitched pattern | a random filter on each step | crushed |
| MULTIDELAY | PATTERN | delay taps in rhythmic patterns (ACTIVITY: how many taps, REPEATS: feedback) | straight | dotted | syncopated | broken |
| | WARP | delay taps, each processed | an envelope filter on each tap | a resonant band-pass on each | pitch shifted taps | taps crossfading with double speed |

FWD/REV (the light above the selector) plays the grains, loops and taps backwards.

## The controls

| Knob | | With SHIFT (F1 again) | |
|---|---|---|---|
| ACTIVITY | the effect's first macro | | |
| SHAPE | the grains' envelope: flat, swell, arch, fade (GLIDE: the glide's pattern) | MOD FREQ | pitch modulation's rate |
| FILTER | a resonant low-pass at the end; open at the top, silent at the bottom | RESONANCE | |
| MIX | dry to effect | EFFECT VOLUME | |
| TIME | SUBDIV mode: the tempo's unit, 1/4 to 8X of the MPC's beat; TEMPO mode: 40–240 BPM | LOOP SPEED | the phrase looper's speed, 1/4X to 4X |
| REPEATS | the effect's second macro | MOD DEPTH | pitch modulation, from chorus to wobble |
| SPACE | the reverb mixed in (all reverb at the top) | REVERB TIME | A bright room, B dark medium, C large hall, D ambient |
| LOOP LEVEL | the phrase looper's volume | FADE TIME | the looper's fades (0–10 s) |

- SELECT (the round light under TIME): a tap switches TIME between SUBDIV and TEMPO.
- The selector knob turns through the 44 effects and variations. The effect lights and the A–D lights can be
  touched too. The MPC's presets are the same 44, with the knobs set for each.
- The footswitches:
  - left: TAP (two taps or more set a tempo: TEMPO mode), or REC/PLAY/DUB with the looper on;
  - middle: BYPASS (the red light is on while the effect is);
  - right: HOLD (the amber light), or STOP with the looper on.
- HOLD freezes the last two units of TIME heard and plays them into the effect in a loop; the dry sound goes on.
- The PHRASE LOOPER box:
  - the big light turns the looper on;
  - PRE-FX records before the effect, so the loop goes through it;
  - LOOPER ONLY mutes the effect (modulation, reverb and filter stay);
  - BURST: one press records, the next plays, the next records anew;
  - QUANTIZE rounds a loop to whole beats of the tempo;
  - REVERSE plays the loop backwards.
  - The ring round the big light shows the loop: red recording, green playing, yellow overdubbing, white stopped.

## Pages

| Key | Page | Q-Links (four at a time) |
|---|---|---|
| F1 | PANEL | the top row of knobs, the bottom row, then the selector, variation, effect and FWD/REV |
| F1 again | SHIFT | the knobs' second functions, then the selector |
| F2 | LOOPER | REC/PLAY/DUB, STOP, UNDO OVERDUB and ERASE keys, the looper's switches; LOOP LEVEL, FADE TIME, SPEED, MIX |
| F3 | SETUP | bypass with or without trails, the looper's fades (in and out, in, out), its order (rec > play > dub or rec > dub > play) |

## Differences from the pedal

- The tempo is the MPC's, divided by TIME; TAP and TEMPO mode give Terrarium a tempo of its own.
- There are no user preset slots: save MPC presets instead. Loops are not saved with a project.
- Holds and erases are keys of the LOOPER page (a touch screen has no press-and-hold).
- No expression pedal, MIDI clock or MIDI CC map: the MPC automates every parameter.
- Mono or stereo input and input level are the MPC's.

## Building and testing

```
python3 tools/build.py      # the native build, the parameter check, the skin, the MPC builds, the validator
sh tests/run.sh             # every program, the looper, hold, tap, bypass, a project, 44.1 and 48 kHz
```

`tools/make_skin.py` draws the pages. `tests/params.lock` keeps the parameters' numbers: new parameters go at the end.

## Licence

GPL-3.0-only. Copyright (C) 2026 Stephane Schmitz.
