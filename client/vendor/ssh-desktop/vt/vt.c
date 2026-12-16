/*
 * Copyright (C) 2026-2027 Dyne.org foundation
 * Designed, written and maintained by Denis Roio <jaromil@dyne.org>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Independent streaming host; behavioral references: pinned xterm charproc.c,
 * button.c and graphics.c (see docs/vt-host.md). No xterm source copied here.
 */
#include "vt.h"
#include "sixel-plus.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))
enum { GROUND, ESCAPE, CSI, DCS, SIXEL, SIXEL_ESC, STRING, STRING_ESC, CHARSET, POINTER, POINTER_ESC, RGB24, RGB24_ESC };
enum { MAX_POINTER_SIZE = 128 };
typedef struct {
    st_vt_pointer_handler handler;
    void *user;
    size_t digits;
    uint32_t pixels[MAX_POINTER_SIZE * MAX_POINTER_SIZE];
} pointer_message;
typedef struct {
    int row, column, wrap;
    uint32_t fg, bg;
    unsigned attr;
} cursor;
typedef struct {
    struct st_vt *vt;
    st_sixel *sixel;
    st_vt_cell *cells;
    unsigned char *rgb;
    cursor pen, saved;
} screen;
typedef struct {
    st_sixel_rect area;
    unsigned char *pixels;
} rgb_patch;

typedef struct {
    int offered, enabled, reference, copy, failed, patch_count;
    st_sixel_rect box;
    int first, rows, source;
    rgb_patch patches[2];
} rgb_scroll;
struct st_vt {
    st_sixel_config config;
    screen screens[2], *active;
    st_vt_output output;
    void *user;
    int parser, params[32], count, prefix, intermediate, invalid, string_bel;
    int sixel_error, last_error;
    int top, bottom, autowrap, origin, cursor_visible, application_cursor;
    int decsdm, saved_decsdm, private_colors, tracking, encoding, scrolled;
    int last_mouse_x, last_mouse_y, last_mouse_button;
    uint32_t utf_value, utf_min;
    int utf_left;
    uint64_t sixel_bytes;
    pointer_message *pointer;
    int frame_acks, frame_decoded;
    int rgb_dpi, rgb_negotiated, replay;
    int plus_enabled, plus_offered, plus_features;
    rgb_scroll scroll;
    unsigned char *compressed;
    size_t compressed_used;
    unsigned bits, bit_count;
    st_vt_resize_state resize_state;
    int resize_rows, resize_columns;
    st_sixel_rect dirty;
};

static void clear_scroll_frame(rgb_scroll *s)
{
    for (int i = 0; i < s->patch_count; ++i)
        free(s->patches[i].pixels);
    s->patch_count = s->copy = s->failed = 0;
}

static void lose_scroll_reference(rgb_scroll *s)
{
    clear_scroll_frame(s);
    s->reference = 0;
}

static void damage(st_vt *t, st_sixel_rect r)
{
    if (r.width <= 0 || r.height <= 0) return;
    if (!t->dirty.width) t->dirty = r;
    else {
        int right = MAX(t->dirty.x + t->dirty.width, r.x + r.width);
        int bottom = MAX(t->dirty.y + t->dirty.height, r.y + r.height);
        t->dirty.x = MIN(t->dirty.x, r.x); t->dirty.y = MIN(t->dirty.y, r.y);
        t->dirty.width = right - t->dirty.x; t->dirty.height = bottom - t->dirty.y;
    }
}
static st_sixel_rect cells_rect(st_vt *t, int row, int col, int rows, int cols)
{
    return (st_sixel_rect){col * t->config.cell_width, row * t->config.cell_height,
                          cols * t->config.cell_width, rows * t->config.cell_height};
}
static void full_damage(st_vt *t) { damage(t, cells_rect(t, 0, 0, t->config.rows, t->config.columns)); }
static void graphic_damage(void *u, st_sixel_rect r)
{
    screen *s = u;
    if (s == s->vt->active) damage(s->vt, r);
}
static st_vt_cell blank(const screen *s)
{
    st_vt_cell c = {0};
    c.codepoint = ' '; c.width = 1; c.foreground = s->pen.fg;
    c.background = s->pen.bg; c.attributes = s->pen.attr;
    return c;
}
static void clear_cells(screen *s, size_t start, size_t count)
{
    st_vt_cell c = blank(s);
    for (size_t i = start; i < start + count; ++i) s->cells[i] = c;
}
static void erase(st_vt *t, int row, int col, int rows, int cols)
{
    screen *s = t->active;
    if (rows == t->config.rows && cols == t->config.columns) {
        free(s->rgb);
        s->rgb = NULL;
    }
    for (int y = row; y < row + rows; ++y)
        clear_cells(s, (size_t)y * t->config.columns + col, (size_t)cols);
    st_sixel_rect r = cells_rect(t, row, col, rows, cols);
    st_sixel_erase(s->sixel, r); damage(t, r);
}
static void get_cursor(void *u, int *row, int *column)
{
    screen *s = u; *row = s->pen.row; *column = s->pen.column;
}
static void set_cursor(void *u, int row, int column)
{
    screen *s = u; s->pen.row = row; s->pen.column = column; s->pen.wrap = 0;
}
static void scroll_text(screen *s, int rows, int top, int bottom)
{
    st_vt *t = s->vt;
    int n = MIN(rows, bottom - top + 1), cols = t->config.columns;
    memmove(s->cells + (size_t)top * cols, s->cells + (size_t)(top + n) * cols,
            (size_t)(bottom - top + 1 - n) * cols * sizeof(*s->cells));
    clear_cells(s, (size_t)(bottom + 1 - n) * cols, (size_t)n * cols);
    t->scrolled += MIN(rows, INT_MAX - t->scrolled);
    full_damage(t);
}
static void graphic_scroll(void *u, int rows)
{
    screen *s = u;
    /* Decoder already moved graphic layers. */
    scroll_text(s, rows, 0, s->vt->config.rows - 1);
}
static void linefeed(st_vt *t)
{
    screen *s = t->active;
    if (s->pen.row == t->bottom) {
        scroll_text(s, 1, t->top, t->bottom);
        st_sixel_scroll(s->sixel, 1);
    } else if (s->pen.row < t->config.rows - 1) ++s->pen.row;
    s->pen.wrap = 0;
}
static void move(st_vt *t, int row, int col)
{
    cursor *p = &t->active->pen;
    p->row = MAX(t->origin ? t->top : 0, MIN(t->origin ? t->bottom : t->config.rows - 1, row));
    p->column = MAX(0, MIN(t->config.columns - 1, col)); p->wrap = 0;
}
static void output(st_vt *t, const char *s)
{
    if (t->output) t->output(t->user, s, strlen(s));
}
static void reply(st_vt *t, const char *format, int a, int b)
{
    char buf[80];
    int n = snprintf(buf, sizeof(buf), format, a, b);
    if (n > 0 && (size_t)n < sizeof(buf) && t->output) t->output(t->user, buf, (size_t)n);
}

