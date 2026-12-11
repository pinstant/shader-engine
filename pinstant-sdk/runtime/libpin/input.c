// input.c - libpin input helpers (keyboard state, edges, quit requests).
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors

#include <string.h>
#include <pinstant/pin.h>

static uint8_t held[32], down_edge[32], up_edge[32];
static int quit, paused, suspending, save_edge, local_quit;
static uint32_t pad_held[PIN_PAD_SLOTS], pad_down[PIN_PAD_SLOTS], pad_up[PIN_PAD_SLOTS];
static int16_t pad_ax[PIN_PAD_SLOTS][PIN_PAD_AXES];
static uint8_t pad_on[PIN_PAD_SLOTS];
static void players_pause_boundary(void);
void (*pin_input_event_hook)(const struct pin_event *ev);

/* overlay-tab events kept for pin_overlay_next() (pin_engine.h) */
static struct pin_event ovq[16];
static unsigned ovq_head, ovq_tail;

static inline void setbit(uint8_t *m, int u, int v)
{
    if (v) m[u >> 3] |= (uint8_t)(1u << (u & 7));
    else m[u >> 3] &= (uint8_t)~(1u << (u & 7));
}
static inline int getbit(const uint8_t *m, int u) { return (m[u >> 3] >> (u & 7)) & 1; }

static void apply(const struct pin_event *e)
{
    switch (e->type) {
    case PIN_EV_KEY_DOWN:
        if (e->code < 256) {
            if (!getbit(held, e->code)) setbit(down_edge, e->code, 1);
            setbit(held, e->code, 1);
        }
        break;
    case PIN_EV_KEY_UP:
        if (e->code < 256) {
            if (getbit(held, e->code)) setbit(up_edge, e->code, 1);
            setbit(held, e->code, 0);
        }
        break;
    case PIN_EV_QUIT_REQUEST:
        save_edge = 1;                      // pin_lifecycle.h: one save path for quit and suspend
        quit = 1;
        break;
    case PIN_EV_CARD_REMOVED:
        quit = 1;
        break;
    case PIN_EV_SUSPENDING:
        save_edge = 1;
        suspending = 1;
        break;
    case PIN_EV_PAUSED:
        players_pause_boundary();
        paused = 1;
        memset(held, 0, sizeof held);       // keys released while the overlay had input
        memset(pad_held, 0, sizeof pad_held);
        break;
    case PIN_EV_RESUMED:
        players_pause_boundary();
        paused = 0;
        suspending = 0;
        break;
    case PIN_EV_PAD_BUTTON:
        if (e->device >= 1 && e->device <= PIN_PAD_SLOTS && e->code < 32) {
            int sl = e->device - 1;
            uint32_t bit = 1u << e->code;
            pad_on[sl] = 1;
            if (e->value) { if (!(pad_held[sl] & bit)) pad_down[sl] |= bit; pad_held[sl] |= bit; }
            else { if (pad_held[sl] & bit) pad_up[sl] |= bit; pad_held[sl] &= ~bit; }
        }
        break;
    case PIN_EV_PAD_AXIS:
        if (e->device >= 1 && e->device <= PIN_PAD_SLOTS && e->code < PIN_PAD_AXES) {
            pad_on[e->device - 1] = 1;
            pad_ax[e->device - 1][e->code] = (int16_t)e->value;
        }
        break;
    case PIN_EV_DEVICE_ADDED:
    case PIN_EV_DEVICE_REMOVED:
        if (e->device >= 1 && e->device <= PIN_PAD_SLOTS && e->code) {
            int sl = e->device - 1;
            pad_on[sl] = e->type == PIN_EV_DEVICE_ADDED;
            if (!pad_on[sl]) { pad_held[sl] = 0; memset(pad_ax[sl], 0, sizeof pad_ax[sl]); }
        }
        break;
    case PIN_EV_OVERLAY_ACTIVATE:
    case PIN_EV_OVERLAY_CHANGE:
        if (ovq_tail - ovq_head < 16) ovq[ovq_tail++ & 15] = *e;
        break;
    }
}

int pin_input_poll(struct pin_event *ev)
{
    if (__pin_abi->event_poll(ev, 1) <= 0) return 0;
    apply(ev);
    if (ev->type == PIN_EV_OVERLAY_ACTIVATE || ev->type == PIN_EV_OVERLAY_CHANGE)
        if (ovq_tail != ovq_head) ovq_tail--;   /* the caller has it; do not report it twice */
    return 1;
}

int pin_overlay_next(struct pin_event *ev)
{
    if (ovq_head == ovq_tail) return 0;
    *ev = ovq[ovq_head++ & 15];
    return 1;
}

