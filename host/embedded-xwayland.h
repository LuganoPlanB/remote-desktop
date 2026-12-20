/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WR_EMBEDDED_XWAYLAND_H
#define WR_EMBEDDED_XWAYLAND_H

const char *embedded_xwayland_version(void);
/* Returns an owned descriptor and sets *path to a malloc'd exec path. */
int embedded_xwayland_open(char **path);

#endif
