#pragma once
#include <stdint.h>
#include <stdbool.h>

// MacSpeak-style WOS (Windowed Oscillator Sync) formant synthesizer.
// Platform-independent: emits 8 kHz signed 8-bit mono samples through
// synth_sink_sample(), which the embedder must implement.

#define SYNTH_SAMPLE_RATE 8000
#define SYNTH_MAX_TEXT    96

// Provided by the embedder: receives one 8 kHz signed 8-bit mono sample.
void synth_sink_sample(int8_t sample);

// Parse text into the internal phoneme sequence; returns phoneme count.
int synth_prepare(const char *text);

// Render the idx-th phoneme of the prepared sequence into the sink.
void synth_render_phoneme(int idx);

// Duration in ms of the idx-th prepared phoneme (for pacing timers).
int synth_phoneme_duration_ms(int idx);

// Whether the idx-th prepared phoneme is voiced (for mouth animation).
bool synth_phoneme_voiced(int idx);

// Convenience: prepare and render the whole phrase.
void synth_speak(const char *text);
