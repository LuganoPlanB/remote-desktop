/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Original 1x 3x5 bitmap glyphs and deterministic wl_shm windows/popups. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "xdg-shell-client-protocol.h"
struct client {
    struct wl_display *display; struct wl_compositor *compositor; struct wl_shm *shm;
    struct xdg_wm_base *shell; struct wl_seat *seat;
    struct wl_keyboard *keyboard; struct wl_pointer *pointer;
    struct wl_surface *surface, *popup_surface;
    struct wl_subcompositor *subcompositor;
    struct wl_surface *children[2]; struct wl_subsurface *subs[2];
    struct xdg_surface *xdg, *popup_xdg;
    struct xdg_toplevel *top; struct xdg_popup *popup;
    FILE *log;
    int width, height, color;
    int font;
    bool done, popup_requested, configured;
    unsigned buttons, counter;
    bool input_mode;
    struct xkb_keymap *keymap;
    struct xkb_state *state;
};
static void paint(struct client *client, struct wl_surface *surface, int width, int height, bool popup) {
    char name[] = "/tmp/window-buffer-XXXXXX";
    int fd = mkstemp(name); unlink(name);
    size_t size = (size_t)width * height * 4;
    if (fd < 0 || ftruncate(fd, (off_t)size)) exit(3);
    uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) exit(3);
    uint32_t color = popup ? 0xffeecc00 : client->color == 1 ? 0xffcc2200 : 0xff22cc44;
    for (int p = 0; p < width * height; p++) pixels[p] = color;
    const char *glyph = client->color == 1 ? "010101111101101" : "110101110101110";
    if (!popup) for (int y = 0; y < 5*client->font && y + 4 < height; y++) for (int x = 0; x < 3*client->font && x + 4 < width; x++)
        if (glyph[(y/client->font) * 3 + x/client->font] == '1') pixels[(y + 4) * width + x + 4] = 0xffffffff;
    struct wl_shm_pool *pool = wl_shm_create_pool(client->shm, fd, (int)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, WL_SHM_FORMAT_XRGB8888);
    wl_surface_attach(surface, buffer, 0, 0); wl_surface_damage_buffer(surface, 0, 0, width, height);
    wl_surface_commit(surface); wl_buffer_destroy(buffer); wl_shm_pool_destroy(pool);
    munmap(pixels, size); close(fd);
    fprintf(client->log, "PAINT %s %dx%d font=%d\n", popup ? "popup" : "top", width, height,client->font);
}
static void paint_child(struct client *client, unsigned child, uint32_t color) {
    char name[]="/tmp/child-XXXXXX"; int fd=mkstemp(name); unlink(name);
    if (fd<0 || ftruncate(fd,40*40*4)) exit(3);
    uint32_t *pixels=mmap(NULL,40*40*4,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if (pixels==MAP_FAILED) exit(3);
    for (unsigned i=0;i<40*40;i++) pixels[i]=color;
    struct wl_shm_pool *pool=wl_shm_create_pool(client->shm,fd,40*40*4);
    struct wl_buffer *buffer=wl_shm_pool_create_buffer(pool,0,40,40,160,WL_SHM_FORMAT_XRGB8888);
    wl_surface_attach(client->children[child],buffer,0,0);
    wl_surface_damage_buffer(client->children[child],0,0,40,40);
    wl_surface_commit(client->children[child]);
    wl_buffer_destroy(buffer); wl_shm_pool_destroy(pool); munmap(pixels,40*40*4); close(fd);
}
static void ping(void *data, struct xdg_wm_base *shell, uint32_t serial) { (void)data; xdg_wm_base_pong(shell, serial); }
static const struct xdg_wm_base_listener shell_listener = {.ping = ping};
static void keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int fd, uint32_t size) {
    (void)keyboard;struct client *client=data;
    if(format==WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
        char *map=mmap(NULL,size,PROT_READ,MAP_PRIVATE,fd,0);
        struct xkb_context *context=xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
        if(map==MAP_FAILED || !context)exit(3);
        xkb_state_unref(client->state);xkb_keymap_unref(client->keymap);
        client->keymap=xkb_keymap_new_from_string(context,map,XKB_KEYMAP_FORMAT_TEXT_V1,0);
        client->state=client->keymap?xkb_state_new(client->keymap):NULL;
        munmap(map,size);xkb_context_unref(context);if(!client->state)exit(3);
    }
    close(fd);
}
static void keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
        struct wl_surface *surface, struct wl_array *keys) {
    (void)keyboard; (void)serial; (void)surface;
    fprintf(((struct client *)data)->log, "KEYBOARD enter\n");
    uint32_t *key;
    wl_array_for_each(key, keys) fprintf(((struct client *)data)->log,"ENTER_KEY %u\n",*key);
}
static void keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial, struct wl_surface *surface) {
    (void)keyboard; (void)serial; (void)surface; fprintf(((struct client *)data)->log, "KEYBOARD leave\n");
}
static void keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
    (void)keyboard; (void)serial; (void)time;
    fprintf(((struct client *)data)->log, "KEY %u %u\n", key, state);
    struct client *client=data;
    if(client->state) {
        xkb_state_update_key(client->state,key+8,state?XKB_KEY_DOWN:XKB_KEY_UP);
        char text[64];int n=state?xkb_state_key_get_utf8(client->state,key+8,text,sizeof(text)):0;
        if(n>0) {fprintf(client->log,"TEXT ");for(int i=0;i<n;i++)fprintf(client->log,"%02x",(unsigned char)text[i]);fprintf(client->log,"\n");}
    }
    if (state && key == 30) {
        struct client *client = data;
        fprintf(client->log, "COUNTER %u pid=%ld\n", ++client->counter, (long)getpid());
    }
    if (state && key==48 && ((struct client *)data)->children[1]) {
        struct client *client=data; paint_child(client,1,0xffffff00);
        wl_surface_commit(client->surface); fprintf(client->log,"OFFSCREEN update\n");
    }
}
static void modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
    (void)keyboard; (void)serial;struct client *client=data;
    if(client->state)xkb_state_update_mask(client->state,depressed,latched,locked,0,0,group);
    fprintf(client->log,"MODS %u %u %u %u\n",depressed,latched,locked,group);
}
static void repeat(void *data, struct wl_keyboard *keyboard, int32_t rate, int32_t delay) { (void)data; (void)keyboard; (void)rate; (void)delay; }
static const struct wl_keyboard_listener keyboard_listener = {keymap, keyboard_enter, keyboard_leave, keyboard_key, modifiers, repeat};
static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y) {
    (void)pointer; (void)serial;struct client *client=data;
    fprintf(client->log,"POINTER enter %s %.2f %.2f\n",surface==client->popup_surface?"popup":"top",wl_fixed_to_double(x),wl_fixed_to_double(y));
}
static void pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial, struct wl_surface *surface) { (void)data; (void)pointer; (void)serial; (void)surface; }
static void pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)pointer;(void)time;fprintf(((struct client *)data)->log,"MOTION %.2f %.2f\n",wl_fixed_to_double(x),wl_fixed_to_double(y));
}
static void pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
    (void)pointer; (void)time;
    struct client *client = data;
    fprintf(client->log,"BUTTON %u %u\n",button,state);
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;
    if (client->input_mode && button!=273 && button!=274)return;
    if ((client->input_mode && button==274) || (!client->input_mode && ++client->buttons == 1)) {
        xdg_toplevel_move(client->top, client->seat, serial);
        fprintf(client->log, "REQUEST move serial=%u\n", serial);
    } else {
        xdg_toplevel_resize(client->top, client->seat, serial, XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT);
        fprintf(client->log, "REQUEST resize serial=%u\n", serial);
    }
}
static void pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)pointer;(void)time;fprintf(((struct client *)data)->log,"AXIS %u %.2f\n",axis,wl_fixed_to_double(value));
}
static const struct wl_pointer_listener pointer_listener = {.enter=pointer_enter,.leave=pointer_leave,.motion=pointer_motion,.button=pointer_button,.axis=pointer_axis};
static void capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    struct client *client = data;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !client->keyboard) { client->keyboard = wl_seat_get_keyboard(seat); wl_keyboard_add_listener(client->keyboard, &keyboard_listener, client); }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !client->pointer) { client->pointer = wl_seat_get_pointer(seat); wl_pointer_add_listener(client->pointer, &pointer_listener, client); }
}
static void seat_name(void *data, struct wl_seat *seat, const char *name) { (void)data; (void)seat; (void)name; }
static const struct wl_seat_listener seat_listener = {.capabilities=capabilities,.name=seat_name};
static void global(void *data, struct wl_registry *registry, uint32_t id, const char *name, uint32_t version) {
    (void)version; struct client *client = data;
    if (!strcmp(name,"wl_compositor")) client->compositor=wl_registry_bind(registry,id,&wl_compositor_interface,4);
    else if (!strcmp(name,"wl_subcompositor")) client->subcompositor=wl_registry_bind(registry,id,&wl_subcompositor_interface,1);
    else if (!strcmp(name,"wl_shm")) client->shm=wl_registry_bind(registry,id,&wl_shm_interface,1);
    else if (!strcmp(name,"xdg_wm_base")) { client->shell=wl_registry_bind(registry,id,&xdg_wm_base_interface,3); xdg_wm_base_add_listener(client->shell,&shell_listener,client); }
    else if (!strcmp(name,"wl_seat")) { client->seat=wl_registry_bind(registry,id,&wl_seat_interface,4); wl_seat_add_listener(client->seat,&seat_listener,client); }
}
static void removed(void *data, struct wl_registry *registry, uint32_t id) { (void)data; (void)registry; (void)id; }
static const struct wl_registry_listener registry_listener={global,removed};
static void popup_configure(void *data, struct xdg_popup *popup, int32_t x, int32_t y, int32_t w, int32_t h) {
    (void)popup; struct client *client=data; fprintf(client->log,"POPUP geometry=%d,%d %dx%d\n",x,y,w,h);
}
static void popup_done(void *data, struct xdg_popup *popup) { (void)data; (void)popup; }
static const struct xdg_popup_listener popup_listener={.configure=popup_configure,.popup_done=popup_done};
static void surface_configure(void *data, struct xdg_surface *surface, uint32_t serial) {
    struct client *client=data; xdg_surface_ack_configure(surface,serial);
    if (surface==client->popup_xdg) { paint(client,client->popup_surface,40,24,true); return; }
    paint(client,client->surface,client->width,client->height,false);
    if (client->popup_requested && !client->popup) {
        client->popup_surface=wl_compositor_create_surface(client->compositor);
        client->popup_xdg=xdg_wm_base_get_xdg_surface(client->shell,client->popup_surface);
        extern const struct xdg_surface_listener windows_surface_listener;
        xdg_surface_add_listener(client->popup_xdg,&windows_surface_listener,client);
        struct xdg_positioner *positioner=xdg_wm_base_create_positioner(client->shell);
        xdg_positioner_set_size(positioner,40,24); xdg_positioner_set_anchor_rect(positioner,20,20,1,1);
        xdg_positioner_set_anchor(positioner,XDG_POSITIONER_ANCHOR_TOP_LEFT);
        xdg_positioner_set_gravity(positioner,XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
        client->popup=xdg_surface_get_popup(client->popup_xdg,client->xdg,positioner);
        xdg_popup_add_listener(client->popup,&popup_listener,client); xdg_positioner_destroy(positioner);
        wl_surface_commit(client->popup_surface);
    }
    client->configured=true;
}
const struct xdg_surface_listener windows_surface_listener={.configure=surface_configure};
static void top_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *states) {
    (void)top; (void)states; struct client *client=data;
    if (w>0 && h>0 && w<=4096 && h<=4096) { client->width=w; client->height=h; }
    fprintf(client->log,"CONFIGURE %dx%d\n",client->width,client->height);
}
static void close_window(void *data, struct xdg_toplevel *top) { (void)top; struct client *client=data; fprintf(client->log,"CLOSE\n"); client->done=true; }
static const struct xdg_toplevel_listener top_listener={.configure=top_configure,.close=close_window};
int main(int argc, char **argv) {
    if (argc<4) return 2;
    struct client client={.width=160,.height=100,.color=atoi(argv[2]),.popup_requested=!strcmp(argv[3],"popup"),.font=1};
    bool capture=argc>4 && (!strcmp(argv[4],"capture1") || !strcmp(argv[4],"capture2"));
    if (capture && !strcmp(argv[4],"capture2")) client.font=2;
    client.input_mode=argc>4 && (!strcmp(argv[4],"input1") || !strcmp(argv[4],"input2"));
    if(client.input_mode && !strcmp(argv[4],"input2"))client.font=2;
    unsigned inherited=0;
    for (int fd=3;fd<1024;fd++) if (fcntl(fd,F_GETFD)>=0) inherited++;
    struct stat expected,actual; bool null_stdio=stat("/dev/null",&expected)==0;
    for (int fd=0;fd<3;fd++) null_stdio=null_stdio && fstat(fd,&actual)==0 && actual.st_rdev==expected.st_rdev && S_ISCHR(actual.st_mode);
    client.log=fopen(argv[1],"w"); if (!client.log) return 2; setvbuf(client.log,NULL,_IOLBF,0);
    fprintf(client.log,"ENV runtime=%s display=%s parent_display=%s wayland_socket=%s\n",getenv("XDG_RUNTIME_DIR"),getenv("WAYLAND_DISPLAY"),getenv("DISPLAY")?getenv("DISPLAY"):"unset",getenv("WAYLAND_SOCKET")?getenv("WAYLAND_SOCKET"):"unset");
    fprintf(client.log,"ISOLATION inherited=%u null_stdio=%d pid=%ld\n",inherited,null_stdio,(long)getpid());
    sigset_t mask; sigprocmask(SIG_SETMASK,NULL,&mask);
    fprintf(client.log,"SIGNALS term_blocked=%d int_blocked=%d chld_blocked=%d\n",sigismember(&mask,SIGTERM),sigismember(&mask,SIGINT),sigismember(&mask,SIGCHLD));
    for (int i=0;i<argc;i++) { fprintf(client.log,"ARG %d ",i); for (const unsigned char *p=(unsigned char *)argv[i];*p;p++) fprintf(client.log,"%02x",*p); fprintf(client.log,"\n"); }
    client.display=wl_display_connect(NULL); if (!client.display) return 1;
    struct wl_registry *registry=wl_display_get_registry(client.display); wl_registry_add_listener(registry,&registry_listener,&client);
    if (wl_display_roundtrip(client.display)<0 || !client.compositor || !client.shm || !client.shell || !client.seat) return 1;
    client.surface=wl_compositor_create_surface(client.compositor); client.xdg=xdg_wm_base_get_xdg_surface(client.shell,client.surface);
    if (capture) for (unsigned i=0;i<2;i++) {
        client.children[i]=wl_compositor_create_surface(client.compositor);
        client.subs[i]=wl_subcompositor_get_subsurface(client.subcompositor,client.children[i],client.surface);
        wl_subsurface_set_position(client.subs[i],10+(int)i*10,10+(int)i*10);
        paint_child(&client,i,i?0xffff00ff:0xff0000ff);
    }
    xdg_surface_add_listener(client.xdg,&windows_surface_listener,&client); client.top=xdg_surface_get_toplevel(client.xdg);
    xdg_toplevel_add_listener(client.top,&top_listener,&client); xdg_toplevel_set_title(client.top,client.color==1?"A":"B");
    wl_surface_commit(client.surface);
    while (!client.done && wl_display_dispatch(client.display)>=0) {}
    if (client.popup) { xdg_popup_destroy(client.popup); xdg_surface_destroy(client.popup_xdg); wl_surface_destroy(client.popup_surface); }
    for (unsigned i=0;i<2;i++) if (client.subs[i]) { wl_subsurface_destroy(client.subs[i]); wl_surface_destroy(client.children[i]); }
    xdg_toplevel_destroy(client.top); xdg_surface_destroy(client.xdg); wl_surface_destroy(client.surface);
    if (client.keyboard) wl_keyboard_release(client.keyboard);
    if (client.pointer) wl_pointer_release(client.pointer);
    wl_seat_destroy(client.seat); xdg_wm_base_destroy(client.shell); wl_shm_destroy(client.shm); if (client.subcompositor) wl_subcompositor_destroy(client.subcompositor); wl_compositor_destroy(client.compositor); wl_registry_destroy(registry);
    wl_display_flush(client.display); wl_display_disconnect(client.display);xkb_state_unref(client.state);xkb_keymap_unref(client.keymap); fprintf(client.log,"EXIT\n"); fclose(client.log);
    return client.done ? 0 : 4;
}