st_vt *st_vt_create(const st_sixel_config *config, st_vt_output out, void *user)
{
    if (!config) return NULL;
    st_vt *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->config = *config; t->output = out; t->user = user;
    t->plus_offered = t->plus_features = -1;
    t->active = &t->screens[0]; t->autowrap = t->cursor_visible = t->private_colors = 1;
    t->bottom = config->rows - 1; t->last_mouse_x = t->last_mouse_y = -1;
    for (int i = 0; i < 2; ++i) {
        screen *s = &t->screens[i];
        s->vt = t; s->pen.fg = 0xffffff; s->saved = s->pen;
        st_sixel_host ops = {s, get_cursor, set_cursor, graphic_scroll, graphic_damage};
        s->sixel = st_sixel_create(config, &ops);
        if (!s->sixel) { st_vt_destroy(t); return NULL; }
        s->cells = calloc((size_t)config->rows * config->columns, sizeof(*s->cells));
        if (!s->cells) { st_vt_destroy(t); return NULL; }
        clear_cells(s, 0, (size_t)config->rows * config->columns);
    }
    full_damage(t); return t;
}
void st_vt_destroy(st_vt *t)
{
    if (!t) return;
    for (int i = 0; i < 2; ++i) {
        st_sixel_destroy(t->screens[i].sixel);
        free(t->screens[i].cells);
        free(t->screens[i].rgb);
    }
    free(t->compressed);
    clear_scroll_frame(&t->scroll);
    free(t->pointer);
    free(t);
}

