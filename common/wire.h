/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_WIRE_H
#define PLAN_B_REMOTE_WIRE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
enum { WIRE_AXIS = 4096, WIRE_FRAME_MAX = 999999, WIRE_PROFILE = 5, WIRE_SCROLL = 2, WIRE_CURSOR = 8,
       WIRE_FEATURES = WIRE_PROFILE | WIRE_SCROLL | WIRE_CURSOR };
struct wire_bytes { unsigned char *data; size_t size; };
struct wire_server { unsigned stage, frame, ack, features; bool refresh; char reply[96]; size_t used; };
/* stage 0: offer, 1: DA1, 2: selected. All replies are exact 7-bit CSI. */
bool wire_server_feed(struct wire_server *, const void *, size_t);
bool wire_encode(struct wire_bytes *, const uint8_t *rgb, int width, int height,
    int x, int y, int w, int h, unsigned id);
/* Compare an immutable canvas against its acknowledged predecessor. */
bool wire_encode_delta(struct wire_bytes *, const uint8_t *rgb, const uint8_t *previous,
    int width, int height, unsigned id, bool scroll);
struct wire_rect { unsigned x,y,w,h; };
/* Validate the copy geometry. The VT checks the reference at commit. */
unsigned wire_copy_bands(const unsigned char *, size_t, unsigned width, unsigned height,
    struct wire_rect bands[2]);
bool wire_validate_rgb(const unsigned char *, size_t, int width, int height,
    const struct wire_rect *required);
#endif
