/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "session.h"
#include "desktop.h"
#include "capture.h"
#include "../common/protocol.h"
#include "../common/wire.h"
#include "../common/input.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/eventfd.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>

enum { PEERS = 32, QUEUE = 4096, REQUEST_MS = 1000, HEARTBEAT_MS = 3000,
    FRAME_MS=3000, RGB_BYTES=1280*720*3,
    PACKET_CAP=(RGB_BYTES+RGB_BYTES/4+128)*4/3+160 };
struct connection {
    struct wl_list link;
    struct session *session;
    struct wl_event_source *event;
    int fd;
    unsigned char input[WR_HEADER + WR_MAX_BODY], output[QUEUE];
    size_t input_size, output_size, sent;
    unsigned char lease[16];
    bool negotiated, closing, keys[768], buttons[8];
    bool graphics_mode, selected,frame_sent;
    struct wire_server wire;
    unsigned char *graphics, *last_rgb;
    size_t graphics_size, graphics_sent;
    uint64_t generation;
    unsigned stop;
    pid_t pending_exec;
    long long expires, record_expires, drain_expires,wire_deadline,ack_deadline;
};
struct encode_job {
    pthread_t thread;
    int notification;
    unsigned char lease[16], *rgb, *previous;
    uint64_t generation;
    unsigned frame;
    struct wire_bytes packet;
    bool ok,scroll;
    atomic_bool *hold,*waiting;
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
    int notification;
    struct wl_event_source *encoded;
    struct encode_job *job;
    atomic_bool hold,waiting;
    bool testing;
    unsigned jobs,completed,discarded,stalls,queue_peak,packet_peak;
};
static void *encode(void *data) {
    struct encode_job *job=data;
    /* A fixture-only gate proves a late completion crosses a lease boundary.
     * The owner releases it on cleanup; its own deadline also bounds failures. */
    struct timespec start,now;clock_gettime(CLOCK_MONOTONIC,&start);
    while (atomic_load(job->hold)) {
        atomic_store(job->waiting,true);
        clock_gettime(CLOCK_MONOTONIC,&now);
        if (now.tv_sec-start.tv_sec>=2) break;
        struct timespec pause={.tv_nsec=1000000};nanosleep(&pause,NULL);
    }
    atomic_store(job->waiting,false);
    job->ok=wire_encode_delta(&job->packet,job->rgb,job->previous,1280,720,job->frame,job->scroll);
    if (job->packet.size>PACKET_CAP) job->ok=false;
    uint64_t one=1;
    while (write(job->notification,&one,sizeof(one))<0 && errno==EINTR) {}
    return NULL;
}
static void job_free(struct encode_job *job) {
    free(job->rgb);free(job->previous);free(job->packet.data);free(job);
}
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
    desktop_input_reset(session->desktop);
    desktop_local_cursor(session->desktop,true);
    session->viewer = NULL;
}
static void drop(struct connection *peer) {
    struct session *session = peer->session;
    release_viewer(peer);
    if (peer->stop) desktop_shutdown(session->desktop, (int)peer->stop);
    wl_event_source_remove(peer->event); close(peer->fd);
    wl_list_remove(&peer->link); session->count--;
    free(peer->graphics);free(peer->last_rgb);free(peer);
}
static void interest(struct connection *peer) {
    wl_event_source_fd_update(peer->event, (!peer->closing && !peer->pending_exec ? WL_EVENT_READABLE : 0) |
        (peer->sent < peer->output_size || peer->graphics_sent<peer->graphics_size ? WL_EVENT_WRITABLE : 0));
}
static unsigned queued(struct session *session) {
    struct connection *peer=session->viewer;
    return peer?(unsigned)(peer->graphics_size+peer->output_size-peer->sent):0;
}
static void measure_queue(struct session *session) {
    unsigned bytes=queued(session);
    if (bytes>session->queue_peak) session->queue_peak=bytes;
}
static int encoded(int fd,uint32_t mask,void *data) {
    (void)mask;
    struct session *session=data;
    uint64_t count;
    if (read(fd,&count,sizeof(count))!=sizeof(count)) return 0;
    struct encode_job *job=session->job;
    if (!job) return 0;
    pthread_join(job->thread,NULL);session->job=NULL;
    session->completed++;
    struct connection *peer=session->viewer;
    if (peer && !peer->closing && !memcmp(peer->lease,job->lease,16)) {
        if (!job->ok) { drop(peer); }
        else {
            free(peer->last_rgb);peer->last_rgb=job->rgb;job->rgb=NULL;
            peer->generation=job->generation;
            if (job->packet.size) {
                peer->graphics=job->packet.data;peer->graphics_size=job->packet.size;
                peer->graphics_sent=0;job->packet.data=NULL;
                peer->wire.frame=job->frame;peer->wire.ack=0;
                peer->frame_sent=false;peer->ack_deadline=now_ms()+FRAME_MS;
                if (peer->graphics_size>session->packet_peak) session->packet_peak=(unsigned)peer->graphics_size;
                measure_queue(session);
                interest(peer);
            }
        }
    } else session->discarded++;
    job_free(job);return 0;
}
static void schedule_encode(struct session *session) {
    struct connection *peer=session->viewer;
    if (!peer || !peer->graphics_mode || peer->closing || peer->wire.stage!=2 || session->job ||
        peer->graphics || peer->output_size || peer->ack_deadline ||
        (peer->wire.frame && peer->wire.ack!=peer->wire.frame)) return;
    const struct capture *capture=desktop_snapshot(session->desktop);
    if (!capture || capture->generation==peer->generation) return;
    struct encode_job *job=calloc(1,sizeof(*job));
    if (!job) { drop(peer);return; }
    size_t bytes=1280*720*3;
    job->rgb=malloc(bytes);
    if (!job->rgb) { job_free(job);drop(peer);return; }
    memcpy(job->rgb,capture->rgb,bytes);
    /* Exactly one job can own this acknowledged baseline. */
    job->previous=peer->last_rgb;
    peer->last_rgb=NULL;
    memcpy(job->lease,peer->lease,16);job->generation=capture->generation;
    job->scroll=peer->wire.features & WIRE_SCROLL;
    job->frame=peer->wire.frame==WIRE_FRAME_MAX?1:peer->wire.frame+1;
    job->notification=session->notification;
    job->hold=&session->hold;job->waiting=&session->waiting;
    if (pthread_create(&job->thread,NULL,encode,job)) { job_free(job);drop(peer);return; }
    session->job=job;session->jobs++;
}
static bool queue(struct connection *peer, const void *bytes, size_t size) {
    if (peer->sent) {
        memmove(peer->output, peer->output + peer->sent, peer->output_size - peer->sent);
        peer->output_size -= peer->sent; peer->sent = 0;
    }
    if (size > QUEUE - peer->output_size) return false;
    if (!peer->output_size) peer->drain_expires = now_ms() + REQUEST_MS;
    memcpy(peer->output + peer->output_size, bytes, size); peer->output_size += size;
    measure_queue(peer->session);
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
    if (type==WR_TEST && session->testing) {
        const unsigned char zero[16]={0};
        if (size!=8 || memcmp(header+32,zero,16)) return reject(peer,type,WR_PROTOCOL);
        unsigned action=wr_get(body),value=wr_get(body+4);
        if (action==1 && value<=1) atomic_store(&session->hold,value);
        else if (action==2 && session->viewer && value<=WIRE_FRAME_MAX && !session->job &&
            !session->viewer->graphics && !session->viewer->ack_deadline) {
            session->viewer->wire.frame=value;session->viewer->wire.ack=value;
        } else if (action) return reject(peer,type,WR_PROTOCOL);
        const struct capture *capture=desktop_snapshot(session->desktop);
        unsigned values[]={session->jobs,session->completed,session->discarded,session->stalls,
            queued(session),session->queue_peak,session->packet_peak,PACKET_CAP,QUEUE,
            desktop_callbacks(session->desktop),capture?(unsigned)capture->generation:0,
            session->job!=NULL,atomic_load(&session->waiting),session->viewer?session->viewer->wire.frame:0,
            session->viewer?session->viewer->ack_deadline!=0:0,
            session->viewer?(unsigned)(session->viewer->graphics_size-session->viewer->graphics_sent+
                session->viewer->output_size-session->viewer->sent):0};
        unsigned char response[WR_HEADER+sizeof(values)];
        wr_header(response,WR_REPLY|WR_TEST,sizeof(values),session->instance,NULL);
        for (size_t i=0;i<sizeof(values)/sizeof(values[0]);i++) wr_put(response+WR_HEADER+i*4,values[i]);
        peer->closing=true;return queue(peer,response,sizeof(response));
    }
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
        if ((size && (size!=4 || wr_get(body)!=1)) || peer->negotiated) return reject(peer, type, WR_PROTOCOL);
        peer->negotiated = true;
        peer->graphics_mode=size==4;
        desktop_local_cursor(session->desktop,true);
        if (peer->graphics_mode) peer->wire_deadline=now_ms()+REQUEST_MS;
        if (!reply(peer,type,WR_OK,0)) return false;
        if (peer->graphics_mode) {
            const char query[]="\033[=1s\033[c";
            peer->graphics=malloc(sizeof(query)-1);
            if (!peer->graphics) return false;
            memcpy(peer->graphics,query,sizeof(query)-1);peer->graphics_size=sizeof(query)-1;
            interest(peer);
        }
        peer->expires=now_ms()+HEARTBEAT_MS;return true;
    } else if (!peer->negotiated) return reject(peer, type, WR_PROTOCOL);
    else if (type==WR_VT_REPLY) {
        if (!peer->graphics_mode || !size || !wire_server_feed(&peer->wire,body,size)) return reject(peer,type,WR_PROTOCOL);
        if (!peer->frame_sent) {
            peer->wire.ack=0;
            peer->wire.refresh=false;
        } else if (peer->wire.ack==peer->wire.frame) {
            peer->ack_deadline=0;
            if (peer->wire.refresh) {
                free(peer->last_rgb);
                peer->last_rgb=NULL;
                peer->generation=0;
                peer->wire.refresh=false;
            }
        }
        if (peer->wire.stage==2 && !peer->selected) {
            /* Finish capability selection before handing pixels to the worker. */
            bool local=peer->wire.features & WIRE_CURSOR;
            desktop_local_cursor(session->desktop,local);
            char selection[96];
            int length=snprintf(selection,sizeof(selection),"\033[=1;%us\033[=1;1280;720;160;45t%s%s",
                peer->wire.features,peer->wire.features & WIRE_SCROLL ? "\033[=1w" : "",
                local ? "\033P=1;0;0;1;0p\033\\" : "");
            if (peer->graphics || length<0 || (size_t)length>=sizeof(selection)) return reject(peer,type,WR_PROTOCOL);
            peer->graphics=malloc(length);
            if (!peer->graphics) return false;
            memcpy(peer->graphics,selection,length);peer->graphics_size=length;peer->graphics_sent=0;
            peer->selected=true;
        }
        peer->expires=now_ms()+HEARTBEAT_MS;interest(peer);return true;
    }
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
        if (kind == WR_KEY && first < 768 && second < 2) {
            unsigned held=0;for (unsigned k=0;k<768;k++) held+=peer->keys[k];
            if (second && !peer->keys[first] && held>=WR_KEYS_MAX) return reject(peer,type,WR_PROTOCOL);
            if (peer->keys[first]!=!!second) { peer->keys[first] = second; desktop_key(session->desktop, first, second); }
        } else if (kind == WR_MOTION && first < 1280 && second < 720) desktop_pointer_motion(session->desktop, first, second);
        else if (kind == WR_BUTTON && first >= 272 && first < 280 && second < 2) {
            if (peer->buttons[first-272]!=!!second) { peer->buttons[first - 272] = second; desktop_pointer_button(session->desktop, first, second); }
        } else if (kind==WR_WHEEL && first<2 && (int32_t)second>=-12000 && (int32_t)second<=12000) {
            desktop_pointer_axis(session->desktop,first,(int32_t)second);
        } else if (kind==WR_RESET && !first && !second) {
            desktop_input_reset(session->desktop);memset(peer->keys,0,sizeof(peer->keys));memset(peer->buttons,0,sizeof(peer->buttons));
        } else return reject(peer, type, WR_PROTOCOL);
    } else if (type != WR_PING || size) return reject(peer, type, WR_PROTOCOL);
    peer->expires = now_ms() + HEARTBEAT_MS;
    return reply(peer, type, WR_OK, 0);
}
static int io(int fd, uint32_t mask, void *data) {
    struct connection *peer = data;
    if (mask & WL_EVENT_WRITABLE) {
        if (peer->sent==peer->output_size && peer->graphics_sent<peer->graphics_size) {
            peer->sent=peer->output_size=0;
            size_t size=peer->graphics_size-peer->graphics_sent;
            /* Reserve room for lifecycle and input replies while a graphics
             * chunk is immutable or partly written. */
            if (size>QUEUE-WR_HEADER-2048) size=QUEUE-WR_HEADER-2048;
            wr_header(peer->output,WR_GRAPHICS,(unsigned)size,peer->session->instance,peer->lease);
            memcpy(peer->output+WR_HEADER,peer->graphics+peer->graphics_sent,size);
            peer->output_size=WR_HEADER+size;peer->graphics_sent+=size;
            if (!peer->drain_expires) peer->drain_expires=now_ms()+REQUEST_MS;
            if (peer->graphics_sent==peer->graphics_size) {
                free(peer->graphics);peer->graphics=NULL;peer->graphics_size=peer->graphics_sent=0;
            }
            measure_queue(peer->session);
        }
        ssize_t n = send(fd, peer->output + peer->sent, peer->output_size - peer->sent, MSG_NOSIGNAL);
        if (n > 0) peer->sent += (size_t)n;
        else if (n < 0 && errno != EAGAIN && errno != EINTR) { drop(peer); return 0; }
        if (peer->sent == peer->output_size) {
            peer->sent = peer->output_size = 0; peer->drain_expires = 0;
            if (!peer->graphics && peer->wire.frame && peer->ack_deadline) peer->frame_sent=true;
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
        int length = snprintf(text, sizeof(text), "PLAN-B-REMOTE/1 %s instance=%s pid=%ld\n",
            states[state(session)], *session->ready ? instance : "pending", (long)getpid());
        if (!queue(peer, text, (size_t)length)) drop(peer);
    }
    return 0;
}
static int tick(void *data) {
    struct session *session = data;
    struct connection *peer, *temporary; long long now = now_ms();
    wl_list_for_each_safe(peer, temporary, &session->peers, link) {
        if (!peer->closing && peer->ack_deadline && now>=peer->ack_deadline) {
            session->stalls++;peer->closing=true;
            if (!reply(peer,WR_VT_REPLY,WR_TIMEOUT,peer->wire.frame)) drop(peer);
            continue;
        }
        if (now >= peer->expires || (peer->record_expires && now >= peer->record_expires) ||
                (peer->drain_expires && now >= peer->drain_expires) ||
                (peer->wire_deadline && peer->wire.stage<2 && now>=peer->wire_deadline)) drop(peer);
    }
    schedule_encode(session);
    wl_event_source_timer_update(session->timer, 50); return 0;
}
struct session *session_open(struct wl_display *display, struct desktop *desktop, int listener, const char *instance, bool *ready) {
    struct session *session = calloc(1, sizeof(*session));
    if (!session) return NULL;
    session->notification=-1;
    session->testing=getenv("PLAN_B_REMOTE_TESTING") && !strcmp(getenv("PLAN_B_REMOTE_TESTING"),"1");
    atomic_init(&session->hold,false);atomic_init(&session->waiting,false);
    session->display = display; session->desktop = desktop; session->ready = ready;
    wl_list_init(&session->peers);
    if (!wr_unhex(session->instance, instance)) { free(session); return NULL; }
    struct wl_event_loop *loop = wl_display_get_event_loop(display);
    session->accept = wl_event_loop_add_fd(loop, listener, WL_EVENT_READABLE, accept_peer, session);
    session->timer = wl_event_loop_add_timer(loop, tick, session);
    session->notification=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK);
    if (session->notification>=0) session->encoded=wl_event_loop_add_fd(loop,session->notification,WL_EVENT_READABLE,encoded,session);
    if (!session->accept || !session->timer || !session->encoded || wl_event_source_timer_update(session->timer, 50)) { session_close(session); return NULL; }
    return session;
}
void session_close(struct session *session) {
    if (!session) return;
    atomic_store(&session->hold,false);
    if (session->job) { pthread_join(session->job->thread,NULL);job_free(session->job); }
    if (session->encoded) wl_event_source_remove(session->encoded);
    if (session->notification>=0) close(session->notification);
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
