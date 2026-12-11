/*
 * pin_aac.h - AAC decoding (AAC-LC, HE-AAC v1/v2), done by the console OS.
 * Header-only.
 *
 * The decoder (faad2, GPL-2.0-or-later) lives inside the OS and is reached
 * through the ABI entries aac_open / aac_decode / aac_reset / aac_close
 * (rc10). Your program links none of it, so any licence is fine. AAC is
 * covered by pool patents (Via LA): see docs/libraries.md, "Codecs and
 * patents".
 *
 *   const uint8_t *asc; uint32_t asc_len;           // MP4: the esds DecoderSpecificInfo
 *   struct pin_aac_info info;                       //   (pinmp4: the track's config)
 *   int h = pin_aac_open(asc, asc_len, PIN_AAC_FMT_F32, &info);
 *   static float pcm[PIN_AAC_MAX_PCM_BYTES / 4];
 *   for each packet (one MP4 sample = one AAC access unit):
 *       struct pin_aac_frame fr;
 *       int64_t n = pin_aac_decode(h, pkt, len, pcm, sizeof pcm, &fr);
 *       if (n > 0) play n frames of fr.channels interleaved floats at fr.sample_rate
 *       else if (n == PIN_E_IO) skip it (damaged packet; the stream carries on)
 *   pin_aac_reset(h);                               // after a seek
 *   pin_aac_close(h);                               // also done when you exit
 *
 * Rules:
 * - One packet per call, up to PIN_AAC_MAX_PACKET bytes. The OS copies it,
 *   so the buffer can be reused at once.
 * - Ask for PIN_AAC_MAX_PCM_BYTES of PCM space (2048 samples x 2 channels
 *   x 4 bytes). Output is interleaved float32 (-1..1) or s16. At most 2
 *   channels: 5.1 is downmixed to stereo, and 7.1 or a PCE layout gives
 *   PIN_E_NOTSUP.
 * - The first packet after open or reset gives 0 samples (the decoder's
 *   delay). After that, packet k's samples are the audio of packet k (the
 *   same as ffmpeg's), so its pts applies. With pinmp4 (1.1.0), drop each
 *   packet's trim_start / trim_end samples from what the call returned:
 *   the first packet of an MP4 is normally all priming (pts -1024,
 *   trim_start 1024), which is exactly the packet that gives nothing.
 * - HE-AAC: info.sample_rate is the output rate (twice the AAC core's for
 *   SBR), info.frame_samples is 2048.
 * - Up to PIN_AAC_MAX_DECODERS (4) at a time per program.
 * - A call runs in your program's time: about 20 us per AAC-LC stereo
 *   packet on a PC (Pi 400 figures to come; HE-AAC costs more).
 * - On a kernel without these entries every call returns PIN_E_NOSYS.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_AAC_H
#define PINSTANT_PIN_AAC_H

#include <stdint.h>
#include <stddef.h>
#include <pinstant/pin.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline int pin_aac_open(const void *asc, uint32_t asc_len, uint32_t fmt, struct pin_aac_info *info)
{
    if (!PIN_ABI_HAS(__pin_abi, aac_open)) return PIN_E_NOSYS;
    return __pin_abi->aac_open(asc, asc_len, fmt, info);
}

static inline int64_t pin_aac_decode(int h, const void *pkt, uint32_t len, void *pcm, uint32_t pcm_cap,
                                     struct pin_aac_frame *out)
{
    if (!PIN_ABI_HAS(__pin_abi, aac_decode)) return PIN_E_NOSYS;
    return __pin_abi->aac_decode(h, pkt, len, pcm, pcm_cap, out);
}

static inline int pin_aac_reset(int h)
{
    if (!PIN_ABI_HAS(__pin_abi, aac_reset)) return PIN_E_NOSYS;
    return __pin_abi->aac_reset(h);
}

static inline int pin_aac_close(int h)
{
    if (!PIN_ABI_HAS(__pin_abi, aac_close)) return PIN_E_NOSYS;
    return __pin_abi->aac_close(h);
}

/* An AudioSpecificConfig (2 bytes) from a 7-byte ADTS header, for raw ADTS
 * streams: pass the frame without its header (7 bytes, or 9 with a CRC)
 * to pin_aac_decode. Returns the header length, or 0 if it isn't ADTS. */
static inline uint32_t pin_aac_asc_from_adts(const uint8_t *h, uint32_t n, uint8_t asc[2], uint32_t *frame_len)
{
    if (n < 7 || h[0] != 0xFF || (h[1] & 0xF6) != 0xF0) return 0;
    uint32_t ot = (uint32_t)(h[2] >> 6) + 1, sfi = (h[2] >> 2) & 15, ch = (uint32_t)((h[2] & 1) << 2) | (h[3] >> 6);
    uint32_t hl = (h[1] & 1) ? 7 : 9;
    uint32_t fl = ((uint32_t)(h[3] & 3) << 11) | ((uint32_t)h[4] << 3) | (h[5] >> 5);
    if (fl < hl) return 0;
    asc[0] = (uint8_t)(ot << 3 | sfi >> 1);
    asc[1] = (uint8_t)((sfi & 1) << 7 | ch << 3);
    if (frame_len) *frame_len = fl;
    return hl;
}

#ifdef __cplusplus
}
#endif
#endif /* PINSTANT_PIN_AAC_H */
