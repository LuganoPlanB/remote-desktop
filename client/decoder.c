/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* GPL-3.0-or-later: profile guard around the attributed, unmodified VT import.
 * A generic VT deliberately tolerates controls that this desktop profile must
 * reject. Validate complete packets before allowing them to mutate the VT. */
#include "decoder.h"
#include "../common/wire.h"
#include "vendor/ssh-desktop/vt/vt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct decoder {
    st_vt *vt; decoder_reply reply; void *user; uint8_t *committed;
    unsigned char *packet; size_t used,capacity,limit;
    int width,height,columns,rows;
    unsigned stage,frame,last_id,features,patches,band_count;
    struct wire_rect bands[2];
    bool local_cursor,scroll,refresh;
    bool dcs,escaped,failed;
};
static void pointer(void *data,int w,int h,int x,int y,const uint32_t *pixels) {
    (void)pixels;
    struct decoder *d=data;
    d->local_cursor=!w && !h && x==1 && !y;
}
bool decoder_local_cursor(const struct decoder *d) { return d && d->local_cursor; }
static void output(void *data,const void *bytes,size_t size) {
    struct decoder *d=data;
    /* The pinned VT rejects a lost scroll reference atomically. Keep the
     * last displayed canvas until the host sends a full replacement. */
    if (size && ((const char *)bytes)[size-1]=='x') d->refresh=true;
    if (d->reply) d->reply(d->user,bytes,size);
}
struct decoder *decoder_create(int width,int height,int columns,int rows,decoder_reply reply,void *user) {
    if (width<1 || height<1 || width>WIRE_AXIS || height>WIRE_AXIS || columns<1 || rows<1 ||
        width%columns || height%rows) return NULL;
    struct decoder *d=calloc(1,sizeof(*d)); if (!d) return NULL;
    d->width=width;d->height=height;d->columns=columns;d->rows=rows;d->reply=reply;d->user=user;
    size_t raw=(size_t)width*height*3;
    d->limit=(raw+raw/4+128)*4/3+256;
    st_sixel_config config={.rows=rows,.columns=columns,.cell_width=width/columns,.cell_height=height/rows,
        .registers=256,.max_width=width,.max_height=height};
    d->vt=st_vt_create(&config,output,d);d->committed=calloc(raw,1);
    if (!d->vt || !d->committed) { decoder_destroy(d); return NULL; }
    if (st_vt_set_pointer_handler(d->vt,pointer,d)<0) { decoder_destroy(d);return NULL; }
    st_vt_enable_xsixel_scroll(d->vt);
    st_vt_enable_rgb24(d->vt,96); st_vt_enable_xsixel_frame_acks(d->vt); st_vt_enable_sixel_plus(d->vt);
    return d;
}
static bool packet(struct decoder *d) {
    const unsigned char *p=d->packet; size_t n=d->used;
    if (d->stage<4) {
        char expected[96];
        if (d->dcs) return false;
        if (d->stage==0) strcpy(expected,"\033[=1s");
        else if (d->stage==1) strcpy(expected,"\033[c");
        else if (d->stage==2) {
            unsigned mask;
            for (mask=0;mask<=WIRE_FEATURES;mask++) {
                if ((mask&WIRE_PROFILE)!=WIRE_PROFILE) continue;
                snprintf(expected,sizeof(expected),"\033[=1;%us",mask);
                if (strlen(expected)==n && !memcmp(expected,p,n)) break;
            }
            if (mask>WIRE_FEATURES) return false;
            d->features=mask;
        } else snprintf(expected,sizeof(expected),"\033[=1;%d;%d;%d;%dt",d->width,d->height,d->columns,d->rows);
        if (strlen(expected)!=n || memcmp(expected,p,n)) return false;
        d->stage++;
    } else if ((d->features&WIRE_SCROLL) && !d->scroll) {
        if (n!=5 || memcmp(p,"\033[=1w",5)) return false;
        d->scroll=true;
    } else if ((d->features&WIRE_CURSOR) && !d->local_cursor) {
        static const char native[]="\033P=1;0;0;1;0p\033\\";
        if (n!=sizeof(native)-1 || memcmp(p,native,n)) return false;
    } else if (d->dcs) {
        struct wire_rect full={0,0,d->width,d->height};
        if (d->patches >= (d->band_count ? d->band_count : 1)) return false;
        const struct wire_rect *required=d->band_count ? &d->bands[d->patches] : (!d->frame || d->refresh) ? &full : NULL;
        if (!wire_validate_rgb(p,n,d->width,d->height,required)) return false;
        d->patches++;
    } else if (d->scroll && p[n-1]=='v') {
        if (!d->frame || d->refresh || d->patches || d->band_count) return false;
        d->band_count=wire_copy_bands(p,n,d->width,d->height,d->bands);
        if (!d->band_count) return false;
    } else {
        if (!d->patches || (d->band_count && d->patches!=d->band_count) ||
                n<5 || n>10 || memcmp(p,"\033[=",3) || p[n-1]!='n') return false;
        unsigned id=0;
        for (size_t i=3;i<n-1;i++) {
            if (p[i]<'0' || p[i]>'9') return false;
            id=id*10+p[i]-'0';
        }
        if (!id || id>WIRE_FRAME_MAX || id!=(d->last_id==WIRE_FRAME_MAX?1:d->last_id+1)) return false;
        d->last_id=id;d->refresh=false;d->patches=d->band_count=0;
    }
    if (st_vt_feed(d->vt,p,n)<0) return false;
    if (!d->refresh && !d->dcs && d->stage==4 && n>=5 && p[n-1]=='n') {
        d->frame=d->last_id;
        const uint8_t *pixels=st_vt_rgb24_pixels(d->vt);
        if (!pixels) return false;
        memcpy(d->committed,pixels,(size_t)d->width*d->height*3);
    }
    return true;
}
bool decoder_feed(struct decoder *d,const void *bytes,size_t size) {
    if (!d || d->failed) return false;
    const unsigned char *p=bytes;
    for (size_t i=0;i<size;i++) {
        unsigned char ch=p[i];
        if (ch==0x18 || ch==0x1a) {
            if (d->scroll && (d->patches || d->band_count)) goto fail;
            d->used=0;d->dcs=false;d->escaped=false;d->patches=0;
            continue;
        }
        if (!d->used && ch!=27) goto fail;
        if (d->used==d->capacity) {
            size_t capacity=d->capacity?d->capacity*2:128;
            if (capacity>d->limit) capacity=d->limit;
            if (capacity<=d->capacity) goto fail;
            unsigned char *next=realloc(d->packet,capacity);
            if (!next) goto fail;
            d->packet=next; d->capacity=capacity;
        }
        d->packet[d->used++]=ch;
        if (d->used==2) {
            if (ch!='[' && ch!='P') goto fail;
            d->dcs=ch=='P';
        }
        bool complete=false;
        if (d->used>2 && d->dcs) {
            if (d->escaped) { if (ch!='\\') goto fail; complete=true; }
            d->escaped=ch==27;
        } else if (d->used>2 && ch>=0x40 && ch<=0x7e) complete=true;
        if (!d->dcs && d->used>96) goto fail;
        if (complete) {
            if (!packet(d)) goto fail;
            d->used=0;d->dcs=false;d->escaped=false;
        }
    }
    return true;
fail:
    d->failed=true; return false;
}
const uint8_t *decoder_pixels(const struct decoder *d) { return d?st_vt_rgb24_pixels(d->vt):NULL; }
const uint8_t *decoder_frame_pixels(const struct decoder *d) { return d?d->committed:NULL; }
unsigned decoder_frame(const struct decoder *d) { return d?d->frame:0; }
void decoder_destroy(struct decoder *d) { if (d) { st_vt_destroy(d->vt);free(d->committed);free(d->packet);free(d); } }
