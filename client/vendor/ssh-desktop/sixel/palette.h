/*
 * Copyright (C) 2026-2027 Dyne.org foundation
 * Designed, written and maintained by Denis Roio <jaromil@dyne.org>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef SIXEL_TERM_PALETTE_H
#define SIXEL_TERM_PALETTE_H
#include <stdint.h>
void st_sixel_default_palette(uint8_t palette[1024][3]);
void st_sixel_hls(int h, int l, int s, uint8_t rgb[3]);
#endif
