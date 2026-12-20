/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "relay.h"
#include "owner.h"
#include "../common/protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static long long now_ms(void) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
static int transfer(int fd, void *buffer, size_t size, bool writing, bool socket_fd, long long deadline) {
    unsigned char *bytes = buffer; size_t offset = 0;
    while (offset < size) {
        long long remaining = deadline - now_ms();
        if (remaining <= 0) return WR_TIMEOUT;
        struct pollfd wait = {.fd = fd, .events = writing ? POLLOUT : POLLIN};
        int result = poll(&wait, 1, (int)remaining);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) return result ? WR_ERROR : WR_TIMEOUT;
        ssize_t n = writing ? (socket_fd ? send(fd, bytes + offset, size - offset, MSG_NOSIGNAL) : write(fd, bytes + offset, size - offset)) : read(fd, bytes + offset, size - offset);
        if (n > 0) offset += (size_t)n;
        else if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        else return WR_ERROR;
    }
    return WR_OK;
}
int relay_greeting(int fd, char line[160], long long deadline) {
    for (unsigned i = 0; i < 159; i++) {
        int error = transfer(fd, line + i, 1, false, true, deadline);
        if (error) return error;
        if (line[i] == '\n') {
            line[i + 1] = 0;
            char state[16], instance[33], pid_text[24]; int consumed = 0;
            if (sscanf(line, "PLAN-B-REMOTE/1 %15s instance=%32s pid=%23s\n%n", state, instance, pid_text, &consumed) != 3 ||
                    consumed != (int)i + 1 || (strcmp(state, "starting") && strcmp(state, "detached") && strcmp(state, "attached") && strcmp(state, "stopping"))) return WR_PROTOCOL;
            for (const char *p = pid_text; *p; p++) if (*p < '0' || *p > '9') return WR_PROTOCOL;
            errno = 0; char *end; long pid = strtol(pid_text, &end, 10);
            if (errno || *end || pid <= 0 || pid > INT_MAX) return WR_PROTOCOL;
            unsigned char bytes[16];
            return !strcmp(state, "starting") ? (strcmp(instance, "pending") ? WR_PROTOCOL : WR_OK) : wr_unhex(bytes, instance) ? WR_OK : WR_PROTOCOL;
        }
        if ((unsigned char)line[i] < 32 || (unsigned char)line[i] > 126) return WR_PROTOCOL;
    }
    return WR_PROTOCOL;
}
static int connect_peer(unsigned char instance[16], bool allow_stopping) {
    int fd = owner_socket();
    if (fd < 0) return fd;
    char line[160], state[16], hex[33];
    int error = relay_greeting(fd, line, now_ms() + 1000);
    /* A validated owner can close the transport during graceful cleanup.
     * STOP may wait for lock-release proof; unsafe discovery never gets here. */
    if (allow_stopping && error == WR_ERROR) error = WR_TIMEOUT;
    if (!error) {
        if (sscanf(line, "PLAN-B-REMOTE/1 %15s instance=%32s", state, hex) != 2) error = WR_PROTOCOL;
        else if (!strcmp(state, "starting")) error = WR_BUSY;
        else if (!strcmp(state, "stopping") && !allow_stopping) error = WR_BUSY;
        else if (!wr_unhex(instance, hex)) error = WR_PROTOCOL;
    }
    if (error) { close(fd); return -error; }
    return fd;
}
static int request(int fd, unsigned type, const unsigned char instance[16], const unsigned char lease[16],
        void *body, unsigned size, unsigned char reply[WR_HEADER + 12]) {
    unsigned char header[WR_HEADER]; wr_header(header, type, size, instance, lease);
    long long deadline = now_ms() + 1000;
    int error = transfer(fd, header, sizeof(header), true, true, deadline);
    if (!error && size) error = transfer(fd, body, size, true, true, deadline);
    if (!error) error = transfer(fd, reply, WR_HEADER + 12, false, true, deadline);
    if (error) return error;
    if (!wr_valid(reply) || wr_type(reply) != (WR_REPLY | type) || wr_get(reply + 8) != 12 ||
            memcmp(reply + 16, instance, 16) || wr_get(reply + WR_HEADER) > WR_INTERRUPTED) return WR_PROTOCOL;
    return (int)wr_get(reply + WR_HEADER);
}
static volatile sig_atomic_t interrupted;
static void interrupt(int number) { (void)number; interrupted = 1; }
static int control(unsigned type, unsigned argc, char **argv) {
    unsigned char instance[16], reply[WR_HEADER + 12], *body = NULL; size_t size = 0;
    if (type == WR_EXEC) {
        if (!argc || argc > WR_MAX_ARGC) return WR_USAGE;
        size = 4;
        for (unsigned i = 0; i < argc; i++) {
            size_t length = strlen(argv[i]);
            if (length > WR_MAX_BODY - 4 || size > WR_MAX_BODY - 4 - length) return WR_USAGE;
            size += 4 + length;
        }
        body = malloc(size);
        if (!body) return WR_ERROR;
        wr_put(body, argc); size_t offset = 4;
        for (unsigned i = 0; i < argc; i++) {
            unsigned length = (unsigned)strlen(argv[i]); wr_put(body + offset, length); offset += 4;
            memcpy(body + offset, argv[i], length); offset += length;
        }
    }
    int fd = connect_peer(instance, type == WR_STOP);
    if (fd < 0) {
        free(body);
        if (type == WR_STOP && fd == -WR_ABSENT) return WR_OK;
        if (type == WR_STOP && fd == -WR_TIMEOUT) return owner_wait_stopped(NULL);
        return -fd;
    }
    int error = request(fd, type, instance, NULL, body, (unsigned)size, reply);
    close(fd); free(body);
    if (type == WR_STOP && (error == WR_OK || error == WR_BUSY || error == WR_TIMEOUT || error == WR_ERROR)) return owner_wait_stopped(instance);
    if (!error && type == WR_EXEC) printf("EXEC pid=%u\n", wr_get(reply + WR_HEADER + 8));
    return error;
}
static int buffered(int fd, void *target, size_t size, unsigned char *pending, size_t *available, long long deadline) {
    size_t take = size < *available ? size : *available;
    memcpy(target, pending, take); memmove(pending, pending + take, *available - take); *available -= take;
    return transfer(fd, (unsigned char *)target + take, size - take, false, true, deadline);
}
static int quit_viewer(int fd, const unsigned char instance[16], const unsigned char lease[16],
        unsigned char *upstream, size_t up, unsigned char *downstream, size_t down) {
    long long deadline = now_ms() + 1000;
    unsigned char header[WR_HEADER], body[WR_MAX_BODY]; wr_header(header, WR_QUIT, 0, instance, lease);
    if (transfer(fd, upstream, up, true, true, deadline) || transfer(fd, header, sizeof(header), true, true, deadline)) return WR_INTERRUPTED;
    while (now_ms() < deadline) {
        if (buffered(fd, header, sizeof(header), downstream, &down, deadline) || !wr_valid(header) ||
                memcmp(header + 16, instance, 16) || memcmp(header + 32, lease, 16) ||
                buffered(fd, body, wr_get(header+8), downstream, &down, deadline)) return WR_INTERRUPTED;
        if (wr_type(header) == (WR_REPLY | WR_QUIT) && wr_get(header+8)==12)
            return wr_get(body) == WR_OK ? owner_wait_stopped(instance) : WR_INTERRUPTED;
    }
    return WR_INTERRUPTED;
}
static int proxy(int fd, const unsigned char instance[16], const unsigned char lease[16]) {
    unsigned char upstream[WR_HEADER + WR_MAX_BODY], downstream[WR_HEADER + WR_MAX_BODY], input[WR_HEADER + WR_MAX_BODY];
    unsigned char owner[WR_HEADER+WR_MAX_BODY]; size_t owner_used=0;
    size_t up = 0, down = 0, received = 0; bool ended = false;
    bool quit_requested=false,detach_requested=false;
    long long drain = 0, record_deadline = 0,quit_deadline=0;
    for (;;) {
        if (interrupted && !quit_requested) return quit_viewer(fd, instance, lease, upstream, up, owner, owner_used);
        long long now = now_ms();
        if (quit_deadline && now>=quit_deadline) return quit_requested?WR_INTERRUPTED:WR_TIMEOUT;
        if ((drain && now >= drain) || (record_deadline && now >= record_deadline)) return WR_TIMEOUT;
        size_t need = received < WR_HEADER ? WR_HEADER : WR_HEADER + wr_get(input + 8);
        if (received == need && up <= sizeof(upstream) - need) {
            if (wr_type(input)==WR_QUIT || wr_type(input)==WR_DETACH) {
                quit_requested=wr_type(input)==WR_QUIT;detach_requested=!quit_requested;
                quit_deadline=now_ms()+4000;
                /* A closing viewer no longer needs pending image pixels. Drain
                 * owner graphics internally so its QUIT result can arrive even
                 * while stdout is unread. */
                down=0;drain=0;
            }
            memcpy(upstream + up, input, need); up += need; received = 0; need = WR_HEADER; record_deadline = 0;
        }
        size_t owner_need=owner_used<WR_HEADER?WR_HEADER:WR_HEADER+wr_get(owner+8);
        if (owner_used==owner_need) {
            unsigned type=wr_type(owner), size=wr_get(owner+8);
            if (memcmp(owner+16,instance,16) || memcmp(owner+32,lease,16)) return WR_PROTOCOL;
            if (type==WR_GRAPHICS) {
                if (!size) return WR_PROTOCOL;
                if (quit_requested || detach_requested) { owner_used=0;owner_need=WR_HEADER; }
                else if (size<=sizeof(downstream)-down) {
                    if (!down) drain=now_ms()+3000;
                    memcpy(downstream+down,owner+WR_HEADER,size);down+=size;owner_used=0;owner_need=WR_HEADER;
                }
            } else {
                if (!(type&WR_REPLY) || size!=12) return WR_PROTOCOL;
                unsigned code=wr_get(owner+WR_HEADER);
                if (code) return code<=WR_INTERRUPTED?(int)code:WR_PROTOCOL;
                if (type==(WR_REPLY|WR_QUIT)) {
                    int stopped=owner_wait_stopped(instance);
                    const char *confirm=getenv("PLAN_B_REMOTE_CONFIRM_EXIT");
                    return !stopped && confirm && !strcmp(confirm,"1")?WR_STOP_CONFIRMED_EXIT:stopped;
                }
                if (type==(WR_REPLY|WR_DETACH) && detach_requested)
                    return wr_get(owner+WR_HEADER+4)==WR_DETACHED?WR_OK:WR_PROTOCOL;
                owner_used=0;owner_need=WR_HEADER;
            }
        }
        if (ended && owner_used) return WR_PROTOCOL;
        if (ended && !down) return quit_requested?WR_INTERRUPTED:detach_requested?WR_ERROR:WR_OK;
        struct pollfd fds[] = {{.fd = ended?-1:fd, .events = ended ? 0 : (down < sizeof(downstream) ? POLLIN : 0) | (up ? POLLOUT : 0)},
            {.fd = ended||quit_requested||detach_requested?-1:STDIN_FILENO, .events = !ended && !quit_requested && !detach_requested && received < need ? POLLIN : 0},
            {.fd = down?STDOUT_FILENO:-1, .events = down ? POLLOUT : 0}};
        if (owner_used==owner_need) fds[0].events &= ~POLLIN;
        int result = poll(fds, 3, 100);
        if (result < 0) { if (errno == EINTR) continue; return WR_ERROR; }
        if (fds[2].revents & POLLOUT) {
            ssize_t n = write(STDOUT_FILENO, downstream, down);
            if (n > 0) { down -= (size_t)n; memmove(downstream, downstream + n, down); if (!down) drain = 0; }
            else if (n < 0 && errno != EAGAIN && errno != EINTR) return WR_ERROR;
        }
        if (fds[2].revents & (POLLERR | POLLHUP | POLLNVAL)) return WR_ERROR;
        if (fds[0].revents & POLLOUT) {
            ssize_t n = send(fd, upstream, up, MSG_NOSIGNAL);
            if (n > 0) { up -= (size_t)n; memmove(upstream, upstream + n, up); }
            else if (n < 0 && errno != EAGAIN && errno != EINTR) return WR_ERROR;
        }
        if ((fds[0].revents & (POLLIN|POLLHUP)) && owner_used<owner_need) {
            ssize_t n = recv(fd, owner+owner_used, owner_need-owner_used, 0);
            if (n > 0) {
                owner_used+=(size_t)n;
                if (owner_used>=WR_HEADER && !wr_valid(owner)) return WR_PROTOCOL;
            }
            else if (!n) ended = true;
            else if (errno != EAGAIN && errno != EINTR) return WR_ERROR;
        }
        if (fds[0].revents & (POLLERR | POLLNVAL)) return WR_ERROR;
        if (fds[1].revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(STDIN_FILENO, input + received, need - received);
            if (n > 0) {
                if (!received) record_deadline = now_ms() + 1000;
                received += (size_t)n;
                if (received >= WR_HEADER && !wr_valid(input)) return WR_PROTOCOL;
            }
            else if (!n) {
                if (interrupted) return quit_viewer(fd,instance,lease,upstream,up,owner,owner_used);
                return WR_OK;
            }
            else if (errno != EAGAIN && errno != EINTR) return WR_ERROR;
        }
        if (fds[1].revents & (POLLERR | POLLNVAL)) return WR_ERROR;
    }
}
int relay_main(int argc, char **argv) {
    bool connect = !strcmp(argv[0], "connect");
    if (!strcmp(argv[0], "exec")) {
        if (argc < 3 || strcmp(argv[1], "--")) return WR_USAGE;
        return control(WR_EXEC, (unsigned)argc - 2, argv + 2);
    }
    if (!strcmp(argv[0], "stop")) return argc == 1 ? control(WR_STOP, 0, NULL) : WR_USAGE;
    if (!connect && (strcmp(argv[0], "attach") || argc != 1)) return WR_USAGE;
    if (connect) {
        int error = owner_ensure(argc, argv);
        if (error) return error;
    }
    unsigned char instance[16], reply[WR_HEADER + 12], lease[16];
    int fd = connect_peer(instance, false);
    if (fd < 0) return -fd;
    int error = request(fd, WR_HELLO, instance, NULL, NULL, 0, reply);
    if (!error) {
        memcpy(lease, reply + 32, 16);
        unsigned char profile[4];wr_put(profile,1);
        error = request(fd, WR_NEGOTIATE, instance, lease, profile, sizeof(profile), reply);
    }
    if (error) { close(fd); fprintf(stderr, "attach error=%d%s\n", error, error == WR_BUSY ? " BUSY" : ""); return error; }
    int input_flags = fcntl(0, F_GETFL), output_flags = fcntl(1, F_GETFL);
    if (input_flags < 0 || output_flags < 0 || fcntl(0, F_SETFL, input_flags | O_NONBLOCK) || fcntl(1, F_SETFL, output_flags | O_NONBLOCK)) {
        close(fd); if (input_flags >= 0) fcntl(0, F_SETFL, input_flags); return WR_ERROR;
    }
    struct sigaction action = {.sa_handler = interrupt}, previous, old_pipe;
    sigemptyset(&action.sa_mask); sigaction(SIGINT, &action, &previous);
    action.sa_handler = SIG_IGN; sigaction(SIGPIPE, &action, &old_pipe); interrupted = 0;
    char generation[33], token[33], line[200]; wr_hex(generation, instance); wr_hex(token, lease);
    int size = snprintf(line, sizeof(line), "PLAN-B-REMOTE/1 attached instance=%s lease=%s\n", generation, token);
    error = transfer(1, line, (size_t)size, true, false, now_ms() + 1000);
    if (!error) error = proxy(fd, instance, lease);
    close(fd); fcntl(0, F_SETFL, input_flags); fcntl(1, F_SETFL, output_flags);
    sigaction(SIGINT, &previous, NULL); sigaction(SIGPIPE, &old_pipe, NULL);
    return error;
}
