/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Deterministic native Wayland client; no toolkit or inherited display. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
struct slot { struct client *client;unsigned index; };
struct client {
    struct wl_display *display;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *shell;
    struct wl_surface *surface;
    struct xdg_surface *xdg;
    struct xdg_toplevel *toplevel;
    struct wl_buffer *buffers[3];
    struct wl_callback *callback;
    unsigned frames, outputs, seats, subcompositors;
    bool configured, done, hold;
    bool noise;
    int width,height;
    uint32_t *pixels;
    size_t size;
    FILE *log;
    unsigned seed;
    bool available[3];struct slot slots[3];
};
static volatile sig_atomic_t pause_noise;
static void pause_drawing(int number) { (void)number;pause_noise=1; }
static void release(void *data,struct wl_buffer *buffer) {
    (void)buffer;struct slot *slot=data;slot->client->available[slot->index]=true;
}
static const struct wl_buffer_listener buffer_listener={.release=release};
static void ping(void *data, struct xdg_wm_base *shell, uint32_t serial) {
    (void)data; xdg_wm_base_pong(shell, serial);
}
static const struct xdg_wm_base_listener shell_listener = {.ping = ping};
static void global(void *data, struct wl_registry *registry, uint32_t id,
        const char *interface, uint32_t version) {
    (void)version;
    struct client *client = data;
    if (!strcmp(interface, "wl_compositor"))
        client->compositor = wl_registry_bind(registry, id, &wl_compositor_interface, 4);
    else if (!strcmp(interface, "wl_shm"))
        client->shm = wl_registry_bind(registry, id, &wl_shm_interface, 1);
    else if (!strcmp(interface, "xdg_wm_base")) {
        client->shell = wl_registry_bind(registry, id, &xdg_wm_base_interface, 3);
        xdg_wm_base_add_listener(client->shell, &shell_listener, client);
    } else if (!strcmp(interface, "wl_output")) client->outputs++;
    else if (!strcmp(interface, "wl_seat")) client->seats++;
    else if (!strcmp(interface, "wl_subcompositor")) client->subcompositors++;
}
static void removed(void *data, struct wl_registry *registry, uint32_t id) {
    (void)data; (void)registry; (void)id;
}
static const struct wl_registry_listener registry_listener = {global, removed};
static void draw(struct client *client);
static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
    struct client *client = data;
    wl_callback_destroy(callback); client->callback = NULL;
    printf("FRAME %u time=%u\n", ++client->frames, time);
    if (client->noise) {
        fprintf(client->log,"CALLBACK seed=%u time=%u\n",client->seed,time);
        if (pause_noise) { fprintf(client->log,"PAUSED seed=%u\n",client->seed);return; }
    }
    if (client->noise || client->hold || client->frames < 3) draw(client);
    else client->done = true;
}
static const struct wl_callback_listener frame_listener = {.done = frame_done};
static void draw(struct client *client) {
    unsigned index=client->frames%3;
    if (client->noise) {
        if (!client->available[index]) {
            for (index=0;index<3 && !client->available[index];index++) {}
            if (index==3) { fprintf(client->log,"FAIL no released SHM buffer\n");client->done=true;return; }
        }
        client->seed++;
        for (int y=0;y<client->height;y++) for (int x=0;x<client->width;x++) {
            uint32_t v=(uint32_t)(y*client->width+x)^(client->seed*0x9e3779b9u);
            v^=v>>16;v*=0x7feb352du;v^=v>>15;v*=0x846ca68bu;v^=v>>16;
            client->pixels[((size_t)index*client->width*client->height)+(size_t)y*client->width+x]=0xff000000|(v&0xffffff);
        }
    }
    client->callback = wl_surface_frame(client->surface);
    wl_callback_add_listener(client->callback, &frame_listener, client);
    wl_surface_attach(client->surface, client->buffers[index], 0, 0);
    client->available[index]=false;
    wl_surface_damage_buffer(client->surface, 0, 0, client->width, client->height);
    wl_surface_commit(client->surface);
}
static void configure(void *data, struct xdg_surface *surface, uint32_t serial) {
    struct client *client = data;
    xdg_surface_ack_configure(surface, serial);
    if (!client->configured) { client->configured = true; puts("CONFIGURE ACK"); draw(client); }
}
static const struct xdg_surface_listener surface_listener = {.configure = configure};
static void top_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h,
        struct wl_array *states) {
    (void)data; (void)top; (void)w; (void)h; (void)states;
}
static void close_window(void *data, struct xdg_toplevel *top) {
    (void)top; ((struct client *)data)->done = true;
}
static const struct xdg_toplevel_listener top_listener = {
    .configure = top_configure, .close = close_window,
};
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct client client = {.width=160,.height=100};
    if (argc == 2 && !strcmp(argv[1], "--hold")) client.hold = true;
    else if (argc==3 && !strcmp(argv[1],"--noise")) {
        client.noise=true;client.width=1240;client.height=670;
        client.log=fopen(argv[2],"w");if (!client.log) return 2;
        setvbuf(client.log,NULL,_IOLBF,0);
        fprintf(client.log,"PID %ld\n",(long)getpid());
        struct sigaction action={.sa_handler=pause_drawing,.sa_flags=SA_RESTART};
        sigemptyset(&action.sa_mask);sigaction(SIGUSR1,&action,NULL);
    }
    else if (argc != 1) return 2;
    client.display = wl_display_connect(NULL);
    if (!client.display) return 1;
    struct wl_registry *registry = wl_display_get_registry(client.display);
    wl_registry_add_listener(registry, &registry_listener, &client);
    if (wl_display_roundtrip(client.display) < 0 || !client.compositor || !client.shm ||
            !client.shell || client.outputs != 1 || client.seats != 1 ||
            client.subcompositors != 1) return 2;
    puts("REGISTRY compositor shm xdg-shell output=1 seat=1 subcompositor=1");
    char name[] = "/tmp/plan-b-remote-fixture-XXXXXX";
    int fd = mkstemp(name); unlink(name);
    size_t size = (size_t)client.width * client.height * 4 * 3;
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) return 3;
    uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) return 3;
    client.pixels=pixels;client.size=size;
    const uint32_t colors[] = {0xffcc2200, 0xff22cc44, 0xff2244cc};
    struct wl_shm_pool *pool = wl_shm_create_pool(client.shm, fd, (int)size);
    for (unsigned i = 0; i < 3; i++) {
        for (int p = 0; p < client.width * client.height; p++) pixels[(size_t)i * client.width * client.height + p] = colors[i];
        client.buffers[i] = wl_shm_pool_create_buffer(pool, (int)i * client.width * client.height * 4,
            client.width, client.height, client.width * 4, WL_SHM_FORMAT_XRGB8888);
        client.available[i]=true;client.slots[i]=(struct slot){.client=&client,.index=i};
        wl_buffer_add_listener(client.buffers[i],&buffer_listener,&client.slots[i]);
    }
    wl_shm_pool_destroy(pool); close(fd);
    if (!client.noise) munmap(pixels,size);
    client.surface = wl_compositor_create_surface(client.compositor);
    client.xdg = xdg_wm_base_get_xdg_surface(client.shell, client.surface);
    xdg_surface_add_listener(client.xdg, &surface_listener, &client);
    client.toplevel = xdg_surface_get_toplevel(client.xdg);
    xdg_toplevel_add_listener(client.toplevel, &top_listener, &client);
    xdg_toplevel_set_title(client.toplevel, "scene-fixture");
    wl_surface_commit(client.surface);
    while (!client.done && wl_display_dispatch(client.display) >= 0) {}
    wl_surface_attach(client.surface, NULL, 0, 0); wl_surface_commit(client.surface);
    wl_display_roundtrip(client.display);
    xdg_toplevel_destroy(client.toplevel); xdg_surface_destroy(client.xdg);
    wl_surface_destroy(client.surface);
    for (unsigned i = 0; i < 3; i++) wl_buffer_destroy(client.buffers[i]);
    xdg_wm_base_destroy(client.shell); wl_shm_destroy(client.shm);
    wl_compositor_destroy(client.compositor); wl_registry_destroy(registry);
    wl_display_flush(client.display); wl_display_disconnect(client.display);
    puts("UNMAP DESTROY");
    if (client.noise) { munmap(client.pixels,client.size);fclose(client.log); }
    return client.frames == 3 ? 0 : 4;
}
