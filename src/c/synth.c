#include "synth.h"
#include <stddef.h>

#define MAX_WORDS   12
#define SAMPLE_RATE SYNTH_SAMPLE_RATE
#define MAX_TEXT    SYNTH_MAX_TEXT

// ── Sine table (256 entries, int8_t, full cycle) ───────────────────────────
// sin(2π * i / 256) * 127, rounded
static const int8_t SINE[256] = {
      0,   3,   6,   9,  12,  15,  18,  21,  24,  28,  31,  34,  37,  40,  43,  46,
     49,  51,  54,  57,  60,  63,  65,  68,  71,  73,  76,  78,  81,  83,  85,  88,
     90,  92,  94,  96,  98, 100, 102, 104, 106, 107, 109, 111, 112, 113, 115, 116,
    117, 118, 120, 121, 122, 122, 123, 124, 125, 125, 126, 126, 126, 127, 127, 127,
    127, 127, 127, 127, 126, 126, 126, 125, 125, 124, 123, 122, 122, 121, 120, 118,
    117, 116, 115, 113, 112, 111, 109, 107, 106, 104, 102, 100,  98,  96,  94,  92,
     90,  88,  85,  83,  81,  78,  76,  73,  71,  68,  65,  63,  60,  57,  54,  51,
     49,  46,  43,  40,  37,  34,  31,  28,  24,  21,  18,  15,  12,   9,   6,   3,
      0,  -3,  -6,  -9, -12, -15, -18, -21, -24, -28, -31, -34, -37, -40, -43, -46,
    -49, -51, -54, -57, -60, -63, -65, -68, -71, -73, -76, -78, -81, -83, -85, -88,
    -90, -92, -94, -96, -98,-100,-102,-104,-106,-107,-109,-111,-112,-113,-115,-116,
   -117,-118,-120,-121,-122,-122,-123,-124,-125,-125,-126,-126,-126,-127,-127,-127,
   -127,-127,-127,-127,-126,-126,-126,-125,-125,-124,-123,-122,-122,-121,-120,-118,
   -117,-116,-115,-113,-112,-111,-109,-107,-106,-104,-102,-100, -98, -96, -94, -92,
    -90, -88, -85, -83, -81, -78, -76, -73, -71, -68, -65, -63, -60, -57, -54, -51,
    -49, -46, -43, -40, -37, -34, -31, -28, -24, -21, -18, -15, -12,  -9,  -6,  -3
};

// ── Phoneme types ──────────────────────────────────────────────────────────
#define PH_VOICED  0  // vowels, nasals, liquids, glides — WOS three-oscillator
#define PH_FRIC    1  // fricatives — LFSR noise burst
#define PH_STOP    2  // plosives — (murmur +) silence + noise burst
#define PH_SILENCE 3
#define PH_VFRIC   4  // voiced fricative: WOS buzz + filtered noise
                      // f1/f2=voicing Hz, a1=voice amp, a2=noise amp, a3=filter strength

// ── Phoneme descriptor ─────────────────────────────────────────────────────
// PH_VOICED: F1/F2/F3 in Hz; a1/a2/a3 = formant amplitudes (0-8, sum≤16)
// PH_FRIC:   a1 = noise color (0 dark, 1 flat, 2 bright), a2 = peak amp (0-8)
// PH_STOP:   a1 = burst noise color, a2 = burst peak amp (0-8)
// PH_VFRIC:  a1 = voice amp, a2 = noise amp, a3 = noise color
// pit_midi = fundamental pitch (MIDI note), dur = duration in ms
typedef struct {
    uint8_t  type;
    uint16_t f1, f2, f3;   // formant frequencies in Hz
    uint8_t  a1, a2, a3;   // formant amplitudes
    uint8_t  pit_midi;     // glottal fundamental (MIDI note)
    uint16_t dur;          // duration in ms
    bool     voiced;       // for PH_STOP: true = add pre-voicing murmur
    uint16_t g1, g2, g3;   // diphthong glide targets in Hz (0 = static formants)
} Phoneme;

// ── Hz to 8-bit phase delta ────────────────────────────────────────────────
// delta = (f_hz * 256 + SAMPLE_RATE/2) / SAMPLE_RATE
// At 8kHz, 1 Hz = 0.032 delta; range: 0-255
static uint8_t prv_hz_delta(int hz) {
    int d = (hz * 256 + SAMPLE_RATE / 2) / SAMPLE_RATE;
    if (d < 1)   d = 1;
    if (d > 255) d = 255;
    return (uint8_t)d;
}

// ── MIDI note to Hz (integer, good enough for vocal range) ─────────────────
// A4=69=440Hz; approximate integer table for MIDI 36-84
static const uint16_t MIDI_HZ[49] = {
     65,  69,  73,  78,  82,  87,  92,  98, 104, 110, 117, 123, // 36-47
    131, 139, 147, 156, 165, 175, 185, 196, 208, 220, 233, 247, // 48-59
    262, 277, 294, 311, 330, 349, 370, 392, 415, 440, 466, 494, // 60-71
    523, 554, 587, 622, 659, 698, 740, 784, 831, 880, 932, 988, // 72-83
   1047                                                           // 84
};
#define MIDI_HZ_BASE 36

