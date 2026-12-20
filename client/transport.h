/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WR_TRANSPORT_H
#define WR_TRANSPORT_H
#include <stdbool.h>
#include <stddef.h>

#ifdef _WIN32
wchar_t *windows_string(const char *text);
#endif
struct transport;
int client_main(int argc, char **argv);
int run_command(const char *relay, const char *config, const char *target,
                const char *verb, int argc, char **argv);
int viewer(struct transport *transport, bool remote);
bool transport_interrupted(void);
bool transport_exited(struct transport *transport, int *status);
/* Each step services both directions without blocking the SDL loop.
 * Return received byte count, or -1 for a transport error. */
int transport_step(struct transport *transport, unsigned char *queue, size_t *used,
                   unsigned char *bytes, size_t capacity, bool *eof);
#endif
