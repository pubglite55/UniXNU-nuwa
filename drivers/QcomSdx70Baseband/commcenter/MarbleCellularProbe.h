// SPDX-License-Identifier: BSD-2-Clause-Patent
// A single bounded DNS A query over a connected, interface-scoped UDP socket.
// Only a matching answer for the requested name or a linked alias is usable.
#pragma once
#include <stddef.h>
#include <stdint.h>
static inline uint16_t mcp16(const uint8_t *p) {return (uint16_t)((p[0]<<8)|p[1]);}
static inline uint32_t mcp32(const uint8_t *p) {return (uint32_t(mcp16(p))<<16)|mcp16(p+2);}
static constexpr uint8_t mcpQuestion[]={
    7,'c','a','p','t','i','v','e',5,'a','p','p','l','e',3,'c','o','m',0,0,1,0,1};
static constexpr char mcpGet[]="GET /hotspot-detect.html HTTP/1.1\r\nHost: captive.apple.com\r\nConnection: close\r\n\r\n";
static inline size_t mcpQuery(uint8_t *p,size_t room,uint16_t id) {
    if (!id || !p || room<12+sizeof mcpQuestion) return 0;
    __builtin_memset(p,0,12);p[0]=uint8_t(id>>8);p[1]=uint8_t(id);p[2]=1;p[5]=1;
    __builtin_memcpy(p+12,mcpQuestion,sizeof mcpQuestion);
    return 12+sizeof mcpQuestion;
}
static inline bool mcpName(const uint8_t *p,size_t n,size_t &pos,uint8_t out[256]) {
    size_t scan=pos,to=0;bool jumped=false;
    for (unsigned steps=0;steps<128 && scan<n;++steps) {
        unsigned len=p[scan++];
        if ((len&0xc0)==0xc0) {
            if (scan>=n) return false;
            unsigned ptr=((len&63)<<8)|p[scan++];
            if (ptr<12 || ptr>=scan-2) return false;
            if (!jumped) pos=scan;
            jumped=true;scan=ptr;continue;
        }
        if (len>63 || 1+to+len>255 || len>n-scan) return false;
        out[to++]=(uint8_t)len;
        if (!len) { if (!jumped) pos=scan;return true; }
        for (unsigned i=0;i<len;++i) {
            uint8_t c=p[scan++];
            if (!c) return false;
            out[to++]=(c>='A' && c<='Z')?uint8_t(c+32):c;
        }
    }
    return false;
}
static inline bool mcpPublic(uint32_t a) {
    const auto x=a>>24;
    return x && x<224 && x!=10 && x!=127 && (a>>16)!=0xa9fe && (a>>20)!=0xac1 &&
        (a>>16)!=0xc0a8 && (a>>22)!=0x191 && (a>>17)!=0x633f && (a>>8)!=0xc00002 &&
        (a>>8)!=0xc63364 && (a>>8)!=0xcb0071 && (a>>8)!=0xc00000;
}
static inline uint32_t mcpAnswer(const uint8_t *p,size_t n,uint16_t id) {
    if (!id || !p || n<12+sizeof mcpQuestion || n>2048 || mcp16(p)!=id ||
        (mcp16(p+2)&0xfa0f)!=0x8000 || mcp16(p+4)!=1 || mcp16(p+6)>64 ||
        __builtin_memcmp(p+12,mcpQuestion,sizeof mcpQuestion)) return 0;
    uint8_t wanted[256]={},owner[256]={};
    __builtin_memcpy(wanted,mcpQuestion,sizeof mcpQuestion-4);
    size_t at=12+sizeof mcpQuestion;
    for (unsigned i=0;i<mcp16(p+6);++i) {
        if (!mcpName(p,n,at,owner) || n-at<10) return 0;
        unsigned type=mcp16(p+at),cls=mcp16(p+at+2),bytes=mcp16(p+at+8);at+=10;
        if (bytes>n-at) return 0;
        if (cls==1 && !__builtin_strcmp((const char *)owner,(const char *)wanted)) {
            if (type==1 && bytes==4 && mcpPublic(mcp32(p+at))) return mcp32(p+at);
            if (type==5) {
                size_t tmp=at;
                if (!mcpName(p,n,tmp,wanted) || tmp!=at+bytes) return 0;
            }
        }
        at+=bytes;
    }
    return 0;
}
static inline bool mcpSuccess(const uint8_t *p,size_t n) {
    if (!p || n<12 || n>2048 || __builtin_memcmp(p,"HTTP/1.",7) ||
        (p[7]!='0' && p[7]!='1') || __builtin_memcmp(p+8," 200",4)) return false;
    bool body=false;
    for (size_t i=12;i<n;i++) {
        if (!body && i+4<=n && !__builtin_memcmp(p+i,"\r\n\r\n",4)) body=true;
        if (body && i+7<=n && !__builtin_memcmp(p+i,"Success",7)) return true;
    }
    return false;
}
