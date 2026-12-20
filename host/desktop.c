/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Scene/listener structure adapted from wlroots 0.20.3 tinywl (CC0).
 * Source: commit 4748d7d6088bf598e8f0858f128b9d2c99f3f6e0, tinywl/tinywl.c. */
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include "desktop.h"
#include "embedded-xwayland.h"
#include "menu.h"
#include "apps.h"
#include "capture.h"
#include "cursor.h"
#include "us-keymap.h"
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/util/edges.h>
#include <wlr/xwayland.h>
#include <wlr/xwayland/server.h>

enum { WIDTH = 1280, HEIGHT = 720 };
struct desktop {
    struct wl_display *display;
    struct wlr_backend *backend;
    struct wlr_renderer *renderer;
    struct wlr_allocator *allocator;
    struct wlr_scene *scene;
    struct wlr_output_layout *layout;
    struct wlr_scene_output_layout *scene_layout;
    struct wlr_output *output;
    struct wlr_scene_output *scene_output;
    struct wlr_seat *seat;
    struct wlr_keyboard keyboard;
    struct app_manager apps;
    struct wlr_xwayland *xwayland;
    enum desktop_ready startup_status;
    struct wl_listener new_xsurface;
    struct capture capture;
    struct wlr_cursor *cursor;
    bool cursor_visible, local_cursor, held_keys[768], held_buttons[8];
    unsigned held_count;
    struct wlr_surface *pointer_grab_surface;
    struct wl_listener pointer_grab_destroy, pointer_grab_unmap;
    double pointer_origin_x, pointer_origin_y, press_x, press_y;
    uint32_t menu_serial, menu_time, alt_button;
    struct wl_event_source *capture_retry;
    unsigned capture_attempts, test_read_failures;
    struct wl_list windows;
    struct window *focused, *grabbed;
    struct window_menu menu;
    bool placing, space_consumed, escape_consumed, consumed[8];
    double pointer_x, pointer_y, grab_x, grab_y;
    struct wlr_box grab_box;
    uint32_t resize_edges;
    unsigned control_sequence;
    bool keyboard_ready, apps_ready, moving, f1_consumed;
    bool initial_pending;
    pid_t initial_pid;
    int control_fd;
    struct wl_event_source *control;
    char control_bytes[8192];
    size_t control_used;
    struct wl_listener new_output, frame, output_destroy, commit, new_toplevel, new_popup;
    struct wl_event_source *sigint, *sigterm, *unplug;
    unsigned maps, unmaps, destroys, commits, callbacks, outputs_destroyed;
    bool ready, failed, locked, listeners, stopping;
    const struct desktop_hooks *hooks;
    const char *snapshots;
};
const struct capture *desktop_snapshot(struct desktop *desktop) {
    return desktop->capture.valid && !desktop->capture.needs_full ? &desktop->capture : NULL;
}
unsigned desktop_callbacks(struct desktop *desktop) { return desktop->callbacks; }
/* The output owns a lock on this image after set_buffer. The producer drops
 * its reference immediately; reads are paired and no theme assets are needed. */
