/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
// Compile the production power and bypass-SMMU DMA functions with simulated I/O and real QCA types.
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "qbt.h"
#include "qbt_geni.h"
#include "Sm8550GeniUart.h"
#include "SmmuBypass.h"
#include "WcnPower.h"

using IOByteCount = size_t;
constexpr unsigned kIOMemoryMapperNone=0;
struct Buffer {
    uint64_t pa;
    size_t size;
    uint64_t *data;
    uint64_t getPhysicalSegment(unsigned start, size_t *length, unsigned) {
        assert(!start); *length=size; return pa;
    }
    void *getBytesNoCopy() {return data;}
};
struct Radio {
    Buffer *dma;
    struct {uint32_t *va;} gcc,wrapper;
    struct smmu_plan domain;
    uint64_t dma_address;
    qbt *core;
    qbt_geni geni;
    uint8_t address[6];
    bool dma_attached,powered,gated,clocked,service,serial_irq,wake_irq,initializing;
    unsigned log,rx_wake;
} bt;
static uint64_t native_bluetooth_stats[32];
static uint32_t native_bluetooth_boot_state[12],native_bluetooth_boot_rx_length;
static uint32_t gccRegs[0x60000/4],qupRegs[2];
static uint32_t smmuRegs[0xd0000/4];
static bool locked,denyLock,stopped,enablePin,failClockOff,smmuDropWrites;
static int bootResult,stopResult,voteResult;
static unsigned locks,unlocks,smmuWrites,boots,votes,retirements,delays;
static bool clockStuck;
static uint32_t srd(void *,unsigned reg) {
    assert(locked && (reg&3u)==0u && reg<sizeof(smmuRegs));
    return smmuRegs[reg/4u];
}
static void swr(void *,unsigned reg,uint32_t value) {
    assert(locked && stopped && !enablePin && (reg&3u)==0u && reg<sizeof(smmuRegs));
    ++smmuWrites;
    if(!smmuDropWrites)smmuRegs[reg/4u]=value;
}
static int resources() {return 0;}
static uint32_t grd(void *,uint32_t) {return clockStuck?0:1u<<31;}
static void IODelay(unsigned us) {assert(us==1);++delays;}
static uint32_t urd(void *,uint32_t) {return 2u<<8;}
static void pin(unsigned gpio,uint32_t,int output=-1) {
    if(gpio==81 && output>=0)enablePin=output!=0;
}
static void IOSleep(unsigned) {}
static bool serialClock(bool on) {
    if(!on && failClockOff)return false;
    bt.clocked=on;return true;
}
static int stopEngine() {stopped=true;return stopResult;}
static int prepareEngine() {assert(stopped && bt.dma_attached && !locked);return 0;}
static int loopbackCheck() {return 0;}
static void irqMask(void *,bool) {}
static void serialIrq(void *) {}
static void rxIrq(void *) {}
static void disarmRxWake() {}
static void pump(void *) {}
static uint32_t linePins() {return 0;}
static int quiesce() {return 0;}
static int clockVote(void *,bool) {return 0;}
static int armcpu_spi_attach(uint32_t irq,bool,void(*)(void *),void *,uint32_t *,uint64_t *) {
    assert(irq==493);return 0;
}
static int armcpu_spi_share(uint32_t irq,void(*)(void *),void *) {assert(irq==240);return 0;}
extern "C" bool sm8550_apps_smmu_lock() {assert(!locked);if(denyLock)return false;locks++;locked=true;return true;}
extern "C" void sm8550_apps_smmu_unlock() {assert(locked);unlocks++;locked=false;}
bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t) {return true;}
int sheng_wcn_power_get(unsigned radio) {assert(radio==SHENG_WCN_BLUETOOTH);if(!voteResult)++votes;return voteResult;}
int sheng_wcn_power_put(unsigned radio) {assert(radio==SHENG_WCN_BLUETOOTH && votes==1);--votes;++retirements;return 0;}
int qbt_geni_start(qbt_geni *g) {assert(enablePin && bt.dma_address==bt.dma->pa);g->state=QBT_GENI_RUN;return 0;}
int qbt_boot(qbt *,uint32_t speed,const uint8_t *) {assert(speed==3200000 && bt.initializing);boots++;return bootResult;}
int qbt_shutdown(qbt *) {return 0;}
void qbt_set_service(qbt *,bool) {}
void qbt_get_stats(const qbt *,qbt_stats *stats) {*stats={};}

#include "nuwa-bt-functions.inc"

