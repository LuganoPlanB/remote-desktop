/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* GPL-3.0-or-later. Viewport and SDL lifecycle informed by ssh-desktop
 * src/sdl/frontend.c, Copyright 2026-2027 Dyne.org foundation. */
#include "frontend.h"

bool frontend_open(struct frontend *f, int width, int height) {
    if (!SDL_Init(SDL_INIT_VIDEO)) return false;
    f->window=SDL_CreateWindow("plan-b-remote",width,height,SDL_WINDOW_RESIZABLE|SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!f->window) return false;
    f->renderer=SDL_CreateRenderer(f->window,"software");
    if (!f->renderer) return false;
    f->texture=SDL_CreateTexture(f->renderer,SDL_PIXELFORMAT_RGB24,SDL_TEXTUREACCESS_STREAMING,1280,720);
    return f->texture && SDL_SetTextureScaleMode(f->texture,SDL_SCALEMODE_NEAREST) &&
        SDL_SetTextureBlendMode(f->texture,SDL_BLENDMODE_NONE);
}
bool frontend_viewport(struct frontend *f,int *width,int *height) {
    int w,h;
    if (!SDL_GetRenderOutputSize(f->renderer,&w,&h)) return false;
    if (w<=0 || h<=0) return false;
    int vw=w,vh=h;
    if ((int64_t)w*720>(int64_t)h*1280) vw=h*1280/720;
    else vh=w*720/1280;
    f->viewport=(SDL_FRect){(w-vw)/2,(h-vh)/2,vw,vh};
    *width=w;*height=h;return true;
}
bool frontend_point(struct frontend *f,float x,float y,unsigned *rx,unsigned *ry) {
    int w,h,lw,lh;
    if (!frontend_viewport(f,&w,&h) || !SDL_GetWindowSize(f->window,&lw,&lh) || lw<=0 || lh<=0) return false;
    x*= (float)w/lw;y*=(float)h/lh;
    if (!SDL_PointInRectFloat(&(SDL_FPoint){x,y},&f->viewport)) return false;
    /* Match nearest-neighbor sampling of the drawable pixel under the pointer.
     * SDL event coordinates are logical pixels; the renderer samples centers. */
    *rx=(unsigned)(((int)x+0.5-f->viewport.x)*1280/f->viewport.w);
    *ry=(unsigned)(((int)y+0.5-f->viewport.y)*720/f->viewport.h);
    return *rx<1280 && *ry<720;
}
static void update_cursor(struct frontend *f) {
    unsigned rx,ry;
    float x,y;
    SDL_GetMouseState(&x,&y);
    bool visible=f->local_cursor || SDL_GetMouseFocus()!=f->window || !frontend_point(f,x,y,&rx,&ry);
    if (visible!=SDL_CursorVisible()) {
        if (visible) SDL_ShowCursor();
        else SDL_HideCursor();
    }
}
bool frontend_draw(struct frontend *f, const unsigned char *rgb) {
    if (f->suspended) return true;
    int w,h;
    if (!frontend_viewport(f,&w,&h)) return false;
    if (!SDL_SetRenderDrawColor(f->renderer,0,0,0,255) || !SDL_RenderClear(f->renderer)) return false;
    if (rgb && (!SDL_UpdateTexture(f->texture,NULL,rgb,1280*3) ||
        !SDL_RenderTexture(f->renderer,f->texture,NULL,&f->viewport))) return false;
    update_cursor(f);
    return SDL_RenderPresent(f->renderer);
}
int frontend_event(struct frontend *f,const SDL_Event *e) {
    if (f->window && !f->local_cursor && (e->type==SDL_EVENT_MOUSE_MOTION ||
        e->type==SDL_EVENT_WINDOW_MOUSE_ENTER || e->type==SDL_EVENT_WINDOW_MOUSE_LEAVE)) update_cursor(f);
    if (e->type==SDL_EVENT_QUIT || e->type==SDL_EVENT_WINDOW_CLOSE_REQUESTED) return 1;
    if (e->type==SDL_EVENT_WINDOW_MINIMIZED) f->suspended=true;
    if (e->type==SDL_EVENT_WINDOW_RESTORED || e->type==SDL_EVENT_WINDOW_SHOWN) f->suspended=false;
    if (e->type==SDL_EVENT_KEY_DOWN && !e->key.repeat &&
        (e->key.mod&SDL_KMOD_CTRL) && (e->key.mod&SDL_KMOD_SHIFT)) {
        if (e->key.scancode==SDL_SCANCODE_D) return 1;
        if (e->key.scancode==SDL_SCANCODE_Q) return 2;
    }
    return 0;
}
void frontend_close(struct frontend *f) {
    SDL_ShowCursor(); SDL_DestroyTexture(f->texture); SDL_DestroyRenderer(f->renderer);
    SDL_DestroyWindow(f->window); SDL_Quit();
}
