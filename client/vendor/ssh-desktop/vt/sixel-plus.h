/*
 * Copyright (C) 2026-2027 Dyne.org foundation
 * Designed, written and maintained by Denis Roio <jaromil@dyne.org>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <stddef.h>

/* SIXEL+ v1 wire limits and negotiated feature bits. */
enum {
    XSIXEL_RGB_LIMIT = 4096,
    SIXEL_PLUS_RGB = 1u << 0,
    SIXEL_PLUS_SCROLL = 1u << 1,
    SIXEL_PLUS_ACKS = 1u << 2,
    SIXEL_PLUS_CURSOR = 1u << 3,
    SIXEL_PLUS_RESIZE = 1u << 4,
    SIXEL_PLUS_ALL = (1u << 5) - 1
};

static inline size_t xsixel_rgb24_compressed_limit(size_t raw_bytes)
{
    return raw_bytes + raw_bytes / 4 + 128;
}
