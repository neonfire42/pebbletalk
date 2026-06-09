// Host-side harness: renders phrases through the synth to 8kHz WAV files.
// Build:  gcc -O2 -I../src/c -o harness harness.c ../src/c/synth.c
// Usage:  ./harness out.wav "text to speak"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "synth.h"

#define MAX_SAMPLES (SYNTH_SAMPLE_RATE * 30)
static int8_t s_buf[MAX_SAMPLES];
static int    s_len = 0;

void synth_sink_sample(int8_t sample) {
    if (s_len < MAX_SAMPLES) s_buf[s_len++] = sample;
}

static void put_u32(FILE *f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void put_u16(FILE *f, uint16_t v) { fwrite(&v, 2, 1, f); }

static int write_wav(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return 1; }
    uint32_t data_len = (uint32_t)s_len;
    fwrite("RIFF", 1, 4, f); put_u32(f, 36 + data_len);
    fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f); put_u32(f, 16);
    put_u16(f, 1);                       // PCM
    put_u16(f, 1);                       // mono
    put_u32(f, SYNTH_SAMPLE_RATE);
    put_u32(f, SYNTH_SAMPLE_RATE);       // byte rate (8-bit mono)
    put_u16(f, 1);                       // block align
    put_u16(f, 8);                       // bits per sample
    fwrite("data", 1, 4, f); put_u32(f, data_len);
    for (int i = 0; i < s_len; i++) {
        uint8_t u = (uint8_t)((int)s_buf[i] + 128);  // WAV 8-bit is unsigned
        fwrite(&u, 1, 1, f);
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s out.wav \"text\"\n", argv[0]);
        return 1;
    }
    synth_speak(argv[2]);
    if (write_wav(argv[1])) return 1;
    printf("%s: %d samples (%.2fs)\n", argv[1], s_len,
           (double)s_len / SYNTH_SAMPLE_RATE);
    return 0;
}
