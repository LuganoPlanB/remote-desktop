/*
 * Copyright (C) 2026-2027 Dyne.org foundation
 * Designed, written and maintained by Denis Roio <jaromil@dyne.org>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Adapted from graphics_sixel.c,v 1.66 and graphics.c,v 1.142 at xterm pin
 * 5c75ead9a75d4b2e666ca06fa94503b5766ed93f. See docs/decoder-provenance.md.
 */
/*
 * Copyright 2014-2024,2026 by Thomas E. Dickey
 * Copyright 2024           by Benjamin A. Wong
 * Copyright 2014-2022,2023 by Ross Combs
 * Copyright 2013-2025,2026 by Thomas E. Dickey
 * Copyright 2013-2022,2023 by Ross Combs
 *
 *                         All Rights Reserved
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE ABOVE LISTED COPYRIGHT HOLDER(S) BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * Except as contained in this notice, the name(s) of the above copyright
 * holders shall not be used in advertising or otherwise to promote the
 * sale, use or other dealings in this Software without prior written
 * authorization.
 */
#include "sixel.h"
#include "palette.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_COUNT 16
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))

typedef struct {
    uint16_t *pixels;
    uint8_t palette[1024][3];
    int width, height, row, column, valid, private_colors;
    unsigned slot;
    uint32_t serial;
} image;

struct st_sixel {
    st_sixel_config config;
    st_sixel_host host;
    image *images[IMAGE_COUNT];
    unsigned count;
    size_t allocated;
    uint64_t *retired;             /* creation serial plus frozen RGB */
    int retired_width, retired_height;
    uint32_t serial;
    uint8_t shared[1024][3];
    image *current;
    int private_colors, scrolling, scrolls_right;
    int active, error, row, column, background, reg;
    int declared_width, declared_height;
    int accumulator, repeating, color_state, raster_state;
    int color[6], raster[5];
    st_sixel_rect dirty;
};

static void damage(st_sixel *s, int x, int y, int width, int height)
{
    int right = MIN(x + width, s->config.columns * s->config.cell_width);
    int bottom = MIN(y + height, s->config.rows * s->config.cell_height);
    st_sixel_rect r;
    x = MAX(x, 0);
    y = MAX(y, 0);
    if (right <= x || bottom <= y) return;
    r = (st_sixel_rect){x, y, right - x, bottom - y};
    if (!s->dirty.width) s->dirty = r;
    else {
        int old_right = s->dirty.x + s->dirty.width;
        int old_bottom = s->dirty.y + s->dirty.height;
        s->dirty.x = MIN(s->dirty.x, x);
        s->dirty.y = MIN(s->dirty.y, y);
        s->dirty.width = MAX(old_right, right) - s->dirty.x;
        s->dirty.height = MAX(old_bottom, bottom) - s->dirty.y;
    }
    if (s->host.damage) s->host.damage(s->host.user, r);
}

static void damage_image(st_sixel *s, const image *g)
{
    damage(s, g->column * s->config.cell_width, g->row * s->config.cell_height,
           g->width, g->height);
}

st_sixel *st_sixel_create(const st_sixel_config *config, const st_sixel_host *host)
{
    st_sixel *s;
    st_sixel_config c;
    if (!config || !host || !host->get_cursor || !host->set_cursor) return NULL;
    c = *config;
    if (!c.max_width) c.max_width = 1000;
    if (!c.max_height) c.max_height = 1000;
    if (!c.max_bytes) c.max_bytes = 64u * 1024u * 1024u;
    if (c.rows < 1 || c.rows > 4096 || c.columns < 1 || c.columns > 4096 ||
        c.cell_width < 1 || c.cell_width > 128 || c.cell_height < 1 || c.cell_height > 128 ||
        c.rows * c.cell_height > 8192 || c.columns * c.cell_width > 8192 ||
        c.registers < 2 || c.registers > 1024 ||
        c.max_width < 1 || c.max_width > 4096 || c.max_height < 1 || c.max_height > 4096 ||
        (size_t)c.max_width > SIZE_MAX / sizeof(uint16_t) / (size_t)c.max_height)
        return NULL;
    s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->config = c;
    s->host = *host;
    s->private_colors = s->scrolling = 1;
    st_sixel_default_palette(s->shared);
    return s;
}

