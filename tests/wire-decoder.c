/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Reference mode feeds the pinned VT directly without the production guard. */
#include "../client/decoder.h"
#include "vt/vt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct output { FILE *replies; st_vt *vt; struct decoder *decoder; const char *path; size_t bytes; };
static void pointer(void *data,int w,int h,int x,int y,const uint32_t *pixels) {
    (void)data;(void)pixels;
    if (w || h || x!=1 || y) exit(3);
}
static void save(const char *path,const uint8_t *pixels,size_t bytes) {
    if (!pixels) return;
    FILE *file=fopen(path,"wb");if (!file) exit(3);
    if (fwrite(pixels,bytes,1,file)!=1 || fclose(file)) exit(3);
}
static void reply(void *data,const void *bytes,size_t size) {
    struct output *out=data;
    if (fwrite(bytes,size,1,out->replies)!=1) exit(3);
    char text[96];
    if (size>=sizeof(text)) exit(3);
    memcpy(text,bytes,size);text[size]=0;
    unsigned id;int consumed=0;
    if (sscanf(text,"\033[=%un%n",&id,&consumed)==1 && consumed==(int)size) {
        char path[4096];snprintf(path,sizeof(path),"%s.frame%u.rgb",out->path,id);
        save(path,out->vt?st_vt_rgb24_pixels(out->vt):decoder_pixels(out->decoder),out->bytes);
    }
}
int main(int argc,char **argv) {
    if (argc!=8) return 2;
    int width=atoi(argv[2]),height=atoi(argv[3]),columns=atoi(argv[4]),rows=atoi(argv[5]);
    if (width<1 || height<1 || width>4096 || height>4096 || columns<1 || rows<1 || width%columns || height%rows) return 2;
    struct output out={.path=argv[6],.bytes=(size_t)width*height*3};
    out.replies=fopen(argv[7],"wb");if (!out.replies) return 3;
    bool reference=!strcmp(argv[1],"reference");
    if (reference) {
        st_sixel_config config={.rows=rows,.columns=columns,.cell_width=width/columns,.cell_height=height/rows,
            .registers=256,.max_width=width,.max_height=height};
        out.vt=st_vt_create(&config,reply,&out);
        if (!out.vt) return 3;
        if (st_vt_set_pointer_handler(out.vt,pointer,NULL)<0) return 3;
        st_vt_enable_xsixel_scroll(out.vt);
        st_vt_enable_rgb24(out.vt,96);st_vt_enable_xsixel_frame_acks(out.vt);st_vt_enable_sixel_plus(out.vt);
    } else { out.decoder=decoder_create(width,height,columns,rows,reply,&out);if (!out.decoder) return 3; }
    unsigned char byte;bool ok=true;
    while (fread(&byte,1,1,stdin)==1) {
        if (reference) ok=st_vt_feed(out.vt,&byte,1)>=0;
        else ok=decoder_feed(out.decoder,&byte,1);
        if (!ok) break;
    }
    save(out.path,reference?st_vt_rgb24_pixels(out.vt):decoder_pixels(out.decoder),out.bytes);
    if (reference) st_vt_destroy(out.vt);else decoder_destroy(out.decoder);
    if (fclose(out.replies)) return 3;
    return ok?0:2;
}
