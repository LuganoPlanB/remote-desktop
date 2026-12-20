/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_DESKTOP_H
#define PLAN_B_REMOTE_DESKTOP_H
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
struct desktop;
struct capture;
struct wlr_surface;
struct wlr_scene_tree;
struct wlr_scene_tree *desktop_popup_parent(struct wlr_surface *surface);
const struct capture *desktop_snapshot(struct desktop *desktop);
unsigned desktop_callbacks(struct desktop *desktop);
struct wl_display;
/* One-byte readiness offers on the private owner/launcher socket. */
enum desktop_ready {
    DESKTOP_READY = 'R',
    DESKTOP_NO_XWAYLAND = 'X',
    DESKTOP_NO_XDISPLAY = 'D',
};
struct desktop_hooks {
    bool (*setup)(struct desktop *, struct wl_display *, void *);
    void (*ready)(void *, enum desktop_ready);
    void (*finish)(void *);
    void (*exec_result)(void *, pid_t, int);
    void *data;
};
int desktop_run(int argc, char **argv, const struct desktop_hooks *hooks);
int desktop_spawn(struct desktop *desktop, char *const argv[], pid_t *pid);
void desktop_key(struct desktop *desktop, uint32_t key, bool pressed);
void desktop_pointer_motion(struct desktop *desktop, double x, double y);
void desktop_pointer_button(struct desktop *desktop, uint32_t button, bool pressed);
void desktop_pointer_axis(struct desktop *, unsigned axis, int value120);
void desktop_local_cursor(struct desktop *, bool enabled);
void desktop_input_reset(struct desktop *);
void desktop_close_focused(struct desktop *desktop);
void desktop_shutdown(struct desktop *desktop, int reason);
int desktop_main(int argc, char **argv);
#endif
