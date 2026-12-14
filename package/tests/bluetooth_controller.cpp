/* SPDX-License-Identifier: BSD-2-Clause-Patent */
// Compile the production power and DMA functions with simulated I/O and real QCA types.
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include "qbt.h"
#include "qbt_geni.h"
#include "Sm8550GeniUart.h"
#include "Sm8550QupDma.h"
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
    Buffer *dma, *tables;
    struct {uint32_t *va;} gcc,wrapper;
    sm8550_qup_dma domain;
    uint64_t dma_address;
    qbt *core;
    qbt_geni geni;
    uint8_t address[6];
    bool powered,gated,clocked,service,serial_irq,wake_irq,initializing;
    unsigned log,rx_wake;
} bt;
static uint64_t native_bluetooth_stats[32];
static uint32_t native_bluetooth_boot_state[12],native_bluetooth_boot_rx_length;
static uint32_t gccRegs[0x60000/4],qupRegs[2];
static bool locked,denyLock,stopped,enablePin,failClockOff;
static int attachResult,bootResult,stopResult,voteResult;
static unsigned locks,unlocks,attachments,boots,votes,retirements,delays;
static bool clockStuck;
static uint32_t srd(void *,uint32_t) {return 0;}
static void swr(void *,uint32_t,uint32_t) {}
static void delay(void *,unsigned) {}
static void publishTables(void *,void *,size_t) {}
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
static int prepareEngine() {assert(stopped && bt.domain.active && !locked);return 0;}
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
bool sm8550_apps_smmu_lock() {assert(!locked);if(denyLock)return false;locks++;locked=true;return true;}
void sm8550_apps_smmu_unlock() {assert(locked);unlocks++;locked=false;}
bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t) {return true;}
int sm8550_qup_dma_attach(const sm8550_qup_dma_io *io,sm8550_qup_dma *domain,uint16_t sid,
                          uint64_t pa,size_t bytes,uint64_t tpa,uint64_t *tables,size_t pages) {
    assert(locked && stopped && !enablePin && io->publish && sid==0x423);
    assert(pa==bt.dma->pa && tpa==bt.tables->pa && bytes==32768 && tables==bt.tables->data && pages==4);
    ++attachments;
    domain->poisoned=attachResult==-ETIMEDOUT;
    domain->active=attachResult==0;
    return attachResult;
}
int sheng_wcn_power_get(unsigned radio) {assert(radio==SHENG_WCN_BLUETOOTH);if(!voteResult)++votes;return voteResult;}
int sheng_wcn_power_put(unsigned radio) {assert(radio==SHENG_WCN_BLUETOOTH && votes==1);--votes;++retirements;return 0;}
int qbt_geni_start(qbt_geni *g) {assert(enablePin && bt.dma_address==SM8550_QUP_DMA_IOVA);g->state=QBT_GENI_RUN;return 0;}
int qbt_boot(qbt *,uint32_t speed,const uint8_t *) {assert(speed==3200000 && bt.initializing);boots++;return bootResult;}
int qbt_shutdown(qbt *) {return 0;}
void qbt_set_service(qbt *,bool) {}
void qbt_get_stats(const qbt *,qbt_stats *stats) {*stats={};}

#include "nuwa-bt-functions.inc"

static void reset() {
    assert(!locked && locks==unlocks && !votes);
    static uint64_t data[kDmaBytes/8],tables[kTableBytes/8];
    static Buffer buf={0x109000000ULL,sizeof(data),data},pt={0x108000000ULL,sizeof(tables),tables};
    bt={};bt.dma=&buf;bt.tables=&pt;buf.size=sizeof(data);pt.size=sizeof(tables);
    bt.gcc.va=gccRegs;bt.wrapper.va=qupRegs;qupRegs[1]=0x20050000;
    stopped=denyLock=enablePin=failClockOff=clockStuck=false;
    delays=0;
    attachResult=bootResult=stopResult=voteResult=0;
    locks=unlocks=attachments=boots=retirements=0;
}
int main() {
    reset();
    assert(!powerOn() && !powerOn() && votes==1 && attachments==1 && boots==1);
    assert(!powerOff() && !powerOff() && !votes && !enablePin && retirements==1);
    assert(!powerOn() && attachments==1 && boots==2 && !powerOff());
    reset();voteResult=EIO;assert(powerOn()==-EIO && !attachments && !powerOff() && !retirements);
    reset();clockStuck=true;
    assert(powerOn()==-EIO && delays==1000 && !attachments && !boots && !powerOff() && !votes);
    reset();stopResult=-ETIMEDOUT;assert(powerOn()==-ETIMEDOUT && !attachments && !boots);
    stopResult=0;assert(!powerOff());
    reset();denyLock=true;assert(powerOn()==-ENOMEM && !attachments && !powerOff());
    for(unsigned i : {0u,1u}) {
        reset();--(i?bt.dma:bt.tables)->size;
        assert(powerOn()==-EIO && !locks && !powerOff());
    }
    for(int failure : {-EBUSY,-ENOSPC,-ETIMEDOUT}) {
        reset();attachResult=failure;
        assert(powerOn()==failure && !enablePin && !boots && !locked && !powerOff());
        attachResult=0;
        if(failure==-ETIMEDOUT)assert(powerOn()==-EIO && attachments==1 && !boots);
        else assert(!powerOn() && attachments==2 && boots==1);
        assert(!powerOff());
    }
    reset();bootResult=-EIO;assert(powerOn()==-EIO && !bt.initializing && !powerOff());
    reset();assert(!powerOn());failClockOff=true;assert(powerOff()==-EIO && !votes);
    reset();puts("PASS: production Bluetooth DMA, startup, shutdown, retry and fault propagation");
}
