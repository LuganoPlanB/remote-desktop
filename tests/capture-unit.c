/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Exercise real wlr_buffer access pairing with independent RGB expectations. */
#include "../host/capture.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <drm_fourcc.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
struct fixture {
    struct wlr_buffer base;
    uint32_t pixels[2][5], format;
    size_t stride;
    unsigned begins, ends;
    bool fail;
};
static bool begin(struct wlr_buffer *buffer, uint32_t flags, void **pixels,
        uint32_t *format, size_t *stride) {
    struct fixture *f = (struct fixture *)buffer;
    assert(flags == WLR_BUFFER_DATA_PTR_ACCESS_READ);
    f->begins++;
    if (f->fail) return false;
    *pixels = f->pixels; *format = f->format; *stride = f->stride;
    return true;
}
static void end(struct wlr_buffer *buffer) { ((struct fixture *)buffer)->ends++; }
static void destroy(struct wlr_buffer *buffer) { (void)buffer; }
int main(void) {
    static const struct wlr_buffer_impl impl = {.destroy=destroy,
        .begin_data_ptr_access=begin, .end_data_ptr_access=end};
    struct fixture f = {.stride=20, .format=DRM_FORMAT_XRGB8888,
        .pixels={{0xffff0000,0xff00ff00,0xff0000ff,0xdeadbeef,0xdeadbeef},
                 {0xff112233,0xff445566,0xff778899,0xdeadbeef,0xdeadbeef}}};
    wlr_buffer_init(&f.base, &impl, 3, 2);
    struct capture c; capture_init(&c, 3, 2);
    struct wlr_output_state state; wlr_output_state_init(&state);
    assert(!capture_commit(&c,&state) && !c.valid && !f.begins);
    wlr_output_state_set_buffer(&state,&f.base);
    const uint8_t expected[] = {255,0,0,0,255,0,0,0,255,17,34,51,68,85,102,119,136,153};
    assert(capture_commit(&c,&state) && c.valid && c.generation==1);
    assert(!memcmp(c.rgb,expected,sizeof(expected)) && f.ends==1);
    assert(pixman_region32_contains_point(&c.damage,2,1,NULL));
    pixman_region32_clear(&c.damage);
    pixman_region32_t damage; pixman_region32_init_rect(&damage,-1,-1,3,2);
    wlr_output_state_set_damage(&state,&damage);
    f.pixels[0][0]=0xff010203;
    assert(capture_commit(&c,&state));
    assert(c.rgb[0]==1 && c.rgb[1]==2 && c.rgb[2]==3);
    const pixman_box32_t *box=pixman_region32_extents(&c.damage);
    assert(box->x1==0 && box->y1==0 && box->x2==2 && box->y2==1);
    uint8_t saved[18]; memcpy(saved,c.rgb,18);
    f.fail=true;
    assert(!capture_commit(&c,&state) && c.needs_full && c.generation==2 && f.ends==2);
    assert(!memcmp(c.rgb,saved,18));
    f.fail=false; f.format=DRM_FORMAT_RGB565;
    assert(!capture_commit(&c,&state) && f.ends==3 && !memcmp(c.rgb,saved,18));
    f.format=DRM_FORMAT_ARGB8888; f.stride=11;
    assert(!capture_commit(&c,&state) && f.ends==4);
    f.stride=SIZE_MAX;
    assert(!capture_commit(&c,&state) && f.ends==5);
    f.stride=20;
    pixman_region32_clear(&c.damage);
    assert(capture_commit(&c,&state));
    assert(pixman_region32_contains_point(&c.damage,2,1,NULL));
    for (unsigned i=0;i<2;i++) {
        f.format=i?DRM_FORMAT_ABGR8888:DRM_FORMAT_XBGR8888;
        f.pixels[0][0]=0xff030201;
        assert(capture_commit(&c,&state));
        assert(c.rgb[0]==1 && c.rgb[1]==2 && c.rgb[2]==3);
    }
    f.base.width=4;
    assert(!capture_commit(&c,&state) && c.needs_full);
    f.base.width=3;
    assert(capture_commit(&c,&state));
    pixman_region32_clear(&c.damage);
    pixman_region32_clear(&damage);
    pixman_region32_union_rect(&damage,&damage,100,100,10,10);
    wlr_output_state_set_damage(&state,&damage);
    assert(capture_commit(&c,&state) && !pixman_region32_not_empty(&c.damage));
    state.committed &= ~WLR_OUTPUT_STATE_DAMAGE;
    assert(capture_commit(&c,&state) && pixman_region32_contains_point(&c.damage,2,1,NULL));
    /* A no-buffer commit changes neither the current image nor its identity. */
    wlr_output_state_finish(&state); wlr_output_state_init(&state);
    uint64_t generation=c.generation;
    assert(!capture_commit(&c,&state) && c.generation==generation && c.valid);
    state.committed=WLR_OUTPUT_STATE_BUFFER;
    assert(!capture_commit(&c,&state) && c.needs_full);
    wlr_output_state_finish(&state);
    pixman_region32_fini(&damage); capture_finish(&c); wlr_buffer_drop(&f.base);
    puts("PASS capture-unit: 1 case; padded primaries, 4 formats, clipped damage, failures, recovery, no-buffer commits, access pairing");
    return 0;
}