struct cursor_image { struct wlr_buffer base; uint32_t pixels[12][8]; };
static void cursor_destroy(struct wlr_buffer *buffer) { free(buffer); }
static bool cursor_read(struct wlr_buffer *buffer, uint32_t flags, void **pixels,
        uint32_t *format, size_t *stride) {
    if (flags != WLR_BUFFER_DATA_PTR_ACCESS_READ) return false;
    struct cursor_image *image = (struct cursor_image *)buffer;
    *pixels = image->pixels; *format = DRM_FORMAT_ARGB8888; *stride = 8 * 4;
    return true;
}
static void cursor_end(struct wlr_buffer *buffer) { (void)buffer; }
static bool show_cursor(struct desktop *desktop, int x, int y) {
    if (x<0 || y<0 || x>=WIDTH || y>=HEIGHT) {
        wlr_cursor_unset_image(desktop->cursor);desktop->cursor_visible=false;return true;
    }
    if (!desktop->cursor_visible) {
        static const struct wlr_buffer_impl impl = {.destroy = cursor_destroy,
            .begin_data_ptr_access = cursor_read, .end_data_ptr_access = cursor_end};
        struct cursor_image *image = calloc(1, sizeof(*image));
        if (!image) return false;
        wlr_buffer_init(&image->base, &impl, 8, 12);
        for (int row = 0; row < 12; row++) for (int col = 0; col < 8; col++)
            image->pixels[row][col] = fallback_cursor[row][col] == '#' ? 0xff000000 :
                fallback_cursor[row][col] == 'w' ? 0xffffffff : 0;
        wlr_cursor_set_buffer(desktop->cursor, &image->base, 0, 0, 1);
        wlr_buffer_drop(&image->base);
        desktop->cursor_visible=true;
    }
    return wlr_cursor_warp(desktop->cursor, NULL, x, y);
}
struct window {
    struct wl_list link;
    struct desktop *desktop;
    struct wlr_xdg_toplevel *xdg;
    struct wlr_xwayland_surface *x11;
    struct wl_listener associate, dissociate, configure, geometry, tree_destroy;
    struct wlr_scene_tree *tree;
    struct wl_listener map, unmap, commit, destroy, move, resize, maximize, fullscreen, menu;
};
static uint32_t milliseconds(void) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}
static struct wlr_surface *window_surface(struct window *window) {
    return window->x11 ? window->x11->surface : window->xdg->base->surface;
}
static void activate_window(struct window *window, bool active) {
    if (window->x11) wlr_xwayland_surface_activate(window->x11, active);
    else wlr_xdg_toplevel_set_activated(window->xdg, active);
}
static void focus_window(struct desktop *desktop, struct window *window) {
    if (desktop->focused == window) return;
    desktop->menu_serial = 0;
    menu_dismiss(&desktop->menu);
    if (desktop->placing) { desktop->placing=false; desktop->grabbed=NULL; }
    if (desktop->focused) activate_window(desktop->focused, false);
    desktop->focused = window;
    if (!window) { wlr_seat_keyboard_clear_focus(desktop->seat); return; }
    wl_list_remove(&window->link); wl_list_insert(&desktop->windows, &window->link);
    wlr_scene_node_raise_to_top(&window->tree->node);
    activate_window(window, true);
    wlr_seat_keyboard_notify_enter(desktop->seat, window_surface(window),
        desktop->keyboard.keycodes, desktop->keyboard.num_keycodes, &desktop->keyboard.modifiers);
    if (window->x11 && !window->x11->override_redirect) wlr_xwayland_surface_restack(window->x11, NULL, XCB_STACK_MODE_ABOVE);
    const char *title = window->x11 ? window->x11->title : window->xdg->title;
    printf("FOCUS title=%s\n", title ? title : "");
}
static bool managed(struct window *window) {
    return window && window->tree && (!window->x11 || !window->x11->override_redirect);
}
static void open_menu(struct desktop *desktop) {
    if (!managed(desktop->focused) || desktop->grabbed) return;
    desktop->menu_serial = 0;
    menu_open(&desktop->menu, &desktop->scene->tree, desktop->pointer_x, desktop->pointer_y, WIDTH, HEIGHT);
}
static void begin_move(struct window *window) {
    struct desktop *desktop = window->desktop;
    desktop->grabbed = window; desktop->moving = true;
    /* A client may wait for motion before requesting an interactive drag. */
    desktop->grab_x = (desktop->pointer_grab_surface ? desktop->press_x : desktop->pointer_x) - window->tree->node.x;
    desktop->grab_y = (desktop->pointer_grab_surface ? desktop->press_y : desktop->pointer_y) - window->tree->node.y;
    puts("REQUEST move accepted");
}
static void begin_resize(struct window *window, uint32_t edges) {
    struct desktop *desktop = window->desktop;
    desktop->grabbed = window; desktop->moving = false; desktop->resize_edges = edges;
    /* The XDG scene tree already accounts for the decoration offset. */
    struct wlr_box box = {window->tree->node.x, window->tree->node.y,
        window->x11 ? window->x11->width : window->xdg->base->geometry.width,
        window->x11 ? window->x11->height : window->xdg->base->geometry.height};
    desktop->grab_box = box;
    desktop->grab_x = (desktop->pointer_grab_surface ? desktop->press_x : desktop->pointer_x) - (box.x + ((edges & WLR_EDGE_RIGHT) ? box.width : 0));
    desktop->grab_y = (desktop->pointer_grab_surface ? desktop->press_y : desktop->pointer_y) - (box.y + ((edges & WLR_EDGE_BOTTOM) ? box.height : 0));
    puts("REQUEST resize accepted");
}
void desktop_key(struct desktop *desktop, uint32_t key, bool pressed) {
    if (key>=768 || desktop->held_keys[key]==pressed || (pressed && desktop->held_count>=32)) return;
    desktop->held_keys[key]=pressed;
    if (pressed) desktop->held_count++; else desktop->held_count--;
    uint32_t time = milliseconds();
    bool alt = wlr_keyboard_get_modifiers(&desktop->keyboard) & WLR_MODIFIER_ALT;
    if (key == 57 && ((pressed && alt && managed(desktop->focused) &&
            !desktop->pointer_grab_surface && !desktop->grabbed) || desktop->space_consumed)) {
        desktop->space_consumed = pressed;
        if (pressed) open_menu(desktop);
        return;
    }
    if (key == 1 && ((pressed && (desktop->menu.node || desktop->placing)) || desktop->escape_consumed)) {
        desktop->escape_consumed = pressed;
        menu_dismiss(&desktop->menu);
        desktop->placing=false; desktop->grabbed=NULL;
        return;
    }
    bool shortcut = key == 59 && ((pressed &&
        (wlr_keyboard_get_modifiers(&desktop->keyboard) & WLR_MODIFIER_ALT)) || desktop->f1_consumed);
    if (shortcut) {
        desktop->f1_consumed = pressed;
        if (pressed && wl_list_length(&desktop->windows) > 1) {
            struct window *next;
            wl_list_for_each_reverse(next, &desktop->windows, link) {
                if (next != desktop->focused && (!next->x11 || !next->x11->override_redirect)) {
                    focus_window(desktop, next); break;
                }
            }
        }
        return;
    }
    struct wlr_keyboard_key_event event = {.time_msec = time, .keycode = key,
        .update_state = true, .state = pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED};
    struct wlr_keyboard_modifiers before=desktop->keyboard.modifiers;
    wlr_keyboard_notify_key(&desktop->keyboard, &event);
    wlr_seat_keyboard_notify_key(desktop->seat, time, key, event.state);
    if (memcmp(&before,&desktop->keyboard.modifiers,sizeof(before)))
        wlr_seat_keyboard_notify_modifiers(desktop->seat, &desktop->keyboard.modifiers);
}
static struct window *window_at(struct desktop *desktop, struct wlr_surface **surface,
        double *sx, double *sy) {
    struct wlr_scene_node *node = wlr_scene_node_at(&desktop->scene->tree.node,
        desktop->pointer_x, desktop->pointer_y, sx, sy);
    if (!node || node->type != WLR_SCENE_NODE_BUFFER) return NULL;
    struct wlr_scene_surface *scene_surface = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
    if (!scene_surface) return NULL;
    *surface = scene_surface->surface;
    struct wlr_scene_tree *tree = node->parent;
    while (tree && !tree->node.data) tree = tree->node.parent;
    return tree ? tree->node.data : NULL;
}
void desktop_local_cursor(struct desktop *desktop, bool enabled) {
    desktop->local_cursor=enabled;
    if (enabled && desktop->cursor_visible) {
        show_cursor(desktop,-1,-1);
        /* Never give a new lease a snapshot containing the old pointer. */
        desktop->capture.needs_full=true;
        wlr_output_schedule_frame(desktop->output);
    }
}
void desktop_pointer_motion(struct desktop *desktop, double x, double y) {
    if (!desktop->local_cursor && !show_cursor(desktop,(int)x,(int)y)) return;
    desktop->pointer_x=x;desktop->pointer_y=y;
    if (desktop->menu.node) {
        menu_motion(&desktop->menu, x, y);
        return;
    }
    if (desktop->grabbed) {
        struct window *window = desktop->grabbed;
        if (desktop->moving) {
            int wx = (int)(x - desktop->grab_x), wy = (int)(y - desktop->grab_y);
            wlr_scene_node_set_position(&window->tree->node, wx, wy);
            if (window->x11) wlr_xwayland_surface_configure(window->x11, wx, wy, window->x11->width, window->x11->height);
        } else {
            int left = desktop->grab_box.x, top = desktop->grab_box.y;
            int right = left + desktop->grab_box.width, bottom = top + desktop->grab_box.height;
            int edge_x = (int)(x - desktop->grab_x), edge_y = (int)(y - desktop->grab_y);
            if (desktop->resize_edges & WLR_EDGE_LEFT) left = edge_x < right ? edge_x : right - 1;
            if (desktop->resize_edges & WLR_EDGE_RIGHT) right = edge_x > left ? edge_x : left + 1;
            if (desktop->resize_edges & WLR_EDGE_TOP) top = edge_y < bottom ? edge_y : bottom - 1;
            if (desktop->resize_edges & WLR_EDGE_BOTTOM) bottom = edge_y > top ? edge_y : top + 1;
            if (window->x11) {
                wlr_scene_node_set_position(&window->tree->node, left, top);
                wlr_xwayland_surface_configure(window->x11, left, top, right-left, bottom-top);
            } else {
                wlr_scene_node_set_position(&window->tree->node, left, top);
                wlr_xdg_toplevel_set_size(window->xdg, right - left, bottom - top);
            }
        }
        return;
    }
    struct wlr_surface *surface = NULL; double sx, sy;
    if (desktop->pointer_grab_surface) {
        wlr_seat_pointer_notify_motion(desktop->seat,milliseconds(),x-desktop->pointer_origin_x,y-desktop->pointer_origin_y);
    } else if (window_at(desktop, &surface, &sx, &sy)) {
        wlr_seat_pointer_notify_enter(desktop->seat, surface, sx, sy);
        wlr_seat_pointer_notify_motion(desktop->seat, milliseconds(), sx, sy);
    } else wlr_seat_pointer_clear_focus(desktop->seat);
    wlr_seat_pointer_notify_frame(desktop->seat);
}
static void cancel_pointer_grab(struct desktop *desktop) {
    if (desktop->pointer_grab_surface) {
        wl_list_remove(&desktop->pointer_grab_destroy.link);
        wl_list_remove(&desktop->pointer_grab_unmap.link);
        desktop->pointer_grab_surface=NULL;
    }
}
static void pointer_grab_destroy(struct wl_listener *listener,void *data) {
    (void)data;
    struct desktop *desktop=wl_container_of(listener,desktop,pointer_grab_destroy);
    cancel_pointer_grab(desktop);desktop->grabbed=NULL;desktop->moving=false;
    memset(desktop->held_buttons,0,sizeof(desktop->held_buttons));
    memset(desktop->consumed,0,sizeof(desktop->consumed));
    desktop->menu_serial=0;
    wlr_seat_pointer_clear_focus(desktop->seat);
}
static void pointer_grab_unmap(struct wl_listener *listener,void *data) {
    (void)data;
    struct desktop *desktop=wl_container_of(listener,desktop,pointer_grab_unmap);
    cancel_pointer_grab(desktop);desktop->grabbed=NULL;desktop->moving=false;
    memset(desktop->held_buttons,0,sizeof(desktop->held_buttons));
    memset(desktop->consumed,0,sizeof(desktop->consumed));
    desktop->menu_serial=0;
    wlr_seat_pointer_end_grab(desktop->seat);
    wlr_seat_pointer_clear_focus(desktop->seat);
}
void desktop_pointer_button(struct desktop *desktop, uint32_t button, bool pressed) {
    if (button<272 || button>=280 || desktop->held_buttons[button-272]==pressed) return;
    desktop->held_buttons[button-272]=pressed;
    if (pressed) desktop->menu_serial=0;
    if (!pressed && desktop->consumed[button-272]) {
        desktop->consumed[button-272]=false;
        if (button==desktop->alt_button) {
            desktop->alt_button=0;
            desktop->grabbed=NULL;
        }
        desktop_pointer_motion(desktop,desktop->pointer_x,desktop->pointer_y);
        return;
    }
    if (pressed && (desktop->menu.node || desktop->placing)) {
        enum menu_action action = desktop->menu.hover;
        menu_dismiss(&desktop->menu);
        desktop->consumed[button-272]=true;
        desktop->placing=false; desktop->grabbed=NULL;
        if (button==272 && managed(desktop->focused)) {
            if (action==MENU_CLOSE) desktop_close_focused(desktop);
            if (action==MENU_MOVE) begin_move(desktop->focused);
            if (action==MENU_RESIZE) begin_resize(desktop->focused,WLR_EDGE_RIGHT|WLR_EDGE_BOTTOM);
            desktop->placing = desktop->grabbed != NULL;
        }
        return;
    }
    if (pressed && desktop->grabbed && !desktop->pointer_grab_surface) {
        desktop->consumed[button-272]=true;
        return;
    }
    if (pressed && !desktop->pointer_grab_surface) {
        struct wlr_surface *surface = NULL; double sx, sy;
        struct window *window = window_at(desktop, &surface, &sx, &sy);
        if (window) {
            focus_window(desktop, window);
            if (managed(window) && (button==272 || button==273) &&
                    (wlr_keyboard_get_modifiers(&desktop->keyboard) & WLR_MODIFIER_ALT)) {
                desktop->consumed[button-272]=true;
                desktop->alt_button=button;
                if (button==272) begin_move(window);
                else begin_resize(window,WLR_EDGE_RIGHT|WLR_EDGE_BOTTOM);
                return;
            }
            desktop->pointer_grab_surface=surface;
            desktop->press_x=desktop->pointer_x;
            desktop->press_y=desktop->pointer_y;
            desktop->pointer_origin_x=desktop->pointer_x-sx;desktop->pointer_origin_y=desktop->pointer_y-sy;
            desktop->pointer_grab_destroy.notify=pointer_grab_destroy;
            desktop->pointer_grab_unmap.notify=pointer_grab_unmap;
            wl_signal_add(&surface->events.destroy,&desktop->pointer_grab_destroy);
            wl_signal_add(&surface->events.unmap,&desktop->pointer_grab_unmap);
        }
    }
    uint32_t serial=wlr_seat_pointer_notify_button(desktop->seat, milliseconds(), button,
        pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    /* A quick click can be released before show_window_menu arrives. Bind
     * the serial to this focus and validate the original grab while held. */
    struct wlr_surface *origin=desktop->pointer_grab_surface;
    if (pressed && origin && managed(desktop->focused) &&
            wlr_surface_get_root_surface(origin)==window_surface(desktop->focused) &&
            wlr_seat_validate_pointer_grab_serial(desktop->seat,origin,serial)) {
        desktop->menu_serial=serial;
        desktop->menu_time=milliseconds();
    }
    wlr_seat_pointer_notify_frame(desktop->seat);
    bool held=false;for (unsigned b=0;b<8;b++)held|=desktop->held_buttons[b];
    if (!held) { cancel_pointer_grab(desktop);desktop->grabbed = NULL; desktop_pointer_motion(desktop, desktop->pointer_x, desktop->pointer_y); }
}
void desktop_pointer_axis(struct desktop *desktop, unsigned axis, int value120) {
    if (desktop->menu.node || desktop->placing) return;
    wlr_seat_pointer_notify_axis(desktop->seat,milliseconds(),axis,value120*15.0/120.0,
        value120,WL_POINTER_AXIS_SOURCE_WHEEL,WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
    wlr_seat_pointer_notify_frame(desktop->seat);
}
void desktop_input_reset(struct desktop *desktop) {
    menu_dismiss(&desktop->menu);
    desktop->placing=false;
    desktop->grabbed=NULL;desktop->moving=false;
    for (unsigned key=0;key<768;key++) if (desktop->held_keys[key]) desktop_key(desktop,key,false);
    for (unsigned button=0;button<8;button++) if (desktop->held_buttons[button]) desktop_pointer_button(desktop,272+button,false);
    wlr_seat_pointer_end_grab(desktop->seat);
    cancel_pointer_grab(desktop);
    wlr_seat_pointer_clear_focus(desktop->seat);
    desktop->menu_serial=0;
    desktop->alt_button=0;
    desktop->f1_consumed=false;
}
void desktop_close_focused(struct desktop *desktop) {
    if (desktop->focused) {
        if (desktop->focused->x11) wlr_xwayland_surface_close(desktop->focused->x11);
        else wlr_xdg_toplevel_send_close(desktop->focused->xdg);
    }
}
int desktop_spawn(struct desktop *desktop, char *const argv[], pid_t *pid) {
    return apps_spawn(&desktop->apps, argv, pid);
}
static bool valid_grab(struct window *window, struct wlr_seat_client *seat, uint32_t serial) {
    struct desktop *desktop = window->desktop;
    struct wlr_surface *origin = desktop->pointer_grab_surface;
    /* A client-side titlebar or border may be a subsurface. Validate the
     * actual grab as well as its ownership by this exact toplevel. */
    return origin && desktop->focused==window && seat==desktop->seat->pointer_state.focused_client &&
        wlr_surface_get_root_surface(origin)==window_surface(window) &&
        wlr_seat_validate_pointer_grab_serial(desktop->seat,origin,serial);
}
static void request_move(struct wl_listener *listener, void *data) {
    struct window *window = wl_container_of(listener, window, move);
    struct wlr_xdg_toplevel_move_event *event = data;
    if (valid_grab(window,event->seat,event->serial)) {
        begin_move(window);
        desktop_pointer_motion(window->desktop,window->desktop->pointer_x,window->desktop->pointer_y);
    }
}
static void request_resize(struct wl_listener *listener, void *data) {
    struct window *window = wl_container_of(listener, window, resize);
    struct wlr_xdg_toplevel_resize_event *event = data;
    if (valid_grab(window,event->seat,event->serial)) {
        begin_resize(window,event->edges);
        desktop_pointer_motion(window->desktop,window->desktop->pointer_x,window->desktop->pointer_y);
    }
}
static void request_menu(struct wl_listener *listener, void *data) {
    struct window *window = wl_container_of(listener, window, menu);
    struct wlr_xdg_toplevel_show_window_menu_event *event = data;
    struct desktop *desktop=window->desktop;
    if (desktop->focused==window && event->seat==desktop->seat->pointer_state.focused_client &&
            desktop->menu_serial && desktop->menu_serial==event->serial &&
            milliseconds()-desktop->menu_time < 1000) open_menu(desktop);
}
static void request_maximize(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, maximize);
    if (window->xdg->base->initialized) wlr_xdg_surface_schedule_configure(window->xdg->base);
}
static void request_fullscreen(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, fullscreen);
    if (window->xdg->base->initialized) wlr_xdg_surface_schedule_configure(window->xdg->base);
}
static void window_map(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, map);
    window->desktop->maps++;
    wl_list_insert(&window->desktop->windows, &window->link);
    if (!window->x11 || !window->x11->override_redirect ||
            wlr_xwayland_surface_override_redirect_wants_focus(window->x11))
        focus_window(window->desktop, window);
    printf("MAP count=%u\n", window->desktop->maps);
}
static void window_unmap(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, unmap);
    window->desktop->unmaps++;
    struct desktop *desktop = window->desktop;
    wl_list_remove(&window->link); wl_list_init(&window->link);
    if (desktop->grabbed == window) desktop->grabbed = NULL;
    if (desktop->focused == window) {
        menu_dismiss(&desktop->menu);
        desktop->placing=false;
        desktop->menu_serial=0;
        desktop->focused = NULL;
        if (!wl_list_empty(&desktop->windows)) {
            struct window *next = wl_container_of(desktop->windows.next, next, link);
            focus_window(desktop, next);
        } else wlr_seat_keyboard_clear_focus(desktop->seat);
    }
    printf("UNMAP count=%u\n", window->desktop->unmaps);
}
static void window_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, commit);
    if (window->xdg->base->initial_commit)
        wlr_xdg_toplevel_set_size(window->xdg, 0, 0);
}
static void window_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, destroy);
    window->desktop->destroys++;
    wl_list_remove(&window->map.link);
    wl_list_remove(&window->unmap.link);
    wl_list_remove(&window->commit.link);
    wl_list_remove(&window->destroy.link);
    wl_list_remove(&window->move.link); wl_list_remove(&window->resize.link);
    wl_list_remove(&window->menu.link);
    wl_list_remove(&window->maximize.link); wl_list_remove(&window->fullscreen.link);
    /* The scene xdg helper owns its nodes and destroys them with the surface. */
    free(window);
}
static void new_toplevel(struct wl_listener *listener, void *data) {
    struct desktop *desktop = wl_container_of(listener, desktop, new_toplevel);
    struct window *window = calloc(1, sizeof(*window));
    if (!window) { desktop->failed = true; wl_display_terminate(desktop->display); return; }
    window->desktop = desktop;
    wl_list_init(&window->link);
    window->xdg = data;
    window->tree = wlr_scene_xdg_surface_create(&desktop->scene->tree, window->xdg->base);
    if (!window->tree) {
        free(window); desktop->failed = true; wl_display_terminate(desktop->display); return;
    }
    window->xdg->base->data = window->tree;
    window->tree->node.data = window;
    wlr_scene_node_set_position(&window->tree->node, 40, 50);
    window->map.notify = window_map;
    wl_signal_add(&window->xdg->base->surface->events.map, &window->map);
    window->unmap.notify = window_unmap;
    wl_signal_add(&window->xdg->base->surface->events.unmap, &window->unmap);
    window->commit.notify = window_commit;
    wl_signal_add(&window->xdg->base->surface->events.commit, &window->commit);
    window->destroy.notify = window_destroy;
    wl_signal_add(&window->xdg->events.destroy, &window->destroy);
    window->move.notify = request_move; wl_signal_add(&window->xdg->events.request_move, &window->move);
    window->resize.notify = request_resize; wl_signal_add(&window->xdg->events.request_resize, &window->resize);
    window->menu.notify = request_menu;
    wl_signal_add(&window->xdg->events.request_show_window_menu, &window->menu);
    window->maximize.notify = request_maximize; wl_signal_add(&window->xdg->events.request_maximize, &window->maximize);
    window->fullscreen.notify = request_fullscreen; wl_signal_add(&window->xdg->events.request_fullscreen, &window->fullscreen);
}
/* X11 windows share the compositor's window stack, seat and interactive grabs.
 * Association can repeat after unmapping: listeners and scene nodes follow the
 * Wayland surface lifetime, while the X window lives until destroy. */