static void initSmmu(unsigned slots=16,unsigned banks=70,unsigned pagesPow=5,bool topTranslating=false) {
    memset(smmuRegs,0,sizeof(smmuRegs));
    smmuRegs[0x20/4]=(1u<<30)|slots;               // IDR0: S1TS + NUMSMRG
    smmuRegs[0x24/4]=(pagesPow<<28)|banks;         // IDR1: NUMPAGENDXB + NUMCB
    smmuRegs[0x28/4]=(1u<<12)|(2u<<8)|(2u<<4)|2u;  // IDR2: PTF4K + 40-bit IAS/OAS/UBS
    // Existing UFS bypass stream 0x60 sharing bank 68 (if top bank is translating) or bank 69.
    const unsigned pages=1u<<(pagesPow+1u);
    const unsigned bypassBank=topTranslating?(banks-2u):(banks-1u);
    smmuRegs[(0x1000+4*bypassBank)/4]=0x10000u;
    smmuRegs[(0x1800+4*bypassBank)/4]=1u;
    smmuRegs[((pages+bypassBank)*4096u)/4]=0u;
    smmuRegs[0xc00/4]=bypassBank;
    smmuRegs[0x800/4]=0x80000000u|0x60u;
    if(topTranslating) {
        const unsigned top=banks-1u;
        smmuRegs[(0x1000+4*top)/4]=0x1f300u;
        smmuRegs[(0x1800+4*top)/4]=1u;
        smmuRegs[((pages+top)*4096u)/4]=1u;
    }
}
static void reset(bool topTranslating=false) {
    assert(!locked && locks==unlocks && !votes);
    static uint64_t data[kDmaBytes/8];
    static Buffer buf={0x8ddb07000ULL,sizeof(data),data};
    bt={};bt.dma=&buf;buf.size=sizeof(data);
    bt.gcc.va=gccRegs;bt.wrapper.va=qupRegs;qupRegs[1]=0x20050000;
    initSmmu(16,70,5,topTranslating);
    stopped=denyLock=enablePin=failClockOff=clockStuck=smmuDropWrites=false;
    delays=0;
    bootResult=stopResult=voteResult=0;
    locks=unlocks=smmuWrites=boots=retirements=0;
}
int main() {
    // 1. Standard top-bank shared bypass, power cycle, and idempotent attach.
    reset(false);
    assert(!powerOn() && !powerOn() && votes==1 && bt.dma_attached && bt.domain.slot==1 && bt.domain.bank==69 && boots==1);
    assert(smmuRegs[0x804/4]==(0x80000000u|SM8550_QUP2_SID) && smmuRegs[0xc04/4]==69u);
    assert(bt.dma_address==0x8ddb07000ULL);
    assert(!powerOff() && !powerOff() && !votes && !enablePin && retirements==1);
    const unsigned writesAfterFirst=smmuWrites;
    assert(!powerOn() && smmuWrites==writesAfterFirst && boots==2 && !powerOff());

    // 2. nuwa scenario: top bank translating (SCTLR.M=1), scanner selects shared bypass bank 68.
    reset(true);
    assert(!powerOn() && bt.dma_attached && bt.domain.slot==1 && bt.domain.bank==68 && boots==1);
    assert(smmuRegs[0x804/4]==(0x80000000u|SM8550_QUP2_SID) && smmuRegs[0xc04/4]==68u);
    assert(!powerOff());

    // 3. Fault propagation: power rails, clock stuck, engine stop timeout, lock failure, short DMA buffer.
    reset();voteResult=EIO;assert(powerOn()==-EIO && !bt.dma_attached && !powerOff() && !retirements);
    reset();clockStuck=true;
    assert(powerOn()==-EIO && delays==1000 && !bt.dma_attached && !boots && !powerOff() && !votes);
    reset();stopResult=-ETIMEDOUT;assert(powerOn()==-ETIMEDOUT && !bt.dma_attached && !boots);
    stopResult=0;assert(!powerOff());
    reset();denyLock=true;assert(powerOn()==-ENOMEM && !bt.dma_attached && !powerOff());
    reset();--bt.dma->size;assert(powerOn()==-EIO && !locks && !powerOff());

    // 4. Bypass write failure returns -EIO without permanently poisoning retry once hardware accepts writes.
    reset();smmuDropWrites=true;
    assert(powerOn()==-EIO && !bt.dma_attached && !enablePin && !boots && !locked && !powerOff());
    smmuDropWrites=false;
    assert(!powerOn() && bt.dma_attached && boots==1 && !powerOff());

    // 5. Boot and clock-off fault propagation.
    reset();bootResult=-EIO;assert(powerOn()==-EIO && !bt.initializing && !powerOff());
    reset();assert(!powerOn());failClockOff=true;assert(powerOff()==-EIO && !votes);
    reset();puts("PASS: production Bluetooth bypass-SMMU DMA, startup, shutdown, retry and fault propagation");
}
