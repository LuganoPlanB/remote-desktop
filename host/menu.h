/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_MENU_H
#define PLAN_B_REMOTE_MENU_H
struct wlr_scene_tree;
struct wlr_scene_buffer;
enum menu_action { MENU_NONE, MENU_MOVE, MENU_RESIZE, MENU_CLOSE };
struct window_menu {
    struct wlr_scene_buffer *node;
    enum menu_action hover;
};
void menu_open(struct window_menu *, struct wlr_scene_tree *, int x, int y, int width, int height);
void menu_motion(struct window_menu *, int x, int y);
void menu_dismiss(struct window_menu *);
#endif