static int prv_midi_hz(int midi) {
    if (midi < MIDI_HZ_BASE) midi = MIDI_HZ_BASE;
    if (midi > MIDI_HZ_BASE + 48) midi = MIDI_HZ_BASE + 48;
    return (int)MIDI_HZ[midi - MIDI_HZ_BASE];
}

// ── Phoneme table [a..z] ───────────────────────────────────────────────────
// Formant values from Peterson & Barney / Klatt reference data, rounded to
// nearest 10 Hz and trimmed to Pebble's 4kHz Nyquist ceiling.
// F3 capped at 3500 Hz (delta=112) to keep it below Nyquist with headroom.
// pit_midi: typical male speaker fundamental (~100-120 Hz = MIDI 43-47).
static const Phoneme LETTERS[26] = {
    // a  /æ/ as in "cat"
    {PH_VOICED,  730, 1090, 2440, 6, 5, 2, 45, 130, false, 0, 0, 0},
    // b  /b/ voiced bilabial stop
    {PH_STOP,    350,  700, 2400, 0, 4, 0, 45,  80, true,  0, 0, 0},
    // c  /k/ unvoiced velar stop
    {PH_STOP,    300,  800, 2500, 1, 6, 0, 45,  72, false, 0, 0, 0},
    // d  /d/ voiced alveolar stop
    {PH_STOP,    300,  800, 2800, 2, 5, 0, 45,  72, true,  0, 0, 0},
    // e  /ɛ/ as in "bed"
    {PH_VOICED,  530,  1760, 2820, 6, 5, 2, 46, 118, false, 0, 0, 0},
    // f  /f/ labiodental fricative
    {PH_FRIC,      0,    0,    0, 0, 4, 0,  0,  82, false, 0, 0, 0},
    // g  /ɡ/ voiced velar stop
    {PH_STOP,    260,  700, 2800, 1, 4, 0, 45,  75, true,  0, 0, 0},
    // h  /h/ glottal — soft flat aspiration noise
    {PH_FRIC,      0,    0,    0, 0, 2, 0,  0,  50, false, 0, 0, 0},
    // i  /ɪ/ as in "bit"
    {PH_VOICED,  390, 1990, 2550, 5, 6, 2, 47, 108, false, 0, 0, 0},
    // j  /dʒ/ voiced affricate (stop + fric blend — treat as stop)
    {PH_STOP,    300,  800, 2800, 1, 5, 0, 45,  90, true,  0, 0, 0},
    // k  /k/ unvoiced velar stop
    {PH_STOP,    300,  800, 2500, 1, 6, 0, 45,  68, false, 0, 0, 0},
    // l  /l/ lateral liquid
    {PH_VOICED,  360, 1030, 2880, 6, 4, 2, 44,  92, false, 0, 0, 0},
    // m  /m/ bilabial nasal
    {PH_VOICED,  280,  900, 2200, 7, 3, 1, 43, 105, false, 0, 0, 0},
    // n  /n/ alveolar nasal
    {PH_VOICED,  280, 1700, 2600, 7, 3, 1, 44,  95, false, 0, 0, 0},
    // o  /ɔ/ as in "caught"
    {PH_VOICED,  570,  840, 2410, 7, 4, 2, 44, 128, false, 0, 0, 0},
    // p  /p/ unvoiced bilabial stop
    {PH_STOP,    300,  700, 2400, 0, 5, 0, 45,  68, false, 0, 0, 0},
    // q  /k/ (treat same as k)
    {PH_STOP,    300,  800, 2500, 1, 6, 0, 45,  68, false, 0, 0, 0},
    // r  /r/ rhotic approximant
    {PH_VOICED,  490,  800, 1690, 6, 5, 2, 44, 100, false, 0, 0, 0},
    // s  /s/ alveolar sibilant — strong high-pass
    {PH_FRIC,      0,    0,    0, 2, 8, 0,  0,  88, false, 0, 0, 0},
    // t  /t/ unvoiced alveolar stop
    {PH_STOP,    300,  700, 2800, 2, 6, 0, 45,  62, false, 0, 0, 0},
    // u  /ʊ/ as in "book"
    {PH_VOICED,  440,  960, 2300, 7, 4, 1, 44, 112, false, 0, 0, 0},
    // v  /v/ voiced labiodental fricative: low buzz + flat noise
    {PH_VFRIC,   300,  700,    0, 4, 5, 0, 44,  78, false, 0, 0, 0},
    // w  /w/ labio-velar glide
    {PH_VOICED,  300,  610, 2200, 6, 5, 2, 43,  80, false, 0, 0, 0},
    // x  /ks/ — sibilant fric, strong high-pass
    {PH_FRIC,      0,    0,    0, 2, 8, 0,  0,  78, false, 0, 0, 0},
    // y  /j/ palatal glide
    {PH_VOICED,  280, 2250, 3100, 5, 6, 2, 46,  72, false, 0, 0, 0},
    // z  /z/ voiced sibilant: alveolar buzz + strong HP noise
    {PH_VFRIC,   300, 1700,    0, 3, 5, 2, 44,  82, false, 0, 0, 0},
};

// ── Named phonemes for pattern outputs ─────────────────────────────────────
#define L(ch) (&LETTERS[(ch) - 'a'])

