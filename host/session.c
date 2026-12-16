#define _GNU_SOURCE
#include "session.h"
#include "desktop.h"
#include "../common/protocol.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>

enum { PEERS = 32, QUEUE = 4096, REQUEST_MS = 1000, HEARTBEAT_MS = 3000 };
struct connection {
    struct wl_list link;
    struct session *session;
    struct wl_event_source *event;
    int fd;
    unsigned char input[WR_HEADER + WR_MAX_BODY], output[QUEUE];
    size_t input_size, output_size, sent;
    unsigned char lease[16];
    bool negotiated, closing, keys[768], buttons[8];
    unsigned stop;
    pid_t pending_exec;
    long long expires, record_expires, drain_expires;
};
struct session {
    struct wl_display *display;
    struct desktop *desktop;
    struct wl_event_source *accept, *timer;
    struct wl_list peers;
    struct connection *viewer;
    unsigned char instance[16];
    bool *ready, stopping;
    unsigned count;
};
static long long now_ms(void) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
static unsigned state(struct session *session) {
    return session->stopping ? WR_STOPPING : !*session->ready ? WR_STARTING : session->viewer ? WR_ATTACHED : WR_DETACHED;
}
static void release_viewer(struct connection *peer) {
    struct session *session = peer->session;
    if (session->viewer != peer) return;
    for (unsigned key = 0; key < 768; key++) if (peer->keys[key]) desktop_key(session->desktop, key, false);
    for (unsigned button = 0; button < 8; button++) if (peer->buttons[button]) desktop_pointer_button(session->desktop, 272 + button, false);
    session->viewer = NULL;
}
static void drop(struct connection *peer) {
    struct session *session = peer->session;
    release_viewer(peer);
    if (peer->stop) desktop_shutdown(session->desktop, (int)peer->stop);
    wl_event_source_remove(peer->event); close(peer->fd);
    wl_list_remove(&peer->link); session->count--; free(peer);
}
static void interest(struct connection *peer) {
    wl_event_source_fd_update(peer->event, (!peer->closing && !peer->pending_exec ? WL_EVENT_READABLE : 0) |
        (peer->sent < peer->output_size ? WL_EVENT_WRITABLE : 0));
}
static bool queue(struct connection *peer, const void *bytes, size_t size) {
    if (peer->sent) {
        memmove(peer->output, peer->output + peer->sent, peer->output_size - peer->sent);
        peer->output_size -= peer->sent; peer->sent = 0;
    }
    if (size > QUEUE - peer->output_size) return false;
    if (!peer->output_size) peer->drain_expires = now_ms() + REQUEST_MS;
    memcpy(peer->output + peer->output_size, bytes, size); peer->output_size += size;
    interest(peer); return true;
}
static bool reply(struct connection *peer, unsigned type, unsigned code, unsigned detail) {
    unsigned char response[WR_HEADER + 12];
    wr_header(response, WR_REPLY | type, 12, *peer->session->ready ? peer->session->instance : NULL, peer->lease);
    wr_put(response + WR_HEADER, code); wr_put(response + WR_HEADER + 4, state(peer->session));
    wr_put(response + WR_HEADER + 8, detail);
    return queue(peer, response, sizeof(response));
}
static bool reject(struct connection *peer, unsigned type, unsigned code) {
    peer->closing = true;
    return reply(peer, type, code, 0);
}
static bool execute(struct connection *peer, unsigned char *body, size_t size) {
    if (size < 4) return reject(peer, WR_EXEC, WR_PROTOCOL);
    unsigned argc = wr_get(body); size_t offset = 4;
    if (!argc || argc > WR_MAX_ARGC) return reject(peer, WR_EXEC, WR_PROTOCOL);
    char *argv[WR_MAX_ARGC + 1];
    /* An extra byte per argument permits embedded empty args without shell or
     * in-place length overwrites. Total allocation remains explicitly bounded. */
    char *strings = malloc(size + argc); size_t used = 0;
    if (!strings) return reject(peer, WR_EXEC, WR_ERROR);
    for (unsigned i = 0; i < argc; i++) {
        if (offset + 4 > size) goto bad;
        unsigned length = wr_get(body + offset); offset += 4;
        if (length > size - offset || memchr(body + offset, 0, length) || (!i && !length)) goto bad;
        argv[i] = strings + used; memcpy(argv[i], body + offset, length); argv[i][length] = 0;
        used += length + 1; offset += length;
    }
    if (offset != size) goto bad;
    argv[argc] = NULL;
    int error = desktop_spawn(peer->session->desktop, argv, &peer->pending_exec);
    free(strings);
    if (error) return reject(peer, WR_EXEC, WR_ERROR);
    peer->expires = now_ms() + REQUEST_MS; interest(peer); return true;
bad:
    free(strings); return reject(peer, WR_EXEC, WR_PROTOCOL);
}
static bool record(struct connection *peer) {
    struct session *session = peer->session;
    unsigned char *header = peer->input, *body = header + WR_HEADER;
    unsigned type = wr_type(header), size = wr_get(header + 8);
    if (memcmp(header + 16, session->instance, 16)) return reject(peer, type, WR_STALE);
    if (!*session->ready || session->stopping) return reject(peer, type, WR_BUSY);
    if (type == WR_EXEC || type == WR_STOP || type == WR_HELLO) {
        const unsigned char zero[16] = {0};
        if (memcmp(header + 32, zero, 16) || session->viewer == peer) return reject(peer, type, WR_STALE);
        if (type == WR_EXEC) return execute(peer, body, size);
        if (size) return reject(peer, type, WR_PROTOCOL);
        if (type == WR_STOP) { session->stopping = true; peer->stop = WR_STOP; peer->closing = true; return reply(peer, type, WR_OK, 0); }
        if (session->viewer) return reject(peer, type, WR_BUSY);
        if (getrandom(peer->lease, 16, 0) != 16) return reject(peer, type, WR_ERROR);
        session->viewer = peer; peer->expires = now_ms() + REQUEST_MS;
        return reply(peer, type, WR_OK, 0);
    }
    if (session->viewer != peer || memcmp(header + 32, peer->lease, 16)) return reject(peer, type, WR_STALE);
    if (type == WR_NEGOTIATE) {
        if (size || peer->negotiated) return reject(peer, type, WR_PROTOCOL);
        peer->negotiated = true;
    } else if (!peer->negotiated) return reject(peer, type, WR_PROTOCOL);
    else if (type == WR_QUIT) {
        if (size) return reject(peer, type, WR_PROTOCOL);
        session->stopping = true; peer->stop = WR_QUIT; peer->closing = true;
    }
    else if (type == WR_DETACH) {
        if (size) return reject(peer, type, WR_PROTOCOL);
        release_viewer(peer); peer->closing = true;
    } else if (type == WR_INPUT) {
        if (size != 12) return reject(peer, type, WR_PROTOCOL);
        unsigned kind = wr_get(body), first = wr_get(body + 4), second = wr_get(body + 8);
        if (kind == 1 && first < 768 && second < 2) {
            peer->keys[first] = second; desktop_key(session->desktop, first, second);
        } else if (kind == 2 && first < 1280 && second < 720) desktop_pointer_motion(session->desktop, first, second);
        else if (kind == 3 && first >= 272 && first < 280 && second < 2) {
            peer->buttons[first - 272] = second; desktop_pointer_button(session->desktop, first, second);
        } else return reject(peer, type, WR_PROTOCOL);
    } else if (type != WR_PING || size) return reject(peer, type, WR_PROTOCOL);
    peer->expires = now_ms() + HEARTBEAT_MS;
    return reply(peer, type, WR_OK, 0);
}
static int io(int fd, uint32_t mask, void *data) {
    struct connection *peer = data;
    if (mask & WL_EVENT_WRITABLE) {
        ssize_t n = send(fd, peer->output + peer->sent, peer->output_size - peer->sent, MSG_NOSIGNAL);
        if (n > 0) peer->sent += (size_t)n;
        else if (n < 0 && errno != EAGAIN && errno != EINTR) { drop(peer); return 0; }
        if (peer->sent == peer->output_size) {
            peer->sent = peer->output_size = 0; peer->drain_expires = 0;
            if (peer->closing) { drop(peer); return 0; }
        }
    }
    if ((mask & WL_EVENT_READABLE) && !peer->closing && !peer->pending_exec) {
        /* Bound work per dispatch, even if a local peer keeps sending. */
        for (unsigned attempt = 0; attempt < 16; attempt++) {
            size_t need = peer->input_size < WR_HEADER ? WR_HEADER : WR_HEADER + wr_get(peer->input + 8);
            if (peer->input_size == need) {
                if (!record(peer)) { drop(peer); return 0; }
                peer->input_size = 0; peer->record_expires = 0;
                if (peer->closing || peer->pending_exec) break;
                continue;
            }
            ssize_t n = recv(fd, peer->input + peer->input_size, need - peer->input_size, 0);
            if (n > 0) {
                if (!peer->input_size) peer->record_expires = now_ms() + REQUEST_MS;
                peer->input_size += (size_t)n;
                if (peer->input_size >= WR_HEADER && !wr_valid(peer->input)) {
                    if (!reject(peer, 0, WR_PROTOCOL)) { drop(peer); return 0; }
                    break;
                }
                if (peer->input_size >= WR_HEADER && peer->input_size == WR_HEADER + wr_get(peer->input + 8)) {
                    if (!record(peer)) { drop(peer); return 0; }
                    peer->input_size = 0; peer->record_expires = 0;
                    if (peer->closing || peer->pending_exec) break;
                }
            } else if (!n) { drop(peer); return 0; }
            else if (errno == EAGAIN || errno == EINTR) break;
            else { drop(peer); return 0; }
        }
    }
    if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) { drop(peer); return 0; }
    interest(peer); return 0;
}
static int accept_peer(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct session *session = data;
    for (unsigned i = 0; i < 16; i++) {
        int client = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (client < 0) break;
        struct ucred credentials; socklen_t size = sizeof(credentials);
        if (session->count >= PEERS || getsockopt(client, SOL_SOCKET, SO_PEERCRED, &credentials, &size) || credentials.uid != getuid()) { close(client); continue; }
        struct connection *peer = calloc(1, sizeof(*peer));
        if (!peer) { close(client); continue; }
        peer->fd = client; peer->session = session; peer->expires = now_ms() + REQUEST_MS;
        peer->event = wl_event_loop_add_fd(wl_display_get_event_loop(session->display), client, WL_EVENT_READABLE, io, peer);
        if (!peer->event) { close(client); free(peer); continue; }
        wl_list_insert(&session->peers, &peer->link); session->count++;
        const char *states[] = {"invalid", "starting", "detached", "attached", "stopping"};
        char text[160], instance[33]; wr_hex(instance, session->instance);
        int length = snprintf(text, sizeof(text), "WAYREMOTE/1 %s instance=%s pid=%ld\n",
            states[state(session)], *session->ready ? instance : "pending", (long)getpid());
        if (!queue(peer, text, (size_t)length)) drop(peer);
    }
    return 0;
}
static int tick(void *data) {
    struct session *session = data;
    struct connection *peer, *temporary; long long now = now_ms();
    wl_list_for_each_safe(peer, temporary, &session->peers, link) {
        if (now >= peer->expires || (peer->record_expires && now >= peer->record_expires) ||
                (peer->drain_expires && now >= peer->drain_expires)) drop(peer);
    }
    wl_event_source_timer_update(session->timer, 50); return 0;
}
struct session *session_open(struct wl_display *display, struct desktop *desktop, int listener, const char *instance, bool *ready) {
    struct session *session = calloc(1, sizeof(*session));
    if (!session) return NULL;
    session->display = display; session->desktop = desktop; session->ready = ready;
    wl_list_init(&session->peers);
    if (!wr_unhex(session->instance, instance)) { free(session); return NULL; }
    struct wl_event_loop *loop = wl_display_get_event_loop(display);
    session->accept = wl_event_loop_add_fd(loop, listener, WL_EVENT_READABLE, accept_peer, session);
    session->timer = wl_event_loop_add_timer(loop, tick, session);
    if (!session->accept || !session->timer || wl_event_source_timer_update(session->timer, 50)) { session_close(session); return NULL; }
    return session;
}
void session_close(struct session *session) {
    if (!session) return;
    struct connection *peer, *temporary;
    wl_list_for_each_safe(peer, temporary, &session->peers, link) drop(peer);
    if (session->accept) wl_event_source_remove(session->accept);
    if (session->timer) wl_event_source_remove(session->timer);
    free(session);
}
void session_exec_result(struct session *session, pid_t pid, int error) {
    if (!session) return;
    struct connection *peer, *temporary;
    wl_list_for_each_safe(peer, temporary, &session->peers, link) if (peer->pending_exec == pid) {
        peer->pending_exec = 0; peer->closing = true;
        if (!reply(peer, WR_EXEC, error ? WR_ERROR : WR_OK, (unsigned)(error ? error : pid))) drop(peer);
    }
}
