/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Native integration fixture; not included in the static host. */
#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 2 || !freopen(argv[1], "w", stdout)) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("ENV display=%s wayland=%s authority=%s\n", getenv("DISPLAY") ? getenv("DISPLAY") : "unset",
        getenv("WAYLAND_DISPLAY") ? getenv("WAYLAND_DISPLAY") : "unset",
        getenv("XAUTHORITY") ? getenv("XAUTHORITY") : "unset");
    Display *d = XOpenDisplay(NULL);
    if (!d) { puts("NO_DISPLAY"); return 1; }
    Window root = DefaultRootWindow(d);
    Window w = XCreateSimpleWindow(d, root, 40, 50, 160, 100, 0, 0, 0xcc2200);
    XStoreName(d, w, "X11 fixture");
    Atom close = XInternAtom(d, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(d, w, &close, 1);
    XSelectInput(d, w, ExposureMask | KeyPressMask | KeyReleaseMask | ButtonPressMask |
        ButtonReleaseMask | StructureNotifyMask | FocusChangeMask | PointerMotionMask);
    XMapWindow(d, w); XFlush(d);
    Window popup = None;
    for (;;) {
        XEvent e; XNextEvent(d, &e);
        if (e.type == Expose) { puts("PAINT"); }
        if (e.type == FocusIn) puts("FOCUS");
        if (e.type == ConfigureNotify) printf("CONFIGURE %d,%d %dx%d\n",e.xconfigure.x,e.xconfigure.y,e.xconfigure.width,e.xconfigure.height);
        if (e.type == KeyPress || e.type == KeyRelease) {
            printf("KEY %u %d\n",e.xkey.keycode,e.type==KeyPress);
            if (e.type == KeyPress && e.xkey.keycode == 33) { /* p */
                if (popup) { XDestroyWindow(d,popup);popup=None; }
                else {
                    XWindowAttributes a; XGetWindowAttributes(d,w,&a);
                    XSetWindowAttributes attrs = {.override_redirect=True,.background_pixel=0xeecc00};
                    popup=XCreateWindow(d,root,a.x+20,a.y+20,40,24,0,CopyFromParent,InputOutput,
                        CopyFromParent,CWOverrideRedirect|CWBackPixel,&attrs);
                    Atom kind=XInternAtom(d,"_NET_WM_WINDOW_TYPE_TOOLTIP",False);
                    XChangeProperty(d,popup,XInternAtom(d,"_NET_WM_WINDOW_TYPE",False),XA_ATOM,32,PropModeReplace,(unsigned char *)&kind,1);
                    XSetTransientForHint(d,popup,w); XMapRaised(d,popup);
                }
                XFlush(d); puts("POPUP");
            }
        }
        if (e.type == ButtonPress) {
            printf("BUTTON %u\n",e.xbutton.button);
            if (e.xbutton.button == 1) {
                XEvent request = {0}; request.xclient.type=ClientMessage;request.xclient.window=w;
                request.xclient.message_type=XInternAtom(d,"_NET_WM_MOVERESIZE",False);
                request.xclient.format=32;request.xclient.data.l[0]=e.xbutton.x_root;
                request.xclient.data.l[1]=e.xbutton.y_root;
                request.xclient.data.l[2]=e.xbutton.x>130 ? 4 : 8; /* SE resize or move */
                request.xclient.data.l[3]=1;
                XUngrabPointer(d,CurrentTime);
                XSendEvent(d,root,False,SubstructureRedirectMask|SubstructureNotifyMask,&request);
                XFlush(d);
            }
        }
        if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == close) {
            puts("CLOSE"); XDestroyWindow(d,w);XCloseDisplay(d);return 0;
        }
    }
}