static const Phoneme P_SH    = {PH_FRIC,      0,    0,    0, 1, 7, 0,  0,  92, false, 0, 0, 0};
static const Phoneme P_CH    = {PH_STOP,    300,  800, 2800, 1, 6, 0, 45,  95, false, 0, 0, 0};
static const Phoneme P_THF   = {PH_FRIC,      0,    0,    0, 0, 3, 0,  0,  88, false, 0, 0, 0};
static const Phoneme P_NG    = {PH_VOICED,  280,  800, 2200, 7, 3, 1, 43,  95, false, 0, 0, 0};
static const Phoneme P_EE    = {PH_VOICED,  270, 2290, 3010, 5, 7, 2, 48, 135, false, 0, 0, 0};
// word-final y: short /iː/ ("happy")
static const Phoneme P_IY    = {PH_VOICED,  270, 2290, 3010, 5, 7, 2, 47,  90, false, 0, 0, 0};
static const Phoneme P_UU    = {PH_VOICED,  300,  870, 2240, 7, 4, 1, 44, 132, false, 0, 0, 0};
static const Phoneme P_ER    = {PH_VOICED,  490, 1350, 1690, 6, 5, 2, 44, 115, false, 0, 0, 0};
static const Phoneme P_OR    = {PH_VOICED,  490, 1000, 1690, 6, 5, 2, 44, 115, false, 0, 0, 0};
static const Phoneme P_AR    = {PH_VOICED,  850, 1200, 2000, 7, 4, 1, 43, 115, false, 0, 0, 0};
static const Phoneme P_SCHWA = {PH_VOICED,  620, 1200, 2400, 5, 4, 2, 44,  80, false, 0, 0, 0};
static const Phoneme P_GH    = {PH_SILENCE,   0,    0,    0, 0, 0, 0,  0,  18, false, 0, 0, 0};
// Diphthongs (formants glide from f1/f2/f3 to g1/g2/g3)
static const Phoneme P_AY    = {PH_VOICED,  530, 1760, 2820, 6, 5, 2, 46, 140, false, 390, 1990, 2550}; // /eɪ/ day
static const Phoneme P_EYE   = {PH_VOICED,  750, 1200, 2400, 6, 5, 2, 45, 160, false, 390, 1990, 2550}; // /aɪ/ light
static const Phoneme P_OH    = {PH_VOICED,  570,  840, 2410, 7, 4, 2, 44, 140, false, 440,  960, 2300}; // /oʊ/ boat
static const Phoneme P_OY    = {PH_VOICED,  570,  840, 2410, 7, 4, 2, 44, 165, false, 390, 1990, 2550}; // /ɔɪ/ boy
static const Phoneme P_OW    = {PH_VOICED,  730, 1090, 2440, 7, 4, 2, 44, 150, false, 440,  960, 2300}; // /aʊ/ now

// ── Spelling-pattern table ─────────────────────────────────────────────────
// 2-4 letter patterns, each emitting 1-3 phonemes. Ordered longest-first so
// "eigh" wins over "igh"; matched before single letters.
typedef struct { const char *pat; const Phoneme *out[3]; } Pattern;
static const Pattern PATTERNS[] = {
    {"eigh", {&P_AY}},                       // weigh, eight
    {"tion", {&P_SH, &P_SCHWA, L('n')}},     // nation → "shun"
    {"igh",  {&P_EYE}},                      // light
    {"dge",  {L('j')}},                      // edge
    {"sh",   {&P_SH}},
    {"ch",   {&P_CH}},
    {"th",   {&P_THF}},
    {"ph",   {L('f')}},
    {"wh",   {L('w')}},
    {"ng",   {&P_NG}},
    {"ck",   {L('k')}},
    {"qu",   {L('k'), L('w')}},              // quick → /kw/
    {"ee",   {&P_EE}},
    {"ea",   {&P_EE}},
    {"oo",   {&P_UU}},
    {"ew",   {&P_UU}},                       // new
    {"ue",   {&P_UU}},                       // blue
    {"ou",   {&P_OW}},
    {"ow",   {&P_OW}},                       // /oʊ/ word-finally — see code
    {"oa",   {&P_OH}},                       // boat
    {"oi",   {&P_OY}},
    {"oy",   {&P_OY}},
    {"ai",   {&P_AY}},
    {"ay",   {&P_AY}},
    {"aw",   {L('o')}},                      // saw → /ɔ/
    {"au",   {L('o')}},                      // auto
    {"gh",   {&P_GH}},                       // silent
    {"er",   {&P_ER}},
    {"ir",   {&P_ER}},
    {"ur",   {&P_ER}},
    {"or",   {&P_OR}},
    {"ar",   {&P_AR}},
};
#define NUM_PATTERNS ((int)(sizeof(PATTERNS) / sizeof(PATTERNS[0])))

#define SPACE_DUR  80
#define COMMA_DUR  120
#define STOP_DUR   160


// ── Noise source ───────────────────────────────────────────────────────────
static uint16_t s_lfsr = 0xACE1;

static int8_t prv_noise(void) {
    uint16_t lsb = s_lfsr & 1;
    s_lfsr >>= 1;
    if (lsb) s_lfsr ^= 0xB400;
    return (int8_t)(s_lfsr >> 8);
}

