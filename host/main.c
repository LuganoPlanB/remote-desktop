/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <drm_fourcc.h>
#include <pixman.h>
#include <wayland-server-core.h>
#include <wayland-version.h>
#include <wlr/backend.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/version.h>
#include <xkbcommon/xkbcommon.h>
#include <zlib.h>
#include "cursor.h"
#include "embedded-xwayland.h"
#include "us-keymap.h"
#include "desktop.h"
#include "owner.h"
#include "relay.h"

enum { WIDTH = 1280, HEIGHT = 720 };

struct observation {
    struct wl_listener commit;
    struct wl_listener destroy;
    unsigned frames, pixels, mismatches, output_destroyed;
    uLong rgb_crc;
};

static int fd_count(void) {
    int count = 0;
    /* The smoke runner sets RLIMIT_NOFILE to 256, and closes inherited fds. */
    for (int fd = 0; fd < 256; fd++) {
        if (fcntl(fd, F_GETFD) >= 0) count++;
    }
    return count;
}

static uint32_t expected_pixel(unsigned x, unsigned y) {
    if (x >= 16 && x < 24 && y >= 16 && y < 28) {
        char cell = fallback_cursor[y - 16][x - 16];
        if (cell == '#') return 0;
        if (cell == 'w') return 0xffffff;
    }
    return 0x204080;
}

static void observe_commit(struct wl_listener *listener, void *data) {
    struct observation *observation = wl_container_of(listener, observation, commit);
    struct wlr_output_event_commit *event = data;
    if (!(event->state->committed & WLR_OUTPUT_STATE_BUFFER)) return;
    struct wlr_buffer *buffer = event->state->buffer;
    void *pixels = NULL;
    uint32_t format = 0;
    size_t stride = 0;
    if (!buffer || buffer->width != WIDTH || buffer->height != HEIGHT ||
            !wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ,
                &pixels, &format, &stride)) {
        observation->mismatches++;
        return;
    }
    if ((format != DRM_FORMAT_XRGB8888 && format != DRM_FORMAT_ARGB8888) ||
            stride < WIDTH * sizeof(uint32_t)) {
        observation->mismatches++;
    } else {
        for (unsigned y = 0; y < HEIGHT; y++) {
            const uint8_t *row = (uint8_t *)pixels + y * stride;
            uint8_t rgb[WIDTH * 3];
            for (unsigned x = 0; x < WIDTH; x++) {
                uint32_t pixel;
                memcpy(&pixel, row + x * sizeof(pixel), sizeof(pixel));
                if ((pixel & 0xffffff) != expected_pixel(x, y)) observation->mismatches++;
                rgb[x * 3] = (uint8_t)(pixel >> 16);
                rgb[x * 3 + 1] = (uint8_t)(pixel >> 8);
                rgb[x * 3 + 2] = (uint8_t)pixel;
                observation->pixels++;
            }
            observation->rgb_crc = crc32(observation->rgb_crc, rgb, sizeof(rgb));
        }
        observation->frames++;
    }
    wlr_buffer_end_data_ptr_access(buffer);
}

static void observe_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct observation *observation = wl_container_of(listener, observation, destroy);
    observation->output_destroyed++;
    wl_list_remove(&observation->commit.link);
    wl_list_remove(&observation->destroy.link);
}

static bool check_keymap(void) {
    bool ok = false;
    struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES |
        XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    if (!context) return false;
    struct xkb_keymap *keymap = xkb_keymap_new_from_string(context, default_keymap,
        XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    struct xkb_state *state = keymap ? xkb_state_new(keymap) : NULL;
    if (state) {
        /* Linux evdev codes plus the XKB offset; fixed US layout. */
        ok = xkb_state_key_get_one_sym(state, 30 + 8) == XKB_KEY_a &&
            xkb_state_key_get_one_sym(state, 28 + 8) == XKB_KEY_Return &&
            xkb_state_key_get_one_sym(state, 59 + 8) == XKB_KEY_F1;
        xkb_state_update_key(state, 42 + 8, XKB_KEY_DOWN);
        ok = ok && xkb_state_key_get_one_sym(state, 30 + 8) == XKB_KEY_A &&
            xkb_state_key_get_one_sym(state, 2 + 8) == XKB_KEY_exclam;
        xkb_state_update_key(state, 42 + 8, XKB_KEY_UP);
        xkb_state_update_key(state, 29 + 8, XKB_KEY_DOWN);
        ok = ok && xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL,
            XKB_STATE_MODS_EFFECTIVE) == 1;
        xkb_state_update_key(state, 29 + 8, XKB_KEY_UP);
        ok = ok && xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL,
            XKB_STATE_MODS_EFFECTIVE) == 0;
    }
    xkb_state_unref(state);
    xkb_keymap_unref(keymap);
    xkb_context_unref(context);
    return ok;
}

