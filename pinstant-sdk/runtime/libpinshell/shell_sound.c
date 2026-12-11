// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_sound.c - libpinshell: pin_shell_ui_sound (pin_shell.h "UI sounds").
//
// The UI sound set (uisnd.c) is rendered once on first use (~190 KB) and
// mixed here into the app's one audio push stream (48 kHz mono). Up to
// three sounds at once; a fourth replaces the oldest, so a held d-pad never
// piles up. Never blocks: each call / poll tops the stream up to TARGET
// frames ahead and returns. When nothing plays nothing is written, the
// stream runs dry, and the kernel starts the next sound's first write ~2 ms
// after the DMA position (not behind a queue of silence): a sound started
// from silence is heard at once; one started while another plays waits
// behind at most TARGET frames (~33 ms).
// Without audio (no HDMI audio, host tests) every call is a no-op.

#include <stdlib.h>
#include <string.h>
#include <pinstant/pin_shell.h>
#include "pinshell_int.h"
#include "uisnd.h"

#define VOICES 3
#define TARGET 1600                     // frames kept queued while sounds play (2 video frames)
#define CHUNK  512

static int state;                       // 0 = untried, 1 = ready, -1 = no audio
static int16_t *pcm[UISND_COUNT];
static int len[UISND_COUNT];
static struct { int id, pos; } voice[VOICES];
static int next_voice;
static int level = 100;                 // pin_shell_ui_sound_level, 0..100

static int ready(void)
{
    if (state) return state > 0;
    state = -1;
    if (psa_audio_open(UISND_RATE, 1, 4096) != 0) return 0;
    int total = 0;
    for (int i = 0; i < UISND_COUNT; i++) total += uisnd_frames(i);
    int16_t *pool = malloc((size_t)total * sizeof *pool);
    if (!pool) return 0;
    for (int i = 0, at = 0; i < UISND_COUNT; i++) {
        pcm[i] = pool + at;
        len[i] = uisnd_frames(i);
        uisnd_render(i, pcm[i]);
        at += len[i];
    }
    for (int v = 0; v < VOICES; v++) voice[v].id = -1;
    state = 1;
    return 1;
}

static void pump(void)
{
    int16_t buf[CHUNK];
    for (;;) {
        int active = 0;
        for (int v = 0; v < VOICES; v++) if (voice[v].id >= 0) active = 1;
        if (!active) return;
        int room = TARGET - psa_audio_queued();
        if (room <= 0) return;
        int n = room < CHUNK ? room : CHUNK;
        int32_t acc[CHUNK];
        memset(acc, 0, sizeof acc);
        for (int v = 0; v < VOICES; v++) {
            if (voice[v].id < 0) continue;
            const int16_t *s = pcm[voice[v].id];
            int left = len[voice[v].id] - voice[v].pos, k = left < n ? left : n;
            for (int i = 0; i < k; i++) acc[i] += s[voice[v].pos + i];
            voice[v].pos += k;
            if (voice[v].pos >= len[voice[v].id]) voice[v].id = -1;
        }
        for (int i = 0; i < n; i++) {
            int32_t x = acc[i] * level / 100;
            buf[i] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
        }
        int took = psa_audio_write(buf, (uint32_t)n);
        if (took < n) return;           // queue full: the rest of this chunk is dropped (never stall)
    }
}

void pin_shell_ui_sound(int id)
{
    if (id < 0 || id >= UISND_COUNT || level <= 0 || !ready()) return;
    voice[next_voice].id = id;
    voice[next_voice].pos = 0;
    next_voice = (next_voice + 1) % VOICES;
    pump();
}

void pin_shell_ui_sound_level(int percent)
{
    level = percent < 0 ? 0 : percent > 100 ? 100 : percent;
}

void ps_sound_poll(void)
{
    if (state > 0) pump();
}
