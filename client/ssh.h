/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WR_SSH_H
#define WR_SSH_H
#include <stdbool.h>
#include <stddef.h>

struct ssh_io;
int ssh_transfer(struct ssh_io *io, void *data, size_t size, bool writing, long long deadline);
int ssh_setup(struct ssh_io *io, const char *verb, int count, char **app, long long deadline);
const char *ssh_command(void);
#ifndef _WIN32
#include <sys/types.h>
int transport_pipe(int ends[2]);
void transport_child(pid_t parent);
int ssh_relay(int argc, char **argv);
#endif
#endif
