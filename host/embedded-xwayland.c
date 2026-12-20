/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "embedded-xwayland.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include <xwayland-payload.h>

#ifndef MFD_EXEC
#define MFD_EXEC 0x0010U
#endif

const char *embedded_xwayland_version(void) {
    return XWAYLAND_VERSION;
}

int embedded_xwayland_open(char **path) {
    *path = NULL;
    if (access("/proc/self/fd", X_OK) < 0) return -1;

    /* wlroots forks before execvp. The child can open this path until
     * exec, then CLOEXEC drops its copy. Keep the parent fd for restarts. */
    unsigned flags = MFD_CLOEXEC | MFD_ALLOW_SEALING;
    int fd = memfd_create("Xwayland", flags | MFD_EXEC);
    if (fd < 0 && errno == EINVAL) /* kernels before MFD_EXEC */
        fd = memfd_create("Xwayland", flags);
    if (fd < 0) return -1;

    if (ftruncate(fd, XWAYLAND_SIZE) < 0) goto fail;
    unsigned char *data = mmap(NULL, XWAYLAND_SIZE, PROT_READ | PROT_WRITE,
                               MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) goto fail;
    uLongf size = XWAYLAND_SIZE;
    int result = uncompress(data, &size, xwayland_z, sizeof(xwayland_z));
    if (munmap(data, XWAYLAND_SIZE) < 0) goto fail;
    if (result != Z_OK || size != XWAYLAND_SIZE) {
        errno = EIO;
        goto fail;
    }
    int seals = F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_WRITE | F_SEAL_SEAL;
    if (fchmod(fd, 0500) < 0 || fcntl(fd, F_ADD_SEALS, seals) < 0) goto fail;
    char *name;
    if (asprintf(&name, "/proc/self/fd/%d", fd) < 0) goto fail;
    if (access(name, X_OK) < 0) {
        free(name);
        goto fail;
    }
    *path = name;
    return fd;
fail:
    close(fd);
    return -1;
}
