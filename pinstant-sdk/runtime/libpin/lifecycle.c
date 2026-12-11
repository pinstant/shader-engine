// lifecycle.c - libpin: pin_request_quit / pin_request_suspend
// (pin_lifecycle.h) over the kernel's sys_request_quit / sys_request_suspend
// (ABI rc9), and pin_loading (the app watcher's loading hint). The events
// they lead to are tracked in input.c.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <pinstant/pin.h>

void __pin_input_local_quit(void);   // input.c: raise pin_quit_requested() ourselves

#ifdef PIN_REQUEST_CHECK
#define HAS(fn) (__pin_abi && PIN_ABI_HAS(__pin_abi, fn))
static int req_quit(uint32_t f) { return HAS(sys_request_quit) ? __pin_abi->sys_request_quit(f) : PIN_E_NOSYS; }
static int req_suspend(uint32_t f) { return HAS(sys_request_suspend) ? __pin_abi->sys_request_suspend(f) : PIN_E_NOSYS; }
int pin_loading(uint32_t ms) { return HAS(sys_loading) ? __pin_abi->sys_loading(ms) : PIN_E_NOSYS; }
#define CHECK_FLAG PIN_REQUEST_CHECK
#else                                 // header from before rc9
static int req_quit(uint32_t f) { (void)f; return PIN_E_NOSYS; }
static int req_suspend(uint32_t f) { (void)f; return PIN_E_NOSYS; }
int pin_loading(uint32_t ms) { (void)ms; return PIN_E_NOSYS; }
#define CHECK_FLAG 1u
#endif

int pin_request_quit(void)
{
    int r = req_quit(0);
    if (r != PIN_E_NOSYS) return r;
    __pin_input_local_quit();         // older kernel: the same path, from libpin
    return 0;
}

int pin_can_request_quit(void)
{
    int r = req_quit(CHECK_FLAG);
    return r == PIN_E_NOSYS ? 0 : r;
}

int pin_request_suspend(void) { return req_suspend(0); }
int pin_can_request_suspend(void) { return req_suspend(CHECK_FLAG); }
