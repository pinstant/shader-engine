// engine.c - libpin helpers for engines (launch info, engine folders, save
// states) and the overlay tab. See include/pinstant/pin_engine.h.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <pinstant/pin.h>
#include <pinstant/pin_engine.h>

#define A (__pin_abi)

int   __pin_root_write(uint32_t root, const char *path, const void *data, size_t len);
void *__pin_root_load(uint32_t root, const char *path, size_t *len);

/* ------------------------------------------------------------ launch info */
const struct pin_engine_launch *pin_engine_launch(void)
{
    const struct pin_boot *b = pin_boot_info();
    if (!b || b->app_type != PIN_APP_ENGINE) return 0;
    const struct pin_engine_launch *l = b->engine;
    if (!l || l->size < offsetof(struct pin_engine_launch, flags) || !l->content_count) return 0;
    return l;
}

int pin_is_engine(void)
{
    const struct pin_boot *b = pin_boot_info();
    return b && b->app_type == PIN_APP_ENGINE;
}

const char *pin_engine_format(void)
{
    const struct pin_engine_launch *l = pin_engine_launch();
    return l && l->format ? l->format : "";
}

const char *pin_engine_game_id(void)
{
    const struct pin_engine_launch *l = pin_engine_launch();
    return l && l->game_id ? l->game_id : "";
}

int pin_engine_content_count(void)
{
    const struct pin_engine_launch *l = pin_engine_launch();
    return l ? (int)l->content_count : 0;
}

const char *pin_engine_content(int i)
{
    const struct pin_engine_launch *l = pin_engine_launch();
    if (!l || i < 0 || (uint32_t)i >= l->content_count) return 0;
    return l->content[i];
}

const char *pin_engine_manifest(void)
{
    const struct pin_engine_launch *l = pin_engine_launch();
    return l && l->manifest_json ? l->manifest_json : "";
}

/* Tiny JSON walker: enough to find a string value by key at depth 1 or 2
 * ("title", "creator.name"). Not a validator. */
static const char *skip_ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++; return p; }

static const char *skip_str(const char *p)          /* p at '"' -> after closing '"' */
{
    for (p++; *p && *p != '"'; p++)
        if (*p == '\\' && p[1]) p++;
    return *p ? p + 1 : p;
}

static const char *skip_val(const char *p)
{
    p = skip_ws(p);
    if (*p == '"') return skip_str(p);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        for (; *p; p++) {
            if (*p == '"') { p = skip_str(p) - 1; continue; }
            if (*p == '{' || *p == '[') depth++;
            else if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']') p++;
    return p;
}

/* p at '{': returns pointer to the value of key, or NULL */
static const char *obj_find(const char *p, const char *key, size_t klen)
{
    p = skip_ws(p);
    if (*p != '{') return 0;
    p++;
    for (;;) {
        p = skip_ws(p);
        if (*p != '"') return 0;
        const char *k = p + 1, *ke = skip_str(p) - 1;
        p = skip_ws(ke + 1);
        if (*p != ':') return 0;
        p = skip_ws(p + 1);
        if ((size_t)(ke - k) == klen && !memcmp(k, key, klen)) return p;
        p = skip_ws(skip_val(p));
        if (*p != ',') return 0;
        p++;
    }
}

int pin_engine_manifest_str(const char *key, char *out, size_t cap)
{
    const char *p = pin_engine_manifest();
    const char *dot = strchr(key, '.');
    if (dot) {
        p = obj_find(p, key, (size_t)(dot - key));
        if (!p) return -1;
        key = dot + 1;
    }
    p = p ? obj_find(p, key, strlen(key)) : 0;
    if (!p || *p != '"') return -1;
    size_t n = 0;
    for (p++; *p && *p != '"'; p++) {
        char c = *p;
        if (c == '\\' && p[1]) {
            p++;
            c = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == 'u' ? '?' : *p;
            if (*p == 'u') { int k = 0; while (k < 4 && p[1]) { p++; k++; } }
        }
        if (out && n + 1 < cap) out[n] = c;
        n++;
    }
    if (out && cap) out[n < cap ? n : cap - 1] = 0;
    return (int)n;
}