// ── WOS (Windowed Oscillator Sync) synthesizer ─────────────────────────────
// Three oscillators: F1 sine, F2 sine, F3 rectangle.
// ph0 is the glottal (fundamental) accumulator — uint8_t overflow = pulse boundary.
// On each pulse boundary, ph1/ph2/ph3 reset to 0 (formant phase sync = WOS).
// out = (SINE[ph1]*a1 + SINE[ph2]*a2 + RECT[ph3]*a3) / 32
static void prv_emit_wos(
    int f1, int f2, int f3,   // Hz
    int a1, int a2, int a3,   // amplitudes (0-8 each)
    int pit_hz,               // glottal fundamental Hz
    int dur_samples,          // total samples to render
    int env_attack,           // attack samples
    int env_release           // release-start sample index
) {
    uint8_t d0 = prv_hz_delta(pit_hz);
    uint8_t d1 = prv_hz_delta(f1);
    uint8_t d2 = prv_hz_delta(f2);
    uint8_t d3 = prv_hz_delta(f3);

    uint8_t ph0 = 0, ph1 = 0, ph2 = 0, ph3 = 0;

    for (int i = 0; i < dur_samples; i++) {
        // Envelope
        int amp;
        if (i < env_attack) {
            amp = i * 127 / env_attack;
        } else if (i >= env_release) {
            int tail = dur_samples - env_release;
            amp = (tail > 0) ? (dur_samples - 1 - i) * 127 / tail : 0;
        } else {
            amp = 127;
        }

        // Advance glottal oscillator; detect overflow = pulse boundary
        uint8_t old0 = ph0;
        ph0 += d0;
        if (ph0 < old0) {
            // Glottal pulse: sync formant phases to 0
            ph1 = 0; ph2 = 0; ph3 = 0;
        }

        // Advance formant oscillators
        ph1 += d1;
        ph2 += d2;
        ph3 += d3;

        // Rectangle wave for F3: top half of 8-bit cycle
        int rect3 = (ph3 >= 128) ? 64 : -64;

        // Mix
        int s = ((int)SINE[ph1] * a1 + (int)SINE[ph2] * a2 + rect3 * a3) / 32;
        // Apply envelope (s is already in roughly -127..127 range from mix/32)
        s = s * amp / 127;
        if (s >  127) s =  127;
        if (s < -127) s = -127;
        synth_sink_sample((int8_t)s);
    }
}

// ── Spectrally shaped noise ────────────────────────────────────────────────
// mode 0 = dark   (two cascaded one-pole LPs, centroid ≈1.5kHz) — p/b, f/th
// mode 1 = flat   (raw LFSR, centroid ≈2.3kHz)                  — k/g, sh
// mode 2 = bright (first difference, centroid ≈2.7kHz)          — s, t/d
static int8_t prv_noise_shaped(int mode) {
    static int lp1 = 0, lp2 = 0;
    static int8_t prev = 0;
    int8_t in = prv_noise();
    int out;
    if (mode <= 0) {
        lp1 += ((int)in - lp1) / 2;
        lp2 += (lp1 - lp2) / 2;
        out = lp2 * 2;
    } else if (mode == 1) {
        out = (int)in;
    } else {
        out = ((int)in - (int)prev) / 2;
    }
    prev = in;
    if (out >  127) out =  127;
    if (out < -127) out = -127;
    return (int8_t)out;
}

// ── Voiced fricative renderer ──────────────────────────────────────────────
// WOS voicing (F1/F2, low amplitude) mixed with spectrally shaped noise.
static void prv_emit_vfric(const Phoneme *ph, int poff) {
    int dur = (int)ph->dur * SAMPLE_RATE / 1000;
    int attack = dur / 6;
    if (attack < 4) attack = 4;
    int release_start = dur - dur / 5;
    if (release_start < attack) release_start = attack;

    int pit_midi = (int)ph->pit_midi + poff;
    if (pit_midi < MIDI_HZ_BASE) pit_midi = MIDI_HZ_BASE;
    if (pit_midi > MIDI_HZ_BASE + 48) pit_midi = MIDI_HZ_BASE + 48;
    int pit_hz = prv_midi_hz(pit_midi);

    uint8_t d0 = prv_hz_delta(pit_hz);
    uint8_t d1 = prv_hz_delta((int)ph->f1);
    uint8_t d2 = prv_hz_delta((int)ph->f2);
    uint8_t ph0 = 0, ph1 = 0, ph2 = 0;
    int va = (int)ph->a1;
    int na = (int)ph->a2;
    int fs = (int)ph->a3;

    for (int i = 0; i < dur; i++) {
        int amp;
        if (i < attack) amp = i * 127 / attack;
        else if (i >= release_start) {
            int tail = dur - release_start;
            amp = (tail > 0) ? (dur - 1 - i) * 127 / tail : 0;
        } else amp = 127;

        uint8_t old0 = ph0;
        ph0 += d0;
        if (ph0 < old0) { ph1 = 0; ph2 = 0; }
        ph1 += d1;
        ph2 += d2;

        int voice = ((int)SINE[ph1] * va + (int)SINE[ph2] * va / 2) / 16;
        int noise  = (int)prv_noise_shaped(fs) * na / 8;
        int s = (voice + noise) * amp / 127;
        if (s >  127) s =  127;
        if (s < -127) s = -127;
        synth_sink_sample((int8_t)s);
    }
}

