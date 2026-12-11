// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
// pinsys_bridge.c - what the installer and the store list know about store
// bridges (docs/store-bridge.md). libpinsys does not run bridges: the shell
// does (libpinshell, shell_bridge.c). This file holds the rules that must
// hold whoever runs them:
//   - a bridge package ("type": "bridge") is a script, a manifest and art;
//   - a package that came out of a bridge is engine-run data and nothing else;
//   - an installed bridge is a store entry "bridge://<package id>", made at
//     install and removed at uninstall, with a store id derived from the
//     package id.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pinstant/pin.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"
#include "json.h"
#include "sha256.h"

#define A (__pin_abi)

static int pkg_id_ok(const char *id)
{
    size_t n = strlen(id);
    if (!n || n > 64 || !strchr(id, '.')) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return 0;
    }
    return 1;
}

// "bridge://<package id>" exactly (no path): the id, or 0.
const char *pinsys_bridge_url_id(const char *url)
{
    return url && !strncmp(url, "bridge://", 9) && pkg_id_ok(url + 9) ? url + 9 : 0;
}

int pinsys_store_is_bridge(int i) { return pinsys_bridge_url_id(pinsys_store_url(i)) != 0; }

// The same derivation as the bridge host's (libpinbridge br_store_id).
void pinsys_bridge_store_id(char out[40], const char *package_id)
{
    sha256_ctx c;
    uint8_t d[32];
    char h[65];
    sha256_init(&c);
    sha256_update(&c, "pinstant-bridge:", 16);
    sha256_update(&c, package_id, strlen(package_id));
    sha256_final(&c, d);
    d[6] = (uint8_t)((d[6] & 0x0f) | 0x50);
    d[8] = (uint8_t)((d[8] & 0x3f) | 0x80);
    sha256_hex(d, h);
    snprintf(out, 40, "%.8s-%.4s-%.4s-%.4s-%.12s", h, h + 8, h + 12, h + 16, h + 20);
}

static int str_is(const char *js, const json_tok_t *t, int n, int o, const char *key, const char *want)
{
    char v[40] = "";
    return json_obj_get(js, t, n, o, key) >= 0 && json_get_str(js, t, n, o, key, v, sizeof v) >= 0 && !strcmp(v, want);
}