static void x11_geometry(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, geometry);
    if (window->tree) wlr_scene_node_set_position(&window->tree->node, window->x11->x, window->x11->y);
}
static void x11_configure(struct wl_listener *listener, void *data) {
    struct window *window = wl_container_of(listener, window, configure);
    struct wlr_xwayland_surface_configure_event *event = data;
    wlr_xwayland_surface_configure(window->x11, event->x, event->y, event->width, event->height);
}
static void x11_move(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, move);
    struct desktop *desktop = window->desktop;
    if (!window->tree || desktop->focused != window || !desktop->held_buttons[0]) return;
    begin_move(window);
}
static void x11_resize(struct wl_listener *listener, void *data) {
    struct window *window = wl_container_of(listener, window, resize);
    struct wlr_xwayland_resize_event *event = data;
    struct desktop *desktop = window->desktop;
    if (!window->tree || desktop->focused != window || !desktop->held_buttons[0]) return;
    begin_resize(window,event->edges);
}
static void x11_tree_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, tree_destroy);
    wl_list_remove(&window->tree_destroy.link);
    window->tree = NULL;
}
static void x11_map(struct wl_listener *, void *);
static void x11_unmap(struct wl_listener *, void *);
static void x11_associate(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, associate);
    window->tree = wlr_scene_subsurface_tree_create(&window->desktop->scene->tree, window->x11->surface);
    if (!window->tree) { desktop_shutdown(window->desktop, ENOMEM); return; }
    window->tree->node.data = window;
    window->tree_destroy.notify = x11_tree_destroy;
    wl_signal_add(&window->tree->node.events.destroy, &window->tree_destroy);
    wlr_scene_node_set_enabled(&window->tree->node, false);
    x11_geometry(&window->geometry, NULL);
    window->map.notify = x11_map;
    wl_signal_add(&window->x11->surface->events.map, &window->map);
    window->unmap.notify = x11_unmap;
    wl_signal_add(&window->x11->surface->events.unmap, &window->unmap);
}
static void x11_map(struct wl_listener *listener, void *data) {
    struct window *window = wl_container_of(listener, window, map);
    wlr_scene_node_set_enabled(&window->tree->node, true);
    window_map(listener, data);
}
static void x11_unmap(struct wl_listener *listener, void *data) {
    struct window *window = wl_container_of(listener, window, unmap);
    if (window->tree) wlr_scene_node_set_enabled(&window->tree->node, false);
    window_unmap(listener, data);
}
static void x11_dissociate(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, dissociate);
    wl_list_remove(&window->map.link); wl_list_remove(&window->unmap.link);
    if (window->tree) wlr_scene_node_destroy(&window->tree->node);
}
static void x11_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct window *window = wl_container_of(listener, window, destroy);
    wl_list_remove(&window->associate.link); wl_list_remove(&window->dissociate.link);
    wl_list_remove(&window->destroy.link); wl_list_remove(&window->configure.link);
    wl_list_remove(&window->geometry.link); wl_list_remove(&window->move.link); wl_list_remove(&window->resize.link);
    window->desktop->destroys++;
    free(window);
}
static void new_xsurface(struct wl_listener *listener, void *data) {
    struct desktop *desktop = wl_container_of(listener, desktop, new_xsurface);
    struct window *window = calloc(1, sizeof(*window));
    if (!window) { desktop_shutdown(desktop, ENOMEM); return; }
    window->desktop = desktop; window->x11 = data; wl_list_init(&window->link);
    wl_list_init(&window->map.link); wl_list_init(&window->unmap.link);
    window->associate.notify = x11_associate; wl_signal_add(&window->x11->events.associate, &window->associate);
    window->dissociate.notify = x11_dissociate; wl_signal_add(&window->x11->events.dissociate, &window->dissociate);
    window->destroy.notify = x11_destroy; wl_signal_add(&window->x11->events.destroy, &window->destroy);
    window->configure.notify = x11_configure; wl_signal_add(&window->x11->events.request_configure, &window->configure);
    window->geometry.notify = x11_geometry; wl_signal_add(&window->x11->events.set_geometry, &window->geometry);
    window->move.notify = x11_move; wl_signal_add(&window->x11->events.request_move, &window->move);
    window->resize.notify = x11_resize; wl_signal_add(&window->x11->events.request_resize, &window->resize);
}
struct popup {
    struct wlr_xdg_popup *xdg;
    struct wl_listener commit, destroy;
};
static void popup_commit(struct wl_listener *listener, void *data) {
    (void)data;
    struct popup *popup = wl_container_of(listener, popup, commit);
    if (popup->xdg->base->initial_commit) wlr_xdg_surface_schedule_configure(popup->xdg->base);
}
static void popup_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct popup *popup = wl_container_of(listener, popup, destroy);
    wl_list_remove(&popup->commit.link); wl_list_remove(&popup->destroy.link); free(popup);
}
struct wlr_scene_tree *desktop_popup_parent(struct wlr_surface *surface) {
    /* A popup may be announced before it has a parent. Only XDG parents
     * with a scene tree can host a popup on this desktop. */
    if (!surface) return NULL;
    struct wlr_xdg_surface *parent = wlr_xdg_surface_try_from_wlr_surface(surface);
    return parent ? parent->data : NULL;
}
static void new_popup(struct wl_listener *listener, void *data) {
    struct desktop *desktop = wl_container_of(listener, desktop, new_popup);
    struct wlr_xdg_popup *xdg = data;
    struct wlr_scene_tree *parent = desktop_popup_parent(xdg->parent);
    if (!parent) return;
    struct popup *popup = calloc(1, sizeof(*popup));
    if (!popup) { desktop->failed = true; wl_display_terminate(desktop->display); return; }
    popup->xdg = xdg;
    xdg->base->data = wlr_scene_xdg_surface_create(parent, xdg->base);
    if (!xdg->base->data) { free(popup); desktop->failed = true; wl_display_terminate(desktop->display); return; }
    popup->commit.notify = popup_commit; wl_signal_add(&xdg->base->surface->events.commit, &popup->commit);
    popup->destroy.notify = popup_destroy; wl_signal_add(&xdg->events.destroy, &popup->destroy);
}
/* Diagnostic files use the same owned snapshot as a newly attached viewer. */
static bool snapshot_write(struct desktop *desktop, const char *name) {
    if (!desktop->snapshots || !desktop_snapshot(desktop)) return false;
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/%s", desktop->snapshots, name);
    if (length < 0 || length >= (int)sizeof(path)) return false;
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    bool ok = fprintf(file, "P6\n%d %d\n255\n", WIDTH, HEIGHT) > 0 &&
        fwrite(desktop->capture.rgb, WIDTH * HEIGHT * 3, 1, file) == 1;
    if (fclose(file)) ok = false;
    return ok;
}
static int retry_capture(void *data) {
    struct desktop *desktop=data;
    if (desktop->output && desktop->scene_output) {
        wlr_damage_ring_add_whole(&desktop->scene_output->damage_ring);
        wlr_output_schedule_frame(desktop->output);
    }
    return 0;
}
static void output_commit(struct wl_listener *listener, void *data) {
    struct desktop *desktop = wl_container_of(listener, desktop, commit);
    struct wlr_output_event_commit *event = data;
    if (!(event->state->committed & WLR_OUTPUT_STATE_BUFFER)) return;
    desktop->commits++;
    struct wlr_output_state injected;
    const struct wlr_output_state *state=event->state;
    if (desktop->test_read_failures) {
        desktop->test_read_failures--; injected=*state; injected.buffer=NULL; state=&injected;
    }
    if (!capture_commit(&desktop->capture, state)) {
        /* Preserve the last successful image and recover with full damage on
         * the next readable commit; failure never stops frame callbacks. */
        fprintf(stderr, "CAPTURE readback failed generation=%llu\n",
            (unsigned long long)desktop->capture.generation);
        if (++desktop->capture_attempts < 4) wl_event_source_timer_update(desktop->capture_retry, 50);
        else {
            fprintf(stderr,"CAPTURE retries exhausted\n");
            if (!desktop->ready) { desktop->failed=true; wl_display_terminate(desktop->display); }
        }
        return;
    }
    desktop->capture_attempts=0;
    if (desktop->snapshots) {
        char name[32]; snprintf(name, sizeof(name), "%06u.ppm", desktop->commits);
        if (!snapshot_write(desktop, name)) {
            desktop->failed = true; wl_display_terminate(desktop->display);
        }
    }
}
static void output_frame(struct wl_listener *listener, void *data) {
    (void)data;
    struct desktop *desktop = wl_container_of(listener, desktop, frame);
    if (!wlr_scene_output_commit(desktop->scene_output, NULL)) {
        desktop->failed = true; wl_display_terminate(desktop->display); return;
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_scene_output_send_frame_done(desktop->scene_output, &now);
    desktop->callbacks++;
    if (!desktop->ready && desktop_snapshot(desktop) && !desktop->failed && !desktop->initial_pending) {
        desktop->ready = true;
        if (desktop->hooks) desktop->hooks->ready(desktop->hooks->data, desktop->startup_status);
        printf("READY wayland=plan-b-remote-0 size=1280x720 scale=1 outputs=1 pid=%ld\n", (long)getpid());
    }
}
static void output_destroy(struct wl_listener *listener, void *data) {
    (void)data;
    struct desktop *desktop = wl_container_of(listener, desktop, output_destroy);
    if (desktop->cursor) wlr_cursor_unset_image(desktop->cursor);
    desktop->cursor_visible=false;
    if (desktop->locked) {
        wlr_output_lock_software_cursors(desktop->output, false);
        wlr_output_lock_attach_render(desktop->output, false);
        desktop->locked = false;
    }
    wl_list_remove(&desktop->frame.link);
    wl_list_remove(&desktop->commit.link);
    wl_list_remove(&desktop->output_destroy.link);
    desktop->output = NULL;
    desktop->outputs_destroyed++;
    wl_display_terminate(desktop->display);
}
static void new_output(struct wl_listener *listener, void *data) {
    struct desktop *desktop = wl_container_of(listener, desktop, new_output);
    struct wlr_output *output = data;
    if (desktop->output || !wlr_output_init_render(output, desktop->allocator, desktop->renderer))
        goto fail;
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, true);
    wlr_output_state_set_custom_mode(&state, WIDTH, HEIGHT, 60000);
    wlr_output_state_set_scale(&state, 1);
    bool ok = wlr_output_commit_state(output, &state);
    wlr_output_state_finish(&state);
    if (!ok) goto fail;
    desktop->output = output;
    wlr_output_lock_attach_render(output, true);
    wlr_output_lock_software_cursors(output, true);
    desktop->locked = true;
    desktop->frame.notify = output_frame;
    wl_signal_add(&output->events.frame, &desktop->frame);
    desktop->commit.notify = output_commit;
    wl_signal_add(&output->events.commit, &desktop->commit);
    desktop->output_destroy.notify = output_destroy;
    wl_signal_add(&output->events.destroy, &desktop->output_destroy);
    struct wlr_output_layout_output *layout_output = wlr_output_layout_add(desktop->layout, output, 0, 0);
    desktop->scene_output = wlr_scene_output_create(desktop->scene, output);
    if (!layout_output || !desktop->scene_output) goto fail;
    wlr_scene_output_layout_add_output(desktop->scene_layout, layout_output, desktop->scene_output);
    return;
fail:
    desktop->failed = true;
    wl_display_terminate(desktop->display);
}
static int stop_signal(int signal_number, void *data) {
    struct desktop *desktop = data;
    desktop_shutdown(desktop, 128 + signal_number);
    return 0;
}
void desktop_shutdown(struct desktop *desktop, int reason) {
    if (desktop->stopping) return;
    desktop->stopping = true;
    printf("SHUTDOWN reason=%d\n", reason);
    wl_display_terminate(desktop->display);
}
static int unplug_signal(int signal_number, void *data) {
    (void)signal_number;
    struct desktop *desktop = data;
    if (desktop->output) wlr_output_destroy(desktop->output);
    return 0;
}
static int count_fds(void) {
    int count = 0;
    for (int fd = 0; fd < 256; fd++) if (fcntl(fd, F_GETFD) >= 0) count++;
    return count;
}
static void initial_exec_result(void *data, pid_t pid, int error) {
    struct desktop *desktop = data;
    if (desktop->hooks && desktop->hooks->exec_result) desktop->hooks->exec_result(desktop->hooks->data, pid, error);
    if (desktop->initial_pending && desktop->initial_pid == pid) {
        desktop->initial_pending = false;
        if (error) { desktop->failed = true; wl_display_terminate(desktop->display); }
        else if (desktop->output) wlr_output_schedule_frame(desktop->output);
    }
}
/* A bounded, foreground-only diagnostic adapter. It calls owner operations;
 * it is not the session transport. Each line is a verb and tab-separated argv. */
