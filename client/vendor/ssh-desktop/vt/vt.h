/*
 * Copyright (C) 2026-2027 Dyne.org foundation
 * Designed, written and maintained by Denis Roio <jaromil@dyne.org>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef SIXEL_TERM_VT_H
#define SIXEL_TERM_VT_H
#include "sixel/sixel.h"

typedef struct st_vt st_vt;
enum { ST_VT_BOLD = 1, ST_VT_UNDERLINE = 2, ST_VT_REVERSE = 4 };
typedef struct {
    uint32_t codepoint, combining[3];
    uint32_t foreground, background; /* 0xRRGGBB */
    unsigned attributes;
    int width;                     /* 0 = continuation of wide cell */
} st_vt_cell;
typedef void (*st_vt_output)(void *user, const void *bytes, size_t length);
/* Painter receives a cell with resolved colors, after its background was
 * filled. It paints glyphs only; graphics are composed over text afterward. */
typedef void (*st_vt_painter)(void *user, const st_vt_cell *cell, int x, int y,
                              uint8_t *rgb, size_t stride);
typedef struct {
    int row, column, wrap_pending, alternate, cursor_visible, scrolled;
    int mouse_tracking, mouse_encoding, decsdm;
} st_vt_state;

/* Geometry is validated by sixel-core. output is synchronous and may be NULL;
 * callbacks may not mutate the terminal. All coordinates in the API are zero
 * based; protocol replies/input are one based. Managed pointer and RGB
 * controls require opt-in and accept bounded payloads. */
st_vt *st_vt_create(const st_sixel_config *config, st_vt_output output, void *user);
void st_vt_destroy(st_vt *terminal);
int st_vt_resize(st_vt *terminal, int rows, int columns, int cell_width, int cell_height);
int st_vt_feed(st_vt *terminal, const void *bytes, size_t length);
void st_vt_get_state(const st_vt *terminal, st_vt_state *state);
const st_vt_cell *st_vt_cell_at(const st_vt *terminal, int row, int column);
uint64_t st_vt_sixel_bytes(const st_vt *terminal);
/* A graphics update has begun and its string terminator has not arrived. */
int st_vt_sixel_in_progress(const st_vt *terminal);
/* Install before feeding the managed Xsixel stream. The callback borrows
 * straight-alpha ARGB pixels until it returns. For a zero-sized cursor,
 * hot_x == 0 hides it and hot_x == 1 selects the native default. */
typedef void (*st_vt_pointer_handler)(void *user, int width, int height, int hot_x, int hot_y,
                                      const uint32_t *pixels);
int st_vt_set_pointer_handler(st_vt *terminal, st_vt_pointer_handler handler, void *user);
/* Managed Xsixel sends its initial size and acknowledges PTY changes in the
 * stream. The new geometry is ready after the first complete SIXEL frame. */
typedef enum {
    ST_VT_RESIZE_OFF, ST_VT_RESIZE_PROBE, ST_VT_RESIZE_READY,
    ST_VT_RESIZE_REQUESTED, ST_VT_RESIZE_REDRAW
} st_vt_resize_state;
void st_vt_enable_xsixel_resize(st_vt *terminal);
/* Acknowledge numbered, completely decoded frames in managed Xsixel sessions. */
void st_vt_enable_xsixel_frame_acks(st_vt *terminal);
void st_vt_enable_xsixel_scroll(st_vt *terminal);
/* Opt in to Xsixel's RGB24 capability query and report the desired X11 DPI. */
void st_vt_enable_rgb24(st_vt *terminal, int dpi);
/* Advertise enabled desktop features in response to a SIXEL+ version 1 query. */
void st_vt_enable_sixel_plus(st_vt *terminal);
/* Borrow the committed packed RGB framebuffer until the next VT mutation. */
const uint8_t *st_vt_rgb24_pixels(const st_vt *terminal);
/* Local playback follows size announcements captured in the managed stream. */
void st_vt_enable_rgb24_replay(st_vt *terminal, int dpi);
const st_sixel_config *st_vt_recorded_geometry(const st_vt *terminal);
int st_vt_request_xsixel_resize(st_vt *terminal, int rows, int columns);
st_vt_resize_state st_vt_xsixel_resize_state(const st_vt *terminal);
int st_vt_render_rgb(const st_vt *terminal, uint8_t *rgb, size_t stride,
                     st_vt_painter paint, void *user);
int st_vt_take_damage(st_vt *terminal, st_sixel_rect *rectangle);

enum { ST_VT_PRESS, ST_VT_RELEASE, ST_VT_MOTION, ST_VT_WHEEL_UP, ST_VT_WHEEL_DOWN };
enum { ST_VT_SHIFT = 4, ST_VT_ALT = 8, ST_VT_CTRL = 16 };
/* Pixel coordinates are already converted to drawable coordinates relative to
 * the grid origin. button: 0 left, 1 middle, 2 right, 3 none. Returns 1 iff sent. */
int st_vt_mouse(st_vt *terminal, int action, int button, unsigned modifiers, int x, int y);
void st_vt_text_input(st_vt *terminal, const void *utf8, size_t length);
enum { ST_VT_UP, ST_VT_DOWN, ST_VT_RIGHT, ST_VT_LEFT, ST_VT_HOME, ST_VT_END,
       ST_VT_ENTER, ST_VT_BACKSPACE, ST_VT_TAB, ST_VT_ESCAPE, ST_VT_DELETE };
void st_vt_key(st_vt *terminal, int key);
#endif
