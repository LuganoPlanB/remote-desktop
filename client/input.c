/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* GPL-3.0-or-later. Explicit USB HID (SDL physical) -> Linux evdev map.
 * Unlisted physical keys are unsupported and never converted arithmetically. */
#include "input.h"
#include "../common/input.h"
#include <math.h>
#include <string.h>
static const unsigned short evdev[SDL_SCANCODE_COUNT]={
 [SDL_SCANCODE_A]=30,[SDL_SCANCODE_B]=48,[SDL_SCANCODE_C]=46,[SDL_SCANCODE_D]=32,
 [SDL_SCANCODE_E]=18,[SDL_SCANCODE_F]=33,[SDL_SCANCODE_G]=34,[SDL_SCANCODE_H]=35,
 [SDL_SCANCODE_I]=23,[SDL_SCANCODE_J]=36,[SDL_SCANCODE_K]=37,[SDL_SCANCODE_L]=38,
 [SDL_SCANCODE_M]=50,[SDL_SCANCODE_N]=49,[SDL_SCANCODE_O]=24,[SDL_SCANCODE_P]=25,
 [SDL_SCANCODE_Q]=16,[SDL_SCANCODE_R]=19,[SDL_SCANCODE_S]=31,[SDL_SCANCODE_T]=20,
 [SDL_SCANCODE_U]=22,[SDL_SCANCODE_V]=47,[SDL_SCANCODE_W]=17,[SDL_SCANCODE_X]=45,
 [SDL_SCANCODE_Y]=21,[SDL_SCANCODE_Z]=44,
 [SDL_SCANCODE_1]=2,[SDL_SCANCODE_2]=3,[SDL_SCANCODE_3]=4,[SDL_SCANCODE_4]=5,
 [SDL_SCANCODE_5]=6,[SDL_SCANCODE_6]=7,[SDL_SCANCODE_7]=8,[SDL_SCANCODE_8]=9,
 [SDL_SCANCODE_9]=10,[SDL_SCANCODE_0]=11,[SDL_SCANCODE_RETURN]=28,[SDL_SCANCODE_ESCAPE]=1,
 [SDL_SCANCODE_BACKSPACE]=14,[SDL_SCANCODE_TAB]=15,[SDL_SCANCODE_SPACE]=57,
 [SDL_SCANCODE_MINUS]=12,[SDL_SCANCODE_EQUALS]=13,[SDL_SCANCODE_LEFTBRACKET]=26,
 [SDL_SCANCODE_RIGHTBRACKET]=27,[SDL_SCANCODE_BACKSLASH]=43,[SDL_SCANCODE_SEMICOLON]=39,
 [SDL_SCANCODE_APOSTROPHE]=40,[SDL_SCANCODE_GRAVE]=41,[SDL_SCANCODE_COMMA]=51,
 [SDL_SCANCODE_PERIOD]=52,[SDL_SCANCODE_SLASH]=53,[SDL_SCANCODE_CAPSLOCK]=58,
 [SDL_SCANCODE_F1]=59,[SDL_SCANCODE_F2]=60,[SDL_SCANCODE_F3]=61,[SDL_SCANCODE_F4]=62,
 [SDL_SCANCODE_F5]=63,[SDL_SCANCODE_F6]=64,[SDL_SCANCODE_F7]=65,[SDL_SCANCODE_F8]=66,
 [SDL_SCANCODE_F9]=67,[SDL_SCANCODE_F10]=68,[SDL_SCANCODE_F11]=87,[SDL_SCANCODE_F12]=88,
 [SDL_SCANCODE_PRINTSCREEN]=99,[SDL_SCANCODE_SCROLLLOCK]=70,[SDL_SCANCODE_PAUSE]=119,
 [SDL_SCANCODE_INSERT]=110,[SDL_SCANCODE_HOME]=102,[SDL_SCANCODE_PAGEUP]=104,
 [SDL_SCANCODE_DELETE]=111,[SDL_SCANCODE_END]=107,[SDL_SCANCODE_PAGEDOWN]=109,
 [SDL_SCANCODE_RIGHT]=106,[SDL_SCANCODE_LEFT]=105,[SDL_SCANCODE_DOWN]=108,[SDL_SCANCODE_UP]=103,
 [SDL_SCANCODE_NUMLOCKCLEAR]=69,[SDL_SCANCODE_KP_DIVIDE]=98,[SDL_SCANCODE_KP_MULTIPLY]=55,
 [SDL_SCANCODE_KP_MINUS]=74,[SDL_SCANCODE_KP_PLUS]=78,[SDL_SCANCODE_KP_ENTER]=96,
 [SDL_SCANCODE_KP_1]=79,[SDL_SCANCODE_KP_2]=80,[SDL_SCANCODE_KP_3]=81,
 [SDL_SCANCODE_KP_4]=75,[SDL_SCANCODE_KP_5]=76,[SDL_SCANCODE_KP_6]=77,
 [SDL_SCANCODE_KP_7]=71,[SDL_SCANCODE_KP_8]=72,[SDL_SCANCODE_KP_9]=73,
 [SDL_SCANCODE_KP_0]=82,[SDL_SCANCODE_KP_PERIOD]=83,
 [SDL_SCANCODE_LCTRL]=29,[SDL_SCANCODE_LSHIFT]=42,[SDL_SCANCODE_LALT]=56,[SDL_SCANCODE_LGUI]=125,
 [SDL_SCANCODE_RCTRL]=97,[SDL_SCANCODE_RSHIFT]=54,[SDL_SCANCODE_RALT]=100,[SDL_SCANCODE_RGUI]=126,
 [SDL_SCANCODE_APPLICATION]=127
};
static unsigned button(unsigned sdl) {
    switch(sdl) {case SDL_BUTTON_LEFT:return 272;case SDL_BUTTON_RIGHT:return 273;
    case SDL_BUTTON_MIDDLE:return 274;case SDL_BUTTON_X1:return 275;case SDL_BUTTON_X2:return 276;default:return 0;}
}
void input_event(struct input_state *s,struct frontend *f,const SDL_Event *e,bool local,input_send send,void *user) {
    if (local || e->type==SDL_EVENT_WINDOW_FOCUS_LOST || e->type==SDL_EVENT_WINDOW_MINIMIZED) {
        memset(s,0,sizeof(*s));send(user,WR_RESET,0,0);return;
    }
    if (e->type==SDL_EVENT_KEY_DOWN || e->type==SDL_EVENT_KEY_UP) {
        unsigned code=e->key.scancode;bool down=e->type==SDL_EVENT_KEY_DOWN;
        if (code>=SDL_SCANCODE_COUNT || !evdev[code] || e->key.repeat || s->keys[code]==down || (down && s->held>=WR_KEYS_MAX)) return;
        s->keys[code]=down;if(down)s->held++;else s->held--;
        send(user,WR_KEY,evdev[code],down);return;
    }
    unsigned x,y;
    if(e->type==SDL_EVENT_MOUSE_MOTION) {
        if(frontend_point(f,e->motion.x,e->motion.y,&x,&y))send(user,WR_MOTION,x,y);
    } else if(e->type==SDL_EVENT_MOUSE_BUTTON_DOWN || e->type==SDL_EVENT_MOUSE_BUTTON_UP) {
        unsigned b=button(e->button.button);bool down=e->type==SDL_EVENT_MOUSE_BUTTON_DOWN;
        if(!b || s->buttons[b-272]==down)return;
        bool inside=frontend_point(f,e->button.x,e->button.y,&x,&y);
        if(down && !inside)return;
        if(inside)send(user,WR_MOTION,x,y);
        s->buttons[b-272]=down;send(user,WR_BUTTON,b,down);
    } else if(e->type==SDL_EVENT_MOUSE_WHEEL) {
        if(!frontend_point(f,e->wheel.mouse_x,e->wheel.mouse_y,&x,&y))return;
        send(user,WR_MOTION,x,y);
        float values[2]={-e->wheel.y,e->wheel.x};
        for(unsigned axis=0;axis<2;axis++) {
            float value=values[axis]*120;
            if(e->wheel.direction==SDL_MOUSEWHEEL_FLIPPED)value=-value;
            if(!isfinite(value) || value==0)continue;
            if(value>12000)value=12000;
            if(value< -12000)value=-12000;
            send(user,WR_WHEEL,axis,(unsigned)(int)value);
        }
    }
}