static void control_line(struct desktop *desktop, char *line) {
    char *fields[65]; size_t count = 0;
    for (char *field = line; field && count < 65;) {
        fields[count++] = field;
        char *next = strchr(field, '\t');
        if (next) *next++ = 0;
        field = next;
    }
    int error = EINVAL;
    if (count < 65 && count > 1 && !strcmp(fields[0], "spawn")) {
        fields[count] = NULL; pid_t pid;
        error = desktop_spawn(desktop, fields + 1, &pid);
        if (!error) printf("SPAWN pid=%ld\n", (long)pid);
    } else if (count == 1 && !strcmp(fields[0], "close")) { desktop_close_focused(desktop); error = 0; }
    else if (count == 1 && !strcmp(fields[0], "snapshot")) {
        if (snapshot_write(desktop, "current.rgb")) {
            printf("SNAPSHOT generation=%llu\n", (unsigned long long)desktop->capture.generation);
            error = 0;
        }
    }
    else if (count == 1 && !strcmp(fields[0], "read-fail")) {
        desktop->test_read_failures=1; retry_capture(desktop); error=0;
    }
    else if (count == 3) {
        char *end_x, *end_y;
        long x = strtol(fields[1], &end_x, 10), y = strtol(fields[2], &end_y, 10);
        if (*fields[1] && *fields[2] && !*end_x && !*end_y && x >= 0 && x <= 4096 && y >= 0 && y <= 4096) {
            if (!strcmp(fields[0], "motion")) { desktop_pointer_motion(desktop, x, y); error = 0; }
            else if (!strcmp(fields[0], "cursor") && desktop->output && show_cursor(desktop, x, y)) error = 0;
            else if (!strcmp(fields[0], "button") && y <= 1) { desktop_pointer_button(desktop, (uint32_t)x, y); error = 0; }
            else if (!strcmp(fields[0], "key") && x < 768 && y <= 1) { desktop_key(desktop, (uint32_t)x, y); error = 0; }
        }
    }
    printf("CONTROL sequence=%u errno=%d\n", ++desktop->control_sequence, error);
}
static int control_ready(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct desktop *desktop = data;
    for (unsigned budget = 0; budget < 4096; budget++) {
        char byte; ssize_t n = read(fd, &byte, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return 0;
        if (n <= 0) {
            wl_event_source_remove(desktop->control); desktop->control = NULL;
            close(desktop->control_fd); desktop->control_fd = -1; return 0;
        }
        if (byte == '\n') {
            desktop->control_bytes[desktop->control_used] = 0;
            control_line(desktop, desktop->control_bytes); desktop->control_used = 0;
        } else if (!byte || desktop->control_used == sizeof(desktop->control_bytes) - 1) {
            desktop->failed = true; wl_display_terminate(desktop->display); return 0;
        } else desktop->control_bytes[desktop->control_used++] = byte;
    }
    return 0;
}
/* Resolve the host executable once before exposing a lazy display. wlroots'
 * compiled fallback access check does not search PATH. */
static bool executable_file(const char *path) {
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode) && access(path, X_OK) == 0;
}
static char *search_executable(const char *path, const char *name) {
    for (const char *entry = path;;) {
        const char *end = strchr(entry, ':');
        size_t length = end ? (size_t)(end-entry) : strlen(entry);
        char candidate[4096];
        int n = snprintf(candidate, sizeof(candidate), "%.*s%s%s", (int)length, entry, length ? "/" : "./", name);
        if (n > 0 && n < (int)sizeof(candidate) && executable_file(candidate)) {
            char *absolute = realpath(candidate, NULL);
            if (absolute) return absolute;
        }
        if (!end) break;
        entry = end+1;
    }
    return NULL;
}
static char *xwayland_executable(void) {
    const char *override = getenv("WLR_XWAYLAND");
    const char *name = override ? override : "Xwayland";
    if (!name[0]) return NULL;
    if (strchr(name, '/')) return executable_file(name) ? realpath(name, NULL) : NULL;
    const char *path = getenv("PATH");
    char *found = search_executable(path ? path : "/usr/bin:/bin", name);
    if (found || override) return found;

    /* sshd often supplies a smaller PATH than the interactive shell. Resolve
     * only the server here, leaving the application's own PATH unchanged. */
    const char *home = getenv("HOME");
    if (home && home[0] == '/') {
        char local[4096];
        int n = snprintf(local, sizeof(local), "%s/.local/bin/Xwayland", home);
        if (n > 0 && n < (int)sizeof(local) && executable_file(local)) {
            found = realpath(local, NULL);
            if (found) return found;
        }
    }
    return search_executable("/usr/local/bin:/usr/bin:/bin:/usr/libexec:/usr/lib/xorg:/run/current-system/sw/bin", name);
}
/* Read on desktop creation, including an SSH-deployed owner. Environment wins
 * over the per-account setting; attaching never changes an existing desktop. */
