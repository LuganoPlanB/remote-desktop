/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "owner.h"
#include "desktop.h"
#include "session.h"
#include "relay.h"
#include "../common/protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>

enum { START_MS = 5000 };
struct owner {
    int listener, startup, dir;
    struct wl_display *display;
    struct wl_event_source *accept, *handshake, *timer;
    struct session *session;
    struct wl_event_source *delay_timer;
    int delay_ms;
    bool ready, failed, offered;
    char startup_status;
    char instance[33];
};

/* Traverse every component without following links. Private final directories
 * may live below root-owned system directories (including sticky /tmp). */
static int directory(const char *path, bool private) {
    if (!path || path[0] != '/' || strlen(path) >= 100) { errno = ENAMETOOLONG; return -1; }
    char copy[100]; strcpy(copy, path);
    int fd = open("/", O_DIRECTORY | O_CLOEXEC);
    char *save, *part = strtok_r(copy, "/", &save);
    while (fd >= 0 && part) {
        if (!strcmp(part, ".") || !strcmp(part, "..")) { close(fd); errno = EINVAL; return -1; }
        int next = openat(fd, part, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd); fd = next;
        if (fd < 0) return -1;
        struct stat st;
        if (fstat(fd, &st) || (st.st_uid != 0 && st.st_uid != getuid()) ||
                ((st.st_mode & 0022) && !(st.st_uid == 0 && (st.st_mode & S_ISVTX)))) {
            close(fd); errno = EPERM; return -1;
        }
        part = strtok_r(NULL, "/", &save);
    }
    struct stat st;
    if (fd >= 0 && private && (fstat(fd, &st) || st.st_uid != getuid() || (st.st_mode & 0077))) {
        close(fd); errno = EPERM; return -1;
    }
    return fd;
}
static int runtime(char path[108], bool create) {
    const char *provided = getenv("XDG_RUNTIME_DIR");
    if (provided && *provided) {
        int checked = directory(provided, true);
        if (checked < 0) return -1;
        close(checked);
    }
    const char *base = "/tmp";
    int parent = directory(base, false);
    char leaf[40];
    snprintf(leaf, sizeof(leaf), "plan-b-remote-%lu", (unsigned long)getuid());
    if (parent < 0) return -1;
    if (snprintf(path, 108, "%s/%s", base, leaf) + (int)sizeof("/plan-b-remote-0.lock") > 108) {
        close(parent); errno = ENAMETOOLONG; return -1;
    }
    if (create && mkdirat(parent, leaf, 0700) && errno != EEXIST) { close(parent); return -1; }
    int fd = openat(parent, leaf, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(parent);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) || st.st_uid != getuid() || (st.st_mode & 0077))) {
        close(fd); errno = EPERM; return -1;
    }
    return fd;
}
static int safe_file(int dir, const char *name, bool create) {
    int fd = openat(dir, name, O_RDWR | (create ? O_CREAT : 0) | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
    struct stat st;
    if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
            (st.st_mode & 0077) || st.st_nlink != 1)) { close(fd); errno = EPERM; return -1; }
    return fd;
}
static bool atomic_record(int dir, const char *name, const unsigned char *bytes, size_t size) {
    int existing = safe_file(dir, name, false);
    if (existing < 0 && errno != ENOENT) return false;
    if (existing >= 0) close(existing);
    char temporary[40]; snprintf(temporary, sizeof(temporary), "%s.new", name);
    int fd = safe_file(dir, temporary, true);
    if (fd < 0) return false;
    bool ok = !ftruncate(fd, 0); size_t written = 0;
    while (ok && written < size) {
        ssize_t n = write(fd, bytes + written, size - written);
        if (n > 0) written += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else ok = false;
    }
    if (ok) ok = !fsync(fd);
    close(fd);
    if (ok) ok = !renameat(dir, temporary, dir, name);
    if (ok) ok = !fsync(dir);
    return ok;
}
static bool publish_state(int dir, const char *generation, unsigned state) {
    unsigned char bytes[28] = {0}; memcpy(bytes, "WRS1", 4); wr_put(bytes + 4, state);
    if (generation) {
        if (!wr_unhex(bytes + 12, generation)) return false;
        wr_put(bytes + 8, (unsigned)getpid());
    }
    return atomic_record(dir, "state", bytes, sizeof(bytes));
}
static int fallback_state(int dir, char line[160]) {
    int fd = safe_file(dir, "state", false);
    if (fd < 0) return errno == ENOENT ? WR_STARTING : -1;
    unsigned char bytes[28]; struct stat st;
    bool valid = !fstat(fd, &st) && st.st_size == (off_t)sizeof(bytes) && pread(fd, bytes, sizeof(bytes), 0) == (ssize_t)sizeof(bytes) && !memcmp(bytes, "WRS1", 4);
    close(fd);
    if (!valid) return -1;
    unsigned state = wr_get(bytes + 4);
    if (state == WR_STARTING) return WR_STARTING;
    if (state != WR_STOPPING || !wr_get(bytes + 8)) return -1;
    char generation[33]; wr_hex(generation, bytes + 12);
    snprintf(line, 160, "PLAN-B-REMOTE/1 stopping instance=%s pid=%u\n", generation, wr_get(bytes + 8));
    return WR_STOPPING;
}
static void address(struct sockaddr_un *addr, const char *runtime_path) {
    *addr = (struct sockaddr_un){.sun_family = AF_UNIX};
    /* runtime() checked the longest endpoint, including its terminator. */
    strcpy(addr->sun_path, runtime_path);
    strcat(addr->sun_path, "/control");
}
static bool peer(int fd) {
    struct ucred cred; socklen_t size = sizeof(cred);
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) == 0 && cred.uid == getuid();
}
static long long milliseconds(void) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
/* 0 ready/observed; 1 endpoint not yet present; 2 unsafe/unresponsive. */
static int discover(const char *path, bool ready_only, long long deadline, bool announce) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_un addr; address(&addr, path);
    if (fd < 0) return 2;
    struct stat st;
    if (lstat(addr.sun_path, &st)) { close(fd); return errno == ENOENT ? 1 : 2; }
    if (!S_ISSOCK(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077)) { close(fd); return 2; }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr))) {
        int error = errno; close(fd);
        /* The lock holder may be unlinking a stale socket, or have bound the
         * replacement before listen(). No connection or peer was accepted. */
        return error == ENOENT || error == ECONNREFUSED || error == EAGAIN ? 1 : 2;
    }
    if (!peer(fd)) { close(fd); return 2; }
    char line[160];
    long long short_deadline = milliseconds() + 500;
    int result = relay_greeting(fd, line, deadline < short_deadline ? deadline : short_deadline);
    close(fd);
    if (result) return 2;
    if (ready_only && strncmp(line, "PLAN-B-REMOTE/1 detached ", sizeof("PLAN-B-REMOTE/1 detached ") - 1) && strncmp(line, "PLAN-B-REMOTE/1 attached ", sizeof("PLAN-B-REMOTE/1 attached ") - 1)) return 1;
    if (announce) fputs(line, stdout);
    return 0;
}
static void fail(struct owner *owner) {
    owner->failed = true; wl_display_terminate(owner->display);
}
static int startup_event(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct owner *owner = data;
    char ack;
    ssize_t n = recv(fd, &ack, 1, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    if (n == 1 && ack == 'A' && owner->offered) {
        if (!publish_state(owner->dir, owner->instance, WR_DETACHED)) { fail(owner); return 0; }
        owner->ready = true;
        wl_event_source_remove(owner->handshake); owner->handshake = NULL;
        wl_event_source_remove(owner->timer); owner->timer = NULL;
    } else fail(owner);
    return 0;
}
static int expired(void *data) { fail(data); return 0; }
static bool setup(struct desktop *desktop, struct wl_display *display, void *data) {
    struct owner *owner = data; owner->display = display;
    struct wl_event_loop *loop = wl_display_get_event_loop(display);
    char children[80]; snprintf(children, sizeof(children), "/proc/self/task/%ld/children", (long)getpid());
    int probe = open(children, O_RDONLY | O_CLOEXEC);
    if (probe < 0) { perror("owner requires proc child ownership tracking"); return false; }
    close(probe);
    owner->session = session_open(display, desktop, owner->listener, owner->instance, &owner->ready);
    owner->handshake = wl_event_loop_add_fd(loop, owner->startup, WL_EVENT_READABLE, startup_event, owner);
    owner->timer = wl_event_loop_add_timer(loop, expired, owner);
    return owner->session && owner->handshake && owner->timer && wl_event_source_timer_update(owner->timer, START_MS) == 0;
}
static int offer(void *data) {
    struct owner *owner = data;
    owner->offered = true;
    if (send(owner->startup, &owner->startup_status, 1, MSG_NOSIGNAL) != 1) fail(owner);
    return 0;
}
static void ready(void *data, enum desktop_ready status) {
    struct owner *owner = data;
    owner->startup_status = (char)status;
    if (!owner->delay_ms) { offer(owner); return; }
    owner->delay_timer = wl_event_loop_add_timer(wl_display_get_event_loop(owner->display), offer, owner);
    if (!owner->delay_timer || wl_event_source_timer_update(owner->delay_timer, owner->delay_ms)) fail(owner);
}
static void finish(void *data) {
    struct owner *owner = data;
    if (owner->ready && !publish_state(owner->dir, owner->instance, WR_STOPPING)) owner->failed = true;
    session_close(owner->session); owner->session = NULL;
    shutdown(owner->listener, SHUT_RDWR);
    if (owner->accept) wl_event_source_remove(owner->accept);
    if (owner->handshake) wl_event_source_remove(owner->handshake);
    if (owner->timer) wl_event_source_remove(owner->timer);
    if (owner->delay_timer) wl_event_source_remove(owner->delay_timer);
}
static void exec_result(void *data, pid_t pid, int error) {
    struct owner *owner = data;
    session_exec_result(owner->session, pid, error);
}
static bool stale(int dir, const char *name, bool regular) {
    struct stat st;
    if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW)) return errno == ENOENT;
    if (st.st_uid != getuid() || (st.st_mode & 0077) ||
            !(regular ? S_ISREG(st.st_mode) : S_ISSOCK(st.st_mode))) { errno = EPERM; return false; }
    return unlinkat(dir, name, 0) == 0;
}
enum { OUTCOME_COUNT = 16, OUTCOME_SIZE = 8 + OUTCOME_COUNT * 20 };
static int read_outcomes(int dir, unsigned char bytes[OUTCOME_SIZE]) {
    int fd = safe_file(dir, "outcomes", false);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    struct stat st; ssize_t n = pread(fd, bytes, OUTCOME_SIZE, 0);
    bool valid = !fstat(fd, &st) && n >= 8 && st.st_size == n && !memcmp(bytes, "WRE1", 4) &&
        wr_get(bytes + 4) <= OUTCOME_COUNT && n == 8 + (ssize_t)wr_get(bytes + 4) * 20;
    close(fd); return valid ? (int)wr_get(bytes + 4) : -1;
}
static bool publish_outcome(int dir, const char *generation, bool clean) {
    unsigned char previous[OUTCOME_SIZE], bytes[OUTCOME_SIZE] = {0}, instance[16];
    int count = read_outcomes(dir, previous);
    if (count < 0 || !wr_unhex(instance, generation)) return false;
    if (count >= OUTCOME_COUNT) count = OUTCOME_COUNT - 1;
    memcpy(bytes, "WRE1", 4); wr_put(bytes + 4, (unsigned)count + 1);
    memcpy(bytes + 8, instance, 16); wr_put(bytes + 24, clean ? WR_OK : WR_INTERRUPTED);
    if (count) memcpy(bytes + 28, previous + 8, (size_t)count * 20);
    size_t size = 28 + (size_t)count * 20;
    return atomic_record(dir, "outcomes", bytes, size);
}
static int completed(const unsigned char generation[16]) {
    if (!generation) return WR_OK; /* Idempotent absent discovery, no accepted request. */
    char path[108]; int dir = runtime(path, false);
    if (dir < 0) return WR_INTERRUPTED;
    unsigned char bytes[OUTCOME_SIZE]; int count = read_outcomes(dir, bytes); close(dir);
    for (int i = 0; i < count; i++) if (!memcmp(bytes + 8 + i * 20, generation, 16))
        return wr_get(bytes + 24 + i * 20) == WR_OK ? WR_OK : WR_INTERRUPTED;
    return WR_INTERRUPTED;
}
static void daemon_run(int dir, int lock, int channel, const char *path, int argc, char **argv, int delay_ms) {
    if (setsid() < 0 || chdir("/") || setenv("XDG_RUNTIME_DIR", path, 1)) _exit(1);
    /* Relocate retained fds, then drop every SSH/launcher descriptor. */
    int saved[3] = {fcntl(dir, F_DUPFD_CLOEXEC, 10), fcntl(lock, F_DUPFD_CLOEXEC, 10), fcntl(channel, F_DUPFD_CLOEXEC, 10)};
    for (int i = 0; i < 3; i++) if (saved[i] < 0 || dup3(saved[i], 3 + i, O_CLOEXEC) < 0) _exit(1);
    if (syscall(SYS_close_range, 6u, ~0u, 0)) {
        struct rlimit limit; if (getrlimit(RLIMIT_NOFILE, &limit)) _exit(1);
        for (rlim_t fd = 6; fd < limit.rlim_cur; fd++) close((int)fd);
    }
    dir = 3; lock = 4; channel = 5;
    int log = safe_file(dir, "owner.log", true), null = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (log < 0 || null < 0 || dup2(null, 0) < 0 || dup2(log, 1) < 0 || dup2(log, 2) < 0) _exit(1);
    close(log); close(null);
    umask(0077);
    sigset_t empty; sigemptyset(&empty); sigprocmask(SIG_SETMASK, &empty, NULL);
    struct sigaction action = {.sa_handler = SIG_DFL}; sigemptyset(&action.sa_mask);
    for (int sig = 1; sig < NSIG; sig++) if (sig != SIGKILL && sig != SIGSTOP) sigaction(sig, &action, NULL);
    struct owner owner = {.listener = -1, .startup = channel, .dir = dir, .delay_ms = delay_ms};
    unsigned char random[16];
    if (getrandom(random, sizeof(random), 0) != sizeof(random)) _exit(1);
    for (unsigned i = 0; i < sizeof(random); i++) snprintf(owner.instance + 2 * i, 3, "%02x", random[i]);
    if (!stale(dir, "control", false) || !stale(dir, "plan-b-remote-0", false) || !stale(dir, "plan-b-remote-0.lock", true)) _exit(1);
    owner.listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr; address(&addr, path);
    if (owner.listener < 0 || bind(owner.listener, (struct sockaddr *)&addr, sizeof(addr)) || listen(owner.listener, 16)) _exit(1);
    const struct desktop_hooks hooks = {.setup = setup, .ready = ready, .finish = finish, .exec_result = exec_result, .data = &owner};
    int result = desktop_run(argc, argv, &hooks);
    close(owner.listener); close(channel);
    unlinkat(dir, "control", 0);
    bool recorded = publish_outcome(dir, owner.instance, !result && !owner.failed);
    printf("OWNER_EXIT instance=%s clean=%d recorded=%d\n", owner.instance, !result && !owner.failed, recorded);
    close(dir); close(lock);
    _exit(result || owner.failed || !recorded ? 1 : 0);
}
static int owner_command(int argc, char **argv, bool quiet) {
    bool start = quiet || !strcmp(argv[0], "start");
    int delay_ms = 0;
    if (start && argc >= 3 && !strcmp(argv[1], "--test-start-delay-ms")) {
        char *end; long value = strtol(argv[2], &end, 10);
        if (*end || value < 1 || value > 60000) return 2;
        delay_ms = (int)value; argc -= 2; argv += 2;
    }
    if ((!start && argc != 1) || (start && argc > 1 && (strcmp(argv[1], "--") || argc < 3))) return 2;
    char path[108]; int dir = runtime(path, start);
    if (dir < 0) {
        if (!start && errno == ENOENT) { puts("PLAN-B-REMOTE/1 absent"); return 0; }
        perror("unsafe session runtime"); return 1;
    }
    int lock = safe_file(dir, "owner.lock", start);
    if (lock < 0 && !start && errno == ENOENT) { close(dir); puts("PLAN-B-REMOTE/1 absent"); return 0; }
    if (lock < 0) { perror("unsafe session lock"); close(dir); return 1; }
    long long deadline = milliseconds() + START_MS;
    while (flock(lock, LOCK_EX | LOCK_NB)) {
        if (errno != EWOULDBLOCK) { close(lock); close(dir); return 1; }
        int observed = discover(path, start, deadline, !quiet);
        if (!observed || observed == 2 || !start || milliseconds() >= deadline) {
            char fallback[160];
            int phase = !start && observed == 1 ? fallback_state(dir, fallback) : 0;
            close(lock); close(dir);
            if (!start && observed == 1) {
                if (phase == WR_STOPPING) { fputs(fallback, stdout); return 0; }
                if (phase == WR_STARTING) { puts("PLAN-B-REMOTE/1 starting"); return 0; }
                fprintf(stderr, "unsafe or inconsistent session state\n"); return 1;
            }
            if (observed) fprintf(stderr, "session discovery %s\n", observed == 2 ? "unsafe or unresponsive" : "startup deadline expired");
            return observed ? 1 : 0;
        }
        struct timespec delay = {.tv_nsec = 10000000}; nanosleep(&delay, NULL);
    }
    if (!start) { puts("PLAN-B-REMOTE/1 absent"); close(lock); close(dir); return 0; }
    if (!publish_state(dir, NULL, WR_STARTING)) { close(lock); close(dir); return WR_ERROR; }
    int channels[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, channels)) { close(lock); close(dir); return 1; }
    pid_t child = fork();
    if (child == 0) {
        close(channels[0]);
        char *defaults[] = {"--", "foot", NULL};
        daemon_run(dir, lock, channels[1], path, argc > 1 ? argc - 1 : 2, argc > 1 ? argv + 1 : defaults, delay_ms);
        _exit(1);
    }
    close(channels[1]); close(lock); close(dir);
    if (child < 0) { close(channels[0]); return 1; }
    struct pollfd wait = {.fd = channels[0], .events = POLLIN};
    char response;
    bool ok = poll(&wait, 1, START_MS + 1000) > 0 && recv(channels[0], &response, 1, 0) == 1 &&
        (response == DESKTOP_READY || response == DESKTOP_NO_XWAYLAND || response == DESKTOP_NO_XDISPLAY) &&
        send(channels[0], "A", 1, MSG_NOSIGNAL) == 1;
    close(channels[0]);
    if (!ok) {
        kill(child, SIGTERM);
        for (int i = 0; i < 100; i++) {
            if (waitpid(child, NULL, WNOHANG) == child) return 1;
            struct timespec delay = {.tv_nsec = 10000000}; nanosleep(&delay, NULL);
        }
        kill(child, SIGKILL);
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
        return 1;
    }
    deadline = milliseconds() + 1000;
    while (milliseconds() < deadline) {
        /* Discovery is authoritative, never a PID file. */
        if (!discover(path, true, deadline, !quiet)) {
            if (response == DESKTOP_NO_XWAYLAND)
                fprintf(stderr, "X11 unavailable (Xwayland executable not found). Check WLR_XWAYLAND and the owner log before starting a new desktop.\n");
            else if (response == DESKTOP_NO_XDISPLAY)
                fprintf(stderr, "X11 unavailable (cannot reserve a display). Check %s/owner.log on the remote host.\n", path);
            return 0;
        }
        struct timespec delay = {.tv_nsec = 10000000}; nanosleep(&delay, NULL);
    }
    return 1;
}
int owner_main(int argc, char **argv) { return owner_command(argc, argv, false); }
int owner_ensure(int argc, char **argv) { return owner_command(argc, argv, true); }
int owner_socket(void) {
    char path[108]; int dir = runtime(path, false);
    if (dir < 0) return errno == ENOENT ? -WR_ABSENT : -WR_ERROR;
    int lock = safe_file(dir, "owner.lock", false); close(dir);
    if (lock < 0) return errno == ENOENT ? -WR_ABSENT : -WR_ERROR;
    if (!flock(lock, LOCK_EX | LOCK_NB)) { close(lock); return -WR_ABSENT; }
    int error = errno; close(lock);
    if (error != EWOULDBLOCK) return -WR_ERROR;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -WR_ERROR;
    struct sockaddr_un addr; address(&addr, path); struct stat st;
    if (lstat(addr.sun_path, &st)) { error = errno; close(fd); return error == ENOENT ? -WR_TIMEOUT : -WR_ERROR; }
    if (!S_ISSOCK(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077)) { close(fd); return -WR_ERROR; }
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr))) {
        error = errno; close(fd);
        return error == ENOENT || error == ECONNREFUSED || error == EAGAIN ? -WR_TIMEOUT : -WR_ERROR;
    }
    if (!peer(fd)) { close(fd); return -WR_ERROR; }
    return fd;
}
int owner_wait_stopped(const unsigned char generation[16]) {
    long long deadline = milliseconds() + 2500;
    while (milliseconds() < deadline) {
        int fd = owner_socket();
        if (fd == -WR_ABSENT) return completed(generation);
        if (fd < 0 && fd != -WR_TIMEOUT) return -fd;
        if (fd >= 0) {
            char line[160], state[16], hex[33]; unsigned char observed[16];
            long long short_deadline = milliseconds() + 100;
            int error = relay_greeting(fd, line, short_deadline < deadline ? short_deadline : deadline);
            close(fd);
            if (!error && generation && sscanf(line, "PLAN-B-REMOTE/1 %15s instance=%32s", state, hex) == 2 &&
                    ((!strcmp(state, "starting") && !strcmp(hex, "pending")) ||
                     (wr_unhex(observed, hex) && memcmp(observed, generation, 16)))) return completed(generation);
            if (error && error != WR_TIMEOUT && error != WR_ERROR) return error;
        }
        struct timespec delay = {.tv_nsec = 10000000}; nanosleep(&delay, NULL);
    }
    return WR_TIMEOUT;
}
