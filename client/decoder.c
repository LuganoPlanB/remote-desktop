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
    unsigned stage,frame;
    bool dcs,escaped,decoded,failed;
};
static void output(void *data,const void *bytes,size_t size) {
    struct decoder *d=data;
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
    st_vt_enable_rgb24(d->vt,96); st_vt_enable_xsixel_frame_acks(d->vt); st_vt_enable_sixel_plus(d->vt);
    return d;
}
static bool packet(struct decoder *d) {
    const unsigned char *p=d->packet; size_t n=d->used;
    if (d->dcs) {
        if (d->stage!=4 || d->decoded || !wire_validate_rgb(p,n,d->width,d->height,!d->frame)) return false;
        d->decoded=true;
    } else if (d->stage<4) {
        char expected[96];
        if (d->stage==0) strcpy(expected,"\033[=1s");
        else if (d->stage==1) strcpy(expected,"\033[c");
        else if (d->stage==2) strcpy(expected,"\033[=1;5s");
        else snprintf(expected,sizeof(expected),"\033[=1;%d;%d;%d;%dt",d->width,d->height,d->columns,d->rows);
        if (strlen(expected)!=n || memcmp(expected,p,n)) return false;
        d->stage++;
    } else {
        if (!d->decoded || n<5 || n>10 || memcmp(p,"\033[=",3) || p[n-1]!='n') return false;
        unsigned id=0;
        for (size_t i=3;i<n-1;i++) {
            if (p[i]<'0' || p[i]>'9') return false;
            id=id*10+p[i]-'0';
        }
        if (!id || id>WIRE_FRAME_MAX || id!=(d->frame==WIRE_FRAME_MAX?1:d->frame+1)) return false;
        d->frame=id; d->decoded=false;
    }
    if (st_vt_feed(d->vt,p,n)<0) return false;
    if (!d->dcs && d->stage==4 && n>=5 && p[n-1]=='n') {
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
            d->used=0;d->dcs=false;d->escaped=false;d->decoded=false;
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