/* ------------------------------------------------------------ engine files */
void *pin_engine_data_load(const char *path, size_t *len)
{
    return __pin_root_load(pin_is_engine() ? PIN_ROOT_ENGINE : PIN_ROOT_GAME, path, len);
}

int pin_engine_settings_write(const char *path, const void *data, size_t len)
{
    return __pin_root_write(pin_is_engine() ? PIN_ROOT_ENGINE_SAVE : PIN_ROOT_SAVE, path, data, len);
}

void *pin_engine_settings_load(const char *path, size_t *len)
{
    return __pin_root_load(pin_is_engine() ? PIN_ROOT_ENGINE_SAVE : PIN_ROOT_SAVE, path, len);
}

/* ------------------------------------------------------------ overlay */
int pin_overlay_set(const char *title, const struct pin_overlay_item *items, uint32_t count)
{
    if (!PIN_ABI_HAS(A, overlay_set)) return PIN_E_NOSYS;
    return A->overlay_set(title, items, count);
}

int pin_overlay_update(const struct pin_overlay_item *item)
{
    if (!PIN_ABI_HAS(A, overlay_update)) return PIN_E_NOSYS;
    return A->overlay_update(item);
}

int pin_overlay_slot_image(uint32_t item_id, uint32_t slot, const void *px, uint32_t w, uint32_t h, uint32_t stride)
{
    if (!PIN_ABI_HAS(A, overlay_slot_image)) return PIN_E_NOSYS;
    return A->overlay_slot_image(item_id, slot, px, w, h, stride);
}

int pin_overlay_clear(void) { return pin_overlay_set(0, 0, 0); }

/* ------------------------------------------------------------ save states */
#define THUMB_MAGIC 0x424D4854u     /* "THMB" */
struct thumb_hdr { uint32_t magic, w, h, stride; };

static void state_path(char *o, size_t cap, int slot, const char *ext)
{
    snprintf(o, cap, "states/%d.%s", slot, ext);
}

int pin_state_write(int slot, const void *data, size_t len, const void *thumb, uint32_t tw, uint32_t th)
{
    char p[64];
    if (slot < 0) return PIN_E_INVAL;
    if (thumb && tw && th) {
        if (tw > 640 || th > 360) return PIN_E_INVAL;
        size_t n = sizeof(struct thumb_hdr) + (size_t)tw * th * 4;
        uint8_t *b = malloc(n);
        if (!b) return PIN_E_NOMEM;
        struct thumb_hdr hd = { THUMB_MAGIC, tw, th, tw * 4 };
        memcpy(b, &hd, sizeof hd);
        memcpy(b + sizeof hd, thumb, (size_t)tw * th * 4);
        state_path(p, sizeof p, slot, "thumb");
        int r = pin_save_write(p, b, n);
        free(b);
        if (r < 0) return r;
    }
    state_path(p, sizeof p, slot, "state");
    return pin_save_write(p, data, len);
}

void *pin_state_load(int slot, size_t *len)
{
    char p[64];
    state_path(p, sizeof p, slot, "state");
    return pin_save_load(p, len);
}

int pin_state_exists(int slot)
{
    char p[64];
    state_path(p, sizeof p, slot, "state");
    return pin_save_exists(p);
}

int pin_state_delete(int slot)
{
    char p[64];
    state_path(p, sizeof p, slot, "thumb");
    pin_save_delete(p);
    state_path(p, sizeof p, slot, "state");
    return pin_save_delete(p);
}

int pin_state_show_thumb(uint32_t item_id, int slot)
{
    char p[64];
    size_t n = 0;
    state_path(p, sizeof p, slot, "thumb");
    uint8_t *b = pin_save_load(p, &n);
    if (!b) return pin_overlay_slot_image(item_id, (uint32_t)slot, 0, 0, 0, 0);
    struct thumb_hdr hd;
    int r = PIN_E_IO;
    if (n >= sizeof hd) {
        memcpy(&hd, b, sizeof hd);
        if (hd.magic == THUMB_MAGIC && hd.w && hd.h && hd.stride >= hd.w * 4 &&
            n >= sizeof hd + (size_t)hd.stride * hd.h)
            r = pin_overlay_slot_image(item_id, (uint32_t)slot, b + sizeof hd, hd.w, hd.h, hd.stride);
    }
    free(b);
    return r;
}
