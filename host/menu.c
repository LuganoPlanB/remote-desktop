/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* A compositor-owned scene buffer keeps the menu in the same frame and
 * coordinate space as remote windows, without a font server or toolkit. */
#include "menu.h"
#include <drm_fourcc.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/types/wlr_scene.h>

enum { WIDTH = 154, PAD = 5, ROW = 32, HEIGHT = ROW*3 + PAD*2 };
struct image { struct wlr_buffer base; uint32_t pixels[HEIGHT][WIDTH]; };
static void destroy(struct wlr_buffer *buffer) { free(buffer); }
static bool read_pixels(struct wlr_buffer *buffer, uint32_t flags, void **data,
        uint32_t *format, size_t *stride) {
    if (flags != WLR_BUFFER_DATA_PTR_ACCESS_READ) return false;
    struct image *image = (struct image *)buffer;
    *data = image->pixels;
    *format = DRM_FORMAT_ARGB8888;
    *stride = sizeof(image->pixels[0]);
    return true;
}
static void end_read(struct wlr_buffer *buffer) { (void)buffer; }

static void draw(struct window_menu *menu) {
    static const struct wlr_buffer_impl impl = {
        .destroy = destroy, .begin_data_ptr_access = read_pixels, .end_data_ptr_access = end_read
    };
    static const uint8_t glyphs[128][7] = {
        ['M']={17,27,21,21,17,17,17}, ['O']={14,17,17,17,17,17,14},
        ['V']={17,17,17,17,17,10,4}, ['E']={31,16,16,30,16,16,31},
        ['R']={30,17,17,30,20,18,17}, ['S']={15,16,16,14,1,1,30},
        ['I']={14,4,4,4,4,4,14}, ['Z']={31,1,2,4,8,16,31},
        ['C']={14,17,16,16,16,17,14}, ['L']={16,16,16,16,16,16,31}
    };
    static const char *labels[] = {"MOVE", "RESIZE", "CLOSE"};
    static const uint8_t icons[][7] = {
        {8,28,42,127,42,28,8}, {7,3,5,8,80,96,112}, {65,34,20,8,20,34,65}
    };
    struct image *image = calloc(1,sizeof(*image));
    if (!image) return;
    wlr_buffer_init(&image->base,&impl,WIDTH,HEIGHT);
    for (int y=0;y<HEIGHT;y++) for (int x=0;x<WIDTH;x++) {
        uint32_t color = (x && y && x<WIDTH-1 && y<HEIGHT-1) ? 0xff172232 : 0xff71859e;
        if (x>=PAD && x<WIDTH-PAD && y>=PAD && y<HEIGHT-PAD) {
            unsigned row=(y-PAD)/ROW;
            if (menu->hover==row+1) color=row==2 ? 0xff9f3545 : 0xff225ba2;
            int line=(y-PAD)%ROW-9;
            if (line>=0 && line<14) {
                bool ink = x>=17 && x<31 && (icons[row][line/2] & (64 >> ((x-17)/2)));
                if (x>=48 && (size_t)(x-48)/13 < strlen(labels[row])) {
                    unsigned char c=labels[row][(x-48)/13];
                    ink=glyphs[c][line/2] & (16 >> (((x-48)%13)/2));
                }
                if (ink) color=row==2 && menu->hover!=MENU_CLOSE ? 0xffffa7ab : 0xfff0f7ff;
            }
        }
        image->pixels[y][x]=color;
    }
    wlr_scene_buffer_set_buffer(menu->node,&image->base);
    wlr_buffer_drop(&image->base);
}

void menu_dismiss(struct window_menu *menu) {
    if (menu->node) wlr_scene_node_destroy(&menu->node->node);
    *menu=(struct window_menu){0};
}
void menu_motion(struct window_menu *menu, int x, int y) {
    x-=menu->node->node.x;
    y-=menu->node->node.y;
    enum menu_action hover = x>=PAD && x<WIDTH-PAD && y>=PAD && y<HEIGHT-PAD ?
        (y-PAD)/ROW+1 : MENU_NONE;
    if (menu->hover!=hover) { menu->hover=hover; draw(menu); }
}
void menu_open(struct window_menu *menu, struct wlr_scene_tree *parent, int x, int y,
        int width, int height) {
    menu_dismiss(menu);
    menu->node=wlr_scene_buffer_create(parent,NULL);
    if (!menu->node) return;
    if (x+WIDTH>width) x=width-WIDTH;
    if (y+HEIGHT>height) y=height-HEIGHT;
    wlr_scene_node_set_position(&menu->node->node,x,y);
    draw(menu);
}
