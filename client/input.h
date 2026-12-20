/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WR_CLIENT_INPUT_H
#define WR_CLIENT_INPUT_H
#include "frontend.h"
typedef void (*input_send)(void *,unsigned,unsigned,unsigned);
struct input_state { bool keys[SDL_SCANCODE_COUNT],buttons[8]; unsigned held; };
void input_event(struct input_state *,struct frontend *,const SDL_Event *,bool local,input_send,void *);
#endif
