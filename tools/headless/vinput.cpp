// sphere-vinput: input for headless compositor tests (zwlr_virtual_pointer_v1, zwp_virtual_keyboard_v1).
//   sphere-vinput WxH  move X Y | click [left|right] | down | up | key super+t | key super | wait MS |
//                      hold super | release super | scroll DY ...
// X Y are logical pixels of the output layout, WxH its size.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/mman.h>
#include <time.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

static wl_seat* gSeat;
static zwlr_virtual_pointer_manager_v1* gPtrMgr;
static zwp_virtual_keyboard_manager_v1* gKbMgr;

static void global(void*, wl_registry* r, uint32_t name, const char* iface, uint32_t) {
    if (!strcmp(iface, wl_seat_interface.name) && !gSeat) gSeat = (wl_seat*)wl_registry_bind(r, name, &wl_seat_interface, 1);
    else if (!strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name))
        gPtrMgr = (zwlr_virtual_pointer_manager_v1*)wl_registry_bind(r, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
    else if (!strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name))
        gKbMgr = (zwp_virtual_keyboard_manager_v1*)wl_registry_bind(r, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
}
static void globalRemove(void*, wl_registry*, uint32_t) {}

static uint32_t now() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: sphere-vinput WxH move X Y | click [left|right] | down | up | key super+t | wait MS ...\n");
        return 2;
    }
    int W = 0, H = 0;
    sscanf(argv[1], "%dx%d", &W, &H);
    wl_display* dpy = wl_display_connect(nullptr);
    if (!dpy) { fprintf(stderr, "no Wayland display\n"); return 1; }
    wl_registry* reg = wl_display_get_registry(dpy);
    static const wl_registry_listener rl = {global, globalRemove};
    wl_registry_add_listener(reg, &rl, nullptr);
    wl_display_roundtrip(dpy);
    if (!gSeat || !gPtrMgr || !gKbMgr) { fprintf(stderr, "compositor lacks virtual input\n"); return 1; }
    zwlr_virtual_pointer_v1* ptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(gPtrMgr, gSeat);
    zwp_virtual_keyboard_v1* kb = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(gKbMgr, gSeat);

    xkb_context* ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    xkb_rule_names names{};
    names.layout = "us";
    xkb_keymap* km = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    char* str = xkb_keymap_get_as_string(km, XKB_KEYMAP_FORMAT_TEXT_V1);
    size_t len = strlen(str) + 1;
    int fd = memfd_create("keymap", 0);
    if (write(fd, str, len) != (ssize_t)len) return 1;
    zwp_virtual_keyboard_v1_keymap(kb, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, len);
    wl_display_roundtrip(dpy);

    xkb_state* st = xkb_state_new(km);
    auto keycodeFor = [&](xkb_keysym_t sym) -> int {
        for (xkb_keycode_t c = xkb_keymap_min_keycode(km); c <= xkb_keymap_max_keycode(km); c++) {
            const xkb_keysym_t* syms;
            int n = xkb_keymap_key_get_syms_by_level(km, c, 0, 0, &syms);
            for (int i = 0; i < n; i++)
                if (syms[i] == sym) return (int)c - 8;
        }
        return -1;
    };
    for (int i = 2; i < argc; i++) {
        std::string c = argv[i];
        if (c == "move" && i + 2 < argc) {
            double x = atof(argv[++i]), y = atof(argv[++i]);
            zwlr_virtual_pointer_v1_motion_absolute(ptr, now(), (uint32_t)x, (uint32_t)y, W, H);
            zwlr_virtual_pointer_v1_frame(ptr);
        } else if (c == "click" || c == "down" || c == "up") {
            uint32_t btn = 0x110;   // BTN_LEFT
            if (c == "click" && i + 1 < argc && !strcmp(argv[i + 1], "right")) { btn = 0x111; i++; }
            else if (c == "click" && i + 1 < argc && !strcmp(argv[i + 1], "left")) i++;
            if (c != "up") { zwlr_virtual_pointer_v1_button(ptr, now(), btn, 1); zwlr_virtual_pointer_v1_frame(ptr); }
            if (c == "click") { wl_display_roundtrip(dpy); usleep(30000); }
            if (c != "down") { zwlr_virtual_pointer_v1_button(ptr, now(), btn, 0); zwlr_virtual_pointer_v1_frame(ptr); }
        } else if (c == "scroll" && i + 1 < argc) {   // scroll <dy>: wheel pixels, positive = down
            double dy = atof(argv[++i]);
            zwlr_virtual_pointer_v1_axis_source(ptr, WL_POINTER_AXIS_SOURCE_WHEEL);
            zwlr_virtual_pointer_v1_axis(ptr, now(), WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(dy));
            zwlr_virtual_pointer_v1_frame(ptr);
            wl_display_roundtrip(dpy);
        } else if (c == "key" && i + 1 < argc) {
            // super+shift+3: modifiers down, the key, everything up in reverse
            std::vector<int> codes;
            std::string combo = argv[++i];
            size_t p = 0;
            while (true) {
                size_t q = combo.find('+', p);
                std::string part = combo.substr(p, q == std::string::npos ? std::string::npos : q - p);
                std::string name = part == "super" ? "Super_L" : part == "alt" ? "Alt_L" : part == "ctrl" ? "Control_L"
                                 : part == "shift" ? "Shift_L" : part;
                xkb_keysym_t sym = xkb_keysym_from_name(name.c_str(), XKB_KEYSYM_NO_FLAGS);
                if (sym == XKB_KEY_NoSymbol) sym = xkb_keysym_from_name(name.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
                int code = keycodeFor(sym);
                if (code < 0) { fprintf(stderr, "no key for %s\n", part.c_str()); return 1; }
                codes.push_back(code);
                if (q == std::string::npos) break;
                p = q + 1;
            }
            // virtual keyboards send their modifier state themselves
            auto sendMods = [&] {
                zwp_virtual_keyboard_v1_modifiers(kb, xkb_state_serialize_mods(st, XKB_STATE_MODS_DEPRESSED),
                                                  xkb_state_serialize_mods(st, XKB_STATE_MODS_LATCHED),
                                                  xkb_state_serialize_mods(st, XKB_STATE_MODS_LOCKED),
                                                  xkb_state_serialize_layout(st, XKB_STATE_LAYOUT_EFFECTIVE));
            };
            for (int code : codes) {
                zwp_virtual_keyboard_v1_key(kb, now(), code, 1);
                xkb_state_update_key(st, code + 8, XKB_KEY_DOWN);
                sendMods();
                wl_display_roundtrip(dpy);
            }
            for (auto it = codes.rbegin(); it != codes.rend(); ++it) {
                zwp_virtual_keyboard_v1_key(kb, now(), *it, 0);
                xkb_state_update_key(st, *it + 8, XKB_KEY_UP);
                sendMods();
                wl_display_roundtrip(dpy);
            }
        } else if ((c == "hold" || c == "release") && i + 1 < argc) {
            // a key held across the commands that follow (hold super move .. down move .. up release super)
            std::string part = argv[++i];
            std::string name = part == "super" ? "Super_L" : part == "alt" ? "Alt_L" : part == "ctrl" ? "Control_L"
                             : part == "shift" ? "Shift_L" : part;
            int code = keycodeFor(xkb_keysym_from_name(name.c_str(), XKB_KEYSYM_CASE_INSENSITIVE));
            if (code < 0) { fprintf(stderr, "no key for %s\n", part.c_str()); return 1; }
            bool down = c == "hold";
            zwp_virtual_keyboard_v1_key(kb, now(), code, down ? 1 : 0);
            xkb_state_update_key(st, code + 8, down ? XKB_KEY_DOWN : XKB_KEY_UP);
            zwp_virtual_keyboard_v1_modifiers(kb, xkb_state_serialize_mods(st, XKB_STATE_MODS_DEPRESSED),
                                              xkb_state_serialize_mods(st, XKB_STATE_MODS_LATCHED),
                                              xkb_state_serialize_mods(st, XKB_STATE_MODS_LOCKED),
                                              xkb_state_serialize_layout(st, XKB_STATE_LAYOUT_EFFECTIVE));
            wl_display_roundtrip(dpy);
        } else if (c == "wait" && i + 1 < argc) {
            wl_display_flush(dpy);
            usleep(atoi(argv[++i]) * 1000);
        }
        wl_display_roundtrip(dpy);
    }
    wl_display_roundtrip(dpy);
    return 0;
}
