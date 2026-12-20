/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SHA-256 implementation from the FIPS 180-4 algorithm, written for this project.
 */
#define _GNU_SOURCE
#include "payload.h"
#include "host-payload.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#ifdef _WIN32
#include <windows.h>
#include "transport.h"
#else
#include <unistd.h>
#endif
#include <zlib.h>

static uint32_t rotr(uint32_t x,unsigned n) { return (x>>n)|(x<<(32-n)); }
static void sha256(const unsigned char *p,size_t n,char hex[65]) {
    static const uint32_t k[64]={
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    uint32_t h[8]={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    size_t blocks=(n+9+63)/64;
    for(size_t block=0;block<blocks;block++) {
        unsigned char bytes[64]={0};uint32_t w[64];
        for(size_t j=0;j<64;j++) {
            size_t pos=block*64+j;
            if(pos<n) bytes[j]=p[pos];
            else if(pos==n) bytes[j]=128;
            if(pos>=blocks*64-8) bytes[j]=(unsigned char)(((uint64_t)n*8)>>((blocks*64-1-pos)*8));
        }
        for(unsigned j=0;j<16;j++) w[j]=((uint32_t)bytes[j*4]<<24)|((uint32_t)bytes[j*4+1]<<16)|((uint32_t)bytes[j*4+2]<<8)|bytes[j*4+3];
        for(unsigned j=16;j<64;j++) w[j]=w[j-16]+(rotr(w[j-15],7)^rotr(w[j-15],18)^(w[j-15]>>3))+w[j-7]+(rotr(w[j-2],17)^rotr(w[j-2],19)^(w[j-2]>>10));
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],v=h[7];
        for(unsigned j=0;j<64;j++) {
            uint32_t t=v+(rotr(e,6)^rotr(e,11)^rotr(e,25))+((e&f)^(~e&g))+k[j]+w[j];
            uint32_t u=(rotr(a,2)^rotr(a,13)^rotr(a,22))+((a&b)^(a&c)^(b&c));
            v=g;g=f;f=e;e=d+t;d=c;c=b;b=a;a=t+u;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=v;
    }
    for(unsigned j=0;j<8;j++) snprintf(hex+j*8,9,"%08x",h[j]);
}

const unsigned char *payload_foot(size_t *size, const char **digest, const char **manifest) {
    *size = sizeof(foot_payload);
    *digest = foot_sha256;
    *manifest = foot_manifest;
    return foot_payload;
}

int payload_unpack(unsigned char **bytes,size_t *length,const char **expected) {
    if(!host_size || !sizeof(host_payload) || host_size>128ul*1024*1024) return 1;
    unsigned char *data=malloc(host_size);uLongf size=host_size;char digest[65];
    if(!data) return 1;
    int ok=uncompress(data,&size,host_payload,sizeof(host_payload))==Z_OK && size==host_size;
    if(ok) {
        sha256(data,size,digest);
        ok=!strcmp(digest,host_sha256) && size>=64 && !memcmp(data,"\177ELF\002\001",6) && data[18]==62 && data[19]==0;
    }
    if(!ok) { fprintf(stderr,"host payload integrity failure\n");free(data);return 1; }
    *bytes=data;*length=size;*expected=host_sha256;return 0;
}
int payload_cli(int argc,char **argv) {
    if(argc==2 && !strcmp(argv[1],"--payload-info")) { puts(host_inventory);return 0; }
    if(strcmp(argv[1],"--extract-host") || (argc!=3 && argc!=5)) {
        fprintf(stderr,"usage: plan-b-remote --payload-info | --extract-host NEW_PATH [OS CPU]\n");return 2;
    }
    if(argc==5 && (strcmp(argv[3],"linux") || strcmp(argv[4],"x86_64"))) {
        fprintf(stderr,"unsupported host target (available: linux x86_64)\n");return 2;
    }
    unsigned char *data;size_t size;const char *digest;
    if(payload_unpack(&data,&size,&digest)) return 1;
#ifdef _WIN32
    wchar_t *path=windows_string(argv[2]);
    HANDLE file=path ? CreateFileW(path,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL)
                     : INVALID_HANDLE_VALUE;
    if(file==INVALID_HANDLE_VALUE) {
        fprintf(stderr,"cannot create new host file (Windows error %lu)\n",GetLastError());
        free(path);free(data);return 1;
    }
    DWORD written=0;
    int ok=WriteFile(file,data,(DWORD)size,&written,NULL) && written==size;
    if(!CloseHandle(file)) ok=0;
    if(!ok) DeleteFileW(path);
    free(path);free(data);
    return ok?0:1;
#else
    int fd=open(argv[2],O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0700);
    if(fd<0) { perror("extract host");free(data);return 1; }
    FILE *out=fdopen(fd,"wb");
    if(!out) { close(fd);unlink(argv[2]);free(data);return 1; }
    int ok=fwrite(data,1,size,out)==size;
    if(fclose(out)) ok=0;
    free(data);
    if(!ok) { unlink(argv[2]);fprintf(stderr,"host extraction failed\n");return 1; }
    return 0;
#endif
}