// ── Phoneme expansion with formant transitions ─────────────────────────────
// Each phoneme call accepts neighbor formant context for crossfade at edges.
// Blend zone: first and last BLEND_MS ms linearly interpolate with neighbor.
#define BLEND_MS 25
#define BLEND_SAMPLES ((BLEND_MS * SAMPLE_RATE) / 1000)  // 200 samples

static void prv_emit_phoneme(const Phoneme *ph, int poff) {
    int dur = (int)ph->dur * SAMPLE_RATE / 1000;
    int attack        = dur / 8;
    if (attack < 4) attack = 4;
    int release_start = dur - dur / 6;
    if (release_start < attack) release_start = attack;

    int pit_midi = (int)ph->pit_midi + poff;
    if (pit_midi < MIDI_HZ_BASE) pit_midi = MIDI_HZ_BASE;
    if (pit_midi > MIDI_HZ_BASE + 48) pit_midi = MIDI_HZ_BASE + 48;
    int pit_hz = prv_midi_hz(pit_midi);

    switch (ph->type) {

        case PH_FRIC: {
            int fs   = (int)ph->a1;
            int peak = 12 * (int)ph->a2;  // 0-96
            for (int i = 0; i < dur; i++) {
                int amp;
                if (i < attack) amp = i * peak / attack;
                else if (i >= release_start) {
                    int tail = dur - release_start;
                    amp = (tail > 0) ? (dur - 1 - i) * peak / tail : 0;
                } else amp = peak;
                synth_sink_sample((int8_t)((int)prv_noise_shaped(fs) * amp / 127));
            }
            break;
        }

        case PH_STOP: {
            int fs   = (int)ph->a1;       // burst spectrum: place of articulation
            int peak = 12 * (int)ph->a2;  // burst peak amplitude, 0-96
            if (ph->voiced) {
                // Pre-voicing murmur: ~18ms at low amplitude
                int murmur = 18 * SAMPLE_RATE / 1000;
                prv_emit_wos(ph->f1 > 0 ? ph->f1 : 300, 700, 2400,
                             3, 2, 0, pit_hz, murmur, murmur / 4, murmur);
            }
            // Closure silence
            int closure = 20 * SAMPLE_RATE / 1000;
            for (int i = 0; i < closure; i++) synth_sink_sample(0);
            // Release burst: starts at peak and decays. Voiced stops release
            // short and weak; voiceless stops get a longer aspirated burst.
            int burst_ms;
            if (ph->voiced) {
                burst_ms = 18;
            } else {
                burst_ms = (int)ph->dur - 20;
                if (burst_ms < 20) burst_ms = 20;
                if (burst_ms > 45) burst_ms = 45;
            }
            int burst = burst_ms * SAMPLE_RATE / 1000;
            for (int i = 0; i < burst; i++) {
                int amp = (burst - 1 - i) * peak / burst;
                synth_sink_sample((int8_t)((int)prv_noise_shaped(fs) * amp / 127));
            }
            break;
        }

        case PH_SILENCE:
            for (int i = 0; i < dur; i++) synth_sink_sample(0);
            break;
    }
}

