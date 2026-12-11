/* Pinstant OS-owned semantic UI, optional major PUI1. ABI1 unchanged.
 * OS draws in XRGB8888; the app owns geometry, input/focus and presentation.
 * SPDX-License-Identifier: MIT */
#ifndef PIN_NATIVE_UI_H
#define PIN_NATIVE_UI_H
#include <stdint.h>
#define PIN_NATIVE_UI_ABI 0x50554931u /* PUI1 */
#define PIN_UI_MAX_ITEMS 64u
#define PIN_UI_MAX_W 1920u
#define PIN_UI_MAX_H 1080u
#define PIN_UI_MAX_STRIDE 4096u
#define PIN_UI_FRAME_CLEAR 1u
/* Semantic types: title/label/status are text; panel is a card background;
 * row/button/field/toggle are controls; progress amounts are 0..1000. */
enum { PIN_UI_TITLE=1,PIN_UI_PANEL,PIN_UI_BUTTON,PIN_UI_ROW,PIN_UI_FIELD,PIN_UI_TOGGLE,PIN_UI_LABEL,PIN_UI_STATUS,PIN_UI_PROGRESS,PIN_UI_SEPARATOR };
#define PIN_UI_F_FOCUSED  1u
#define PIN_UI_F_PRIMARY  2u
#define PIN_UI_F_DISABLED 4u
#define PIN_UI_F_ON       8u
#define PIN_UI_F_DANGER  16u
#define PIN_UI_F_MUTED   32u
struct pin_ui_item {
    uint32_t type,flags,amount;
    int32_t x,y,w,h;
    char label[96],value[160];
};
struct pin_ui_frame {
    uint32_t size,width,height,stride,flags,count;
    uint32_t *pixels;                 /* stride in pixels, writable app memory */
    const struct pin_ui_item *items;  /* ordered, read-only for duration of call */
};
#define PIN_UI_TEXT_FORCE_KEYBOARD 1u
#define PIN_UI_TEXT_SECRET         2u
#define PIN_UI_TEXT_MAX 127u
struct pin_ui_text_request {
    uint32_t size,flags,max_len;
    char title[64],prompt[96],initial[128];
};
struct pin_ui_text_result {uint32_t size;char text[128];};
/* text_take: 0 pending/no result, 1 confirmed, 2 cancelled; <0 error.
 * text_open always opens OS-owned text entry; the keyboard is visible if no
 * physical keyboard, or forced, and can be revealed with the gamepad. */
struct pin_native_ui_api {
    uint32_t abi_major,abi_minor,size,reserved;
    int (*render)(const struct pin_ui_frame *frame);
    int (*text_open)(const struct pin_ui_text_request *request);
    int (*text_take)(struct pin_ui_text_result *result);
    int (*keyboard_present)(void);
};
#endif
/* Optional SDK helpers: query once at startup; older kernels return NULL. */
#ifndef PIN_NATIVE_UI_HELPERS_H
#define PIN_NATIVE_UI_HELPERS_H
#include <stddef.h>
#include <pinstant/pin.h>
static inline const struct pin_native_ui_api *pin_native_ui_get(void) {
    const struct pin_boot *b=pin_boot_info();
    if(!b||b->size<offsetof(struct pin_boot,get_abi)+sizeof b->get_abi||!b->get_abi)return 0;
    const struct pin_native_ui_api*a=(const struct pin_native_ui_api*)b->get_abi(PIN_NATIVE_UI_ABI,sizeof(struct pin_native_ui_api));
    return a&&a->abi_major==PIN_NATIVE_UI_ABI&&a->size>=sizeof *a&&a->render&&a->text_open&&a->text_take&&a->keyboard_present?a:0;
}
#endif
