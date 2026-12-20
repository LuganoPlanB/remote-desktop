/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include <stdbool.h>
#include "apps.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
struct managed_app {
    struct wl_list link;
    struct app_manager *manager;
    struct wl_event_source *status_source;
    int status_fd;
    struct { int error, stage; } status;
    size_t status_bytes;
    pid_t pid;
    bool reaped, status_done, terminated;
};
/* Only kernel-listed, unreaped direct children authorize signaling. Subreaper
 * adoption brings descendants here after each parent dies. No persisted PID
 * participates, and a PID is never signaled after waitpid has reaped it. */
static void collect_children(struct app_manager *manager) {
    if (manager->children_fd < 0) return; /* Foreground diagnostic without proc. */
    char bytes[65536];
    if (lseek(manager->children_fd, 0, SEEK_SET) < 0) { manager->tracking_failed = true; return; }
    size_t size = 0;
    for (;;) {
        if (size == sizeof(bytes) - 1) { manager->tracking_failed = true; return; }
        ssize_t n = read(manager->children_fd, bytes + size, sizeof(bytes) - 1 - size);
        if (n > 0) size += (size_t)n;
        else if (!n) break;
        else if (errno != EINTR) { manager->tracking_failed = true; return; }
    }
    bytes[size] = 0;
    char *cursor = bytes;
    while (*cursor) {
        while (*cursor == ' ') cursor++;
        if (!*cursor) break;
        char *end; errno = 0; long number = strtol(cursor, &end, 10);
        if (errno || end == cursor || number <= 0 || number > INT32_MAX) { manager->tracking_failed = true; return; }
        cursor = end;
        if (manager->external_child && number == *manager->external_child) continue;
        bool known = false; unsigned count = 0;
        struct managed_app *app;
        wl_list_for_each(app, &manager->children, link) {
            count++;
            if (!app->reaped && app->pid == number) known = true;
        }
        if (known) continue;
        if (count >= 1024) { manager->tracking_failed = true; return; }
        app = calloc(1, sizeof(*app));
        if (!app) { manager->tracking_failed = true; return; }
        app->manager = manager; app->pid = (pid_t)number; app->status_done = true; app->status_fd = -1;
        wl_list_insert(&manager->children, &app->link); manager->adopted++;
        printf("ADOPT pid=%ld\n", number);
    }
}
static void release_if_done(struct managed_app *app) {
    if (!app->reaped || !app->status_done) return;
    wl_list_remove(&app->link);
    free(app);
}
static int exec_status(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct managed_app *app = data;
    for (;;) {
        ssize_t n = read(fd, (char *)&app->status + app->status_bytes,
                        sizeof(app->status) - app->status_bytes);
        if (n > 0) {
            app->status_bytes += (size_t)n;
            if (app->status_bytes < sizeof(app->status)) continue;
        } else if (n < 0 && errno == EINTR) continue;
        else if (n < 0 && errno == EAGAIN) return 0;
        else if (n < 0 || (n == 0 && app->status_bytes)) app->status.error = EIO;
        app->status_done = true;
        if (app->status.error) app->manager->exec_errors++;
        else app->manager->launched++;
        printf("EXEC pid=%ld errno=%d stage=%d\n", (long)app->pid, app->status.error, app->status.stage);
        if (app->manager->exec_result) app->manager->exec_result(app->manager->result_data, app->pid, app->status.error);
        wl_event_source_remove(app->status_source); app->status_source = NULL;
        close(app->status_fd); app->status_fd = -1;
        release_if_done(app);
        return 0;
    }
}
static int reap_children(int signal_number, void *data) {
    (void)signal_number;
    struct app_manager *manager = data;
    collect_children(manager);
    struct managed_app *app, *temporary;
    wl_list_for_each_safe(app, temporary, &manager->children, link) {
        if (app->reaped) continue;
        int status;
        pid_t result = waitpid(app->pid, &status, WNOHANG);
        if (result == app->pid) {
            app->reaped = true; manager->reaped++;
            printf("REAP pid=%ld status=%d\n", (long)app->pid, status);
            release_if_done(app);
        } else if (result < 0 && errno == ECHILD) {
            /* Lost child authority: never signal a potentially reused PID. */
            manager->tracking_failed = true; app->reaped = true; release_if_done(app);
        }
    }
    return 0;
}
bool apps_init(struct app_manager *manager, struct wl_event_loop *loop, const char *runtime, bool require_tracking) {
    *manager = (struct app_manager){.loop = loop, .runtime = runtime, .children_fd = -1};
    wl_list_init(&manager->children);
    if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0)) return false;
    char path[80]; snprintf(path, sizeof(path), "/proc/self/task/%ld/children", (long)getpid());
    manager->children_fd = open(path, O_RDONLY | O_CLOEXEC);
    if (require_tracking && manager->children_fd < 0) return false;
    manager->sigchld = wl_event_loop_add_signal(loop, SIGCHLD, reap_children, manager);
    if (!manager->sigchld && manager->children_fd >= 0) { close(manager->children_fd); manager->children_fd = -1; }
    return manager->sigchld != NULL;
}
static void child_error_to(int fd, int error, int stage) {
    /* fd 3 is a close-on-exec status pipe. The two-int record fits atomically.
     * Stages: 1 status fd, 2 stdio/fds, 3 signals/environment, 4 exec. */
    ssize_t n;
    int status[] = {error, stage};
    do { n = write(fd, status, sizeof(status)); } while (n < 0 && errno == EINTR);
    _exit(127);
}
static int child_stage;
static void child_error(int error) { child_error_to(3, error, child_stage); }
extern char **environ;
/* Prepare environment and PATH before fork. Encoding may run in another
 * thread; the child uses only async-signal-safe setup and execve. */
