/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_SESSION_H
#define PLAN_B_REMOTE_SESSION_H
#include <stdbool.h>
#include <sys/types.h>
struct desktop;
struct wl_display;
struct session;
struct session *session_open(struct wl_display *, struct desktop *, int listener,
    const char *instance, bool *ready);
void session_close(struct session *);
void session_exec_result(struct session *, pid_t, int error);
#endif
