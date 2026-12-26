// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../commcenter/MarbleTelephony.h"

// Observe the system VOICE client after enqueue. No address, caller data or
// audio is retained. The board client and the host have independent epochs.
namespace marble_call {
struct NativeCall {
    uint64_t owner;
    uint32_t route,slot,generation,started,hostEpoch,boardEpoch;
    uint16_t txn;
    uint8_t operation,id,sub;
    bool acknowledged,connected;
    void clear() { *this={}; }
    bool request(uint64_t epoch,unsigned line,unsigned index,unsigned gen,const uint8_t *p,
                 unsigned n,unsigned now,unsigned lineSub=0) {
        if (lineSub>1 || !epoch || !line || !gen || !mwds_unique(p,n) || p[0]!=0) return false;
        const auto op=cbd_rd16(p+3);
        if (op==0x21) {clear();return false;}
        if (op!=0x20 && op!=0x22) return false;
        clear();
        unsigned len=0;
        const auto *target=cbd_find(p,n,1,&len);
        if (!target || !len || !cbd_rd16(p+1) || (op==0x22 && (len!=1 || !*target))) return false;
        owner=epoch;sub=uint8_t(lineSub);route=line;slot=index;generation=gen;started=now;
        txn=cbd_rd16(p+1);operation=uint8_t(op);id=op==0x22?*target:0;
        return true;
    }
    bool response(unsigned index,unsigned gen,const uint8_t *p,unsigned n,unsigned now) {
        if (!operation || acknowledged || slot!=index || gen!=generation || !p || n<7 ||
            p[0]!=2 || cbd_rd16(p+1)!=txn || cbd_rd16(p+3)!=operation) return false;
        const auto *result=mwds_unique(p,n)?mwds_field(p,n,2,4):nullptr;
        const auto *returned=result?mwds_field(p,n,0x10,1):nullptr;
        if (now-started>=10000 || !result || cbd_rd32(result) || !returned || !*returned ||
            (id && id!=*returned)) {clear();return false;}
        id=*returned;acknowledged=true;return true;
    }
    bool current(uint64_t epoch,unsigned line,unsigned gen,unsigned now) {
        if (owner!=epoch || !line || line!=route || generation!=gen ||
            (!acknowledged && now-started>=10000) || (!connected && now-started>=90000)) {
            clear();return false;
        }
        return operation!=0;
    }
    bool downlink(XiguaVoiceCall board,XiguaVoiceCall host,bool exclusive) {
        if (operation!=0x20 || !acknowledged || connected || !exclusive || !id ||
            !board.epoch || !host.epoch || board.sub!=sub || host.sub!=sub ||
            board.id!=id || host.id!=id || board.direction!=1 || host.direction!=1 ||
            board.state!=5 || host.state!=5 || (boardEpoch && boardEpoch!=board.epoch) ||
            (hostEpoch && hostEpoch!=host.epoch)) return false;
        boardEpoch=board.epoch;hostEpoch=host.epoch;
        return true;
    }
    bool select(XiguaVoiceCall board,XiguaVoiceCall host,bool exclusive) {
        if (!acknowledged) return false;
        if (!exclusive || !board.epoch || !host.epoch || board.sub!=sub || host.sub!=sub ||
            board.state!=3 || host.state!=3 || board.id!=id || host.id!=id ||
            board.direction!=host.direction || board.direction!=(operation==0x22?2:1)) {
            if (connected) clear();
            return false;
        }
        if ((boardEpoch && boardEpoch!=board.epoch) || (hostEpoch && hostEpoch!=host.epoch)) {
            clear();return false;
        }
        hostEpoch=host.epoch;boardEpoch=board.epoch;connected=true;
        return true;
    }
};
}