// ── Full WOS voiced-phoneme renderer with per-sample formant interpolation ──
static void prv_emit_voiced(
    const Phoneme *ph,
    int poff, int poff_next,  // intonation semitone offset at start and end of this phoneme
    int prev_f1, int prev_f2, int prev_f3,
    int next_f1, int next_f2, int next_f3
) {
    int dur = (int)ph->dur * SAMPLE_RATE / 1000;
    int attack        = dur / 8;
    if (attack < 4) attack = 4;
    int release_start = dur - dur / 6;
    if (release_start < attack) release_start = attack;

    int f1 = (int)ph->f1;
    int f2 = (int)ph->f2;
    int f3 = (int)ph->f3;
    int a1 = (int)ph->a1;
    int a2 = (int)ph->a2;
    int a3 = (int)ph->a3;

    int blend = BLEND_SAMPLES;
    if (blend > dur / 2) blend = dur / 2;

    // Precompute pitch Hz at start and end for per-sample interpolation
    int pit_midi_start = (int)ph->pit_midi + poff;
    int pit_midi_end   = (int)ph->pit_midi + poff_next;
    if (pit_midi_start < MIDI_HZ_BASE) pit_midi_start = MIDI_HZ_BASE;
    if (pit_midi_start > MIDI_HZ_BASE + 48) pit_midi_start = MIDI_HZ_BASE + 48;
    if (pit_midi_end < MIDI_HZ_BASE) pit_midi_end = MIDI_HZ_BASE;
    if (pit_midi_end > MIDI_HZ_BASE + 48) pit_midi_end = MIDI_HZ_BASE + 48;
    int pit_hz_start = prv_midi_hz(pit_midi_start);
    int pit_hz_end   = prv_midi_hz(pit_midi_end);

    uint8_t ph0 = 0, ph1 = 0, ph2 = 0, ph3 = 0;

    for (int i = 0; i < dur; i++) {
        // Interpolate glottal pitch across this phoneme
        int pit_hz = pit_hz_start + (pit_hz_end - pit_hz_start) * i / dur;
        uint8_t d0 = prv_hz_delta(pit_hz);
        // Diphthong glide: base formants move toward g1/g2/g3 across the phoneme
        int bf1 = f1, bf2 = f2, bf3 = f3;
        if (ph->g1 > 0) {
            bf1 = f1 + ((int)ph->g1 - f1) * i / dur;
            bf2 = f2 + ((int)ph->g2 - f2) * i / dur;
            bf3 = f3 + ((int)ph->g3 - f3) * i / dur;
        }
        // Interpolated formants (neighbor blending at the edges)
        int cf1, cf2, cf3;
        if (i < blend && prev_f1 > 0) {
            cf1 = prev_f1 + (bf1 - prev_f1) * i / blend;
            cf2 = prev_f2 + (bf2 - prev_f2) * i / blend;
            cf3 = prev_f3 + (bf3 - prev_f3) * i / blend;
        } else if (i >= (dur - blend) && next_f1 > 0 && ph->g1 == 0) {
            int t = i - (dur - blend);
            cf1 = bf1 + (next_f1 - bf1) * t / blend;
            cf2 = bf2 + (next_f2 - bf2) * t / blend;
            cf3 = bf3 + (next_f3 - bf3) * t / blend;
        } else {
            cf1 = bf1; cf2 = bf2; cf3 = bf3;
        }

        uint8_t d1 = prv_hz_delta(cf1);
        uint8_t d2 = prv_hz_delta(cf2);
        uint8_t d3 = prv_hz_delta(cf3);

        // Envelope
        int amp;
        if (i < attack) {
            amp = i * 127 / attack;
        } else if (i >= release_start) {
            int tail = dur - release_start;
            amp = (tail > 0) ? (dur - 1 - i) * 127 / tail : 0;
        } else {
            amp = 127;
        }

        // Glottal oscillator — overflow = pulse boundary
        uint8_t old0 = ph0;
        ph0 += d0;
        if (ph0 < old0) {
            ph1 = 0; ph2 = 0; ph3 = 0;
        }

        ph1 += d1;
        ph2 += d2;
        ph3 += d3;

        int rect3 = (ph3 >= 128) ? 64 : -64;
        int s = ((int)SINE[ph1] * a1 + (int)SINE[ph2] * a2 + rect3 * a3) / 16;
        s = s * amp / 127;
        if (s >  127) s =  127;
        if (s < -127) s = -127;
        synth_sink_sample((int8_t)s);
    }
}

// ── Intonation curve ───────────────────────────────────────────────────────
// Statement: hat shape — rises to +3, falls to -2.
// Question:  rising terminal — flat at -1, rises to +4 in second half.
static int prv_pitch_for_pos(int pos, int total, bool question) {
    if (total <= 4) return question ? 2 : 0;
    if (question) {
        if (pos * 2 < total) return -1;
        int hp = pos - total / 2;
        int ht = total - total / 2;
        return -1 + hp * 5 / ht;
    }
    if (pos * 2 < total) {
        return pos * 6 / total;
    } else {
        int hp = pos - total / 2;
        int ht = total - total / 2;
        return 3 - hp * 5 / ht;
    }
}

// ── Number expansion ───────────────────────────────────────────────────────
// Dictation transcribes numbers as digits ("3 cats"). Expand to words using
// respellings the letter rules pronounce correctly ("for" not "four").
static const char *DIGIT_WORDS[10] = {
    "zeero", "wun", "too", "three", "for",
    "five", "six", "seven", "eight", "nine"
};
static const char *TEEN_WORDS[10] = {
    "ten", "eleven", "twelve", "thirteen", "forteen",
    "fifteen", "sixteen", "seventeen", "eighteen", "nighnteen"
};
static const char *TENS_WORDS[10] = {
    "", "", "twenty", "thirty", "forty",
    "fifty", "sixty", "seventy", "eighty", "nighntee"
};

static int prv_append(char *out, int oi, int osz, const char *s) {
    while (*s && oi < osz - 1) out[oi++] = *s++;
    return oi;
}

// Copies text, expanding digit runs to number words (1-2 digits as a number,
// longer runs digit-by-digit) and dropping apostrophes ("don't" → "dont").
static void prv_expand_text(const char *in, char *out, int osz) {
    int oi = 0;
    for (int i = 0; in[i] && oi < osz - 1; ) {
        char c = in[i];
        if (c == '\'') { i++; continue; }
        if (c >= '0' && c <= '9') {
            int run = 0;
            while (in[i + run] >= '0' && in[i + run] <= '9') run++;
            if (run == 2) {
                int v = (c - '0') * 10 + (in[i + 1] - '0');
                if (v < 10) {
                    oi = prv_append(out, oi, osz, DIGIT_WORDS[v]);
                } else if (v < 20) {
                    oi = prv_append(out, oi, osz, TEEN_WORDS[v - 10]);
                } else {
                    oi = prv_append(out, oi, osz, TENS_WORDS[v / 10]);
                    if (v % 10) {
                        oi = prv_append(out, oi, osz, " ");
                        oi = prv_append(out, oi, osz, DIGIT_WORDS[v % 10]);
                    }
                }
            } else {
                for (int k = 0; k < run; k++) {
                    if (k) oi = prv_append(out, oi, osz, " ");
                    oi = prv_append(out, oi, osz, DIGIT_WORDS[in[i + k] - '0']);
                }
            }
            i += run;
            continue;
        }
        out[oi++] = c;
        i++;
    }
    out[oi] = '\0';
}