void st_sixel_destroy(st_sixel *s)
{
    if (!s) return;
    for (unsigned i = 0; i < s->count; ++i) {
        free(s->images[i]->pixels);
        free(s->images[i]);
    }
    free(s->retired);
    free(s);
}

int st_sixel_resize(st_sixel *s, int rows, int columns, int cw, int ch)
{
    if (!s || rows < 1 || rows > 4096 || columns < 1 || columns > 4096 ||
        cw < 1 || cw > 128 || ch < 1 || ch > 128 || rows * ch > 8192 || columns * cw > 8192)
        return ST_SIXEL_INVALID;
    if(s->retired && (cw != s->config.cell_width || ch != s->config.cell_height))
        memset(s->retired,0,(size_t)s->retired_width*s->retired_height*sizeof(*s->retired));
    s->config.rows = rows; s->config.columns = columns;
    s->config.cell_width = cw; s->config.cell_height = ch;
    /* Pixels outside a shrunken viewport must not reappear after growth. */
    for (int y = 0; y < s->retired_height; ++y)
        for (int x = 0; x < s->retired_width; ++x)
            if (x >= columns * cw || y >= rows * ch) s->retired[(size_t)y * s->retired_width + x] = 0;
    s->dirty = (st_sixel_rect){0};
    damage(s, 0, 0, columns * cw, rows * ch);
    return ST_SIXEL_OK;
}

static int retire_image(st_sixel *s, const image *g)
{
    int w = s->config.columns * s->config.cell_width, h = s->config.rows * s->config.cell_height;
    if (w > s->retired_width || h > s->retired_height) {
        int nw = MAX(w, s->retired_width), nh = MAX(h, s->retired_height);
        size_t old = (size_t)s->retired_width * s->retired_height * sizeof(uint64_t);
        size_t bytes = (size_t)nw * nh * sizeof(uint64_t);
        if (bytes - old > s->config.max_bytes - s->allocated) return ST_SIXEL_LIMIT;
        uint64_t *p = calloc((size_t)nw * nh, sizeof(*p));
        if (!p) return ST_SIXEL_NOMEM;
        for (int y = 0; y < s->retired_height; ++y)
            memcpy(p + (size_t)y * nw, s->retired + (size_t)y * s->retired_width,
                   (size_t)s->retired_width * sizeof(*p));
        free(s->retired); s->retired = p; s->retired_width = nw; s->retired_height = nh;
        s->allocated += bytes - old;
    }
    const uint8_t *palette = g->private_colors ? &g->palette[0][0] : &s->shared[0][0];
    if (!g->valid) return ST_SIXEL_OK;
    for (int y = 0; y < g->height; ++y) for (int x = 0; x < g->width; ++x) {
        int dx = g->column * s->config.cell_width + x, dy = g->row * s->config.cell_height + y;
        uint16_t reg = g->pixels[(size_t)y * s->config.max_width + x];
        if (dx < 0 || dy < 0 || dx >= w || dy >= h || reg == ST_SIXEL_HOLE) continue;
        size_t pos = (size_t)dy * s->retired_width + dx;
        if ((s->retired[pos] >> 32) > g->serial) continue;
        uint32_t rgb = 0;
        for (int c = 0; c < 3; ++c) rgb |= (((unsigned)palette[(size_t)reg * 3 + c] * 65535u / 100u) >> 8) << (16 - c * 8);
        s->retired[pos] = ((uint64_t)g->serial << 32) | rgb;
    }
    return ST_SIXEL_OK;
}