void pin_input_update(void)
{
    struct pin_event ev[32];
    memset(down_edge, 0, sizeof down_edge);
    memset(up_edge, 0, sizeof up_edge);
    memset(pad_down, 0, sizeof pad_down);
    memset(pad_up, 0, sizeof pad_up);
    save_edge = 0;
    if (local_quit == 1) { local_quit = 2; quit = 1; save_edge = 1; }   // pin_request_quit on a pre-rc9 kernel
    pin_yield();
    for (;;) {
        int n = __pin_abi->event_poll(ev, 32);
        if (n <= 0) break;
        for (int i = 0; i < n; i++) {
            apply(&ev[i]);
            if (pin_input_event_hook) pin_input_event_hook(&ev[i]);
        }
        if (n < 32) break;
    }
    pin_player_update();
}

int pin_key_down(int u)     { return u >= 0 && u < 256 && getbit(held, u); }
int pin_key_pressed(int u)  { return u >= 0 && u < 256 && getbit(down_edge, u); }
int pin_key_released(int u) { return u >= 0 && u < 256 && getbit(up_edge, u); }
int pin_quit_requested(void) { return quit; }
int pin_save_requested(void) { return save_edge; }
int pin_suspending(void) { return suspending; }
void __pin_input_local_quit(void) { if (!local_quit) local_quit = 1; }   // lifecycle.c: seen at the next pin_input_update
int pin_paused(void) { return paused; }

int pin_key_to_ascii(int u, int shift)
{
    static const char lo[] = "1234567890\n\x1b\b\t -=[]\\#;'`,./";
    static const char hi[] = "!@#$%^&*()\n\x1b\b\t _+{}|~:\"~<>?";
    if (u >= PIN_KEY_A && u <= PIN_KEY_Z) return (shift ? 'A' : 'a') + (u - PIN_KEY_A);
    if (u >= PIN_KEY_1 && u <= PIN_KEY_SLASH) return (shift ? hi : lo)[u - PIN_KEY_1];
    if (u == PIN_KEY_KP_ENTER) return '\n';
    return 0;
}

static int pad_ok(int sl) { return sl >= 0 && sl < PIN_PAD_SLOTS; }
int pin_pad_connected(int sl) { return pad_ok(sl) && pad_on[sl]; }
int pin_pad_down(int sl, int b) { return pad_ok(sl) && b >= 0 && b < 32 && (pad_held[sl] >> b & 1); }
int pin_pad_pressed(int sl, int b) { return pad_ok(sl) && b >= 0 && b < 32 && (pad_down[sl] >> b & 1); }
int pin_pad_released(int sl, int b) { return pad_ok(sl) && b >= 0 && b < 32 && (pad_up[sl] >> b & 1); }
int pin_pad_axis(int sl, int a) { return pad_ok(sl) && a >= 0 && a < PIN_PAD_AXES ? pad_ax[sl][a] : 0; }
int pin_pad_get(int sl, struct pin_pad_state *out)
{
    if (!PIN_ABI_HAS(__pin_abi, input_pad)) return PIN_E_NOSYS;
    return __pin_abi->input_pad((uint32_t)sl, out);
}
int pin_input_last_device(int *pad_kind)
{
    if (!PIN_ABI_HAS(__pin_abi, input_last_device)) return PIN_E_NOSYS;
    int32_t k = 0;
    int r = __pin_abi->input_last_device(&k);
    if (pad_kind) *pad_kind = (int)k;
    return r;
}