static void paths_free(char **paths) {
    if (paths) { for (size_t i=0;paths[i];i++) free(paths[i]);free(paths); }
}
static char **executable_paths(const char *name,int *error) {
    const char *path=getenv("PATH"); if (!path) path="/usr/bin:/bin";
    size_t count=1;
    if (!strchr(name,'/')) for (const char *p=path;*p;p++) if (*p==':') count++;
    if (count>4096) { *error=E2BIG;return NULL; }
    char **paths=calloc(count+1,sizeof(char *));if (!paths) return NULL;
    if (strchr(name,'/')) { paths[0]=strdup(name);if (!paths[0]) { free(paths);return NULL; }return paths; }
    size_t used=0;
    for (const char *entry=path;;) {
        const char *end=strchr(entry,':'); size_t length=end?(size_t)(end-entry):strlen(entry);
        char *candidate=NULL;
        if (asprintf(&candidate,"%.*s%s%s",(int)length,entry,length?"/":"",name)<0) { paths_free(paths);return NULL; }
        paths[used++]=candidate;
        if (!end) break;
        entry=end+1;
    }
    return paths;
}
int apps_spawn(struct app_manager *manager, char *const argv[], pid_t *pid) {
    if (!argv || !argv[0] || !argv[0][0]) return EINVAL;
    struct managed_app *app = calloc(1, sizeof(*app));
    if (!app) return ENOMEM;
    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC | O_NONBLOCK) != 0) { int error = errno; free(app); return error; }
    size_t variables=0; while (environ[variables]) variables++;
    char **environment=calloc(variables+4,sizeof(char *));
    char *runtime=NULL, *xdisplay=NULL;
    if (!environment || asprintf(&runtime,"XDG_RUNTIME_DIR=%s",manager->runtime)<0) {
        free(environment);free(app);close(pipe_fds[0]);close(pipe_fds[1]);return ENOMEM;
    }
    if (manager->xdisplay && asprintf(&xdisplay,"DISPLAY=%s",manager->xdisplay)<0) {
        free(runtime);free(environment);free(app);close(pipe_fds[0]);close(pipe_fds[1]);return ENOMEM;
    }
    size_t used=0;
    for (size_t i=0;i<variables;i++) if (strncmp(environ[i],"XDG_RUNTIME_DIR=",16) &&
        strncmp(environ[i],"WAYLAND_DISPLAY=",16) && strncmp(environ[i],"WAYLAND_SOCKET=",15) &&
        /* WLR_XWAYLAND can name a host-only close-on-exec descriptor. */
        strncmp(environ[i],"WLR_XWAYLAND=/proc/self/fd/",sizeof("WLR_XWAYLAND=/proc/self/fd/")-1) &&
        strncmp(environ[i],"DISPLAY=",8) && strncmp(environ[i],"XAUTHORITY=",11)) environment[used++]=environ[i];
    environment[used++]=runtime;environment[used++]="WAYLAND_DISPLAY=plan-b-remote-0";
    if (xdisplay) environment[used++]=xdisplay;
    int resolve_error=ENOMEM; char **programs=executable_paths(argv[0],&resolve_error);
    pid_t child = fork();
    if (child < 0) {
        int error = errno; close(pipe_fds[0]); close(pipe_fds[1]); free(app);
        paths_free(programs);free(xdisplay);free(runtime);free(environment);return error;
    }
    if (child == 0) {
        if (pipe_fds[1] != 3 && dup3(pipe_fds[1], 3, O_CLOEXEC) < 0) child_error_to(pipe_fds[1], errno, 1);
        child_stage = 2;
        int null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (null_fd < 0) child_error(errno);
        for (int fd = 0; fd < 3; fd++) if (dup2(null_fd, fd) < 0 || fcntl(fd, F_SETFD, 0) < 0) child_error(errno);
        if (syscall(SYS_close_range, 4u, ~0u, 0) != 0) {
            struct rlimit limit;
            if (getrlimit(RLIMIT_NOFILE, &limit) != 0) child_error(errno);
            for (rlim_t fd = 4; fd < limit.rlim_cur; fd++) close((int)fd);
        }
        child_stage = 3;
        sigset_t empty; sigemptyset(&empty);
        if (sigprocmask(SIG_SETMASK, &empty, NULL)) child_error(errno);
        struct sigaction action = {.sa_handler = SIG_DFL}; sigemptyset(&action.sa_mask);
        for (int sig = 1; sig < NSIG; sig++) if (sig != SIGKILL && sig != SIGSTOP &&
                sigaction(sig, &action, NULL) && errno != EINVAL) child_error(errno);
        if (setpgid(0, 0) != 0) child_error(errno);
        child_stage = 4;
        if (!programs) child_error(resolve_error);
        int exec_error=ENOENT;
        for (size_t i=0;programs[i];i++) {
            execve(programs[i], argv, environment);
            if (errno==EACCES) exec_error=EACCES;
            else if (errno!=ENOENT && errno!=ENOTDIR) child_error(errno);
        }
        child_error(exec_error);
    }
    paths_free(programs);free(xdisplay);free(runtime);free(environment);
    close(pipe_fds[1]);
    app->manager = manager; app->pid = child; app->status_fd = pipe_fds[0];
    app->status_source = wl_event_loop_add_fd(manager->loop, pipe_fds[0], WL_EVENT_READABLE, exec_status, app);
    if (!app->status_source) {
        int error = errno ? errno : ENOMEM;
        /* Retain unreaped child authority for the normal bounded cleanup path;
         * failure to allocate an event source must not introduce a blocking wait. */
        kill(child, SIGKILL); close(pipe_fds[0]); app->status_fd = -1;
        app->status_done = true; app->terminated = true;
        wl_list_insert(&manager->children, &app->link);
        return error;
    }
    wl_list_insert(&manager->children, &app->link);
    if (pid) *pid = child;
    return 0;
}
static long long now_ms(void) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
bool apps_finish(struct app_manager *manager) {
    if (manager->sigchld) wl_event_source_remove(manager->sigchld);
    struct managed_app *app, *temporary;
    long long term_deadline = now_ms() + 1000, deadline = term_deadline + 1000;
    unsigned remaining = 0;
    /* Shutdown only. Both phases are bounded, including descendants adopted
     * after killing an intermediate parent. No blocking waitpid follows KILL. */
    do {
        reap_children(0, manager);
        remaining = 0;
        bool force = now_ms() >= term_deadline;
        wl_list_for_each(app, &manager->children, link) if (!app->reaped) {
            remaining++;
            if (force || !app->terminated) {
                printf("APP_SIGNAL pid=%ld signal=%d\n", (long)app->pid, force ? SIGKILL : SIGTERM);
                kill(app->pid, force ? SIGKILL : SIGTERM); app->terminated = true;
            }
        }
        if (!remaining) break;
        struct timespec delay = {.tv_nsec = 10000000}; nanosleep(&delay, NULL);
    } while (now_ms() < deadline);
    reap_children(0, manager);
    remaining = 0;
    wl_list_for_each_safe(app, temporary, &manager->children, link) {
        if (!app->reaped) remaining++;
        if (app->status_source) wl_event_source_remove(app->status_source);
        if (app->status_fd >= 0) close(app->status_fd);
        wl_list_remove(&app->link); free(app);
    }
    if (manager->children_fd >= 0) close(manager->children_fd);
    printf("APPS launched=%u exec_errors=%u reaped=%u remaining=%u adopted=%u tracking_failed=%d\n",
        manager->launched, manager->exec_errors, manager->reaped, remaining, manager->adopted, manager->tracking_failed);
    return !remaining && !manager->tracking_failed;
}
