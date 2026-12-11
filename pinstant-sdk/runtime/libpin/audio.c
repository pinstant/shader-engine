/*
 * audio.c - libpin's half of pin_audio.h: sounds copied into your heap,
 * stream rings malloc'd, both freed with their handles. The OS (ABI rc11)
 * only references this memory while it plays.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin_audio.h>

#define SLOTS 288                       /* 256 sounds + 32 voices (a program's limits) */
static struct { int32_t h; int sound; void *mem; } slot[SLOTS];

static int remember(int32_t h, int sound, void *mem)
{
    for (int i = 0; i < SLOTS; i++)
        if (!slot[i].mem) { slot[i].h = h; slot[i].sound = sound; slot[i].mem = mem; return 0; }
    return -1;
}
static void *forget(int32_t h, int sound)
{
    for (int i = 0; i < SLOTS; i++)
        if (slot[i].mem && slot[i].h == h && slot[i].sound == sound) { void *m = slot[i].mem; slot[i].mem = 0; return m; }
    return 0;
}

pin_sound_t pin_sound_load(const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    if (!pcm || !bytes) return PIN_E_INVAL;
    void *m = malloc(bytes);
    if (!m) return PIN_E_NOMEM;
    memcpy(m, pcm, bytes);
    pin_sound_t s = __pin_abi->audio_sound_load(m, bytes, f);
    if (s < 0 || remember(s, 1, m)) {
        if (s >= 0) __pin_abi->audio_sound_free(s);
        free(m);
        return s < 0 ? s : PIN_E_NOMEM;
    }
    return s;
}

int pin_sound_free(pin_sound_t s)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    int r = __pin_abi->audio_sound_free(s);       /* its voices stop first: then the PCM can go */
    if (r == 0) free(forget(s, 1));
    return r;
}

pin_voice_t pin_stream_create(const struct pin_audio_fmt *f, uint32_t ring_ms, uint32_t low_water_ms, uint32_t flags)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    if (!f || !f->rate || !f->channels) return PIN_E_INVAL;
    uint32_t bps = f->format == PIN_AUDIO_F32 ? 4 : f->format == PIN_AUDIO_U8 ? 1 : 2;
    uint64_t bytes = (uint64_t)f->rate * ring_ms / 1000 * f->channels * bps;
    if (bytes < 1024) bytes = 1024;
    if (bytes > (64u << 20)) return PIN_E_INVAL;
    void *raw = malloc((size_t)bytes + 15);
    if (!raw) return PIN_E_NOMEM;
    void *ring = (void *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);   /* 16-byte aligned */
    struct pin_stream_cfg c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.fmt = *f;
    c.ring = (uint64_t)(uintptr_t)ring;
    c.ring_bytes = (uint32_t)bytes;
    c.low_water_ms = low_water_ms;
    c.flags = flags;
    c.voice.size = sizeof c.voice;
    pin_voice_t v = __pin_abi->audio_stream_create(&c);
    if (v < 0 || remember(v, 0, raw)) {
        if (v >= 0) __pin_abi->audio_voice_destroy(v);
        free(raw);
        return v < 0 ? v : PIN_E_NOMEM;
    }
    return v;
}

pin_voice_t pin_stream_create_encoded(uint32_t format, uint32_t ring_bytes, uint32_t low_water_ms, uint32_t flags)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    if (format < PIN_AUDIO_ENC_MP3 || ring_bytes < (16u << 10) || ring_bytes > (64u << 20)) return PIN_E_INVAL;
    void *raw = malloc((size_t)ring_bytes + 15);
    if (!raw) return PIN_E_NOMEM;
    void *ring = (void *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);   /* 16-byte aligned */
    struct pin_stream_cfg c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    c.fmt.format = (uint16_t)format;          /* rate and channels 0: from the stream */
    c.ring = (uint64_t)(uintptr_t)ring;
    c.ring_bytes = ring_bytes;
    c.low_water_ms = low_water_ms;
    c.flags = flags;
    c.voice.size = sizeof c.voice;
    pin_voice_t v = __pin_abi->audio_stream_create(&c);
    if (v < 0 || remember(v, 0, raw)) {
        if (v >= 0) __pin_abi->audio_voice_destroy(v);
        free(raw);
        return v < 0 ? v : PIN_E_NOMEM;
    }
    return v;
}

int pin_voice_destroy(pin_voice_t v)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    int r = __pin_abi->audio_voice_destroy(v);    /* the OS lets go of the ring at once */
    if (r == 0) free(forget(v, 0));
    return r;
}
