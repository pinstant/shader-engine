// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
// bridge_json.c - the `json` host module: json.decode(text) and
// json.encode(value). Written for untrusted input: bounded depth, no
// recursion deeper than JSON_DEPTH, every allocation through the Lua state
// (so the script's memory cap applies). JSON null decodes to nil.
#include "bridge_int.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JSON_DEPTH 48

struct jp { const char *p, *end; const char *err; };

static void ws(struct jp *j)
{
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r')) j->p++;
}

static int hex4(const char *p, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        int c = (unsigned char)p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

static void utf8_add(luaL_Buffer *b, unsigned cp)
{
    char u[4];
    int n;
    if (cp < 0x80) { u[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { u[0] = (char)(0xc0 | (cp >> 6)); u[1] = (char)(0x80 | (cp & 0x3f)); n = 2; }
    else if (cp < 0x10000) { u[0] = (char)(0xe0 | (cp >> 12)); u[1] = (char)(0x80 | ((cp >> 6) & 0x3f)); u[2] = (char)(0x80 | (cp & 0x3f)); n = 3; }
    else { u[0] = (char)(0xf0 | (cp >> 18)); u[1] = (char)(0x80 | ((cp >> 12) & 0x3f)); u[2] = (char)(0x80 | ((cp >> 6) & 0x3f)); u[3] = (char)(0x80 | (cp & 0x3f)); n = 4; }
    luaL_addlstring(b, u, (size_t)n);
}

static int p_string(lua_State *L, struct jp *j)
{
    luaL_Buffer b;
    j->p++;                                            // opening quote
    luaL_buffinit(L, &b);
    for (;;) {
        const char *s = j->p;
        while (j->p < j->end && *j->p != '"' && *j->p != '\\' && (unsigned char)*j->p >= 0x20) j->p++;
        luaL_addlstring(&b, s, (size_t)(j->p - s));
        if (j->p >= j->end || (unsigned char)*j->p < 0x20) { luaL_pushresult(&b); lua_pop(L, 1); j->err = "unterminated string"; return -1; }
        if (*j->p == '"') { j->p++; break; }
        j->p++;                                        // backslash
        if (j->p >= j->end) { luaL_pushresult(&b); lua_pop(L, 1); j->err = "bad escape"; return -1; }
        char c = *j->p++;
        switch (c) {
        case '"': case '\\': case '/': luaL_addchar(&b, c); break;
        case 'b': luaL_addchar(&b, '\b'); break;
        case 'f': luaL_addchar(&b, '\f'); break;
        case 'n': luaL_addchar(&b, '\n'); break;
        case 'r': luaL_addchar(&b, '\r'); break;
        case 't': luaL_addchar(&b, '\t'); break;
        case 'u': {
            unsigned cp, lo;
            if (j->end - j->p < 4 || hex4(j->p, &cp)) { luaL_pushresult(&b); lua_pop(L, 1); j->err = "bad \\u escape"; return -1; }
            j->p += 4;
            if (cp >= 0xd800 && cp < 0xdc00 && j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u' &&
                !hex4(j->p + 2, &lo) && lo >= 0xdc00 && lo < 0xe000) {
                cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                j->p += 6;
            } else if (cp >= 0xd800 && cp < 0xe000) cp = 0xfffd;
            utf8_add(&b, cp);
            break;
        }
        default: luaL_pushresult(&b); lua_pop(L, 1); j->err = "bad escape"; return -1;
        }
    }
    luaL_pushresult(&b);
    return 0;
}

// A scalar (string, number, true, false, null) at j->p: pushes it.
static int p_scalar(lua_State *L, struct jp *j)
{
    char c = *j->p;
    if (c == '"') return p_string(L, j);
    if (j->end - j->p >= 4 && !memcmp(j->p, "true", 4)) { j->p += 4; lua_pushboolean(L, 1); return 0; }
    if (j->end - j->p >= 5 && !memcmp(j->p, "false", 5)) { j->p += 5; lua_pushboolean(L, 0); return 0; }
    if (j->end - j->p >= 4 && !memcmp(j->p, "null", 4)) { j->p += 4; lua_pushnil(L); return 0; }
    if (c == '-' || (c >= '0' && c <= '9')) {
        char num[40];
        size_t k = 0;
        int isfloat = 0;
        while (j->p < j->end && k < sizeof num - 1) {
            char d = *j->p;
            if (d >= '0' && d <= '9') {}
            else if (d == '-' || d == '+') {}
            else if (d == '.' || d == 'e' || d == 'E') isfloat = 1;
            else break;
            num[k++] = d;
            j->p++;
        }
        num[k] = 0;
        if (k == sizeof num - 1) { j->err = "number too long"; return -1; }
        char *e;
        if (!isfloat) {
            long long v = strtoll(num, &e, 10);
            if (*e) { j->err = "bad number"; return -1; }
            lua_pushinteger(L, (lua_Integer)v);
        } else {
            double v = strtod(num, &e);
            if (*e) { j->err = "bad number"; return -1; }
            lua_pushnumber(L, v);
        }
        return 0;
    }
    j->err = "unexpected character";
    return -1;
}

// The decoder is a loop with its own stack, not a recursion, so that a long
// text can be decoded over several slices (pin_lua_pause). Its state lives
// in a userdata at stack index 2; index 1 is the text; open containers and
// pending keys are above.
enum { JM_VALUE, JM_KEY, JM_AFTER };
struct jdec {
    size_t pos, mark;                  // mark: where the work was last counted
    int    depth, mode;
    char   kind[JSON_DEPTH + 1];       // 'o' or 'a' per open container
    lua_Integer n[JSON_DEPTH + 1];     // array length so far
};

static int j_fail(lua_State *L, const char *err, size_t pos)
{
    lua_settop(L, 2);
    luaL_pushfail(L);
    lua_pushfstring(L, "json: %s at byte %d", err ? err : "error", (int)pos + 1);
    return 2;
}

static int j_run(lua_State *L, int status, lua_KContext ctx)
{
    (void)status; (void)ctx;
    size_t len;
    const char *s = lua_tolstring(L, 1, &len);
    struct jdec *d = lua_touserdata(L, 2);
    struct jp j = { s + d->pos, s + len, 0 };
    for (;;) {
        // every 4 KiB of text: count it; give the slice back when it is used up
        if ((size_t)(j.p - s) - d->mark >= 4096) {
            size_t done = (size_t)(j.p - s);
            uint32_t units = (uint32_t)(done - d->mark);
            d->mark = d->pos = done;
            if (pin_lua_work(L, units)) pin_lua_pause(L, j_run, 0);      // returns only if it cannot pause
        }
        luaL_checkstack(L, 6, "json");
        ws(&j);
        if (d->mode == JM_AFTER) {                       // a value is on top: give it to its parent
            if (!d->depth) break;
            char k = d->kind[d->depth - 1];
            if (k == 'o') lua_rawset(L, -3);
            else lua_rawseti(L, -2, ++d->n[d->depth - 1]);
            if (j.p < j.end && *j.p == ',') { j.p++; d->mode = k == 'o' ? JM_KEY : JM_VALUE; continue; }
            if (j.p < j.end && *j.p == (k == 'o' ? '}' : ']')) { j.p++; d->depth--; continue; }   // the container is the value now
            return j_fail(L, k == 'o' ? "expected ',' or '}'" : "expected ',' or ']'", (size_t)(j.p - s));
        }
        if (d->mode == JM_KEY) {
            if (j.p >= j.end || *j.p != '"') return j_fail(L, "expected a key", (size_t)(j.p - s));
            if (p_string(L, &j)) return j_fail(L, j.err, (size_t)(j.p - s));
            ws(&j);
            if (j.p >= j.end || *j.p != ':') return j_fail(L, "expected ':'", (size_t)(j.p - s));
            j.p++;
            d->mode = JM_VALUE;
            continue;
        }
        if (j.p >= j.end) return j_fail(L, "unexpected end", (size_t)(j.p - s));
        if (*j.p == '{' || *j.p == '[') {
            char k = *j.p == '{' ? 'o' : 'a';
            if (d->depth >= JSON_DEPTH) return j_fail(L, "nested too deeply", (size_t)(j.p - s));
            j.p++;
            lua_newtable(L);
            ws(&j);
            if (j.p < j.end && *j.p == (k == 'o' ? '}' : ']')) { j.p++; d->mode = JM_AFTER; continue; }   // empty
            d->kind[d->depth] = k;
            d->n[d->depth] = 0;
            d->depth++;
            d->mode = k == 'o' ? JM_KEY : JM_VALUE;
            continue;
        }
        if (p_scalar(L, &j)) return j_fail(L, j.err, (size_t)(j.p - s));
        d->mode = JM_AFTER;
    }
    ws(&j);
    if (j.p != j.end) return j_fail(L, "text after the value", (size_t)(j.p - s));
    return 1;
}

// json.decode(text) -> value | nil, message
static int j_decode(lua_State *L)
{
    luaL_checkstring(L, 1);
    lua_settop(L, 1);
    struct jdec *d = lua_newuserdatauv(L, sizeof *d, 0);
    memset(d, 0, sizeof *d);
    d->mode = JM_VALUE;
    return j_run(L, 0, 0);
}

#define ENCODE_MAX (2u << 20)

static void e_string(struct sb *b, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    sb_put(b, "\"", 1);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { char e[2] = { '\\', (char)c }; sb_put(b, e, 2); }
        else if (c < 0x20) { char e[6] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15] }; sb_put(b, e, 6); }
        else sb_put(b, s + i, 1);
    }
    sb_put(b, "\"", 1);
}

