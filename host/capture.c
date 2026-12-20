/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "capture.h"
#include <stdlib.h>
#include <string.h>
#include <drm_fourcc.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>

void capture_init(struct capture *capture, int width, int height) {
    *capture = (struct capture){.width = width, .height = height, .needs_full = true};
    pixman_region32_init(&capture->damage);
}
void capture_finish(struct capture *capture) {
    free(capture->rgb);
    pixman_region32_fini(&capture->damage);
    capture->rgb = NULL; capture->valid = false;
}
bool capture_commit(struct capture *capture, const struct wlr_output_state *state) {
    if (!(state->committed & WLR_OUTPUT_STATE_BUFFER)) return false;
    struct wlr_buffer *buffer = state->buffer;
    void *pixels = NULL; uint32_t format = 0; size_t stride = 0;
    if (!buffer || buffer->width != capture->width || buffer->height != capture->height ||
            capture->width <= 0 || capture->width > 4096 || capture->height <= 0 || capture->height > 4096 ||
            !wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ,
                &pixels, &format, &stride)) goto fail;
    bool red_low = format == DRM_FORMAT_XBGR8888 || format == DRM_FORMAT_ABGR8888;
    bool ok = pixels && (red_low || format == DRM_FORMAT_XRGB8888 || format == DRM_FORMAT_ARGB8888) &&
        stride >= (size_t)capture->width * 4 && stride <= SIZE_MAX / (size_t)capture->height;
    size_t bytes = (size_t)capture->width * capture->height * 3;
    if (ok && !capture->rgb) { capture->rgb = malloc(bytes); ok = capture->rgb != NULL; }
    if (ok) {
        /* Read the complete committed buffer. Damage is a backend hint, not a
         * guarantee about buffer age. Full copies also recover missed reads. */
        for (int y = 0; y < capture->height; y++) for (int x = 0; x < capture->width; x++) {
            uint32_t pixel;
            memcpy(&pixel, (uint8_t *)pixels + (size_t)y * stride + (size_t)x * 4, 4);
            uint8_t *rgb = capture->rgb + ((size_t)y * capture->width + x) * 3;
            rgb[0] = pixel >> (red_low ? 0 : 16);
            rgb[1] = pixel >> 8; rgb[2] = pixel >> (red_low ? 16 : 0);
        }
        /* One enclosing box bounds region work and needs no region allocation.
         * Missing/failed read history always widens it to the full output. */
        int x1=0, y1=0, x2=capture->width, y2=capture->height;
        if (!capture->needs_full && (state->committed & WLR_OUTPUT_STATE_DAMAGE)) {
            const pixman_box32_t *box = pixman_region32_extents(&state->damage);
            x1=box->x1>0?box->x1:0; y1=box->y1>0?box->y1:0;
            x2=box->x2<capture->width?box->x2:capture->width;
            y2=box->y2<capture->height?box->y2:capture->height;
            if (x2<=x1 || y2<=y1) x1=y1=x2=y2=0;
            if (pixman_region32_not_empty(&capture->damage)) {
                box=pixman_region32_extents(&capture->damage);
                if (x2<=x1 || y2<=y1) { x1=box->x1; y1=box->y1; x2=box->x2; y2=box->y2; }
                else {
                    if (box->x1<x1) x1=box->x1;
                    if (box->y1<y1) y1=box->y1;
                    if (box->x2>x2) x2=box->x2;
                    if (box->y2>y2) y2=box->y2;
                }
            }
        }
        pixman_region32_clear(&capture->damage);
        ok=pixman_region32_union_rect(&capture->damage,&capture->damage,x1,y1,x2-x1,y2-y1);
        if (!ok) capture->valid=false;
    }
    if (ok) {
        capture->generation++; capture->valid = true; capture->needs_full = false;
    }
    wlr_buffer_end_data_ptr_access(buffer);
    if (ok) return true;
fail:
    capture->failures++; capture->needs_full = true;
    return false;
}
