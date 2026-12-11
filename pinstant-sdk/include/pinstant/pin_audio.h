/*
 * pin_audio.h - sounds, voices and streams, mixed by the console OS
 * (ABI rc11, entries 127..140; console docs/audio-streams.md). The model is
 * MonoGame's:
 *
 *   SoundEffect                 -> a sound      pin_sound_load / pin_sound_free
 *   SoundEffectInstance         -> a voice      pin_play(sound, cfg) + pin_voice_*
 *   DynamicSoundEffectInstance  -> a stream     pin_stream_create / pin_stream_write
 *       BufferNeeded            -> PIN_EV_AUDIO_NEED (your event loop)
 *       PendingBufferCount      -> pin_stream_queued (bytes)
 *
 *   // effects: load once, play many times (each play is a voice: ~2 ms latency)
 *   struct pin_audio_fmt f = { 22050, 1, PIN_AUDIO_S16 };
 *   pin_sound_t jump = pin_sound_load(pcm, bytes, &f);      // copied into your heap
 *   pin_play(jump, NULL);                                    // fire and forget
 *   pin_voice_t hum = pin_play(engine, &(struct pin_voice_cfg){ .size = sizeof(struct pin_voice_cfg),
 *                                       .flags = PIN_VOICE_LOOP, .volume = 30000 });
 *   pin_voice_volume(hum, 0, 200);                           // fade out over 200 ms
 *
 *   // music / generated audio: a ring you keep fed when the OS asks
 *   pin_voice_t mus = pin_stream_create(&f44k_stereo, 1000, 250, 0);  // 1 s ring, NEED below 250 ms
 *   in the event loop:  case PIN_EV_AUDIO_NEED: if (ev.value2 == mus) decode_and_write(mus); break;
 *                       case PIN_EV_AUDIO_DRAINED: ...it ran out (value 1) or played out (0)
 *   pin_stream_write(mus, pcm, bytes);                       // -> bytes taken (never blocks)
 *   pin_stream_end(mus);                                     // last data: play out, then DRAINED
 *
 * Rules:
 * - Volume 0..65536 (= 1.0), pan -32768..32767, pitch 16.16 (0.25..4.0).
 *   Every change ramps (>= 5 ms), so nothing clicks.
 * - A stream starts once start_ms is queued (default: its low-water mark).
 *   If it runs dry it fades out over 2 ms and stops (DRAINED, value 1); write
 *   more and pin_voice_play it again. Emulators and video-paced producers:
 *   flags PIN_STREAM_RESUME | PIN_STREAM_FOLLOW instead (it waits silently
 *   and re-primes; its speed follows the fill level by up to 0.3 %).
 * - Events come at your pause points, so a low-water mark must cover a
 *   frame and a margin: >= 35 ms for per-frame games, 250 ms for music.
 * - Rings and sounds are your memory (these wrappers malloc them): they
 *   count against your program and go with it. Up to 32 voices (past that
 *   your quietest sound voice is taken) and 8 streams per program.
 * - On a kernel without rc11 every call returns PIN_E_NOSYS; on a console
 *   with no audio output, streams give PIN_E_NOSYS (cope: play silently).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_AUDIO_H
#define PINSTANT_PIN_AUDIO_H

#include <stdint.h>
#include <stddef.h>
#include <pinstant/pin.h>

#ifdef __cplusplus
extern "C" {
#endif

/* libpin (runtime/libpin/audio.c): the copies and rings live in your heap */
pin_sound_t pin_sound_load(const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f);   /* copies */
int         pin_sound_free(pin_sound_t s);
pin_voice_t pin_stream_create(const struct pin_audio_fmt *f, uint32_t ring_ms, uint32_t low_water_ms,
                              uint32_t flags);                                                 /* mallocs */
/* Encoded streams (rc11 stage 5; the OS decodes MP3, FLAC, AAC in ADTS, Ogg Vorbis): write the
 * file's bytes as they are. ring_bytes counts compressed bytes (16 KB .. 64 MB; 64 KB or more
 * for FLAC), as do pin_stream_queued and PIN_EV_AUDIO_NEED's value. Rate and channels come from
 * the stream. Gapless albums: pin_stream_mark(v, PIN_MARK_TRACK, id) between tracks. */