int st_vt_set_pointer_handler(st_vt *t, st_vt_pointer_handler handler, void *user)
{
    if (!t || !handler || t->pointer) return ST_SIXEL_INVALID;
    t->pointer = malloc(sizeof(*t->pointer));
    if (!t->pointer) return ST_SIXEL_NOMEM;
    t->pointer->handler = handler;
    t->pointer->user = user;
    return ST_SIXEL_OK;
}
int st_vt_resize(st_vt *t, int rows, int cols, int cw, int ch)
{
    if (!t || rows < 1 || rows > 4096 || cols < 1 || cols > 4096 ||
        cw < 1 || cw > 128 || ch < 1 || ch > 128 || rows * ch > 8192 || cols * cw > 8192)
        return ST_SIXEL_INVALID;
    st_vt_cell *cells[2] = {NULL,NULL};
    for (int i = 0; i < 2; ++i) {
        cells[i] = malloc((size_t)rows * cols * sizeof(**cells));
        if (!cells[i]) { free(cells[0]); free(cells[1]); return ST_SIXEL_NOMEM; }
        st_vt_cell empty = blank(&t->screens[i]);
        for (size_t j = 0; j < (size_t)rows * cols; ++j) cells[i][j] = empty;
        for (int row = 0; row < MIN(rows,t->config.rows); ++row) {
            memcpy(cells[i] + (size_t)row * cols, t->screens[i].cells + (size_t)row * t->config.columns,
                   (size_t)MIN(cols,t->config.columns) * sizeof(**cells));
            if (cells[i][(size_t)row * cols + cols - 1].width == 2) cells[i][(size_t)row * cols + cols - 1] = empty;
        }
    }
    for (int i = 0; i < 2; ++i) {
        screen *s = &t->screens[i]; free(s->cells); s->cells = cells[i];
        free(s->rgb);
        s->rgb = NULL;
        s->pen.row = MIN(s->pen.row,rows-1); s->pen.column = MIN(s->pen.column,cols-1); s->pen.wrap = 0;
        s->saved.row = MIN(s->saved.row,rows-1); s->saved.column = MIN(s->saved.column,cols-1); s->saved.wrap = 0;
        st_sixel_resize(s->sixel,rows,cols,cw,ch);
    }
    lose_scroll_reference(&t->scroll);
    t->config.rows = rows; t->config.columns = cols; t->config.cell_width = cw; t->config.cell_height = ch;
    t->top = 0; t->bottom = rows - 1; t->dirty = (st_sixel_rect){0}; full_damage(t);
    return ST_SIXEL_OK;
}
static int char_width(uint32_t cp)
{
    /* Fixed deterministic terminal widths. Ambiguous characters use one cell.
     * Combining support deliberately bounded to the ranges documented below. */
    if ((cp >= 0x300 && cp <= 0x36f) || (cp >= 0x1ab0 && cp <= 0x1aff) ||
        (cp >= 0x1dc0 && cp <= 0x1dff) || (cp >= 0xfe00 && cp <= 0xfe0f)) return 0;
    if ((cp >= 0x1100 && cp <= 0x115f) || (cp >= 0x2e80 && cp <= 0xa4cf && cp != 0x303f) ||
        (cp >= 0xac00 && cp <= 0xd7a3) || (cp >= 0xf900 && cp <= 0xfaff) ||
        (cp >= 0xfe10 && cp <= 0xfe19) || (cp >= 0xfe30 && cp <= 0xfe6f) ||
        (cp >= 0xff01 && cp <= 0xff60) || (cp >= 0xffe0 && cp <= 0xffe6) ||
        (cp >= 0x1f300 && cp <= 0x1faff) || (cp >= 0x20000 && cp <= 0x3fffd)) return 2;
    return 1;
}
static void put_char(st_vt *t, uint32_t cp)
{
    screen *s = t->active;
    cursor *p = &s->pen;
    int cols = t->config.columns, width = char_width(cp);
    if (!width) {
        int col = p->wrap ? p->column : p->column - 1;
        if (col < 0) return;
        st_vt_cell *c = &s->cells[(size_t)p->row * cols + col];
        if (!c->width && col) --c;
        for (int i = 0; i < 3; ++i) if (!c->combining[i]) { c->combining[i] = cp; break; }
        st_sixel_erase(s->sixel, cells_rect(t, p->row, (int)(c - s->cells) % cols, 1, c->width));
        damage(t, cells_rect(t, p->row, MAX(0, col - 1), 1, MIN(2, cols - MAX(0, col - 1))));
        return;
    }
    if (p->wrap || (width == 2 && p->column == cols - 1)) {
        if (t->autowrap) { p->column = 0; linefeed(t); }
        p->wrap = 0;
    }
    if (width > cols - p->column) width = 1;
    size_t pos = (size_t)p->row * cols + p->column;
    int left = p->column, right = left + width;
    if (s->cells[pos].width == 0 && left) --left;
    if (s->cells[(size_t)p->row * cols + right - 1].width == 2 && right < cols) ++right;
    erase(t, p->row, left, 1, right - left);
    st_vt_cell c = blank(s); c.codepoint = cp; c.width = width; s->cells[pos] = c;
    if (width == 2) { c.codepoint = 0; c.width = 0; s->cells[pos + 1] = c; }
    if (p->column + width >= cols) { p->column = cols - 1; p->wrap = t->autowrap; }
    else p->column += width;
}
static int mode_value(st_vt *t, int mode)
{
    switch (mode) {
    case 1: return t->application_cursor;
    case 6: return t->origin;
    case 7: return t->autowrap;
    case 25: return t->cursor_visible;
    case 80: return t->decsdm;
    case 1000: case 1002: case 1003: return t->tracking == mode;
    case 1006: case 1015: case 1016: return t->encoding == mode;
    case 1049: return t->active == &t->screens[1];
    case 1070: return t->private_colors;
    default: return -1;
    }
}
static void set_mode(st_vt *t, int mode, int on)
{
    switch (mode) {
    case 1: t->application_cursor = on; break;
    case 6: t->origin = on; move(t, on ? t->top : 0, 0); break;
    case 7: t->autowrap = on; t->active->pen.wrap = 0; break;
    case 25: t->cursor_visible = on; break;
    case 80:
        t->decsdm = on;
        for (int i = 0; i < 2; ++i) st_sixel_set_scrolling(t->screens[i].sixel, !on);
        break;
    case 1070:
        t->private_colors = on;
        for (int i = 0; i < 2; ++i) st_sixel_set_private(t->screens[i].sixel, on);
        break;
    case 1000: case 1002: case 1003:
        t->tracking = on ? mode : 0; t->last_mouse_x = t->last_mouse_y = -1; break;
    case 1006: case 1015: case 1016:
        t->encoding = on ? mode : 0; break;
    case 1049:
        if (on && t->active != &t->screens[1]) {
            lose_scroll_reference(&t->scroll);
            t->screens[0].saved = t->screens[0].pen;
            t->active = &t->screens[1];
            t->active->pen = t->screens[0].pen;
            t->active->pen.row = t->active->pen.column = t->active->pen.wrap = 0;
            clear_cells(t->active, 0, (size_t)t->config.rows * t->config.columns);
            free(t->active->rgb);
            t->active->rgb = NULL;
            st_sixel_clear(t->active->sixel);
        } else if (!on && t->active == &t->screens[1]) {
            lose_scroll_reference(&t->scroll);
            t->active = &t->screens[0]; t->active->pen = t->active->saved;
        }
        full_damage(t); break;
    }
}
static uint32_t ansi_color(int n)
{
    static const uint32_t colors[] = {0x000000,0xcd0000,0x00cd00,0xcdcd00,0x0000ee,0xcd00cd,0x00cdcd,0xe5e5e5,
        0x7f7f7f,0xff0000,0x00ff00,0xffff00,0x5c5cff,0xff00ff,0x00ffff,0xffffff};
    return colors[n];
}
static void sgr(st_vt *t)
{
    cursor *p = &t->active->pen;
    for (int i = 0; i <= t->count; ++i) {
        int n = t->params[i];
        if (!n) { p->fg = 0xffffff; p->bg = p->attr = 0; }
        else if (n == 1) p->attr |= ST_VT_BOLD;
        else if (n == 4) p->attr |= ST_VT_UNDERLINE;
        else if (n == 7) p->attr |= ST_VT_REVERSE;
        else if (n == 22) p->attr &= ~ST_VT_BOLD;
        else if (n == 24) p->attr &= ~ST_VT_UNDERLINE;
        else if (n == 27) p->attr &= ~ST_VT_REVERSE;
        else if (n == 39) p->fg = 0xffffff;
        else if (n == 49) p->bg = 0;
        else if (n == 38 || n == 48) {
            /* Consume unsupported extended-color operands as one operation. */
            if (i < t->count) {
                int operands = t->params[++i] == 2 ? 3 : t->params[i] == 5 ? 1 : 0;
                i += MIN(operands, t->count - i);
            }
        }
        else if (n >= 30 && n <= 37) p->fg = ansi_color(n - 30);
        else if (n >= 40 && n <= 47) p->bg = ansi_color(n - 40);
        else if (n >= 90 && n <= 97) p->fg = ansi_color(n - 90 + 8);
        else if (n >= 100 && n <= 107) p->bg = ansi_color(n - 100 + 8);
    }
}
static int rgb_width(const st_vt *t) { return t->config.columns * t->config.cell_width; }
static int rgb_height(const st_vt *t) { return t->config.rows * t->config.cell_height; }

static int full_rgb(const st_vt *t, st_sixel_rect area)
{
    return !area.x && !area.y && area.width == rgb_width(t) && area.height == rgb_height(t);
}

static void apply_rgb(st_vt *t, rgb_patch patch)
{
    st_sixel_rect r = patch.area;
    if (full_rgb(t, r)) {
        free(t->active->rgb);
        t->active->rgb = patch.pixels;
        if (t->resize_state == ST_VT_RESIZE_REDRAW) t->resize_state = ST_VT_RESIZE_READY;
    } else {
        for (int row = 0; row < r.height; ++row)
            memcpy(t->active->rgb + ((size_t)(r.y + row) * rgb_width(t) + r.x) * 3,
                   patch.pixels + (size_t)row * r.width * 3, (size_t)r.width * 3);
        free(patch.pixels);
    }
    damage(t, r);
}

static void scroll_begin(st_vt *t)
{
    rgb_scroll *s = &t->scroll;
    st_sixel_rect box = {t->params[2], t->params[3], t->params[4], t->params[5]};
    int first = t->params[6], rows = t->params[7], source = t->params[8];
    if (s->copy || s->patch_count || t->invalid || t->intermediate || t->count != 8 ||
        t->params[0] != 1 || !s->reference || t->params[1] != s->reference ||
        !t->active->rgb || box.width < 1 || box.height < 1 || box.x > rgb_width(t) - box.width ||
        box.y > rgb_height(t) - box.height || rows < 1 || first > box.height - rows ||
        source > box.height - rows || first == source) {
        s->failed = 1;
        return;
    }
    s->copy = 1;
    s->box = box;
    s->first = first;
    s->rows = rows;
    s->source = source;
}

