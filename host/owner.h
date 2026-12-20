/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_OWNER_H
#define PLAN_B_REMOTE_OWNER_H
#include <stdint.h>
int owner_main(int argc, char **argv);
int owner_ensure(int argc, char **argv);
/* Non-creating discovery: connected fd, or a negative protocol exit code. */
int owner_socket(void);
int owner_wait_stopped(const unsigned char generation[16]);
#endif