pin_voice_t pin_stream_create_encoded(uint32_t format, uint32_t ring_bytes, uint32_t low_water_ms,
                                      uint32_t flags);                                         /* mallocs */
int         pin_voice_destroy(pin_voice_t v);             /* frees a stream's ring too */

#define PIN_AUDIO_HAS() PIN_ABI_HAS(__pin_abi, audio_voice_ctl)

static inline pin_voice_t pin_play(pin_sound_t s, const struct pin_voice_cfg *c)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    return __pin_abi->audio_play(s, c);
}
static inline int64_t pin_stream_write(pin_voice_t v, const void *data, uint32_t bytes)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    return __pin_abi->audio_stream_write(v, data, bytes);
}
static inline int64_t pin_stream_queued(pin_voice_t v)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    return __pin_abi->audio_stream_queued(v);
}
static inline int pin_stream_end(pin_voice_t v)   { return PIN_AUDIO_HAS() ? __pin_abi->audio_stream_end(v) : PIN_E_NOSYS; }
static inline int pin_stream_flush(pin_voice_t v) { return PIN_AUDIO_HAS() ? __pin_abi->audio_stream_flush(v) : PIN_E_NOSYS; }
/* A marker at what has been written so far: PIN_MARK_TRACK (gapless track boundary) or
 * PIN_MARK_EVENT; PIN_EV_AUDIO_MARK (value = id) when it plays. PIN_E_NOMEM: 8 pending. */
static inline int pin_stream_mark(pin_voice_t v, uint32_t kind, uint32_t id)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    return __pin_abi->audio_stream_mark(v, kind, id);
}
/* A whole buffer, played once (it is the ring: keep it until DRAINED / destroy). */
static inline pin_voice_t pin_play_buffer(const void *data, uint32_t bytes, const struct pin_audio_fmt *f,
                                          const struct pin_voice_cfg *c)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    return __pin_abi->audio_stream_play_buffer(data, bytes, f, c);
}
static inline int pin_voice_ctl(pin_voice_t v, uint32_t op, int32_t value, uint32_t ramp_ms)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    return __pin_abi->audio_voice_ctl(v, op, value, ramp_ms);
}
static inline int pin_voice_play(pin_voice_t v)   { return pin_voice_ctl(v, PIN_VOICE_OP_PLAY, 0, 0); }
static inline int pin_voice_pause(pin_voice_t v)  { return pin_voice_ctl(v, PIN_VOICE_OP_PAUSE, 0, 0); }
static inline int pin_voice_resume(pin_voice_t v) { return pin_voice_ctl(v, PIN_VOICE_OP_RESUME, 0, 0); }
static inline int pin_voice_stop(pin_voice_t v)   { return pin_voice_ctl(v, PIN_VOICE_OP_STOP, 0, 0); }
static inline int pin_voice_volume(pin_voice_t v, int32_t vol, uint32_t ramp_ms) { return pin_voice_ctl(v, PIN_VOICE_OP_VOLUME, vol, ramp_ms); }
static inline int pin_voice_pan(pin_voice_t v, int32_t pan)     { return pin_voice_ctl(v, PIN_VOICE_OP_PAN, pan, 0); }
static inline int pin_voice_pitch(pin_voice_t v, uint32_t p16)  { return pin_voice_ctl(v, PIN_VOICE_OP_PITCH, (int32_t)p16, 0); }
static inline int pin_voice_loop(pin_voice_t v, int on)         { return pin_voice_ctl(v, PIN_VOICE_OP_LOOP, on, 0); }
static inline int pin_voice_state(pin_voice_t v, struct pin_voice_state *out)
{
    if (!PIN_AUDIO_HAS()) return PIN_E_NOSYS;
    return __pin_abi->audio_voice_state(v, out);
}

/* Per-calling-program groups: volume and duck gains multiply voice volume.
 * Settings apply to future voices, survive suspend and reset on owner exit.
 * Group pause fades then freezes timelines; individual voice pause is preserved. */
static inline int pin_audio_group_set(uint32_t group, uint32_t op, int32_t value, uint32_t ramp_ms)
{
    const struct pin_abi *a = pin_abi();
    return a && PIN_ABI_HAS(a, audio_group_set) && a->audio_group_set
        ? a->audio_group_set(group, op, value, ramp_ms) : PIN_E_NOSYS;
}

#ifdef __cplusplus
}
#endif
#endif
