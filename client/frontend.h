/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WR_FRONTEND_H
#define WR_FRONTEND_H
#include <SDL3/SDL.h>
struct frontend { SDL_Window *window; SDL_Renderer *renderer; SDL_Texture *texture; SDL_FRect viewport; bool suspended,local_cursor; };
bool frontend_open(struct frontend *, int width, int height);
bool frontend_draw(struct frontend *, const unsigned char *rgb);
bool frontend_viewport(struct frontend *, int *width, int *height);
bool frontend_point(struct frontend *, float x, float y, unsigned *rx, unsigned *ry);
/* Local lifecycle shortcuts consume both edges. 1 detach, 2 quit. */
int frontend_event(struct frontend *, const SDL_Event *);
void frontend_close(struct frontend *);
#endif
