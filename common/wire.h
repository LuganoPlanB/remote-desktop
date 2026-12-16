#ifndef WAYREMOTE_WIRE_H
#define WAYREMOTE_WIRE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
enum { WIRE_AXIS = 4096, WIRE_FRAME_MAX = 999999, WIRE_PROFILE = 5 };
struct wire_bytes { unsigned char *data; size_t size; };
struct wire_server { unsigned stage, frame, ack; char reply[96]; size_t used; };
/* stage 0: offer, 1: DA1, 2: selected. All replies are exact 7-bit CSI. */
bool wire_server_feed(struct wire_server *, const void *, size_t);
bool wire_encode(struct wire_bytes *, const uint8_t *rgb, int width, int height,
    int x, int y, int w, int h, unsigned id);
bool wire_validate_rgb(const unsigned char *, size_t, int width, int height,
    bool require_full);
#endif
