/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PLAN_B_REMOTE_PROTOCOL_H
#define PLAN_B_REMOTE_PROTOCOL_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
/* Opt-in process exit for an injected viewer transport. This is not a wire
 * status. Ordinary success/EOF cannot establish that QUIT completed. */
enum { WR_STOP_CONFIRMED_EXIT = 9 };
enum { WR_HEADER = 48, WR_MAX_BODY = 65536, WR_MAX_ARGC = 64,
    WR_REPLY = 0x8000, WR_HELLO = 1, WR_NEGOTIATE = 2, WR_PING = 3,
    WR_EXEC = 4, WR_STOP = 5, WR_DETACH = 6, WR_INPUT = 7, WR_QUIT = 8,
    WR_VT_REPLY = 9, WR_GRAPHICS = 10,
    WR_TEST = 11, /* Only admitted by explicit PLAN_B_REMOTE_TESTING=1 fixtures. */
    WR_OK = 0, WR_ERROR = 1, WR_USAGE = 2, WR_ABSENT = 3, WR_BUSY = 4,
    WR_STALE = 5, WR_PROTOCOL = 6, WR_TIMEOUT = 7, WR_INTERRUPTED = 8,
    WR_STARTING = 1, WR_DETACHED = 2, WR_ATTACHED = 3, WR_STOPPING = 4 };
static inline uint32_t wr_get(const unsigned char *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static inline void wr_put(unsigned char *p, uint32_t n) {
    p[0] = (unsigned char)(n >> 24); p[1] = (unsigned char)(n >> 16);
    p[2] = (unsigned char)(n >> 8); p[3] = (unsigned char)n;
}
static inline unsigned wr_type(const unsigned char *p) { return (unsigned)p[4] << 8 | p[5]; }
static inline bool wr_valid(const unsigned char *p) {
    return !memcmp(p, "WR01", 4) && !p[6] && !p[7] && !wr_get(p + 12) && wr_get(p + 8) <= WR_MAX_BODY;
}
static inline void wr_header(unsigned char *p, unsigned type, unsigned size,
        const unsigned char instance[16], const unsigned char lease[16]) {
    memset(p, 0, WR_HEADER); memcpy(p, "WR01", 4);
    p[4] = (unsigned char)(type >> 8); p[5] = (unsigned char)type; wr_put(p + 8, size);
    if (instance) memcpy(p + 16, instance, 16);
    if (lease) memcpy(p + 32, lease, 16);
}
static inline void wr_hex(char text[33], const unsigned char bytes[16]) {
    const char *digits = "0123456789abcdef";
    for (unsigned i = 0; i < 16; i++) { text[i * 2] = digits[bytes[i] >> 4]; text[i * 2 + 1] = digits[bytes[i] & 15]; }
    text[32] = 0;
}
static inline bool wr_unhex(unsigned char bytes[16], const char *text) {
    const char *digits = "0123456789abcdef";
    for (unsigned i = 0; i < 16; i++) {
        unsigned value = 0;
        for (unsigned j = 0; j < 2; j++) {
            const char *digit = strchr(digits, text[i * 2 + j]);
            if (!text[i * 2 + j] || !digit) return false;
            value = value * 16 + (unsigned)(digit - digits);
        }
        bytes[i] = (unsigned char)value;
    }
    return text[32] == 0;
}
#endif
