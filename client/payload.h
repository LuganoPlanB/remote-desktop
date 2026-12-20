/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WR_PAYLOAD_H
#define WR_PAYLOAD_H
#include <stddef.h>
const unsigned char *payload_foot(size_t *size, const char **digest, const char **manifest);
int payload_unpack(unsigned char **data, size_t *size, const char **digest);
int payload_cli(int argc, char **argv);
#endif
