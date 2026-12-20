/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_CAPTURE_H
#define PLAN_B_REMOTE_CAPTURE_H
#include <stdbool.h>
#include <stdint.h>
#include <pixman.h>
struct wlr_output_state;
/* All storage belongs to the owner event loop. Consumers copy pixels before
 * dispatching again; no wlroots buffer or event state escapes capture_commit. */
struct capture {
    uint8_t *rgb;
    int width, height;
    uint64_t generation, failures;
    bool valid, needs_full;
    pixman_region32_t damage;
};
void capture_init(struct capture *capture, int width, int height);
void capture_finish(struct capture *capture);
bool capture_commit(struct capture *capture, const struct wlr_output_state *state);
#endif
