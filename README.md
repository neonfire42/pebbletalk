# PebbleTalk

A MacinTalk-style speech synthesizer that runs entirely on a Pebble Time 2 smartwatch and talks through its speaker. No samples, no internet, no phone-side processing — just a fully algorithmic formant synthesizer streaming 8 kHz PCM, in the spirit of the 1984 Macintosh "Hello" demo.

**[Get it on the Pebble App Store](https://apps.rePebble.com/23692844dacf4630bbd80f96)**

<img src="screenshot_emery.png" width="200" alt="PebbleTalk on a Pebble Time 2">

## What it does

- Press **Select** to hear *"Hello, I am Pebble"*
- Flip to the second page and **dictate anything** — the watch speaks your words back in a charming retro robot voice
- **Up/Down** switch pages; Select stops speech mid-sentence

## How it works

Everything is synthesized on-watch in integer math (the Pebble has no FPU) and streamed to the speaker via the emery Speaker API (`speaker_stream_open` / `speaker_stream_write`, 8 kHz signed 8-bit mono).

### The synthesizer (`src/c/synth.c`)

A **windowed oscillator sync (WOS)** formant engine, the same family of trick MacinTalk-era synths used:

- A glottal-pulse oscillator (an overflowing 8-bit phase accumulator) sets the voice pitch. On every pulse, the phases of three formant oscillators — F1 sine, F2 sine, F3 rectangle — are reset to zero, which imposes a pitch-synchronous window on the formant energy.
- Formant frequencies, pitch, and amplitude are interpolated **per sample**: neighboring phonemes blend at the edges, diphthongs glide across their duration, and a hat-shaped intonation contour (rising terminal for questions) spans the sentence.
- Consonant noise comes from a 16-bit LFSR, shaped into three colors: dark (cascaded one-pole low-passes) for p/b/f, flat for k/g/sh, bright (first difference) for s/t/d. Plosives are closure-silence + a decaying, place-of-articulation-colored burst; voiced stops add a pre-voicing murmur.

### Text-to-phoneme rules

Letter-driven with a spelling-pattern table (2–4 letter patterns → up to 3 phonemes, longest match first): the usual digraphs plus `tion`→"shun", `igh`, `eigh`, `dge`, `qu`→/kw/, and friends. On top of that:

- **Magic-e**: "time" gets a real /aɪ/ diphthong, "make" /eɪ/, "bone" /oʊ/
- Soft c ("city"), word-final y as a vowel ("happy" vs "my"), silent final e, doubled-letter collapsing, silent "-ed" endings
- Numbers are expanded to words ("25" → "twenty five") using respellings the engine pronounces correctly
- Single-letter words "I" and "a" get their proper diphthong/schwa

English spelling being what it is, some words still come out delightfully wrong. This is considered a feature.

## Building

Requires the [Pebble SDK](https://developer.repebble.com/sdk/).

```bash
pebble build
pebble install --cloudpebble   # or --emulator emery
```

## Host harness

The synth core is platform-independent — `host/harness.c` compiles it with plain gcc and renders text to WAV files, which makes iterating on the voice fast (spectrograms, level checks, A/B comparisons) without touching the watch:

```bash
cd host
gcc -O2 -I../src/c -o harness harness.c ../src/c/synth.c
./harness out.wav "hello world"
```

## Project layout

```
src/c/synth.h     # engine API: prepare text, render phonemes into a sample sink
src/c/synth.c     # WOS formant engine + phoneme tables + spelling rules
src/c/main.c      # watch app: UI, dictation, PCM streaming sink
host/harness.c    # render-to-WAV harness for development
```

## License

MIT — see [LICENSE](LICENSE).