static int self_test(void) {
    int baseline = fd_count();
    int result = 1;
    bool keymap_ok = check_keymap();
    struct wlr_surface roleless = {0};
    bool popup_parent_ok = !desktop_popup_parent(NULL) && !desktop_popup_parent(&roleless);
    bool output_configured = false;
    struct wl_display *display = NULL;
    struct wlr_backend *backend = NULL;
    struct wlr_renderer *renderer = NULL;
    struct wlr_allocator *allocator = NULL;
    struct wlr_scene *scene = NULL;
    struct observation observation = {0};
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    if (!keymap_ok || !popup_parent_ok) goto cleanup;
    display = wl_display_create();
    if (!display) goto cleanup;
    backend = wlr_headless_backend_create(wl_display_get_event_loop(display));
    if (!backend) goto cleanup;
    renderer = wlr_pixman_renderer_create();
    if (!renderer || !wlr_renderer_init_wl_display(renderer, display)) goto cleanup;
    allocator = wlr_allocator_autocreate(backend, renderer);
    if (!allocator) goto cleanup;
    struct wlr_output *output = wlr_headless_add_output(backend, WIDTH, HEIGHT);
    if (!output) goto cleanup;
    observation.commit.notify = observe_commit;
    observation.destroy.notify = observe_destroy;
    wl_list_init(&observation.commit.link);
    wl_signal_add(&output->events.destroy, &observation.destroy);
    if (!wlr_output_init_render(output, allocator, renderer) || !wlr_backend_start(backend))
        goto cleanup;
    wlr_output_state_set_enabled(&state, true);
    wlr_output_state_set_custom_mode(&state, WIDTH, HEIGHT, 60000);
    if (!wlr_output_commit_state(output, &state)) goto cleanup;
    wlr_output_state_finish(&state);
    wlr_output_state_init(&state);
    output_configured = true;
    wl_signal_add(&output->events.commit, &observation.commit);
    scene = wlr_scene_create();
    if (!scene) goto cleanup;
    const float color[4] = {32.0f / 255, 64.0f / 255, 128.0f / 255, 1};
    if (!wlr_scene_rect_create(&scene->tree, WIDTH, HEIGHT, color)) goto cleanup;
    for (int y = 0; y < 12; y++) {
        for (int x = 0; x < 8; x++) {
            char cell = fallback_cursor[y][x];
            if (cell == '.') continue;
            float value = cell == 'w' ? 1 : 0;
            float cursor_color[4] = {value, value, value, 1};
            struct wlr_scene_rect *pixel = wlr_scene_rect_create(&scene->tree, 1, 1, cursor_color);
            if (!pixel) goto cleanup;
            wlr_scene_node_set_position(&pixel->node, 16 + x, 16 + y);
        }
    }
    struct wlr_scene_output *scene_output = wlr_scene_output_create(scene, output);
    if (!scene_output || !wlr_scene_output_build_state(scene_output, &state, NULL) ||
            !wlr_output_commit_state(output, &state)) goto cleanup;
    if (observation.frames == 1 && observation.pixels == WIDTH * HEIGHT &&
            observation.mismatches == 0) result = 0;
cleanup:
    wlr_output_state_finish(&state);
    if (scene) wlr_scene_node_destroy(&scene->tree.node);
    if (backend) wlr_backend_destroy(backend);
    if (allocator) wlr_allocator_destroy(allocator);
    if (renderer) wlr_renderer_destroy(renderer);
    if (display) wl_display_destroy(display);
    int remaining = fd_count();
    if (remaining != baseline || observation.output_destroyed != 1) result = 1;
    printf("self-test result=%s size=%dx%d frames=%u pixels=%u mismatches=%u "
        "keymap=%s cursor=builtin output=%s destroyed=%u fds_before=%d fds_after=%d rgb_crc32=%08lx "
        "popup_parent=%s\n",
        result == 0 ? "PASS" : "FAIL", WIDTH, HEIGHT, observation.frames,
        observation.pixels, observation.mismatches, keymap_ok ? "us" : "FAIL",
        output_configured ? "headless-pixman-shm" : "FAIL", observation.output_destroyed,
        baseline, remaining, (unsigned long)observation.rgb_crc, popup_parent_ok ? "PASS" : "FAIL");
    return result;
}

int main(int argc, char **argv) {
    if (argc == 1) { char *command[] = {"connect", NULL}; return relay_main(1, command); }
    if (argc >= 2 && (!strcmp(argv[1], "attach") || !strcmp(argv[1], "connect") || !strcmp(argv[1], "exec") || !strcmp(argv[1], "stop")))
        return relay_main(argc - 1, argv + 1);
    if (argc >= 2 && (!strcmp(argv[1], "start") || !strcmp(argv[1], "status")))
        return owner_main(argc - 1, argv + 1);
    if (argc >= 2 && strcmp(argv[1], "--desktop") == 0)
        return desktop_main(argc - 2, argv + 2);
    if (argc != 1 && (argc != 2 || (strcmp(argv[1], "--version") != 0 &&
            strcmp(argv[1], "--self-test") != 0 && strcmp(argv[1], "--help") != 0))) {
        fprintf(stderr, "usage: plan-b-remote-host [connect|start [-- PROGRAM ARG...]|attach|status|exec -- PROGRAM ARG...|stop|--version|--self-test|--help|--desktop [OPTIONS]]\n");
        return 2;
    }
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        puts("usage: plan-b-remote-host [connect|start [-- PROGRAM ARG...]|attach|status|exec -- PROGRAM ARG...|stop|--version|--self-test|--help|--desktop [OPTIONS]]");
        return 0;
    }
    printf("plan-b-remote-host wlroots=%s wayland=%s pixman=%s zlib=%s xkbcommon=%s xwayland=%s version=%s\n",
        WLR_VERSION_STR, WAYLAND_VERSION, pixman_version_string(), zlibVersion(), XKB_VERSION, embedded_xwayland_version(), WR_VERSION);
    if (argc == 2 && !strcmp(argv[1], "--version")) puts("Copyright (C) 2026-2027 Denis Roio, Plan-B foundation\nGPLv3+ (GNU GPL version 3 or later). No warranty.");
    return argc == 2 && strcmp(argv[1], "--self-test") == 0 ? self_test() : 0;
}