/* Canonical player numbers1..8; raw ABI/legacy indices remain0..7. */
static struct pin_player_state players[PIN_INPUT_PLAYERS];
static uint8_t player_keys_down[PIN_INPUT_PLAYERS][32],player_keys_up[PIN_INPUT_PLAYERS][32];
static uint32_t player_pad_down[PIN_INPUT_PLAYERS],player_pad_up[PIN_INPUT_PLAYERS];
static uint32_t player_mouse_down[PIN_INPUT_PLAYERS],player_mouse_up[PIN_INPUT_PLAYERS];
static int64_t player_delta[PIN_INPUT_PLAYERS][3];
static uint8_t player_ready[PIN_INPUT_PLAYERS];
static void players_pause_boundary(void){memset(player_ready,0,sizeof player_ready);}
static int player_slot(int p){return p>=1&&p<=PIN_INPUT_PLAYERS?p-1:-1;}
void pin_player_update(void)
{
    for(int p=0;p<PIN_INPUT_PLAYERS;p++){
        struct pin_player_state next;memset(&next,0,sizeof next);next.size=sizeof next;
        int rc=pin_input_player((uint32_t)p,&next);
        if(rc==PIN_E_NOSYS && __pin_abi){
            /* Old kernels keep their slot mapping; merged keyboard P1 is assumed. */
            if(p<PIN_PAD_SLOTS && PIN_ABI_HAS(__pin_abi,input_pad) && __pin_abi->input_pad){struct pin_pad_state pad;memset(&pad,0,sizeof pad);
                if(pin_pad_get(p,&pad)==0&&pad.kind){next.flags|=PIN_PLAYER_F_PAD;next.devices++;next.buttons=pad.buttons;memcpy(next.axis,pad.axis,sizeof next.axis);next.pad_kind=pad.kind;next.pad_source=pad.source;}}
            if(!p){memcpy(next.keys,held,sizeof held);next.flags|=PIN_PLAYER_F_KEYBOARD;next.devices++;}
        }else if(rc<0){memset(&next,0,sizeof next);next.size=sizeof next;player_ready[p]=0;}
        for(int k=0;k<32;k++){
            player_keys_down[p][k]=next.keys[k]&~players[p].keys[k];
            player_keys_up[p][k]=players[p].keys[k]&~next.keys[k];
        }
        player_pad_down[p]=next.buttons&~players[p].buttons;
        player_pad_up[p]=players[p].buttons&~next.buttons;
        player_mouse_down[p]=next.mouse_buttons&~players[p].mouse_buttons;
        player_mouse_up[p]=players[p].mouse_buttons&~next.mouse_buttons;
        player_delta[p][0]=(player_ready[p]&&(players[p].flags&PIN_PLAYER_F_MOUSE)&&(next.flags&PIN_PLAYER_F_MOUSE))?next.mouse_x-players[p].mouse_x:0;
        player_delta[p][1]=(player_ready[p]&&(players[p].flags&PIN_PLAYER_F_MOUSE)&&(next.flags&PIN_PLAYER_F_MOUSE))?next.mouse_y-players[p].mouse_y:0;
        player_delta[p][2]=(player_ready[p]&&(players[p].flags&PIN_PLAYER_F_MOUSE)&&(next.flags&PIN_PLAYER_F_MOUSE))?next.mouse_wheel-players[p].mouse_wheel:0;
        if(rc>=0||rc==PIN_E_NOSYS)player_ready[p]=1;
        players[p]=next;
    }
}
int pin_player_count(void){int n=0;for(int p=0;p<PIN_INPUT_PLAYERS;p++)n+=players[p].devices!=0;return n;}
int pin_player_connected(int p){p=player_slot(p);return p>=0&&players[p].devices!=0;}
int pin_player_get(int p,struct pin_player_state *out){p=player_slot(p);if(p<0||!out)return PIN_E_INVAL;*out=players[p];return 0;}
#define PLAYER_BIT(name,array) int name(int p,int b){p=player_slot(p);return p>=0&&b>=0&&b<32&&((array[p]>>b)&1);}
int pin_player_pad_down(int p,int b){p=player_slot(p);return p>=0&&b>=0&&b<32&&((players[p].buttons>>b)&1);}
PLAYER_BIT(pin_player_pad_pressed,player_pad_down)
PLAYER_BIT(pin_player_pad_released,player_pad_up)
int pin_player_axis(int p,int a){p=player_slot(p);return p>=0&&a>=0&&a<6?players[p].axis[a]:0;}
int pin_player_key_down(int p,int k){p=player_slot(p);return p>=0&&k>=0&&k<256&&getbit(players[p].keys,k);}
int pin_player_key_pressed(int p,int k){p=player_slot(p);return p>=0&&k>=0&&k<256&&getbit(player_keys_down[p],k);}
int pin_player_key_released(int p,int k){p=player_slot(p);return p>=0&&k>=0&&k<256&&getbit(player_keys_up[p],k);}
int pin_player_mouse_down(int p,int b){p=player_slot(p);return p>=0&&b>=0&&b<32&&((players[p].mouse_buttons>>b)&1);}
PLAYER_BIT(pin_player_mouse_pressed,player_mouse_down)
PLAYER_BIT(pin_player_mouse_released,player_mouse_up)
int64_t pin_player_mouse_dx(int p){p=player_slot(p);return p>=0?player_delta[p][0]:0;}
int64_t pin_player_mouse_dy(int p){p=player_slot(p);return p>=0?player_delta[p][1]:0;}
int64_t pin_player_mouse_wheel(int p){p=player_slot(p);return p>=0?player_delta[p][2]:0;}
#undef PLAYER_BIT
