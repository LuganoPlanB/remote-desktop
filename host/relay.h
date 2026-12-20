/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_RELAY_H
#define PLAN_B_REMOTE_RELAY_H
int relay_greeting(int fd, char line[160], long long deadline);
int relay_main(int argc, char **argv);
#endif
