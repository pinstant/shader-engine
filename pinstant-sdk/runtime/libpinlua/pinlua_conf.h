// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
//
// pinlua_conf.h - force-included (-include) into every vendored Lua source
// file. It uses the configuration points Lua already has (llimits.h,
// lauxlib.h) so the vendored sources stay unmodified, plus the one hook
// added by patches/0001-lstrlib-pattern-step-hook.patch.
#ifndef PINLUA_CONF_H
#define PINLUA_CONF_H

struct lua_State;

// A coroutine was created / is being freed: the runtime counts them.
void pinlua_thread_new(struct lua_State *L, struct lua_State *L1);
void pinlua_thread_free(struct lua_State *L, struct lua_State *L1);
#define luai_userstatethread(L, L1) pinlua_thread_new((struct lua_State *)(L), (struct lua_State *)(L1))
#define luai_userstatefree(L, L1)   pinlua_thread_free((struct lua_State *)(L), (struct lua_State *)(L1))

// One step of the pattern matcher (string.find/match/gmatch/gsub). Those
// loops run in C, where the instruction-count hook cannot see them.
void pinlua_pattern_step(struct lua_State *L);
#define luai_patternstep(L) pinlua_pattern_step((struct lua_State *)(L))

// Lua's own "print", warnings and panic message go to the runtime's log,
// never to stdout/stderr.
void pinlua_write(const char *s, unsigned long len);
void pinlua_write_error(const char *fmt, const char *arg);
#define lua_writestring(s, l)      pinlua_write((s), (unsigned long)(l))
#define lua_writeline()            pinlua_write("\n", 1)
#define lua_writestringerror(s, p) pinlua_write_error((s), (const char *)(p))

#endif