static int scroll_residuals_valid(const rgb_scroll *s)
{
    int after = s->first + s->rows, count = 0;
    st_sixel_rect expected[] = {
        {s->box.x, s->box.y, s->box.width, s->first},
        {s->box.x, s->box.y + after, s->box.width, s->box.height - after}
    };
    for (int i = 0; i < 2; ++i) {
        st_sixel_rect r = expected[i];
        if (!r.height) continue;
        if (count == s->patch_count) return 0;
        st_sixel_rect got = s->patches[count++].area;
        if (got.x != r.x || got.y != r.y || got.width != r.width || got.height != r.height)
            return 0;
    }
    return s->patch_count == count;
}

static void scroll_move(st_vt *t, const rgb_scroll *s)
{
    size_t stride = (size_t)rgb_width(t) * 3;
    unsigned char *box = t->active->rgb + (size_t)s->box.y * stride + (size_t)s->box.x * 3;
    int step = s->first < s->source ? 1 : -1;
    int row = step == 1 ? 0 : s->rows - 1;
    for (int count = 0; count < s->rows; ++count, row += step)
        memmove(box + (s->first + row) * stride, box + (s->source + row) * stride,
                (size_t)s->box.width * 3);
    damage(t, (st_sixel_rect){s->box.x, s->box.y + s->first, s->box.width, s->rows});
}

static void scroll_finish(st_vt *t, int id)
{
    rgb_scroll *s = &t->scroll;
    int next = s->reference == 999999 ? 1 : s->reference + 1;
    int complete = s->patch_count == 1 && full_rgb(t, s->patches[0].area);
    int dependent = t->active->rgb && s->reference && id == next;
    int valid = !s->failed &&
        (s->copy ? dependent && scroll_residuals_valid(s) :
         s->patch_count == 1 && (complete || dependent));
    if (valid) {
        if (s->copy) scroll_move(t, s);
        for (int p = 0; p < s->patch_count; ++p) {
            apply_rgb(t, s->patches[p]);
            s->patches[p].pixels = NULL;
        }
        s->reference = id;
        if (t->frame_acks) reply(t, "\033[=%dn", id, 0);
    } else {
        s->reference = 0;
        if (t->frame_acks) reply(t, "\033[=%dx", id, 0);
    }
    clear_scroll_frame(s);
}

static void sixel_plus(st_vt *t)
{
    if (t->plus_features >= 0)
        return;
    if (!t->count && t->plus_enabled && !t->replay) {
        int offered = 0;
        if (t->rgb_dpi) offered |= SIXEL_PLUS_RGB;
        if (t->frame_acks) offered |= SIXEL_PLUS_ACKS;
        if (t->scroll.offered && t->rgb_dpi && t->frame_acks) offered |= SIXEL_PLUS_SCROLL;
        if (t->pointer) offered |= SIXEL_PLUS_CURSOR;
        if (t->resize_state == ST_VT_RESIZE_PROBE) offered |= SIXEL_PLUS_RESIZE;
        t->plus_offered = offered;
        reply(t, "\033[=1;%d;%ds", offered, t->rgb_dpi ? t->rgb_dpi : 96);
    } else if (t->count == 1) {
        int selected = t->params[1];
        int offered = t->replay ? SIXEL_PLUS_ALL : t->plus_offered;
        if (offered < 0 || (selected & ~offered))
            return;
        if ((selected & SIXEL_PLUS_SCROLL) &&
            (!(selected & SIXEL_PLUS_RGB) || !(selected & SIXEL_PLUS_ACKS)))
            return;
        t->plus_features = selected;
        t->rgb_negotiated = (selected & SIXEL_PLUS_RGB) != 0;
        t->frame_acks = t->frame_acks && (selected & SIXEL_PLUS_ACKS);
        t->scroll.offered = (selected & SIXEL_PLUS_SCROLL) != 0;
        t->scroll.enabled = 0;
        if (!(selected & SIXEL_PLUS_RESIZE))
            t->resize_state = ST_VT_RESIZE_OFF;
    }
}

