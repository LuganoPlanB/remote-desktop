/*
 * Copyright (C) 2026-2027 Dyne.org foundation
 * Designed, written and maintained by Denis Roio <jaromil@dyne.org>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Adapted from graphics.c,v 1.142, xterm snapshot
 * 5c75ead9a75d4b2e666ca06fa94503b5766ed93f. See docs/decoder-provenance.md.
 */
/*
 * Copyright 2013-2025,2026 by Thomas E. Dickey
 * Copyright 2013-2022,2023 by Ross Combs
 *
 *                         All Rights Reserved
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE ABOVE LISTED COPYRIGHT HOLDER(S) BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * Except as contained in this notice, the name(s) of the above copyright
 * holders shall not be used in advertising or otherwise to promote the
 * sale, use or other dealings in this Software without prior written
 * authorization.
 */
#include "palette.h"
#include <string.h>

void st_sixel_default_palette(uint8_t palette[1024][3])
{
    static const uint8_t defaults[16][3] = {
        {0,0,0}, {20,20,80}, {80,13,13}, {20,80,20},
        {80,20,80}, {20,80,80}, {80,80,20}, {53,53,53},
        {26,26,26}, {33,33,60}, {60,26,26}, {33,60,33},
        {60,33,60}, {33,60,60}, {60,60,33}, {80,80,80}
    };
    memset(palette, 0, 1024 * 3);
    memcpy(palette, defaults, sizeof(defaults));
}

void st_sixel_hls(int h, int l, int s, uint8_t rgb[3])
{
    const double lv = l / 100.0, sv = s / 100.0;
    double c, x, m, c2, r1, g1, b1;
    int hs;
    if (s == 0) {
        rgb[0] = rgb[1] = rgb[2] = (uint8_t)l;
        return;
    }
    h -= 120;
    while (h < 0) h += 360;
    while (h >= 360) h -= 360;
    hs = (h % 120) - 60;
    if (hs < 0) hs = -hs;
    c2 = 2.0 * lv - 1.0;
    if (c2 < 0.0) c2 = -c2;
    c = (1.0 - c2) * sv;
    x = (60 - hs) / 60.0 * c;
    m = lv - 0.5 * c;
    switch (h / 60) {
    case 0: r1 = c;   g1 = x;   b1 = 0.0; break;
    case 1: r1 = x;   g1 = c;   b1 = 0.0; break;
    case 2: r1 = 0.0; g1 = c;   b1 = x;   break;
    case 3: r1 = 0.0; g1 = x;   b1 = c;   break;
    case 4: r1 = x;   g1 = 0.0; b1 = c;   break;
    default:r1 = c;   g1 = 0.0; b1 = x;   break;
    }
    rgb[0] = (uint8_t)((r1 + m) * 100.0 + 0.5);
    rgb[1] = (uint8_t)((g1 + m) * 100.0 + 0.5);
    rgb[2] = (uint8_t)((b1 + m) * 100.0 + 0.5);
}
