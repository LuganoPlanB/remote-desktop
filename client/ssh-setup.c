/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "ssh.h"
#include "payload.h"
#include "ssh-bootstrap.h"
#include "../common/protocol.h"
#include <stdio.h>
#include <stdlib.h>

const char *ssh_command(void) { return ssh_bootstrap; }

static int line(struct ssh_io *channel,char text[512],long long deadline) {
    for(unsigned i=0;i<511;i++) {
        if(ssh_transfer(channel,text+i,1,false,deadline)) return 1;
        if(text[i]=='\n') {text[i]=0;return 0;}
        if((unsigned char)text[i]<32 || (unsigned char)text[i]>126) return 1;
    }
    return 1;
}
static int put(struct ssh_io *channel,const char *s,long long deadline) {return ssh_transfer(channel,(void *)s,strlen(s),true,deadline);}
static int arguments(struct ssh_io *channel,const char *verb,int argc,char **argv,long long deadline) {
    char header[100];snprintf(header,sizeof(header),"PBRARGS/1 %s %d\n",verb,argc);
    if(put(channel,header,deadline)) return 1;
    static const char digits[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t total=4;
    for(int i=0;i<argc;i++) {
        size_t n=strlen(argv[i]);if(n>65528 || total>65532-4-n) return 1;total+=4+n;
        char *encoded=malloc((n+2)/3*4+32);if(!encoded) return 1;
        int prefix=snprintf(encoded,32,"%zu ",n);
        if(prefix<0 || prefix>=32) {free(encoded);return 1;}
        size_t offset=(size_t)prefix;
        for(size_t j=0;j<n;j+=3) {
            unsigned x=(unsigned char)argv[i][j]<<16;
            if(j+1<n) x|=(unsigned char)argv[i][j+1]<<8;
            if(j+2<n) x|=(unsigned char)argv[i][j+2];
            encoded[offset++]=digits[x>>18];encoded[offset++]=digits[(x>>12)&63];
            encoded[offset++]=j+1<n?digits[(x>>6)&63]:'=';encoded[offset++]=j+2<n?digits[x&63]:'=';
        }
        encoded[offset++]='\n';encoded[offset]=0;
        int error=put(channel,encoded,deadline);free(encoded);if(error) return 1;
    }
    return 0;
}
int ssh_setup(struct ssh_io *channel, const char *verb, int count, char **app, long long deadline) {
    if (count < 0 || count > WR_MAX_ARGC) return WR_USAGE;
    char response[512];unsigned noise=0;unsigned char *payload=NULL;size_t size;const char *digest;
    do {
        if(line(channel,response,deadline)) goto fail;
        if(!strncmp(response,"PBRBOOT/",8)) break;
        noise+=(unsigned)strlen(response)+1;if(noise>4096) goto fail;
        fprintf(stderr,"remote startup: %s\n",response);
    } while(1);
    if(strcmp(response,"PBRBOOT/1 Linux x86_64")) {fprintf(stderr,"unsupported remote platform: %s\n",response);goto fail;}
    if(payload_unpack(&payload,&size,&digest)) goto fail;
    char header[192];snprintf(header,sizeof(header),"PBRPAYLOAD/1 %s %zu\n",digest,size);
    if(put(channel,header,deadline) || line(channel,response,deadline)) goto fail;
    if(!strcmp(response,"PBRBOOT/1 upload")) {
        if(ssh_transfer(channel,payload,size,true,deadline)) goto fail;
    } else if(strcmp(response,"PBRBOOT/1 cached")) goto fail;
    free(payload);payload=NULL;
    if(line(channel,response,deadline) || strcmp(response,"PBRBOOT/1 staged") ||
       arguments(channel,verb,count,app,deadline) || line(channel,response,deadline)) goto fail;
    if(!strcmp(response,"PBRBOOT/1 foot")) {
        const char *manifest;
        const unsigned char *foot=payload_foot(&size,&digest,&manifest);
        snprintf(header,sizeof(header),"PBRFOOT/1 %s %zu %s\n",digest,size,manifest);
        if(put(channel,header,deadline) || line(channel,response,deadline)) goto fail;
        if(!strcmp(response,"PBRBOOT/1 foot-upload")) {
            if(ssh_transfer(channel,(void *)foot,size,true,deadline) || line(channel,response,deadline)) goto fail;
        }
    }
    if(strcmp(response,"PBRBOOT/1 run")) goto fail;
    return WR_OK;
fail:
    free(payload);
    fprintf(stderr,"SSH setup/confirmation failed; desktop state may be uncertain\n");
    return WR_ERROR;
}
