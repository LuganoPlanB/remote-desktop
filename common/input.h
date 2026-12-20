/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WR_INPUT_H
#define WR_INPUT_H
/* WR_INPUT body: three big-endian u32 words, exactly 12 bytes.
 * Wheel value is signed two's-complement 1/120 detents, bounded +/-12000. */
enum { WR_KEY=1, WR_MOTION=2, WR_BUTTON=3, WR_WHEEL=4, WR_RESET=5,
       WR_KEYS_MAX=32 };
#endif