static void csi(st_vt *t, int final)
{
    cursor *p = &t->active->pen;
    int n = t->params[0], first = n ? n : 1;
    if (t->prefix == '=' && final == 'v' && t->scroll.enabled) {
        scroll_begin(t);
        return;
    }
    if (t->invalid) return;
    if (t->prefix == '=' && !t->intermediate && final == 's' && n == 1) {
        sixel_plus(t);
    } else if (t->prefix == '=' && !t->intermediate && final == 'u' && !t->count && n == 1 && t->plus_features < 0) {
        if (t->rgb_dpi) {
            t->rgb_negotiated = 1;
            if (t->scroll.offered && t->frame_acks)
                output(t, "\033[=1;1w");
            reply(t, "\033[=1;%du", t->rgb_dpi, 0);
        }
    } else if (t->prefix == '=' && !t->intermediate && final == 'w' && !t->count && n == 1) {
        if (t->rgb_negotiated && (t->scroll.offered || (t->replay && t->plus_features < 0)))
            t->scroll.enabled = 1;
    } else if (t->prefix == '=' && !t->intermediate && final == 'n' && !t->count && n > 0 && n <= 999999) {
        if (t->scroll.enabled && (!t->frame_decoded || t->scroll.failed || t->scroll.copy || t->scroll.patch_count)) {
            t->frame_decoded = 0;
            scroll_finish(t, n);
        } else if (t->frame_decoded) {
            t->frame_decoded = 0;
            if (t->frame_acks) reply(t, "\033[=%dn", n, 0);
        }
    } else if (t->prefix == '?' && t->intermediate == '$' && final == 'p') {
        for (int i = 0; i <= t->count; ++i) {
            int v = mode_value(t, t->params[i]);
            reply(t, "\033[?%d;%d$y", t->params[i], v < 0 ? 0 : v ? 1 : 2);
        }
    } else if (t->prefix == '?' && !t->intermediate) {
        for (int i = 0; i <= t->count; ++i) {
            int mode = t->params[i];
            if (final == 'h' || final == 'l') set_mode(t, mode, final == 'h');
            else if (mode == 80 && final == 's') t->saved_decsdm = t->decsdm;
            else if (mode == 80 && final == 'r') set_mode(t, 80, t->saved_decsdm);
        }
    } else if (!t->prefix && !t->intermediate) {
        switch (final) {
        case 'A': move(t, p->row - first, p->column); break;
        case 'B': move(t, p->row + MIN(first, t->config.rows), p->column); break;
        case 'C': move(t, p->row, p->column + MIN(first, t->config.columns)); break;
        case 'D': move(t, p->row, p->column - first); break;
        case 'E': move(t, p->row + MIN(first, t->config.rows), 0); break;
        case 'F': move(t, p->row - first, 0); break;
        case 'G': case '`': move(t, p->row, first - 1); break;
        case 'd': move(t, MIN(first - 1, t->config.rows) + (t->origin ? t->top : 0), p->column); break;
        case 'H': case 'f': move(t, MIN(first - 1, t->config.rows) + (t->origin ? t->top : 0),
                                t->params[1] ? t->params[1] - 1 : 0); break;
        case 'J':
            if (n == 2 || n == 3) erase(t, 0, 0, t->config.rows, t->config.columns);
            else if (n == 0) {
                erase(t, p->row, p->column, 1, t->config.columns - p->column);
                if (p->row + 1 < t->config.rows) erase(t, p->row + 1, 0, t->config.rows - p->row - 1, t->config.columns);
            } else if (n == 1) {
                if (p->row) erase(t, 0, 0, p->row, t->config.columns);
                erase(t, p->row, 0, 1, p->column + 1);
            }
            break;
        case 'K':
            if (n == 0) erase(t, p->row, p->column, 1, t->config.columns - p->column);
            else if (n == 1) erase(t, p->row, 0, 1, p->column + 1);
            else if (n == 2) erase(t, p->row, 0, 1, t->config.columns);
            break;
        case 'X': erase(t, p->row, p->column, 1, MIN(first, t->config.columns - p->column)); break;
        case 'm': sgr(t); break;
        case 'r': {
            int top = first - 1, bottom = t->params[1] ? t->params[1] - 1 : t->config.rows - 1;
            if (top < bottom && bottom < t->config.rows) { t->top = top; t->bottom = bottom; move(t, t->origin ? top : 0, 0); }
            break;
        }
        case 'c': if (!n) output(t, "\033[?63;4c"); break;
        case 'n':
            if (n == 5) output(t, "\033[0n");
            else if (n == 6) reply(t, "\033[%d;%dR", p->row + 1 - (t->origin ? t->top : 0), p->column + 1);
            break;
        case 't':
            if (n == 14) reply(t, "\033[4;%d;%dt", t->config.rows * t->config.cell_height, t->config.columns * t->config.cell_width);
            else if (n == 16) reply(t, "\033[6;%d;%dt", t->config.cell_height, t->config.cell_width);
            break;
        }
    }
}
static void params_reset(st_vt *t)
{
    memset(t->params, 0, sizeof(t->params));
    t->count = t->prefix = t->intermediate = t->invalid = 0;
}
static void parameter(st_vt *t, unsigned char c)
{
    if (c >= '0' && c <= '9' && !t->intermediate) {
        int *p = &t->params[t->count];
        *p = *p > (INT_MAX - (c - '0')) / 10 ? INT_MAX : *p * 10 + c - '0';
    } else if (c == ';' && !t->intermediate) {
        if (t->count < 31) ++t->count; else t->invalid = 1;
    } else if ((c == '?' || c == '>' || c == '=') && !t->count && !t->params[0] && !t->prefix) t->prefix = c;
    else if (c >= 0x20 && c <= 0x2f && !t->intermediate) t->intermediate = c;
    else t->invalid = 1;
}
static void control(st_vt *t, unsigned char c)
{
    cursor *p = &t->active->pen;
    if (c == '\r') { p->column = p->wrap = 0; }
    else if (c == '\n' || c == '\v' || c == '\f') linefeed(t);
    else if (c == '\b') { if (p->column) --p->column; p->wrap = 0; }
    else if (c == '\t') { p->column = MIN(t->config.columns - 1, (p->column / 8 + 1) * 8); p->wrap = 0; }
}
static void ground(st_vt *t, unsigned char c)
{
    if (t->utf_left) {
        if ((c & 0xc0) == 0x80) {
            t->utf_value = (t->utf_value << 6) | (c & 63);
            if (!--t->utf_left) {
                uint32_t cp = t->utf_value;
                put_char(t, cp < t->utf_min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff) ? 0xfffd : cp);
            }
            return;
        }
        t->utf_left = 0; put_char(t, 0xfffd);
    }
    if (c == 27) t->parser = ESCAPE;
    else if (c < 32 || c == 127) control(t, c);
    else if (c < 128) put_char(t, c);
    else if (c >= 0xc2 && c <= 0xf4) {
        t->utf_left = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        t->utf_min = c < 0xe0 ? 0x80 : c < 0xf0 ? 0x800 : 0x10000;
        t->utf_value = c & (c < 0xe0 ? 31 : c < 0xf0 ? 15 : 7);
    } else if (c == 0x9b) { params_reset(t); t->parser = CSI; }
    else if (c == 0x90) { params_reset(t); t->parser = DCS; }
    else if (c == 0x9d || c == 0x9e || c == 0x9f || c == 0x98) {
        t->string_bel = c == 0x9d; t->parser = STRING;
    } else if (c != 0x9c) put_char(t, 0xfffd);
}
/* Xsixel's private DCS is =1;width;height;hotX;hotYp followed by ARGB hex. */
static int pointer_parameters(const st_vt *t)
{
    if (!t->pointer || t->prefix != '=' || t->intermediate || t->invalid ||
        (t->plus_features >= 0 && !(t->plus_features & SIXEL_PLUS_CURSOR)) ||
        t->count != 4 || t->params[0] != 1)
        return 0;
    int width = t->params[1], height = t->params[2], x = t->params[3], y = t->params[4];
    if (!width && !height)
        return x <= 1 && y == 0;
    return width > 0 && width <= MAX_POINTER_SIZE && height > 0 && height <= MAX_POINTER_SIZE &&
           x < width && y < height;
}

void st_vt_enable_xsixel_frame_acks(st_vt *t)
{
    t->frame_acks = 1;
}
void st_vt_enable_xsixel_scroll(st_vt *t)
{
    t->scroll.offered = 1;
}

void st_vt_enable_rgb24(st_vt *t, int dpi)
{
    t->rgb_dpi = MAX(48, MIN(768, dpi));
}

void st_vt_enable_sixel_plus(st_vt *t)
{
    t->plus_enabled = 1;
}

const uint8_t *st_vt_rgb24_pixels(const st_vt *t)
{
    return t ? t->active->rgb : NULL;
}

