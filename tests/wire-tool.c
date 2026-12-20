/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "../common/wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc,char **argv) {
    if (argc==2 && !strcmp(argv[1],"server")) {
        struct wire_server server={0}; unsigned char byte;
        while (fread(&byte,1,1,stdin)==1) if (!wire_server_feed(&server,&byte,1)) return 2;
        printf("stage=%u frame=%u ack=%u partial=%zu\n",server.stage,server.frame,server.ack,server.used);
        return server.used?2:0;
    }
    if (argc==6 && !strcmp(argv[1],"delta")) {
        int w=atoi(argv[2]),h=atoi(argv[3]);
        if (w<1 || h<1 || w>4096 || h>4096) return 2;
        size_t bytes=(size_t)w*h*3;
        unsigned char *data=malloc(2*bytes);
        struct wire_bytes packet;
        if (!data || fread(data,bytes,2,stdin)!=2 ||
            !wire_encode_delta(&packet,data+bytes,data,w,h,atoi(argv[4]),atoi(argv[5]))) return 2;
        if (packet.size && fwrite(packet.data,1,packet.size,stdout)!=packet.size) return 1;
        free(packet.data);free(data);return 0;
    }
    if (argc!=9 || strcmp(argv[1],"encode")) return 2;
    int width=atoi(argv[2]),height=atoi(argv[3]),x=atoi(argv[4]),y=atoi(argv[5]),w=atoi(argv[6]),h=atoi(argv[7]);
    unsigned id=(unsigned)strtoul(argv[8],NULL,10);
    if (width<1 || height<1 || width>4096 || height>4096) return 2;
    size_t size=(size_t)width*height*3; uint8_t *rgb=malloc(size);
    if (!rgb || fread(rgb,size,1,stdin)!=1) { free(rgb);return 2; }
    struct wire_bytes packet;
    bool ok=wire_encode(&packet,rgb,width,height,x,y,w,h,id);free(rgb);
    if (!ok) return 2;
    ok=fwrite(packet.data,packet.size,1,stdout)==1;free(packet.data);return ok?0:1;
}
