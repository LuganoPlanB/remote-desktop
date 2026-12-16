/* SIXEL+ v1 profile 5, independently implemented from the XLibre specification.
 * Wire reference: XLibre xserver 6df6e91a494b561a144e29b0623753ee1eb1a9b4,
 * hw/xsixel/SIXEL-PLUS.md (Dyne.org, X11 OR MIT OR AGPL-3.0-or-later).
 * No source text is imported from that implementation. */
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
static const char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static bool number(const unsigned char **p, const unsigned char *end, unsigned *n) {
    unsigned value=0, digits=0;
    while (*p<end && **p>='0' && **p<='9') {
        if (++digits>10 || value>(UINT32_MAX-(unsigned)(**p-'0'))/10) return false;
        value=value*10+*(*p)++-'0';
    }
    *n=value; return digits>0;
}
static bool server_reply(struct wire_server *s) {
    const unsigned char *p=(unsigned char *)s->reply, *end=p+s->used;
    if (end-p<4 || *p++!=27 || *p++!='[') return false;
    if (s->stage==0) {
        unsigned version,offer,dpi;
        if (*p++!='=' || !number(&p,end,&version) || p==end || *p++!=';') return false;
        const unsigned char *mask_start=p;
        if (!number(&p,end,&offer) || p-mask_start>5 || p==end || *p++!=';') return false;
        const unsigned char *dpi_start=p;
        if (!number(&p,end,&dpi) || p-dpi_start>5 ||
            p+1!=end || *p!='s' || version!=1 || offer>99999 || dpi<48 || dpi>768 ||
            (offer&WIRE_PROFILE)!=WIRE_PROFILE) return false;
        s->stage=1; return true;
    }
    if (s->stage==1) {
        unsigned terminal,option; bool sixel=false;
        if (*p++!='?' || !number(&p,end,&terminal) || terminal==1) return false;
        while (p<end && *p==';') {
            p++; if (!number(&p,end,&option)) return false;
            if (option==4) sixel=true;
        }
        if (p+1!=end || *p!='c' || !sixel) return false;
        s->stage=2; return true;
    }
    unsigned id;
    if (*p++!='=') return false;
    const unsigned char *id_start=p;
    if (!number(&p,end,&id) || p-id_start>6 || p+1!=end || *p!='n' || !id || id>WIRE_FRAME_MAX) return false;
    /* A foreign/stale ACK has no effect; the next child adds stall accounting. */
    if (id==s->frame) s->ack=id;
    return true;
}
bool wire_server_feed(struct wire_server *s, const void *bytes, size_t size) {
    const unsigned char *p=bytes;
    for (size_t i=0;i<size;i++) {
        unsigned char ch=p[i];
        if (s->used>=sizeof(s->reply)) return false;
        s->reply[s->used++]=(char)ch;
        if (s->used>=3 && ch>=0x40 && ch<=0x7e) {
            if (!server_reply(s)) return false;
            s->used=0;
        } else if (ch<0x20 && !(s->used==1 && ch==27)) return false;
    }
    return true;
}
bool wire_encode(struct wire_bytes *out, const uint8_t *rgb, int width, int height,
        int x, int y, int w, int h, unsigned id) {
    *out=(struct wire_bytes){0};
    if (!rgb || width<1 || height<1 || width>WIRE_AXIS || height>WIRE_AXIS ||
        x<0 || y<0 || w<1 || h<1 || w>width || h>height || x>width-w || y>height-h ||
        !id || id>WIRE_FRAME_MAX) return false;
    size_t raw=(size_t)w*h*3;
    unsigned char *packed=malloc(raw);
    uLongf compressed=compressBound(raw);
    unsigned char *z=malloc(compressed);
    if (!packed || !z) { free(packed); free(z); return false; }
    for (int row=0;row<h;row++) memcpy(packed+(size_t)row*w*3,
        rgb+((size_t)(y+row)*width+x)*3,(size_t)w*3);
    bool ok=compress2(z,&compressed,packed,raw,Z_BEST_SPEED)==Z_OK && compressed<=raw+raw/4+128;
    free(packed);
    if (!ok) { free(z); return false; }
    size_t capacity=(size_t)compressed*4/3+160;
    unsigned char *data=malloc(capacity);
    if (!data) { free(z); return false; }
    int prefix=snprintf((char *)data,capacity,"\033P=1;%d;%d;%d;%d;%lur",x,y,w,h,(unsigned long)compressed);
    size_t used=(size_t)prefix; unsigned bits=0,count=0;
    for (size_t i=0;i<compressed;i++) {
        bits=(bits<<8)|z[i]; count+=8;
        while (count>=6) { count-=6; data[used++]=alphabet[(bits>>count)&63]; }
    }
    if (count) data[used++]=alphabet[(bits<<(6-count))&63];
    free(z);
    int tail=snprintf((char *)data+used,capacity-used,"\033\\\033[=%un",id);
    out->data=data; out->size=used+(size_t)tail; return true;
}
bool wire_validate_rgb(const unsigned char *data, size_t size, int width, int height, bool full) {
    const unsigned char *p=data,*end=data+size;
    unsigned values[6];
    if (width<1 || height<1 || width>WIRE_AXIS || height>WIRE_AXIS || size<8 ||
        *p++!=27 || *p++!='P' || *p++!='=') return false;
    for (unsigned i=0;i<6;i++) {
        if (!number(&p,end,&values[i]) || p==end || *p++!=(i==5?'r':';')) return false;
    }
    unsigned x=values[1],y=values[2],w=values[3],h=values[4],compressed=values[5];
    if (values[0]!=1 || !w || !h || w>(unsigned)width || h>(unsigned)height ||
        x>(unsigned)width-w || y>(unsigned)height-h || !compressed ||
        (full && (x || y || w!=(unsigned)width || h!=(unsigned)height))) return false;
    size_t raw=(size_t)w*h*3, encoded=((size_t)compressed*4+2)/3;
    if (compressed>raw+raw/4+128 || (size_t)(end-p)!=encoded+2 || end[-2]!=27 || end[-1]!='\\') return false;
    unsigned char *z=malloc(compressed),*pixels=malloc(raw);
    if (!z || !pixels) { free(z); free(pixels); return false; }
    unsigned bits=0,count=0; size_t used=0; bool ok=true;
    for (size_t i=0;i<encoded;i++) {
        const char *digit=p[i]?strchr(alphabet,p[i]):NULL;
        if (!digit || used>=compressed) { ok=false; break; }
        bits=(bits<<6)|(unsigned)(digit-alphabet); count+=6;
        if (count>=8) { count-=8; z[used++]=(unsigned char)(bits>>count); bits&=(1u<<count)-1; }
    }
    if (used!=compressed || bits) ok=false;
    if (ok) {
        z_stream stream={.next_in=z,.avail_in=compressed,.next_out=pixels,.avail_out=(uInt)raw};
        ok=inflateInit(&stream)==Z_OK;
        if (ok) { ok=inflate(&stream,Z_FINISH)==Z_STREAM_END && stream.total_in==compressed && stream.total_out==raw; inflateEnd(&stream); }
    }
    free(z); free(pixels); return ok;
}
