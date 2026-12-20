/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_APPS_H
#define PLAN_B_REMOTE_APPS_H
#include <stdbool.h>
#include <sys/types.h>
#include <wayland-server-core.h>
struct managed_app;
struct app_manager {
    struct wl_list children;
    struct wl_event_loop *loop;
    struct wl_event_source *sigchld;
    int children_fd;
    const char *runtime;
    const pid_t *external_child; /* wlroots owns its intermediate child */
    const char *xdisplay; /* owned by the desktop Xwayland instance */
    unsigned launched, reaped, exec_errors, adopted;
    bool tracking_failed;
    void (*exec_result)(void *data, pid_t pid, int error);
    void *result_data;
};
bool apps_init(struct app_manager *manager, struct wl_event_loop *loop, const char *runtime, bool require_tracking);
/* argv is used directly. Success queues a launch; exec outcome is asynchronous. */
int apps_spawn(struct app_manager *manager, char *const argv[], pid_t *pid);
bool apps_finish(struct app_manager *manager);
#endif