static int xwayland_enabled(void) {
    const char *value = getenv("PLAN_B_REMOTE_XWAYLAND");
    if (value) return !strcmp(value, "0") ? 0 : !strcmp(value, "1") ? 1 : -1;
    const char *home = getenv("HOME");
    if (!home || home[0] != '/') return 1;
    char path[4096];
    int n = snprintf(path, sizeof(path), "%s/.config/plan-b-remote/xwayland", home);
    if (n < 0 || n >= (int)sizeof(path)) return -1;
    FILE *file = fopen(path, "re");
    if (!file) return errno == ENOENT ? 1 : -1;
    int setting = fgetc(file), next = fgetc(file);
    if (next == '\n') next = fgetc(file);
    bool valid = next == EOF && !ferror(file) && (setting == '0' || setting == '1');
    fclose(file);
    return valid ? setting - '0' : -1;
}
int desktop_run(int argc, char **argv, const struct desktop_hooks *hooks) {
    int xwayland_fd = -1;
    int baseline_fds = count_fds();
    struct desktop desktop = {.control_fd = -1, .hooks = hooks, .startup_status = DESKTOP_READY};
    capture_init(&desktop.capture, WIDTH, HEIGHT);
    wl_list_init(&desktop.windows);
    char **startup = NULL;
    bool inject_failure = false;
    int enable_xwayland = xwayland_enabled();
    if (enable_xwayland < 0) {
        fprintf(stderr, "Xwayland setting must be 0 or 1 (PLAN_B_REMOTE_XWAYLAND or ~/.config/plan-b-remote/xwayland)\n"); return 2;
    }
    bool inherited_control = false;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--snapshots") && i + 1 < argc) desktop.snapshots = argv[++i];
        else if (!strcmp(argv[i], "--fail-init")) inject_failure = true;
        else if (!strcmp(argv[i], "--test-read-failures") && i+1<argc) {
            desktop.test_read_failures=(unsigned)strtoul(argv[++i],NULL,10);
        }
        else if (!strcmp(argv[i], "--test-control-fd") && i + 1 < argc) {
            char *end; long fd = strtol(argv[++i], &end, 10);
            if (*end || fd < 3 || fd > 65535) return 2;
            desktop.control_fd = (int)fd;
            inherited_control = true;
        } else if (!strcmp(argv[i], "--test-control") && i + 1 < argc) {
            const char *path = argv[++i]; struct stat info;
            if (lstat(path, &info) || !S_ISFIFO(info.st_mode) || info.st_uid != getuid() || (info.st_mode & 0077)) return 2;
            desktop.control_fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
            if (desktop.control_fd < 0) return 2;
        } else if (!strcmp(argv[i], "--") && i + 1 < argc) { startup = argv + i + 1; break; }
        else { fprintf(stderr, "usage: --desktop [--snapshots DIR] [--fail-init]\n"); return 2; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    struct stat runtime_stat;
    if (!runtime || runtime[0] != '/' || strlen(runtime) + sizeof("/plan-b-remote-0") > 108 ||
            lstat(runtime, &runtime_stat) != 0 || !S_ISDIR(runtime_stat.st_mode) ||
            runtime_stat.st_uid != getuid() || (runtime_stat.st_mode & 0077)) {
        fprintf(stderr, "desktop requires a private owner-only XDG_RUNTIME_DIR and short socket path\n");
        return 1;
    }
    desktop.display = wl_display_create();
    if (!desktop.display) goto cleanup;
    struct wl_event_loop *loop = wl_display_get_event_loop(desktop.display);
    desktop.capture_retry=wl_event_loop_add_timer(loop,retry_capture,&desktop);
    if (!desktop.capture_retry) goto cleanup;
    if (hooks && !hooks->setup(&desktop, desktop.display, hooks->data)) goto cleanup;
    if (desktop.control_fd >= 0) {
        int flags = fcntl(desktop.control_fd, F_GETFL);
        if (flags < 0 || fcntl(desktop.control_fd, F_SETFL, flags | O_NONBLOCK) < 0) goto cleanup;
        desktop.control = wl_event_loop_add_fd(loop, desktop.control_fd, WL_EVENT_READABLE, control_ready, &desktop);
        if (!desktop.control) goto cleanup;
        /* This inherited diagnostic descriptor is consumed and closed here. */
        if (inherited_control) baseline_fds--;
    }
    desktop.backend = wlr_headless_backend_create(loop);
    desktop.renderer = wlr_pixman_renderer_create();
    if (!desktop.backend || !desktop.renderer ||
            !wlr_renderer_init_wl_display(desktop.renderer, desktop.display)) goto cleanup;
    desktop.allocator = wlr_allocator_autocreate(desktop.backend, desktop.renderer);
    desktop.scene = wlr_scene_create();
    desktop.layout = wlr_output_layout_create(desktop.display);
    if (!desktop.allocator || !desktop.scene || !desktop.layout) goto cleanup;
    desktop.scene_layout = wlr_scene_attach_output_layout(desktop.scene, desktop.layout);
    desktop.seat = wlr_seat_create(desktop.display, "seat0");
    desktop.cursor=wlr_cursor_create();
    if (!desktop.cursor) goto cleanup;
    wlr_cursor_attach_output_layout(desktop.cursor,desktop.layout);
    struct wlr_compositor *compositor = wlr_compositor_create(desktop.display, 6, desktop.renderer);
    if (!desktop.scene_layout || !desktop.seat || !compositor ||
            !wlr_subcompositor_create(desktop.display) ||
            !wlr_data_device_manager_create(desktop.display)) goto cleanup;
    static const struct wlr_keyboard_impl keyboard_impl = {.name = "plan-b-remote"};
    wlr_keyboard_init(&desktop.keyboard, &keyboard_impl, "plan-b-remote");
    desktop.keyboard_ready = true;
    struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES | XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    struct xkb_keymap *keymap = context ? xkb_keymap_new_from_string(context, default_keymap,
        XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
    bool keymap_ok = keymap && wlr_keyboard_set_keymap(&desktop.keyboard, keymap);
    xkb_keymap_unref(keymap); xkb_context_unref(context);
    if (!keymap_ok) goto cleanup;
    wlr_seat_set_keyboard(desktop.seat, &desktop.keyboard);
    wlr_seat_set_capabilities(desktop.seat, WL_SEAT_CAPABILITY_KEYBOARD | WL_SEAT_CAPABILITY_POINTER);
    if (!apps_init(&desktop.apps, loop, runtime, hooks != NULL)) goto cleanup;
    desktop.apps_ready = true;
    if (enable_xwayland) {
        /* wlroots checks its compiled fallback; WLR_XWAYLAND may select a
         * host binary. Failure reserves no DISPLAY and never blocks Wayland. */
        char *executable = xwayland_executable();
        if (!executable && !getenv("WLR_XWAYLAND")) {
            xwayland_fd = embedded_xwayland_open(&executable);
            if (xwayland_fd >= 0)
                printf("XWAYLAND embedded version=%s\n", embedded_xwayland_version());
            else
                perror("embedded Xwayland unavailable");
        }
        if (executable && setenv("WLR_XWAYLAND", executable, 1) == 0)
            desktop.xwayland = wlr_xwayland_create(desktop.display, compositor, true);
        if (!desktop.xwayland)
            desktop.startup_status = executable ? DESKTOP_NO_XDISPLAY : DESKTOP_NO_XWAYLAND;
        free(executable);
        if (desktop.xwayland) {
            wlr_xwayland_set_seat(desktop.xwayland, desktop.seat);
            desktop.new_xsurface.notify = new_xsurface;
            wl_signal_add(&desktop.xwayland->events.new_surface, &desktop.new_xsurface);
            desktop.apps.external_child = &desktop.xwayland->server->pid;
            desktop.apps.xdisplay = desktop.xwayland->display_name;
            printf("XWAYLAND lazy display=%s\n", desktop.apps.xdisplay);
        } else puts(desktop.startup_status == DESKTOP_NO_XWAYLAND ?
                    "XWAYLAND unavailable (executable not found)" : "XWAYLAND unavailable (display reservation failed)");
    } else puts("XWAYLAND disabled");
    desktop.apps.exec_result = initial_exec_result; desktop.apps.result_data = &desktop;
    const float color[4] = {32.0f / 255, 64.0f / 255, 128.0f / 255, 1};
    if (!wlr_scene_rect_create(&desktop.scene->tree, WIDTH, HEIGHT, color)) goto cleanup;
    struct wlr_xdg_shell *shell = wlr_xdg_shell_create(desktop.display, 3);
    if (!shell) goto cleanup;
    desktop.new_toplevel.notify = new_toplevel;
    wl_signal_add(&shell->events.new_toplevel, &desktop.new_toplevel);
    desktop.new_popup.notify = new_popup;
    wl_signal_add(&shell->events.new_popup, &desktop.new_popup);
    desktop.new_output.notify = new_output;
    wl_signal_add(&desktop.backend->events.new_output, &desktop.new_output);
    desktop.listeners = true;
    desktop.sigint = wl_event_loop_add_signal(loop, SIGINT, stop_signal, &desktop);
    desktop.sigterm = wl_event_loop_add_signal(loop, SIGTERM, stop_signal, &desktop);
    /* Foreground diagnostic unplug, distinct from graceful process shutdown. */
    desktop.unplug = wl_event_loop_add_signal(loop, SIGUSR1, unplug_signal, &desktop);
    if (!desktop.sigint || !desktop.sigterm || !desktop.unplug ||
            wl_display_add_socket(desktop.display, "plan-b-remote-0") != 0 || inject_failure ||
            !wlr_headless_add_output(desktop.backend, WIDTH, HEIGHT) ||
            !wlr_backend_start(desktop.backend) || desktop.failed) goto cleanup;
    if (startup) {
        desktop.initial_pending = true;
        if (desktop_spawn(&desktop, startup, &desktop.initial_pid)) goto cleanup;
    }
    wl_display_run(desktop.display);
cleanup:
    if (hooks) hooks->finish(hooks->data);
    if (desktop.xwayland) {
        wl_list_remove(&desktop.new_xsurface.link);
        wlr_xwayland_destroy(desktop.xwayland);
        desktop.apps.external_child = NULL;
    }
    if (xwayland_fd >= 0) {
        unsetenv("WLR_XWAYLAND");
        close(xwayland_fd);
    }
    if (desktop.display) wl_display_destroy_clients(desktop.display);
    if (desktop.apps_ready && !apps_finish(&desktop.apps)) desktop.failed = true;
    if (desktop.keyboard_ready) wlr_keyboard_finish(&desktop.keyboard);
    if (desktop.control) wl_event_source_remove(desktop.control);
    if (desktop.control_fd >= 0) close(desktop.control_fd);
    if (desktop.sigint) wl_event_source_remove(desktop.sigint);
    if (desktop.sigterm) wl_event_source_remove(desktop.sigterm);
    if (desktop.unplug) wl_event_source_remove(desktop.unplug);
    if (desktop.capture_retry) wl_event_source_remove(desktop.capture_retry);
    if (desktop.listeners) {
        wl_list_remove(&desktop.new_toplevel.link);
        wl_list_remove(&desktop.new_popup.link);
        wl_list_remove(&desktop.new_output.link);
    }
    if (desktop.backend) wlr_backend_destroy(desktop.backend);
    if (desktop.scene) wlr_scene_node_destroy(&desktop.scene->tree.node);
    if (desktop.cursor) wlr_cursor_destroy(desktop.cursor);
    if (desktop.layout) wlr_output_layout_destroy(desktop.layout);
    if (desktop.allocator) wlr_allocator_destroy(desktop.allocator);
    if (desktop.renderer) wlr_renderer_destroy(desktop.renderer);
    if (desktop.display) wl_display_destroy(desktop.display);
    capture_finish(&desktop.capture);
    int remaining_fds = count_fds();
    printf("STOP maps=%u unmaps=%u destroys=%u commits=%u callbacks=%u outputs_destroyed=%u fds_before=%d fds_after=%d\n",
        desktop.maps, desktop.unmaps, desktop.destroys, desktop.commits,
        desktop.callbacks, desktop.outputs_destroyed, baseline_fds, remaining_fds);
    return desktop.ready && !desktop.failed && baseline_fds == remaining_fds ? 0 : 1;
}
int desktop_main(int argc, char **argv) { return desktop_run(argc, argv, NULL); }
