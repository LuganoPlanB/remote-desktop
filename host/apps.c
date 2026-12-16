#define _GNU_SOURCE
#include <stdbool.h>
#include "apps.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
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
    bool reaped, status_done;
};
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
    struct managed_app *app, *temporary;
    wl_list_for_each_safe(app, temporary, &manager->children, link) {
        if (app->reaped) continue;
        int status;
        pid_t result = waitpid(app->pid, &status, WNOHANG);
        if (result == app->pid) {
            app->reaped = true; manager->reaped++;
            printf("REAP pid=%ld status=%d\n", (long)app->pid, status);
            release_if_done(app);
        }
    }
    return 0;
}
bool apps_init(struct app_manager *manager, struct wl_event_loop *loop, const char *runtime) {
    *manager = (struct app_manager){.loop = loop, .runtime = runtime};
    wl_list_init(&manager->children);
    manager->sigchld = wl_event_loop_add_signal(loop, SIGCHLD, reap_children, manager);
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
int apps_spawn(struct app_manager *manager, char *const argv[], pid_t *pid) {
    if (!argv || !argv[0] || !argv[0][0]) return EINVAL;
    struct managed_app *app = calloc(1, sizeof(*app));
    if (!app) return ENOMEM;
    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC | O_NONBLOCK) != 0) { int error = errno; free(app); return error; }
    pid_t child = fork();
    if (child < 0) {
        int error = errno; close(pipe_fds[0]); close(pipe_fds[1]); free(app); return error;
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
        if (setpgid(0, 0) != 0 || setenv("XDG_RUNTIME_DIR", manager->runtime, 1) != 0 ||
                setenv("WAYLAND_DISPLAY", "wayremote-0", 1) != 0 ||
                unsetenv("WAYLAND_SOCKET") != 0 || unsetenv("DISPLAY") != 0) child_error(errno);
        child_stage = 4;
        execvp(argv[0], argv);
        child_error(errno);
    }
    close(pipe_fds[1]);
    app->manager = manager; app->pid = child; app->status_fd = pipe_fds[0];
    app->status_source = wl_event_loop_add_fd(manager->loop, pipe_fds[0], WL_EVENT_READABLE, exec_status, app);
    if (!app->status_source) {
        int error = errno ? errno : ENOMEM;
        kill(child, SIGKILL); waitpid(child, NULL, 0); close(pipe_fds[0]); free(app); return error;
    }
    wl_list_insert(&manager->children, &app->link);
    if (pid) *pid = child;
    return 0;
}
void apps_finish(struct app_manager *manager) {
    if (manager->sigchld) wl_event_source_remove(manager->sigchld);
    struct managed_app *app, *temporary;
    wl_list_for_each(app, &manager->children, link) if (!app->reaped) kill(app->pid, SIGTERM);
    /* Shutdown only; no waits or process I/O run on the dispatch path. */
    for (unsigned attempt = 0; attempt < 100; attempt++) {
        reap_children(0, manager);
        bool pending = false;
        wl_list_for_each(app, &manager->children, link) if (!app->reaped) pending = true;
        if (!pending) break;
        struct timespec delay = {.tv_nsec = 10000000}; nanosleep(&delay, NULL);
    }
    wl_list_for_each_safe(app, temporary, &manager->children, link) {
        if (!app->reaped) { kill(app->pid, SIGKILL); while (waitpid(app->pid, NULL, 0) < 0 && errno == EINTR) {} manager->reaped++; }
        if (app->status_source) wl_event_source_remove(app->status_source);
        if (app->status_fd >= 0) close(app->status_fd);
        wl_list_remove(&app->link); free(app);
    }
    printf("APPS launched=%u exec_errors=%u reaped=%u remaining=0\n", manager->launched, manager->exec_errors, manager->reaped);
}