void st_sixel_set_private(st_sixel *s, int enabled) { if (s) s->private_colors = !!enabled; }
void st_sixel_set_scrolling(st_sixel *s, int enabled) { if (s) s->scrolling = !!enabled; }
void st_sixel_set_scrolls_right(st_sixel *s, int enabled) { if (s) s->scrolls_right = !!enabled; }

void st_sixel_scroll(st_sixel *s, int rows)
{
    int floor;
    if (!s || rows < 1 || rows > 8192) return;
    /* There is no scrollback renderer in this core. Once a complete raster is
     * above the viewport, retain an offscreen sentinel rather than allowing
     * a long-lived session's row coordinate to overflow. */
    floor = -(s->config.max_height / s->config.cell_height + 1);
    for (unsigned i = 0; i < s->count; ++i)
        s->images[i]->row = MAX(s->images[i]->row - rows, floor);
    if (s->retired) {
        /* Pinned xterm scroll refresh reconstructs its screen from the live
         * indexed slots; pixels whose metadata was recycled do not survive.
         * Ordinary presentation/expose keeps the persistent backing intact. */
        memset(s->retired, 0, (size_t)s->retired_width * s->retired_height * sizeof(*s->retired));
    }
    damage(s, 0, 0, s->config.columns * s->config.cell_width, s->config.rows * s->config.cell_height);
}

static void host_scroll(st_sixel *s, int rows)
{
    st_sixel_scroll(s, rows);
    if (s->host.scroll) s->host.scroll(s->host.user, rows);
}

void st_sixel_clear(st_sixel *s)
{
    if (!s) return;
    st_sixel_cancel(s);
    for (unsigned i = 0; i < s->count; ++i) {
        free(s->images[i]->pixels);
        free(s->images[i]);
    }
    s->count = 0;
    s->serial = 0;
    free(s->retired); s->retired = NULL; s->retired_width = s->retired_height = 0;
    s->allocated = 0;
    s->current = NULL;
    damage(s, 0, 0, s->config.columns * s->config.cell_width, s->config.rows * s->config.cell_height);
}

void st_sixel_erase(st_sixel *s, st_sixel_rect r)
{
    if (!s || r.x < 0 || r.y < 0 || r.width < 1 || r.height < 1 ||
        r.x > 8192 || r.y > 8192 || r.width > 8192 || r.height > 8192) return;
    for (int y = r.y; y < MIN(r.y + r.height, s->retired_height); ++y)
        for (int x = r.x; x < MIN(r.x + r.width, s->retired_width); ++x)
            s->retired[(size_t)y * s->retired_width + x] = 0;
    for (unsigned i = 0; i < s->count; ++i) {
        image *g = s->images[i];
        int ox = g->column * s->config.cell_width;
        int oy = g->row * s->config.cell_height;
        int left = MAX(0, r.x - ox), top = MAX(0, r.y - oy);
        int right = MIN(g->width, r.x + r.width - ox);
        int bottom = MIN(g->height, r.y + r.height - oy);
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x)
                g->pixels[(size_t)y * s->config.max_width + x] = ST_SIXEL_HOLE;
    }
    damage(s, r.x, r.y, r.width, r.height);
}

