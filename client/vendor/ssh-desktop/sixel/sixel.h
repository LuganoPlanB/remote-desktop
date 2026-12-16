/*
 * Copyright (C) 2026-2027 Dyne.org foundation
 * Designed, written and maintained by Denis Roio <jaromil@dyne.org>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef SIXEL_TERM_SIXEL_H
#define SIXEL_TERM_SIXEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct st_sixel st_sixel;
typedef struct { int x, y, width, height; } st_sixel_rect;
typedef struct {
    int rows, columns, cell_width, cell_height;
    unsigned registers;             /* 2..1024; explicit reference profile */
    int max_width, max_height;       /* zero selects xterm's 1000x1000 */
    size_t max_bytes;               /* indexed storage budget; zero = 64 MiB */
} st_sixel_config;

typedef struct {
    void *user;
    void (*get_cursor)(void *user, int *row, int *column);
    void (*set_cursor)(void *user, int row, int column);
    void (*scroll)(void *user, int rows);
    void (*damage)(void *user, st_sixel_rect rectangle);
} st_sixel_host;

enum { ST_SIXEL_OK = 0, ST_SIXEL_INVALID = -1, ST_SIXEL_LIMIT = -2,
       ST_SIXEL_NOMEM = -3, ST_SIXEL_HOLE = 0xffff };

typedef struct {
    const uint16_t *indices;
    const uint8_t (*palette)[3];     /* RGB percentages, as in pinned xterm */
    int stride, width, height, row, column;
    unsigned registers;
} st_sixel_image;

/* Geometry and callbacks are copied. All state/storage belongs to this context.
 * Required cursor callbacks use zero-based cells. scroll/damage are optional.
 * No callback may recursively mutate this context. */
st_sixel *st_sixel_create(const st_sixel_config *config, const st_sixel_host *host);
void st_sixel_destroy(st_sixel *context);
void st_sixel_set_private(st_sixel *context, int enabled);
void st_sixel_set_scrolling(st_sixel *context, int enabled);
void st_sixel_set_scrolls_right(st_sixel *context, int enabled);

/* The VT host parses the DCS selector and passes its three numeric parameters.
 * feed consumes body bytes only, in arbitrary chunks; it buffers no full DCS.
 * After a feed error, discard input to ST/CAN and call cancel before begin.
 * finish/cancel reset all partial numeric/operator state. Cancel keeps decoded
 * pixels, as xterm does, but does not move the text cursor. */
int st_sixel_begin(st_sixel *context, int macro, int background, int grid);
int st_sixel_feed(st_sixel *context, const void *bytes, size_t length);
int st_sixel_finish(st_sixel *context);
void st_sixel_cancel(st_sixel *context);

/* clear erases graphics without resetting the shared palette. scroll moves
 * existing graphics only; its caller already owns the host's text scroll.
 * Decoder-induced scrolling calls the host callback and moves graphics itself. */
void st_sixel_clear(st_sixel *context);
/* Remove graphic pixels under text/erase operations, in viewport pixels. */
void st_sixel_erase(st_sixel *context, st_sixel_rect rectangle);
/* Preserve layers, update clipping/cell anchors. No reflow or allocation. */
int st_sixel_resize(st_sixel *context, int rows, int columns, int cell_width, int cell_height);
void st_sixel_scroll(st_sixel *context, int rows);
int st_sixel_take_damage(st_sixel *context, st_sixel_rect *rectangle);

/* Compose oldest-to-newest over the caller's existing RGB888 base pixels.
 * Transparent holes leave that base untouched. stride is in bytes.
 * The last image view is borrowed until the next context mutation. */
int st_sixel_render_rgb(const st_sixel *context, uint8_t *pixels, size_t stride);
int st_sixel_last_image(const st_sixel *context, st_sixel_image *image);

#ifdef __cplusplus
}
#endif
#endif
