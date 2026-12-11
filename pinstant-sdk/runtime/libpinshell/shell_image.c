// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// shell_image.c - PNG/JPEG -> ARGB8888 for pin_shell art. Holds the one copy
// of stb_image (v2.34, Sean Barrett, MIT / public domain - see the end of
// stb_image.h), built static (no stbi_* symbols leak into the app), from
// memory only, PNG + JPEG (the store's smaller art variants are JPEG).

#include <stdlib.h>
#include <string.h>
#include "pinshell_int.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_FAILURE_STRINGS
#define STBI_ASSERT(x) ((void)0)
#define STBI_MAX_DIMENSIONS 8192
#if defined(__aarch64__)
#define STBI_NEON
#else
#define STBI_NO_SIMD
#endif
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif
#include "stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

uint32_t *ps_decode_image(const void *data, size_t len, int *w, int *h)
{
    int x = 0, y = 0, comp = 0;
    if (!data || !len || len > 0x7fffffff) return 0;
    unsigned char *p = stbi_load_from_memory(data, (int)len, &x, &y, &comp, 4);
    if (!p) return 0;
    // bytes R,G,B,A -> u32 0xAARRGGBB, in place
    uint32_t *px = (uint32_t *)(void *)p;
    size_t n = (size_t)x * (size_t)y;
    for (size_t i = 0; i < n; i++) {
        const unsigned char *c = p + i * 4;
        px[i] = (uint32_t)c[3] << 24 | (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
    }
    *w = x;
    *h = y;
    return px;   // stbi uses malloc (STBI_MALLOC default): free() releases it
}