// Encode the value at idx into b. Raises nothing: returns 0 or a message.
// (b lives in a userdata with a finalizer, but not raising keeps it simple.)
static const char *e_value(lua_State *L, int idx, struct sb *b, int depth)
{
    const char *err = 0;
    if (depth > JSON_DEPTH) return "json: nested too deeply (or a table refers to itself)";
    if (!lua_checkstack(L, 6)) return "json: out of stack";
    if (b->fail || b->n > ENCODE_MAX) return "json: the text would be too large";
    idx = lua_absindex(L, idx);
    switch (lua_type(L, idx)) {
    case LUA_TNIL: sb_str(b, "null"); break;
    case LUA_TBOOLEAN: sb_str(b, lua_toboolean(L, idx) ? "true" : "false"); break;
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx)) sb_fmt(b, "%lld", (long long)lua_tointeger(L, idx));
        else {
            double v = lua_tonumber(L, idx);
            if (v != v || v - v != 0) sb_str(b, "null");
            else sb_fmt(b, "%.14g", v);
        }
        break;
    case LUA_TSTRING: {
        size_t n;
        const char *s = lua_tolstring(L, idx, &n);
        e_string(b, s, n);
        break;
    }
    case LUA_TTABLE: {
        lua_Integer n = (lua_Integer)lua_rawlen(L, idx);
        if (n > 0) {
            sb_put(b, "[", 1);
            for (lua_Integer i = 1; i <= n && !err; i++) {
                if (i > 1) sb_put(b, ",", 1);
                lua_rawgeti(L, idx, i);
                err = e_value(L, -1, b, depth + 1);
                lua_pop(L, 1);
            }
            sb_put(b, "]", 1);
        } else {
            int first = 1;
            sb_put(b, "{", 1);
            lua_pushnil(L);
            while (lua_next(L, idx)) {
                if (lua_type(L, -2) == LUA_TSTRING && !err) {
                    size_t kn;
                    const char *k = lua_tolstring(L, -2, &kn);
                    if (!first) sb_put(b, ",", 1);
                    first = 0;
                    e_string(b, k, kn);
                    sb_put(b, ":", 1);
                    err = e_value(L, -1, b, depth + 1);
                }
                lua_pop(L, 1);
            }
            sb_put(b, "}", 1);
        }
        break;
    }
    default: return "json: only nil, booleans, numbers, strings and tables can be encoded";
    }
    return err;
}

static int sb_gc(lua_State *L)
{
    sb_free((struct sb *)lua_touserdata(L, 1));
    return 0;
}

// json.encode(value) -> text. Tables with a sequence part become arrays,
// others objects (string keys only); an empty table is {}.
static int j_encode(lua_State *L)
{
    luaL_checkany(L, 1);
    lua_settop(L, 1);
    struct sb *b = lua_newuserdatauv(L, sizeof *b, 0);
    memset(b, 0, sizeof *b);
    if (luaL_newmetatable(L, "pin.bridge.sb")) { lua_pushcfunction(L, sb_gc); lua_setfield(L, -2, "__gc"); }
    lua_setmetatable(L, -2);
    const char *err = e_value(L, 1, b, 0);
    if (!err && (b->fail || b->n > ENCODE_MAX)) err = "json: the text would be too large";
    if (err) { sb_free(b); return luaL_error(L, "%s", err); }
    lua_pushlstring(L, b->p ? b->p : "", b->n);
    sb_free(b);
    return 1;
}

int br_open_json(lua_State *L)
{
    static const luaL_Reg f[] = { { "decode", j_decode }, { "encode", j_encode }, { 0, 0 } };
    luaL_newlib(L, f);
    return 1;
}