int st_sixel_begin(st_sixel *s, int macro, int background, int grid)
{
    size_t bytes;
    int row, column;
    image *g;
    (void)macro;
    (void)grid;
    if (!s || s->active) return ST_SIXEL_INVALID;
    if (s->serial == UINT32_MAX) return ST_SIXEL_LIMIT;
    s->host.get_cursor(s->host.user, &row, &column);
    if (row < 0 || row >= s->config.rows || column < 0 || column >= s->config.columns)
        return ST_SIXEL_INVALID;
    bytes = (size_t)s->config.max_width * (size_t)s->config.max_height * sizeof(uint16_t);
    if (s->count == IMAGE_COUNT) {
        /* get_new_graphic recycles the furthest-scrolled image, preferring
         * the first physical slot on a tie. Keep drawing in creation order. */
        unsigned oldest = 0;
        for (unsigned i = 1; i < s->count; ++i)
            if (s->images[i]->row < s->images[oldest]->row ||
                (s->images[i]->row == s->images[oldest]->row &&
                 s->images[i]->slot < s->images[oldest]->slot)) oldest = i;
        g = s->images[oldest];
        int result = retire_image(s, g);
        if (result) return result;
        /* Retirement preserves the visible pixels; only the new raster needs
         * damage. No spurious full-frame upload for a small patch. */
        memmove(s->images + oldest, s->images + oldest + 1,
                (s->count - oldest - 1) * sizeof(s->images[0]));
        --s->count;
    } else {
        if (bytes > s->config.max_bytes || s->allocated > s->config.max_bytes - bytes)
            return ST_SIXEL_LIMIT;
        g = calloc(1, sizeof(*g));
        if (!g) return ST_SIXEL_NOMEM;
        g->pixels = malloc(bytes);
        if (!g->pixels) { free(g); return ST_SIXEL_NOMEM; }
        g->slot = s->count;
        s->allocated += bytes;
    }
    memset(g->pixels, 0xff, bytes);
    g->serial = ++s->serial;
    g->width = g->height = g->valid = 0;
    g->row = s->scrolling ? row : 0;
    g->column = s->scrolling ? column : 0;
    g->private_colors = s->private_colors;
    st_sixel_default_palette(g->palette);
    s->images[s->count++] = s->current = g;
    s->row = s->column = s->declared_width = s->declared_height = 0;
    s->color_state = s->raster_state = s->repeating = s->error = 0;
    s->accumulator = -1;
    s->reg = 3;
    s->background = background == 1 ? ST_SIXEL_HOLE : 0;
    memset(s->color, 0, sizeof(s->color));
    memset(s->raster, 0, sizeof(s->raster));
    s->active = 1;
    return ST_SIXEL_OK;
}

static void initialize_background(st_sixel *s)
{
    image *g = s->current;
    if (g->valid) return;
    g->valid = 1;
    if (s->background == ST_SIXEL_HOLE) return;
    for (int y = 0; y < g->height; ++y)
        for (int x = 0; x < g->width; ++x)
            g->pixels[(size_t)y * s->config.max_width + x] = (uint16_t)s->background;
    damage_image(s, g);
}

static int set_sixel(st_sixel *s, unsigned sixel)
{
    image *g = s->current;
    int last = -1;
    if (s->column >= s->config.max_width || s->row >= s->config.max_height) return 0;
    for (int i = 0; i < 6; ++i) {
        if (s->row + i >= s->config.max_height) break;
        if (sixel & (1u << i)) {
            g->pixels[(size_t)(s->row + i) * s->config.max_width + s->column] = (uint16_t)s->reg;
            g->width = MAX(g->width, s->column + 1);
            g->height = MAX(g->height, s->row + i + 1);
            last = i;
        }
    }
    if (last >= 0)
        damage(s, g->column * s->config.cell_width + s->column,
               g->row * s->config.cell_height + s->row, 1, last + 1);
    return s->row + 6 <= s->config.max_height;
}

static void redefine(st_sixel *s, const uint8_t rgb[3])
{
    image *g = s->current;
    if (g->private_colors) {
        memcpy(g->palette[s->reg], rgb, 3);
        damage_image(s, g);
    } else {
        memcpy(s->shared[s->reg], rgb, 3);
        for (unsigned i = 0; i < s->count; ++i)
            if (!s->images[i]->private_colors) damage_image(s, s->images[i]);
    }
}