// ── Word-limit preprocessor ────────────────────────────────────────────────
static void prv_limit_words(const char *in, char *out, int max_words, int out_size) {
    int words = 0, in_word = 0, oi = 0;
    for (int i = 0; in[i] && oi < out_size - 1; i++) {
        char c = in[i];
        bool is_letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (is_letter) {
            if (!in_word) { in_word = 1; words++; }
            if (words > max_words) break;
            out[oi++] = c;
        } else {
            if (in_word) in_word = 0;
            if (words > 0 && words <= max_words) out[oi++] = c;
        }
    }
    out[oi] = '\0';
}

// ── Phoneme sequence builder ───────────────────────────────────────────────
// Pre-parse text into a flat list of (Phoneme*, poff) entries so we can
// look up neighbors for formant transitions.
#define MAX_PHONEMES 128

typedef struct {
    const Phoneme *ph;
    int poff;
} PhEntry;

static PhEntry s_seq[MAX_PHONEMES];
static int     s_seq_len;

int synth_prepare(const char *text) {
    char expanded[MAX_TEXT * 3 + 1];
    prv_expand_text(text, expanded, sizeof(expanded));
    char limited[MAX_TEXT + 1];
    prv_limit_words(expanded, limited, MAX_WORDS, sizeof(limited));
    for (int i = 0; limited[i]; i++)
        if (limited[i] >= 'A' && limited[i] <= 'Z')
            limited[i] = (char)(limited[i] - 'A' + 'a');
    const char *t = limited;

    // Detect question for intonation
    bool is_question = false;
    for (int i = 0; limited[i]; i++)
        if (limited[i] == '?') { is_question = true; break; }

    // Count letters for intonation
    int letter_total = 0;
    for (int i = 0; t[i]; i++)
        if ((t[i] >= 'a' && t[i] <= 'z') || (t[i] >= 'A' && t[i] <= 'Z'))
            letter_total++;

    s_seq_len = 0;

    int letter_pos = 0;
    int word_len   = 0;  // letters consumed so far in the current word
    for (int i = 0; t[i] && s_seq_len < MAX_PHONEMES; i++) {
        char c = t[i];

        // Punctuation → silence entries using a static silence phoneme
        if (c == ' ') {
            static const Phoneme sp = {PH_SILENCE, 0,0,0, 0,0,0, 0, SPACE_DUR, false, 0, 0, 0};
            s_seq[s_seq_len++] = (PhEntry){&sp, 0};
            word_len = 0;
            continue;
        }
        if (c == ',') {
            static const Phoneme cp = {PH_SILENCE, 0,0,0, 0,0,0, 0, COMMA_DUR, false, 0, 0, 0};
            s_seq[s_seq_len++] = (PhEntry){&cp, 0};
            word_len = 0;
            continue;
        }
        if (c == '.' || c == '!' || c == '?') {
            static const Phoneme ep = {PH_SILENCE, 0,0,0, 0,0,0, 0, STOP_DUR, false, 0, 0, 0};
            s_seq[s_seq_len++] = (PhEntry){&ep, 0};
            word_len = 0;
            continue;
        }

        if (c < 'a' || c > 'z') { word_len = 0; continue; }

        char cn = t[i + 1];
        bool next_letter = (cn >= 'a' && cn <= 'z');

        // Word-final "ed": the e is silent ("walked" → walk-d)
        if (c == 'e' && cn == 'd' && word_len >= 3 &&
            !(t[i + 2] >= 'a' && t[i + 2] <= 'z')) {
            letter_pos++;
            continue;
        }

        // Silent final 'e': drop word-final 'e' on words of 4+ letters
        // ("Pebble" → p-e-b-l, "have" → h-a-v; keeps "the", "we", "he")
        if (c == 'e' && !next_letter && word_len >= 3) {
            letter_pos++;
            continue;
        }

        int poff = prv_pitch_for_pos(letter_pos, letter_total, is_question);

        // Single-letter words: "I" /aɪ/ and "a" /ə/
        bool prev_letter = (i > 0) && (t[i-1] >= 'a' && t[i-1] <= 'z');
        if (!prev_letter && !next_letter && (c == 'i' || c == 'a')) {
            s_seq[s_seq_len++] = (PhEntry){(c == 'i') ? &P_EYE : &P_SCHWA, poff};
            letter_pos++;
            word_len++;
            continue;
        }

        // Magic e: vowel + single consonant + final silent 'e' lengthens the
        // vowel ("time" → /aɪ/, "make" → /eɪ/). 'r' is left to the er/or/ar
        // patterns ("more", "fire").
        if (word_len >= 1 &&
            (c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u')) {
            char c1 = t[i + 1];
            char c3 = t[i + 3];
            bool c1_cons = (c1 >= 'a' && c1 <= 'z') &&
                           c1 != 'a' && c1 != 'e' && c1 != 'i' && c1 != 'o' &&
                           c1 != 'u' && c1 != 'r';
            if (c1_cons && t[i + 2] == 'e' && !(c3 >= 'a' && c3 <= 'z')) {
                const Phoneme *lv = (c == 'a') ? &P_AY  :
                                    (c == 'e') ? &P_EE  :
                                    (c == 'i') ? &P_EYE :
                                    (c == 'o') ? &P_OH  : &P_UU;
                s_seq[s_seq_len++] = (PhEntry){lv, poff};
                letter_pos++;
                word_len++;
                continue;
            }
        }

        // Spelling patterns (longest first: table is ordered 4 > 3 > 2 chars)
        const Pattern *m = NULL;
        int plen = 0;
        for (int d = 0; d < NUM_PATTERNS; d++) {
            const char *p = PATTERNS[d].pat;
            int k = 0;
            while (p[k] && t[i + k] == p[k]) k++;
            if (!p[k]) { m = &PATTERNS[d]; plen = k; break; }
        }
        if (m && s_seq_len < MAX_PHONEMES) {
            const Phoneme *first = m->out[0];
            // "ow" is /oʊ/ word-finally (show, window), /aʊ/ otherwise (down)
            if (m->pat[0] == 'o' && m->pat[1] == 'w' && m->pat[2] == '\0') {
                char after = t[i + 2];
                if (!(after >= 'a' && after <= 'z')) first = &P_OH;
            }
            s_seq[s_seq_len++] = (PhEntry){first, poff};
            for (int k = 1; k < 3 && m->out[k] && s_seq_len < MAX_PHONEMES; k++)
                s_seq[s_seq_len++] = (PhEntry){m->out[k], poff};
            i += plen - 1;
            letter_pos += plen;
            word_len   += plen;
            continue;
        }

        // Soft c: /s/ before e, i, y ("city", "nice")
        if (c == 'c' && (cn == 'e' || cn == 'i' || cn == 'y')) {
            s_seq[s_seq_len++] = (PhEntry){L('s'), poff};
            letter_pos++;
            word_len++;
            continue;
        }

        // Word-final y is a vowel: /aɪ/ after a short onset ("my", "try"),
        // /iː/ on longer words ("happy", "really")
        if (c == 'y' && !next_letter && word_len > 0) {
            s_seq[s_seq_len++] = (PhEntry){(word_len <= 2) ? &P_EYE : &P_IY, poff};
            letter_pos++;
            word_len++;
            continue;
        }

        s_seq[s_seq_len++] = (PhEntry){&LETTERS[c - 'a'], poff};
        letter_pos++;
        word_len++;
        // Collapse doubled letters (bb, ll, ss, ...) into one phoneme
        if (cn == c) {
            i++;
            letter_pos++;
            word_len++;
        }
    }

    return s_seq_len;
}

void synth_render_phoneme(int idx) {
    if (idx < 0 || idx >= s_seq_len) return;

    const Phoneme *ph = s_seq[idx].ph;
    int poff      = s_seq[idx].poff;
    int poff_next = (idx + 1 < s_seq_len) ? s_seq[idx + 1].poff : poff;

    // Find nearest voiced neighbor formants
    int prev_f1 = 0, prev_f2 = 0, prev_f3 = 0;
    for (int k = idx - 1; k >= 0; k--) {
        if (s_seq[k].ph->type == PH_VOICED) {
            // A gliding neighbor ends at its glide targets
            const Phoneme *pp = s_seq[k].ph;
            prev_f1 = (int)(pp->g1 > 0 ? pp->g1 : pp->f1);
            prev_f2 = (int)(pp->g1 > 0 ? pp->g2 : pp->f2);
            prev_f3 = (int)(pp->g1 > 0 ? pp->g3 : pp->f3);
            break;
        }
    }
    int next_f1 = 0, next_f2 = 0, next_f3 = 0;
    for (int k = idx + 1; k < s_seq_len; k++) {
        if (s_seq[k].ph->type == PH_VOICED) {
            next_f1 = (int)s_seq[k].ph->f1;
            next_f2 = (int)s_seq[k].ph->f2;
            next_f3 = (int)s_seq[k].ph->f3;
            break;
        }
    }

    if (ph->type == PH_VOICED) {
        prv_emit_voiced(ph, poff, poff_next, prev_f1, prev_f2, prev_f3, next_f1, next_f2, next_f3);
    } else if (ph->type == PH_VFRIC) {
        prv_emit_vfric(ph, poff);
    } else {
        prv_emit_phoneme(ph, poff);
    }
}

int synth_phoneme_duration_ms(int idx) {
    if (idx < 0 || idx >= s_seq_len) return 0;
    return (int)s_seq[idx].ph->dur;
}

bool synth_phoneme_voiced(int idx) {
    if (idx < 0 || idx >= s_seq_len) return false;
    uint8_t t = s_seq[idx].ph->type;
    return t == PH_VOICED || t == PH_VFRIC;
}

void synth_speak(const char *text) {
    int n = synth_prepare(text);
    for (int i = 0; i < n; i++) synth_render_phoneme(i);
}