static int has_suffix(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

static int art_path_ok(const char *p)
{
    if (strncmp(p, "media/", 6) || strchr(p + 6, '/')) return 0;
    return has_suffix(p, ".png") || has_suffix(p, ".jpg");
}

// ---- rules for a package whose manifest says "type": "bridge" ----
// Only data the bridge host reads: the script, art, a licence text. The
// full bridge object is validated by the host when it opens the bridge.
// 1 = it is a bridge and the rules hold, 0 = not a bridge, < 0 = refused.
int pinsys_bridge_package_check(const char *raw, size_t len, const char *const *paths, int npaths, char *title, size_t title_cap)
{
    int max = (int)(len / 2) + 64, r = 0;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    if (!t) return PIN_E_NOMEM;
    int n = json_parse(raw, len, t, max);
    if (n <= 0 || t[0].type != JSON_OBJ || !str_is(raw, t, n, 0, "type", "bridge")) goto out;
    r = PINSYS_E_FORMAT;
    static const char *const never[] = { "entry", "permissions", "provides", "requires", "sdk_api", "abi", "presentation", "background" };
    for (size_t i = 0; i < sizeof never / sizeof never[0]; i++)
        if (json_obj_get(raw, t, n, 0, never[i]) >= 0) { pinsys_fail(r, "bridge package: \"%s\" is not allowed in a bridge", never[i]); goto out; }
    int b = json_obj_get(raw, t, n, 0, "bridge");
    if (b < 0 || t[b].type != JSON_OBJ) { pinsys_fail(r, "bridge package: no \"bridge\" object"); goto out; }
    // declared output: this console installs data-only bridges
    int d = json_obj_get(raw, t, n, b, "delivers");
    if (d < 0 || t[d].type != JSON_ARR || t[d].size != 1 || !json_streq(raw, &t[json_arr_get(t, n, d, 0)], "data")) {
        pinsys_fail(r, "bridge package: this console accepts bridges that deliver \"data\" only");
        goto out;
    }
    char script[64] = "bridge.lua";
    if (json_obj_get(raw, t, n, b, "script") >= 0 && json_get_str(raw, t, n, b, "script", script, sizeof script) < 0) { pinsys_fail(r, "bridge package: bad \"bridge.script\""); goto out; }
    if (!has_suffix(script, ".lua") || strchr(script, '/')) { pinsys_fail(r, "bridge package: the script must be a .lua file at the top of the package"); goto out; }
    int have_script = 0;
    for (int i = 0; i < npaths; i++) {
        const char *p = paths[i];
        if (!strcmp(p, script)) { have_script = 1; continue; }
        if (art_path_ok(p) || !strcmp(p, "LICENSE") || !strcmp(p, "LICENSE.txt")) continue;
        pinsys_fail(r, "bridge package: %s is not allowed (a bridge is its script, manifest and art)", p);
        goto out;
    }
    if (!have_script) { pinsys_fail(r, "bridge package: %s is missing", script); goto out; }
    if (title && title_cap) { title[0] = 0; json_get_str(raw, t, n, 0, "title", title, title_cap); }
    r = 1;
out:
    free(t);
    return r;
}

// ---- rules for a package that came from a bridge store ----
// Whatever the bridge sent, only this shape installs: an engine-run game
// (no program, no permissions), whose id carries the bridge's prefix, made
// of content/ and media/ files. 0 = ok.
int pinsys_bridged_item_check(const char *bridge_id, const char *raw, size_t len, const char *const *paths, int npaths)
{
    char mp[160], prefix[40] = "", item_id[80] = "", type[16] = "game";
    size_t blen = 0;
    int r = PINSYS_E_VERIFY, ok = 0;
    snprintf(mp, sizeof mp, PINSYS_GAMES "/%s/manifest.json", bridge_id);
    char *bjs = pinsys_read_file(PIN_ROOT_CARD, mp, &blen);
    if (bjs) {
        json_tok_t bt[256];
        int bn = json_parse(bjs, blen, bt, 256);
        int b = bn > 0 ? json_obj_get(bjs, bt, bn, 0, "bridge") : -1;
        if (b >= 0) json_get_str(bjs, bt, bn, b, "id_prefix", prefix, sizeof prefix);
        free(bjs);
    }
    if (!prefix[0]) return pinsys_fail(r, "bridge %s is not installed", bridge_id);
    int max = (int)(len / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    if (!t) return PIN_E_NOMEM;
    int n = json_parse(raw, len, t, max);
    if (n <= 0 || t[0].type != JSON_OBJ) { pinsys_fail(r, "bridged item: bad manifest"); goto out; }
    json_get_str(raw, t, n, 0, "id", item_id, sizeof item_id);
    if (json_obj_get(raw, t, n, 0, "type") >= 0 && json_get_str(raw, t, n, 0, "type", type, sizeof type) < 0) type[0] = 0;
    size_t pl = strlen(prefix);
    if (strncmp(item_id, prefix, pl) || item_id[pl] != '.' || !item_id[pl + 1]) { pinsys_fail(r, "bridged item: its id must start with %s.", prefix); goto out; }
    if (strcmp(type, "game")) { pinsys_fail(r, "bridged item: only engine-run games can come from a bridge"); goto out; }
    static const char *const never[] = { "entry", "permissions", "provides", "sdk_api", "abi", "presentation", "background" };
    for (size_t i = 0; i < sizeof never / sizeof never[0]; i++)
        if (json_obj_get(raw, t, n, 0, never[i]) >= 0) { pinsys_fail(r, "bridged item: \"%s\" is not allowed", never[i]); goto out; }
    int rq = json_obj_get(raw, t, n, 0, "requires");
    char fmt[40] = "";
    if (rq < 0 || t[rq].type != JSON_OBJ || json_get_str(raw, t, n, rq, "format", fmt, sizeof fmt) < 0 || !fmt[0]) { pinsys_fail(r, "bridged item: it must name the format an engine runs"); goto out; }
    for (int i = 0; i < npaths; i++)
        if (strncmp(paths[i], "content/", 8) && !art_path_ok(paths[i])) { pinsys_fail(r, "bridged item: %s is not allowed (content/ and media/ only)", paths[i]); goto out; }
    ok = 1;
out:
    free(t);
    return ok ? 0 : r;
}

// ---- the store entry of an installed bridge ----
// After a bridge package was installed: list it as a store (once).
// List an installed bridge as a store if it is not listed yet.
// 0 = it was there, 1 = added, < 0 = error.
int pinsys_bridge_ensure(const char *id, const char *title)
{
    char url[128];
    struct pinsys_store_identity ident;
    if (!pkg_id_ok(id)) return PIN_E_INVAL;
    snprintf(url, sizeof url, "bridge://%s", id);
    if (pinsys_store_find(0, url) >= 0) return 0;
    memset(&ident, 0, sizeof ident);
    pinsys_bridge_store_id(ident.store_id, id);
    snprintf(ident.name, sizeof ident.name, "%s", title && title[0] ? title : id);
    int r = pinsys_store_add_bridge(url, &ident);
    return r < 0 ? r : 1;
}

int pinsys_bridge_installed(const char *id, const char *title)
{
    char cache[160];
    if (!pkg_id_ok(id)) return PIN_E_INVAL;
    snprintf(cache, sizeof cache, PINSYS_CACHE "/bridge/%s", id);
    pinsys_rmtree(PIN_ROOT_CARD, cache);                 // an update: nothing built by the old script is reused
    int r = pinsys_bridge_ensure(id, title);
    return r < 0 ? r : 0;
}

// Before a package is removed: if it is a bridge, its store entry and its
// cache go too. Games installed through it stay (their store is then "gone").
void pinsys_bridge_removed(const char *id)
{
    char url[128], cache[160];
    if (!pkg_id_ok(id)) return;
    snprintf(url, sizeof url, "bridge://%s", id);
    int i = pinsys_store_find(0, url);
    if (i > 0) pinsys_store_remove(i);
    snprintf(cache, sizeof cache, PINSYS_CACHE "/bridge/%s", id);
    pinsys_rmtree(PIN_ROOT_CARD, cache);
}

// Bridge entries whose package is no longer on the card (removed on a PC,
// another card): drop them. Call with the card mounted. Returns how many.
int pinsys_bridge_reconcile(void)
{
    int dropped = 0;
    for (int i = pinsys_store_count() - 1; i > 0; i--) {
        const char *id = pinsys_bridge_url_id(pinsys_store_url(i));
        if (!id) continue;
        char p[160];
        struct pin_stat st;
        snprintf(p, sizeof p, PINSYS_GAMES "/%s/manifest.json", id);
        if (A->fs_stat(PIN_ROOT_CARD, p, &st) == PIN_E_NOENT) {
            char cache[160];
            snprintf(cache, sizeof cache, PINSYS_CACHE "/bridge/%s", id);
            pinsys_rmtree(PIN_ROOT_CARD, cache);
            if (!pinsys_store_remove(i)) dropped++;
        }
    }
    return dropped;
}