void st_vt_enable_rgb24_replay(st_vt *t, int dpi)
{
    st_vt_enable_rgb24(t, dpi);
    t->replay = 1;
}

const st_sixel_config *st_vt_recorded_geometry(const st_vt *t)
{
    return t->replay && t->resize_state != ST_VT_RESIZE_OFF ? &t->config : NULL;
}

void st_vt_enable_xsixel_resize(st_vt *t)
{
    t->resize_state = ST_VT_RESIZE_PROBE;
}

int st_vt_request_xsixel_resize(st_vt *t, int rows, int columns)
{
    if (t->resize_state != ST_VT_RESIZE_READY || rows < 1 || columns < 1 ||
        rows > (t->active->rgb ? XSIXEL_RGB_LIMIT : t->config.max_height) / t->config.cell_height ||
        columns > (t->active->rgb ? XSIXEL_RGB_LIMIT : t->config.max_width) / t->config.cell_width)
        return ST_SIXEL_INVALID;
    t->resize_rows = rows;
    t->resize_columns = columns;
    t->resize_state = ST_VT_RESIZE_REQUESTED;
    return ST_SIXEL_OK;
}

st_vt_resize_state st_vt_xsixel_resize_state(const st_vt *t)
{
    return t->resize_state;
}

static void pointer_finish(st_vt *t)
{
    pointer_message *p = t->pointer;
    int width = t->params[1], height = t->params[2];
    if (p->digits == (size_t)width * height * 8)
        p->handler(p->user, width, height, t->params[3], t->params[4], p->pixels);
    t->parser = GROUND;
}

static void pointer_hex(st_vt *t, unsigned char c)
{
    pointer_message *p = t->pointer;
    int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (digit < 0 || p->digits >= (size_t)t->params[1] * t->params[2] * 8) {
        t->parser = STRING;
        return;
    }
    size_t index = p->digits / 8;
    if (p->digits % 8 == 0) p->pixels[index] = 0;
    p->pixels[index] = (p->pixels[index] << 4) | (unsigned)digit;
    ++p->digits;
}

/* Xsixel announces the PTY geometry before the first full frame at that size. */
static int xsixel_size(st_vt *t)
{
    int rows = t->params[4], columns = t->params[3];
    if (t->invalid || t->intermediate || t->count != 4 || t->params[0] != 1)
        return ST_SIXEL_OK;
    if (t->replay && (t->rgb_negotiated ||
                     (t->plus_features >= 0 && (t->plus_features & SIXEL_PLUS_RESIZE)))) {
        int width = t->params[1], height = t->params[2];
        if (width < 1 || height < 1 || width > XSIXEL_RGB_LIMIT || height > XSIXEL_RGB_LIMIT ||
            rows < 1 || columns < 1 || rows > height || columns > width ||
            rows * columns > 512 * 1024 || width % columns || height % rows)
            return ST_SIXEL_OK;
        int rc = st_vt_resize(t, rows, columns, width / columns, height / rows);
        if (rc) return rc;
        t->resize_state = ST_VT_RESIZE_REDRAW;
        return ST_SIXEL_OK;
    }
    if (t->resize_state == ST_VT_RESIZE_PROBE &&
        rows == t->config.rows && columns == t->config.columns &&
        t->params[1] == columns * t->config.cell_width && t->params[2] == rows * t->config.cell_height) {
        t->resize_state = ST_VT_RESIZE_READY;
    } else if (t->resize_state == ST_VT_RESIZE_REQUESTED &&
               rows == t->resize_rows && columns == t->resize_columns &&
               t->params[1] == columns * t->config.cell_width && t->params[2] == rows * t->config.cell_height) {
        int rc = st_vt_resize(t, rows, columns, t->config.cell_width, t->config.cell_height);
        if (rc) return rc;
        for (int i = 0; i < 2; ++i) st_sixel_clear(t->screens[i].sixel);
        t->last_mouse_x = t->last_mouse_y = -1;
        t->resize_state = ST_VT_RESIZE_REDRAW;
    }
    return ST_SIXEL_OK;
}

static void finish_sixel(st_vt *t, screen *s)
{
    if (t->sixel_error) {
        st_sixel_cancel(s->sixel);
        return;
    }
    t->last_error = st_sixel_finish(s->sixel);
    t->frame_decoded = !t->last_error;
    if (!t->last_error && t->resize_state == ST_VT_RESIZE_REDRAW) {
        st_sixel_image image;
        if (st_sixel_last_image(s->sixel, &image) && image.row == 0 && image.column == 0 &&
            image.width >= t->config.columns * t->config.cell_width &&
            image.height >= t->config.rows * t->config.cell_height)
            t->resize_state = ST_VT_RESIZE_READY;
    }
}

static int rgb_bounds(const st_vt *t)
{
    int x = t->params[1], y = t->params[2], w = t->params[3], h = t->params[4];
    int width = t->config.columns * t->config.cell_width;
    int height = t->config.rows * t->config.cell_height;
    return width <= XSIXEL_RGB_LIMIT && height <= XSIXEL_RGB_LIMIT &&
           w > 0 && h > 0 && x <= width - w && y <= height - h &&
           (t->active->rgb || (w == width && h == height));
}

static void rgb_begin(st_vt *t)
{
    t->frame_decoded = 0;
    t->parser = STRING;
    t->string_bel = 0;
    if (t->invalid || t->intermediate || t->count != 5 || t->params[0] != 1 ||
        !rgb_bounds(t) || !t->params[5] ||
        (size_t)t->params[5] > xsixel_rgb24_compressed_limit((size_t)t->params[3] * t->params[4] * 3))
    {
        if (t->scroll.enabled) t->scroll.failed = 1;
        return;
    }
    t->compressed = malloc((size_t)t->params[5]);
    if (!t->compressed) {
        if (t->scroll.enabled) t->scroll.failed = 1;
        t->last_error = ST_SIXEL_NOMEM;
        return;
    }
    t->compressed_used = t->bits = t->bit_count = 0;
    t->parser = RGB24;
}

static void rgb_end(st_vt *t, int next)
{
    free(t->compressed);
    t->compressed = NULL;
    t->parser = next;
}

