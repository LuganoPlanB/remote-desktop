/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int report;
static void ready(const char *role) {
    char text[128]; int size = snprintf(text, sizeof(text), "%s pid=%ld parent=%ld\n", role, (long)getpid(), (long)getppid());
    if (write(report, text, (size_t)size) != size) _exit(2);
}
static void linger(const char *role, int stubborn) {
    if (stubborn) { signal(SIGTERM, SIG_IGN); signal(SIGINT, SIG_IGN); }
    ready(role);
    for (;;) pause();
}
int main(int argc, char **argv) {
    if (argc != 3) return 2;
    report = open(argv[1], O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (report < 0) return 2;
    if (!strcmp(argv[2], "ignore")) linger("STUBBORN", 1);
    if (!strcmp(argv[2], "orphan") || !strcmp(argv[2], "tree")) {
        pid_t child = fork();
        if (child < 0) return 2;
        if (!child) {
            if (setsid() < 0) return 2;
            if (!strcmp(argv[2], "tree")) {
                pid_t grandchild = fork();
                if (grandchild < 0) return 2;
                if (!grandchild) {
                    if (setsid() < 0) return 2;
                    linger("GRANDCHILD", 1);
                }
            }
            linger("ORPHAN", 1);
        }
        ready("PARENT");
        if (!strcmp(argv[2], "orphan")) return 0;
        for (;;) pause();
    }
    linger("DIRECT", 0);
    return 0;
}