static int consume(st_sixel *s, unsigned char c)
{
    image *g = s->current;
    if (!c || c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f')
        return ST_SIXEL_OK;
    if (c >= '0' && c <= '9') {
        if (s->accumulator < 0) s->accumulator = 0;
        if (s->accumulator > (INT_MAX - (c - '0')) / 10) s->accumulator = INT_MAX;
        else s->accumulator = s->accumulator * 10 + (c - '0');
        return ST_SIXEL_OK;
    }
    if (s->repeating) {
        if (c >= '?' && c <= '~') {
            int count = MAX(1, s->accumulator);
            initialize_background(s);
            if (c != '?') {
                count = MIN(count, s->config.max_width);
                for (int i = 0; i < count; ++i) {
                    if (!set_sixel(s, c - '?')) break;
                    ++s->column;
                }
            } else {
                s->column += MIN(count, s->config.max_width + 1 - s->column);
            }
        }
        s->repeating = 0;
        s->accumulator = -1;
        return ST_SIXEL_OK;
    }
    if (s->raster_state) {
        int state = s->raster_state;
        if (state > 4) return ST_SIXEL_INVALID;
        if (s->accumulator != -1) s->raster[state] = s->accumulator;
        if (state < 3) s->raster[state] = MIN(32767, MAX(1, s->raster[state]));
        else {
            s->raster[state] = MAX(1, s->raster[state]);
            if (s->raster[state] > (state == 3 ? s->config.max_width : s->config.max_height))
                return ST_SIXEL_LIMIT;
        }
        s->accumulator = -1;
        ++s->raster_state;
        if (c == ';') return ST_SIXEL_OK;
        /* Pinned update_sixel_aspect forces pixw=pixh=1. */
        s->declared_width = s->raster[3];
        s->declared_height = s->raster[4];
        g->width = MAX(g->width, s->declared_width);
        g->height = MAX(g->height, s->declared_height);
        s->raster_state = 0;
    }
    if (s->color_state) {
        int state = s->color_state;
        if (state > 5 || s->accumulator == -1) return ST_SIXEL_INVALID;
        s->color[state] = s->accumulator;
        if (state == 1) s->reg = (uint16_t)s->accumulator % s->config.registers;
        s->accumulator = -1;
        ++s->color_state;
        if (c == ';') return ST_SIXEL_OK;
        if (state == 5) {
            uint8_t rgb[3];
            int space = s->color[2], c1 = s->color[3], c2 = s->color[4], c3 = s->color[5];
            if (c2 > 100 || c3 > 100 || c1 > (space == 1 ? 360 : 100) || (space != 1 && space != 2))
                return ST_SIXEL_INVALID;
            if (space == 1) st_sixel_hls(c1, c2, c3, rgb);
            else { rgb[0] = (uint8_t)c1; rgb[1] = (uint8_t)c2; rgb[2] = (uint8_t)c3; }
            redefine(s, rgb);
        } else if (state != 1) return ST_SIXEL_INVALID;
        s->color_state = 0;
    }
    if (c >= '?' && c <= '~') {
        initialize_background(s);
        if (c != '?' && !set_sixel(s, c - '?')) return ST_SIXEL_OK;
        if (s->column <= s->config.max_width) ++s->column;
    } else if (c == '$') s->column = 0;
    else if (c == '-') {
        int extent = s->row + MIN(6, g->height - s->row);
        int bottom = g->row + (extent + s->config.cell_height - 1) / s->config.cell_height;
        int lines = MAX(0, bottom - (s->config.rows - 1));
        s->column = 0;
        s->row = MIN(s->row + 6, s->config.max_height + 6);
        if (lines && s->scrolling) host_scroll(s, lines);
    } else if (c == '!') { s->repeating = 1; s->accumulator = -1; }
    else if (c == '#') { s->color_state = 1; s->accumulator = -1; }
    else if (c == '"') {
        s->raster_state = 1;
        s->accumulator = -1;
        s->raster[1] = s->raster[2] = 1;
        s->raster[3] = s->raster[4] = 0;
    }
    return ST_SIXEL_OK;
}

int st_sixel_feed(st_sixel *s, const void *bytes, size_t length)
{
    const unsigned char *p = bytes;
    if (!s || !s->active || (!bytes && length)) return ST_SIXEL_INVALID;
    if (s->error) return s->error;
    for (size_t i = 0; i < length; ++i) {
        int result = consume(s, p[i]);
        if (result) return s->error = result;
    }
    return ST_SIXEL_OK;
}

int st_sixel_finish(st_sixel *s)
{
    int result;
    if (!s || !s->active) return ST_SIXEL_INVALID;
    result = s->error;
    if (!result && s->scrolling) {
        image *g = s->current;
        int row = g->row - 1 + (g->height + s->config.cell_height - 1) / s->config.cell_height;
        int column = g->column;
        if (s->scrolls_right) column += (g->width + s->config.cell_width - 1) / s->config.cell_width;
        if (column >= s->config.columns) { column = 0; ++row; }
        if (row >= s->config.rows) {
            int lines = row - s->config.rows + 1;
            host_scroll(s, lines);
            row -= lines;
        }
        if (row >= 0) s->host.set_cursor(s->host.user, row, column);
    }
    st_sixel_cancel(s);
    return result;
}

void st_sixel_cancel(st_sixel *s)
{
    if (!s) return;
    s->active = s->error = s->color_state = s->raster_state = s->repeating = 0;
    s->accumulator = -1;
}

int st_sixel_take_damage(st_sixel *s, st_sixel_rect *rectangle)
{
    if (!s || !rectangle) return 0;
    *rectangle = s->dirty;
    s->dirty = (st_sixel_rect){0, 0, 0, 0};
    return rectangle->width != 0;
}

int st_sixel_render_rgb(const st_sixel *s, uint8_t *pixels, size_t stride)
{
    int width, height;
    if (!s || !pixels) return ST_SIXEL_INVALID;
    width = s->config.columns * s->config.cell_width;
    height = s->config.rows * s->config.cell_height;
    if (stride < (size_t)width * 3 || stride > SIZE_MAX / (size_t)height) return ST_SIXEL_INVALID;
    for (int y = 0; y < MIN(height, s->retired_height); ++y)
        for (int x = 0; x < MIN(width, s->retired_width); ++x) {
            uint64_t retired = s->retired[(size_t)y * s->retired_width + x];
            if (!retired) continue;
            uint32_t rgb = (uint32_t)retired;
            uint8_t *p = pixels + (size_t)y * stride + (size_t)x * 3;
            p[0] = (uint8_t)(rgb >> 16); p[1] = (uint8_t)(rgb >> 8); p[2] = (uint8_t)rgb;
        }
    for (unsigned i = 0; i < s->count; ++i) {
        const image *g = s->images[i];
        const uint8_t (*palette)[3] = g->private_colors ? g->palette : s->shared;
        int origin_x = g->column * s->config.cell_width, origin_y = g->row * s->config.cell_height;
        if (!g->valid) continue;
        for (int y = 0; y < g->height; ++y) {
            int dy = origin_y + y;
            if (dy < 0 || dy >= height) continue;
            for (int x = 0; x < g->width; ++x) {
                int dx = origin_x + x;
                uint16_t reg = g->pixels[(size_t)y * s->config.max_width + x];
                if (dx < 0 || dx >= width || reg == ST_SIXEL_HOLE) continue;
                if (dx < s->retired_width && dy < s->retired_height &&
                    (s->retired[(size_t)dy * s->retired_width + dx] >> 32) > g->serial) continue;
                for (int channel = 0; channel < 3; ++channel)
                    pixels[(size_t)dy * stride + (size_t)dx * 3 + channel] =
                        (uint8_t)(((unsigned)palette[reg][channel] * 65535u / 100u) >> 8);
            }
        }
    }
    return ST_SIXEL_OK;
}

int st_sixel_last_image(const st_sixel *s, st_sixel_image *view)
{
    const image *g;
    if (!s || !view || !s->current) return 0;
    g = s->current;
    view->indices = g->pixels;
    view->palette = g->private_colors ? g->palette : s->shared;
    view->stride = s->config.max_width;
    view->width = g->width;
    view->height = g->height;
    view->row = g->row;
    view->column = g->column;
    view->registers = s->config.registers;
    return 1;
}