static void rgb_byte(st_vt *t, unsigned char c)
{
    unsigned digit;
    if (c >= 'A' && c <= 'Z') digit = c - 'A';
    else if (c >= 'a' && c <= 'z') digit = c - 'a' + 26;
    else if (c >= '0' && c <= '9') digit = c - '0' + 52;
    else if (c == '+') digit = 62;
    else if (c == '/') digit = 63;
    else { if (t->scroll.enabled) t->scroll.failed = 1; rgb_end(t, STRING); return; }
    if (t->compressed_used == (size_t)t->params[5]) {
        if (t->scroll.enabled) t->scroll.failed = 1;
        rgb_end(t, STRING);
        return;
    }
    t->bits = (t->bits << 6) | digit;
    t->bit_count += 6;
    if (t->bit_count >= 8) {
        t->bit_count -= 8;
        t->compressed[t->compressed_used++] = (unsigned char)(t->bits >> t->bit_count);
        t->bits &= (1u << t->bit_count) - 1;
    }
}

static void rgb_finish(st_vt *t)
{
    int x = t->params[1], y = t->params[2], w = t->params[3], h = t->params[4];
    uLongf length = (uLong)w * h * 3;
    uLong compressed = (uLong)t->compressed_used;
    int decoded = 0;
    if (compressed == (uLong)t->params[5] && !t->bits && rgb_bounds(t)) {
        unsigned char *patch = malloc(length);
        if (!patch) t->last_error = ST_SIXEL_NOMEM;
        else if (uncompress2(patch, &length, t->compressed, &compressed) == Z_OK &&
                 length == (uLong)w * h * 3 && compressed == t->compressed_used) {
            rgb_patch result = {{x, y, w, h}, patch};
            if (!t->scroll.enabled) {
                apply_rgb(t, result);
                patch = NULL;
                decoded = t->frame_decoded = 1;
            } else if (t->scroll.patch_count < 2) {
                t->scroll.patches[t->scroll.patch_count++] = result;
                patch = NULL;
                decoded = 1;
            }
        }
        free(patch);
    }
    if (t->scroll.enabled && !decoded) t->scroll.failed = 1;
    rgb_end(t, GROUND);
}

