/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_DECODER_H
#define PLAN_B_REMOTE_DECODER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
struct decoder;
typedef void (*decoder_reply)(void *, const void *, size_t);
struct decoder *decoder_create(int width,int height,int columns,int rows,decoder_reply,void *);
bool decoder_feed(struct decoder *,const void *,size_t);
const uint8_t *decoder_pixels(const struct decoder *);
/* Last marker-committed canvas, immune to subsequent partial DCS updates. */
const uint8_t *decoder_frame_pixels(const struct decoder *);
bool decoder_local_cursor(const struct decoder *);
unsigned decoder_frame(const struct decoder *);
void decoder_destroy(struct decoder *);
#endif
