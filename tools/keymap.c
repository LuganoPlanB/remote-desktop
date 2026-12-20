/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Offline asset regeneration helper; run against the pinned xkeyboard-config tree. */
#include <stdio.h>
#include <stdlib.h>
#include <xkbcommon/xkbcommon.h>
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES |
        XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    if (!ctx || !xkb_context_include_path_append(ctx, argv[1])) return 1;
    const char *source = "xkb_keymap { xkb_keycodes { include \"evdev+aliases(qwerty)\" };"
        "xkb_types { include \"complete\" }; xkb_compat { include \"complete\" };"
        "xkb_symbols { include \"pc+us+inet(evdev)\" }; };";
    struct xkb_keymap *map = xkb_keymap_new_from_string(ctx, source,
        XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!map) { xkb_context_unref(ctx); return 1; }
    char *text = xkb_keymap_get_as_string(map, XKB_KEYMAP_FORMAT_TEXT_V1);
    int result = text && fputs(text, stdout) >= 0 ? 0 : 1;
    free(text);
    xkb_keymap_unref(map);
    xkb_context_unref(ctx);
    return result;
}