int st_vt_feed(st_vt *t, const void *bytes, size_t length)
{
    if (!t || (!bytes && length)) return ST_SIXEL_INVALID;
    int old_row = t->active->pen.row, old_col = t->active->pen.column;
    int old_visible = t->cursor_visible;
    const unsigned char *data = bytes;
    t->last_error = 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = data[i]; screen *s = t->active;
        if (t->parser != GROUND && (c == 24 || c == 26)) {
            if (t->compressed) {
                if (t->scroll.enabled) t->scroll.failed = 1;
                rgb_end(t, GROUND);
            }
            if (t->parser == SIXEL || t->parser == SIXEL_ESC) st_sixel_cancel(s->sixel);
            t->parser = GROUND; continue;
        }
        switch (t->parser) {
        case GROUND: ground(t, c); break;
        case ESCAPE:
            t->parser = GROUND;
            if (c == '[' || c == 'P') { params_reset(t); t->parser = c == '[' ? CSI : DCS; }
            else if (c == ']' || c == '^' || c == '_' || c == 'X') { t->string_bel = c == ']'; t->parser = STRING; }
            else if (c == '(' || c == ')' || c == '*' || c == '+') t->parser = CHARSET;
            else if (c == '7') s->saved = s->pen;
            else if (c == '8') s->pen = s->saved;
            else if (c == 'D') linefeed(t);
            else if (c == 'E') { s->pen.column = 0; linefeed(t); }
            else if (c == 27) t->parser = ESCAPE;
            break;
        case CHARSET: t->parser = GROUND; break;
        case CSI: case DCS:
            if (c == 27) t->parser = ESCAPE;
            else if (c < 32) control(t, c);
            else if (c >= 0x40 && c <= 0x7e) {
                if (t->parser == CSI) {
                    if (c == 't' && t->prefix == '=') {
                        int rc = xsixel_size(t);
                        if (rc) return rc;
                    } else csi(t, c);
                    t->parser = GROUND;
                }
                else if (c == 'q' && !t->prefix && !t->intermediate && !t->invalid) {
                    if (t->scroll.enabled) lose_scroll_reference(&t->scroll);
                    if (s->rgb) { free(s->rgb); s->rgb = NULL; full_damage(t); }
                    t->frame_decoded = 0;
                    t->sixel_error = st_sixel_begin(s->sixel, t->params[0], t->params[1], t->params[2]);
                    if (t->sixel_error) t->last_error = t->sixel_error;
                    t->parser = SIXEL;
                } else if (c == 'r' && t->prefix == '=' && t->rgb_negotiated) {
                    rgb_begin(t);
                } else if (c == 'p' && pointer_parameters(t)) {
                    t->pointer->digits = 0;
                    t->string_bel = 0;
                    t->parser = POINTER;
                } else { t->parser = STRING; t->string_bel = 0; }
            } else parameter(t, c);
            break;
        case SIXEL:
            if(c != 27 && c != 0x9c && t->sixel_bytes != UINT64_MAX) ++t->sixel_bytes;
            if (c == 27) t->parser = SIXEL_ESC;
            else if (c == 0x9c) {
                finish_sixel(t, s);
                t->parser = GROUND;
            } else if (!t->sixel_error) {
                t->sixel_error = st_sixel_feed(s->sixel, &c, 1);
                if (t->sixel_error) t->last_error = t->sixel_error;
            }
            break;
        case SIXEL_ESC:
            if (c == '\\') {
                finish_sixel(t, s);
                t->parser = GROUND;
            } else {
                st_sixel_cancel(s->sixel); t->parser = ESCAPE;
                /* Reprocess the byte as the final byte of the new escape. */
                --i;
            }
            break;
        case POINTER:
            if (c == 27) t->parser = POINTER_ESC;
            else if (c == 0x9c) pointer_finish(t);
            else pointer_hex(t, c);
            break;
        case RGB24:
            if (c == 27) t->parser = RGB24_ESC;
            else if (c == 0x9c) rgb_finish(t);
            else rgb_byte(t, c);
            break;
        case RGB24_ESC:
            if (c == '\\') rgb_finish(t);
            else {
                if (t->scroll.enabled) t->scroll.failed = 1;
                rgb_end(t, c == 27 ? STRING_ESC : STRING);
            }
            break;
        case POINTER_ESC:
            if (c == '\\') pointer_finish(t);
            else t->parser = c == 27 ? STRING_ESC : STRING;
            break;
        case STRING:
            if (c == 27) t->parser = STRING_ESC;
            else if (c == 0x9c || (c == 7 && t->string_bel)) t->parser = GROUND;
            break;
        case STRING_ESC:
            t->parser = c == '\\' ? GROUND : c == 27 ? STRING_ESC : STRING;
            break;
        }
    }
    if (old_row != t->active->pen.row || old_col != t->active->pen.column || old_visible != t->cursor_visible) {
        if (old_visible) damage(t, cells_rect(t, old_row, old_col, 1, 1));
        if (t->cursor_visible) damage(t, cells_rect(t, t->active->pen.row, t->active->pen.column, 1, 1));
    }
    return t->last_error;
}
void st_vt_get_state(const st_vt *t, st_vt_state *state)
{
    if (!t || !state) return;
    const cursor *p = &t->active->pen;
    *state = (st_vt_state){p->row, p->column, p->wrap, t->active == &t->screens[1],
        t->cursor_visible, t->scrolled, t->tracking, t->encoding, t->decsdm};
}
const st_vt_cell *st_vt_cell_at(const st_vt *t, int row, int col)
{
    if (!t || row < 0 || row >= t->config.rows || col < 0 || col >= t->config.columns) return NULL;
    return &t->active->cells[(size_t)row * t->config.columns + col];
}
uint64_t st_vt_sixel_bytes(const st_vt *t) { return t ? t->sixel_bytes : 0; }
int st_vt_sixel_in_progress(const st_vt *t)
{
    return t && (t->parser == SIXEL || t->parser == SIXEL_ESC || t->parser == RGB24 ||
                 t->parser == RGB24_ESC || t->scroll.copy || t->scroll.patch_count);
}
int st_vt_render_rgb(const st_vt *t, uint8_t *rgb, size_t stride, st_vt_painter paint, void *user)
{
    if (!t || !rgb || stride < (size_t)t->config.columns * t->config.cell_width * 3 ||
        stride > SIZE_MAX / (size_t)(t->config.rows * t->config.cell_height)) return ST_SIXEL_INVALID;
    if (t->active->rgb) {
        size_t pitch = (size_t)t->config.columns * t->config.cell_width * 3;
        int height = t->config.rows * t->config.cell_height;
        if (stride == pitch) memcpy(rgb, t->active->rgb, pitch * height);
        else for (int y = 0; y < height; ++y)
            memcpy(rgb + y * stride, t->active->rgb + y * pitch, pitch);
        return ST_SIXEL_OK;
    }
    for (int row = 0; row < t->config.rows; ++row) for (int col = 0; col < t->config.columns; ++col) {
        st_vt_cell c = *st_vt_cell_at(t, row, col);
        if (c.attributes & ST_VT_REVERSE) { uint32_t tmp = c.background; c.background = c.foreground; c.foreground = tmp; }
        int x = col * t->config.cell_width, y = row * t->config.cell_height;
        for (int dy = 0; dy < t->config.cell_height; ++dy) for (int dx = 0; dx < t->config.cell_width; ++dx) {
            uint8_t *p = rgb + (size_t)(y + dy) * stride + (size_t)(x + dx) * 3;
            p[0] = (uint8_t)(c.background >> 16); p[1] = (uint8_t)(c.background >> 8); p[2] = (uint8_t)c.background;
        }
    }
    /* Fill every background before painting, so a wide glyph isn't overwritten
     * by the following continuation cell's background. */
    if (paint) for (int row = 0; row < t->config.rows; ++row) for (int col = 0; col < t->config.columns; ++col) {
        st_vt_cell c = *st_vt_cell_at(t, row, col);
        if (!c.width) continue;
        if (c.attributes & ST_VT_REVERSE) { uint32_t tmp = c.background; c.background = c.foreground; c.foreground = tmp; }
        paint(user, &c, col * t->config.cell_width, row * t->config.cell_height, rgb, stride);
    }
    return st_sixel_render_rgb(t->active->sixel, rgb, stride);
}
int st_vt_take_damage(st_vt *t, st_sixel_rect *r)
{
    if (!t || !r) return 0;
    *r = t->dirty; t->dirty = (st_sixel_rect){0};
    st_sixel_rect unused; st_sixel_take_damage(t->active->sixel, &unused);
    return r->width != 0;
}
int st_vt_mouse(st_vt *t, int action, int button, unsigned modifiers, int x, int y)
{
    if (!t || !t->tracking || button < 0 || button > 3 || action < 0 || action > ST_VT_WHEEL_DOWN ||
        x < 0 || y < 0 || x >= t->config.columns * t->config.cell_width || y >= t->config.rows * t->config.cell_height)
        return 0;
    int code = button | (int)(modifiers & 28), release = action == ST_VT_RELEASE;
    int px = t->encoding == 1016 ? x + 1 : x / t->config.cell_width + 1;
    int py = t->encoding == 1016 ? y + 1 : y / t->config.cell_height + 1;
    if (action == ST_VT_MOTION) {
        if (t->tracking == 1000 || (t->tracking == 1002 && button == 3)) return 0;
        if (px == t->last_mouse_x && py == t->last_mouse_y && code == t->last_mouse_button) return 0;
        code |= 32;
    } else if (action == ST_VT_WHEEL_UP || action == ST_VT_WHEEL_DOWN) code = 64 + (action == ST_VT_WHEEL_DOWN) + (int)(modifiers & 28);
    t->last_mouse_x = px; t->last_mouse_y = py; t->last_mouse_button = code & ~32;
    char buf[80]; int n;
    if (t->encoding == 1006 || t->encoding == 1016)
        n = snprintf(buf, sizeof(buf), "\033[<%d;%d;%d%c", code, px, py, release ? 'm' : 'M');
    else if (t->encoding == 1015)
        n = snprintf(buf, sizeof(buf), "\033[%d;%d;%dM", (release ? 3 + (int)(modifiers & 28) : code) + 32, px, py);
    else {
        if (px > 223 || py > 223) return 0;
        n = 6; memcpy(buf, "\033[M", 3); buf[3] = (char)((release ? 3 + (int)(modifiers & 28) : code) + 32);
        buf[4] = (char)(px + 32); buf[5] = (char)(py + 32);
    }
    if (n <= 0 || (size_t)n >= sizeof(buf)) return 0;
    if (t->output) t->output(t->user, buf, (size_t)n);
    return 1;
}
void st_vt_text_input(st_vt *t, const void *utf8, size_t length)
{
    if (t && t->output && utf8 && length) t->output(t->user, utf8, length);
}
void st_vt_key(st_vt *t, int key)
{
    static const char *keys[] = {"A","B","C","D","H","F","\r","\177","\t","\033","\033[3~"};
    if (!t || key < 0 || key > ST_VT_DELETE) return;
    if (key <= ST_VT_END) { output(t, t->application_cursor ? "\033O" : "\033["); output(t, keys[key]); }
    else output(t, keys[key]);
}
