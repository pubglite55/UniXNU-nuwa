#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host gates for the actual nuwa audiopd wire/transport and early service APIs.

GLINK, time, SMMU and allocation are substituted; no device or MMIO is accessed.
Both current kernel C++ modes are checked, with explicit negative RPC paths.
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

WIRE_TEST = r'''
#include "NuwaAudioPd.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    uint8_t guarded[4098], *page=guarded+1;
    memset(guarded,0xa5,sizeof guarded);
    NuwaAudioPdMessage m;
    assert(nuwa_audio_pd_window(0xd0000000,65536,8*1920,32768));
    assert(!nuwa_audio_pd_window(0xd0000001,65536,8*1920,32768));
    assert(!nuwa_audio_pd_window(0xfffff000,65536,8*1920,32768));
    assert(!nuwa_audio_pd_window(0xd0000000,65536,0x6001,32768));
    assert(!nuwa_audio_pd_window(0xd0000000,65536,8*1920,0x6fff));
    assert(nuwa_audio_pd_encode(page,4096,0xd0006000,&m));
    assert(guarded[0]==0xa5 && guarded[4097]==0xa5);
    assert(m.pid==1002 && m.tid==1002 && m.handle==1);
    assert(m.context==NUWA_AUDIO_PD_CONTEXT && m.scalars==0x08030000);
    assert(m.address==0x5d0006000ULL && m.size==4096);
    uint64_t w[26]; memcpy(w,page,sizeof w);
    assert(w[0]==m.address+128 && w[1]==12 && w[2]==m.address+160 && w[3]==8);
    assert(w[4]==m.address+192 && w[5]==16 && w[6]==1 && w[7]==1 && w[8]==1);
    assert(w[9]==m.address && w[10]==4096 && w[16]==(1002ULL|(8ULL<<32)));
    assert(!memcmp(page+160,"audiopd\0",8) && !w[17] && !w[24] && !w[25]);
    for (unsigned i=208;i<4096;i++) assert(page[i]==0);
    assert(!nuwa_audio_pd_encode(page,4095,0xd0006000,&m));
    assert(!nuwa_audio_pd_encode(page,4096,0x1d0006000ULL,&m));
    assert(!nuwa_audio_pd_encode(page,4096,0xd0006001,&m));
    uint8_t reply[21]={0}; uint64_t ctx=NUWA_AUDIO_PD_CONTEXT; int32_t code=-7,out=99;
    memcpy(reply+1,&ctx,8); memcpy(reply+9,&code,4);
    for (size_t n=0;n<12;n++) assert(!nuwa_audio_pd_result(reply+1,n,&out));
    assert(nuwa_audio_pd_result(reply+1,12,&out) && out==-7);
    assert(nuwa_audio_pd_result(reply+1,20,&out) && out==-7);
    reply[1]^=1; assert(!nuwa_audio_pd_result(reply+1,20,&out));
    assert(NUWA_CS35L41_ERROR_MASK==0x800281c0u && NUWA_CS35L41_PLL_LOCK==2);
    puts("audiopd wire/bounds/replies/error-mask PASS");
}
'''

TRANSPORT_PREFIX = r'''
#include "NuwaAudioPd.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#define NUWA_AUDIO_CS35L41 1
static constexpr unsigned kBufferBytes=65536,kSlots=8,kPeriodBytes=1920,kCapOffset=32768;
struct {uint64_t bufferPa; uint8_t *bufferVa; volatile uint32_t up; struct {uintptr_t va;} smmu;} gAudio;
volatile int32_t native_audio_pd[10];
struct ShengAdspClient {void (*state)(void *,int);void (*receive)(void *,const uint8_t *,uint32_t);};
struct ShengAdspChannel {} channel;
static const ShengAdspClient *client;
static uint8_t buffer[65536];
static uint64_t ticks;
static int mode,send_calls,map_calls,free_calls;
static bool replied;
static uint64_t nowMs(){return ticks;}
static void IOSleep(unsigned ms) {
    ticks+=ms;
    if(client && mode!=2 && ticks>=30) client->state(nullptr,1);
    if(client && mode==3 && ticks>=20) gAudio.up=1;
    if(client && send_calls && !replied) {
        if(mode==8) {client->state(nullptr,0);replied=true;return;}
        if(mode==9) return;
        uint8_t response[20]={0};uint64_t context=NUWA_AUDIO_PD_CONTEXT;
        const int32_t result=mode==10?-13:0;
        memcpy(response,&context,8);memcpy(response+8,&result,4);
        if(mode==11) {response[0]^=1;client->receive(nullptr,response,20);response[0]^=1;}
        client->receive(nullptr,response,20);replied=true;
    }
}
static ShengAdspChannel *sheng_adsp_channel(const char *name,unsigned size,unsigned count,int initiator,const ShengAdspClient *c,void*) {
    assert(!strcmp(name,"fastrpcglink-apps-dsp") && size==2048 && count==4 && initiator==0);
    client=c;return mode==1?nullptr:&channel;
}
struct AppsSmmuLock {bool ready()const{return mode!=4;}};
static uint32_t smmuRd(void*,unsigned){return 0;}
static void smmuWr(void*,unsigned,uint32_t){}
struct smmu_io {void *context; uint32_t(*read)(void*,unsigned);void(*write)(void*,unsigned,uint32_t);};
struct smmu_bypass_diag {};
struct smmu_plan {const char *error;};
static smmu_plan smmu_plan_bypass_scan(smmu_io*,unsigned stream,uint64_t pa,unsigned bytes,smmu_bypass_diag*) {
    assert((stream==0x1005 || stream==0x1085 || stream==0x1065) && pa==0xd0006000 && bytes==4096);
    ++map_calls;return {mode==5?"conflict":nullptr};
}
static const char *smmu_configure_bypass(smmu_io*,smmu_plan*,unsigned){return nullptr;}
static int32_t smmuErrorCode(const char*){return 4;}
static void *IOMallocData(size_t bytes){return mode==6?nullptr:malloc(bytes);}
static void IOFreeData(void *p,size_t){++free_calls;free(p);}
static void copyToDevice(volatile uint8_t *d,const void *s,size_t n){memcpy(const_cast<uint8_t*>(d),s,n);}
static int sheng_adsp_send(ShengAdspChannel*,const void *p,unsigned bytes) {
    assert(bytes==40);NuwaAudioPdMessage msg;memcpy(&msg,p,40);
    assert(msg.address==0x5d0006000ULL && !memcmp(buffer+0x6000+160,"audiopd\0",8));
    ++send_calls;return mode==7?-1:0;
}
'''
TRANSPORT_MAIN = r'''
static void reset(int scenario) {
    mode=scenario;client=nullptr;replied=false;send_calls=map_calls=free_calls=0;ticks=0;
    memset(buffer,0x77,sizeof buffer);gAudio.bufferVa=buffer;gAudio.bufferPa=0xd0000000;gAudio.up=0;gAudio.smmu.va=0;
    gPdUp=0;gPdReply=0;gPdResult=0;
    for(unsigned i=0;i<10;i++)native_audio_pd[i]=0;
}
int main() {
    reset(0);assert(startAudioPd() && native_audio_pd[0]==5 && send_calls==1 && map_calls==3 && free_calls==1);
    assert(native_audio_pd[6]==7 && native_audio_pd[4]==0);
    for(unsigned i=0;i<0x6000;i++)assert(buffer[i]==0x77);
    for(unsigned i=0x7000;i<sizeof buffer;i++)assert(buffer[i]==0x77);
    reset(0);gAudio.up=1;assert(startAudioPd() && native_audio_pd[0]==6 && !send_calls && !map_calls);
    reset(0);gAudio.bufferPa=0xfffff000;assert(!startAudioPd() && native_audio_pd[0]==-1 && !client);
    reset(1);assert(!startAudioPd() && native_audio_pd[0]==-2);
    reset(2);assert(!startAudioPd() && native_audio_pd[0]==-3 && ticks==60000 && !send_calls);
    reset(3);assert(startAudioPd() && native_audio_pd[0]==6 && !send_calls);
    for(int scenario : {4,5,6,7,8,9,10}) {
        reset(scenario);assert(!startAudioPd());
        int expected=scenario<=6?-scenario:-(scenario+1);
        assert(native_audio_pd[0]==expected);
        if(scenario==10)assert(native_audio_pd[4]==-13);
        assert(ticks<=70000);
    }
    reset(11);assert(startAudioPd() && native_audio_pd[5]==1 && native_audio_pd[0]==5);
    puts("actual audiopd transport success/timeout/failure/unaligned response/retained page PASS");
}
'''
SERVICE_PREFIX = r'''
#include <cassert>
#include <cstdio>
#include <cstdint>
#include "ShengAudioAbi.h"
struct IOBufferMemoryDescriptor {unsigned refs=0;void retain(){++refs;}};
struct Ptr {IOBufferMemoryDescriptor *p;IOBufferMemoryDescriptor *get(){return p;}};
struct {uint32_t sharedReady,serving,failed,reqSeq,want,ringCount;void *lock;Ptr control,outRing,inRing;} gAudio;
static unsigned wakeups,locks;
static uint64_t nowMs(){return 100;}
static void IOLockLock(void*){++locks;}
static void IOLockUnlock(void*){assert(locks==1);--locks;}
static void IOLockWakeup(void*,void*,bool){assert(locks==1);++wakeups;}
'''
SERVICE_MAIN = r'''
int main(){
 IOBufferMemoryDescriptor c,o,i;gAudio.control.p=&c;gAudio.outRing.p=&o;gAudio.inRing.p=&i;
 uint32_t a=0,b=0,idle=0;
 assert(!sheng_audio_memory(0) && sheng_audio_request(0,&a)==-1);
 gAudio.sharedReady=1;
 assert(sheng_audio_memory(0)==&c && sheng_audio_memory(1)==&o && sheng_audio_memory(2)==&i);
 assert(!sheng_audio_memory(3) && c.refs==1 && o.refs==1 && i.refs==1);
 assert(!gAudio.serving && !sheng_audio_request(ShengAudioStartOutput,&a));
 assert(gAudio.want==ShengAudioOutputRunning && gAudio.reqSeq==1 && wakeups==1);
 assert(!sheng_audio_request(ShengAudioStopOutput,&a) && !gAudio.want && wakeups==2);
 assert(sheng_audio_request(99,&a)==-1 && wakeups==2);
 assert(!sheng_audio_request(ShengAudioStartOutput,&a));
 assert(!sheng_audio_request(ShengAudioStartOutput,&a)); // idempotent
 assert(!sheng_audio_request(ShengAudioStartOutput,&b));
 assert(!sheng_audio_request(ShengAudioStartInput,&b));
 sheng_audio_release_client(&idle);
 assert(wakeups==4 && gAudio.want==(ShengAudioOutputRunning|ShengAudioInputRunning));
 assert(!sheng_audio_request(ShengAudioStopInput,&a) && wakeups==4);
 sheng_audio_release_client(&b);sheng_audio_release_client(&b);
 assert(wakeups==5 && gAudio.want==ShengAudioOutputRunning);
 assert(sheng_audio_request(ShengAudioStartInput,&b)==-1);
 sheng_audio_release_client(&a);
 assert(!gAudio.want && wakeups==6 && !locks && native_audio_requests[16]==6);
 uint32_t fresh=0;gAudio.failed=1;
 assert(sheng_audio_request(ShengAudioStartOutput,&fresh)==-1 && !gAudio.want && !fresh && !locks);
 puts("actual early shared mapping/request/failed-start gates PASS");
}
'''


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--work-dir',type=Path,required=True)
    p.add_argument('--cc',default='cc');p.add_argument('--cxx',default='c++')
    a=p.parse_args();root=Path(__file__).resolve().parents[1];pkg=root/'package'
    a.work_dir.mkdir(parents=True,exist_ok=True)
    audio=(pkg/'AudioProbe.cpp').read_text();boot=(pkg/'BootLog.c').read_text()
    transport=audio.split('// NUWA_AUDIO_PD_BEGIN:',1)[1].split('\n',1)[1].split('// NUWA_AUDIO_PD_END',1)[0]
    transport=transport.replace('__asm__ volatile("dsb sy" ::: "memory");','/* host: device barrier modeled */')
    client=(pkg/'ShengAudioService.cpp').read_text()
    assert 'sheng_audio_release_client(&activeDirections);' in client and 'sheng_audio_request(selector, &activeDirections)' in client
    service=audio.split('extern "C" IOBufferMemoryDescriptor *sheng_audio_memory',1)[1].split('extern "C" void sheng_audio_probe',1)[0]
    service='extern "C" IOBufferMemoryDescriptor *sheng_audio_memory'+service
    cases=[]
    def run(name,source,standard,compiler):
        path=a.work_dir/(name+('.c' if standard=='c11' else '.cpp'));path.write_text(source)
        exe=a.work_dir/(name+('.exe' if sys.platform=='win32' else ''))
        subprocess.run([compiler,'-std='+standard,'-Wall','-Wextra','-Werror','-I'+str(pkg),str(path),'-o',str(exe)],check=True)
        result=subprocess.run([str(exe.resolve())],capture_output=True,text=True,check=True)
        print(result.stdout,end='');cases.append(dict(name=name,output=result.stdout.strip()))
    run('pd-wire',WIRE_TEST,'c11',a.cc)
    for standard in ('c++17','gnu++2b'):
        run('pd-transport-'+standard,TRANSPORT_PREFIX+transport+TRANSPORT_MAIN,standard,a.cxx)
        run('pd-service-'+standard,SERVICE_PREFIX+service+SERVICE_MAIN,standard,a.cxx)
    wait_fn=re.search(r'bool nextAnswer\(.*?\n}',audio,re.S).group(0)
    wake_prefix=r'''#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
static constexpr unsigned kMessage=128,kRing=16,kMillisecondScale=1,THREAD_UNINT=0;
static constexpr int ArBad=-1;
struct ArAnswer {uint32_t opcode;};
struct {void *lock,*ringLock;unsigned ringCount,ringHead,reqSeq;struct {unsigned length;uint8_t data[128];}ring[16];}gAudio;
volatile int32_t native_audio_stats[16];
static uint64_t tick;
static unsigned sleeps,scenario;
static uint64_t nowMs(){return tick;}
static void IOSimpleLockLock(void*){} static void IOSimpleLockUnlock(void*){}
static void IOLockLock(void*){} static void IOLockUnlock(void*){}
static void clock_interval_to_deadline(unsigned d,unsigned,uint64_t *at){*at=tick+d;}
static void IOLockSleepDeadline(void*,void*,uint64_t end,unsigned){
 ++sleeps;
 if(scenario==1 && sleeps==1){tick+=10;gAudio.reqSeq++;}
 else tick=end;
}
static int ar_parse(const uint8_t *,unsigned,ArAnswer *a){a->opcode=7;return 0;}
'''
    wake_main=r'''
int main(){ArAnswer a{};uint32_t seen=0;
 gAudio.reqSeq=1;assert(!nextAnswer(a,1000,&seen) && sleeps==0);
 gAudio.reqSeq=0;scenario=1;assert(!nextAnswer(a,1000,&seen) && tick==10 && sleeps==1);
 tick=0;sleeps=0;gAudio.reqSeq=0;scenario=1;
 assert(!nextAnswer(a,1000) && tick==1000 && sleeps==2); // DSP command wait is not interrupted
 tick=0;sleeps=0;scenario=0;gAudio.reqSeq=0;assert(!nextAnswer(a,1000,&seen) && tick==1000);
 gAudio.ringCount=1;gAudio.ring[0].length=4;
 assert(nextAnswer(a,1000,&seen) && a.opcode==7 && !gAudio.ringCount);
 puts("actual request-sequence receive wake/command wait/packet path PASS");}
'''
    for standard in ('c++17','gnu++2b'):
        run('pd-wake-'+standard,wake_prefix+wait_fn+wake_main,standard,a.cxx)
    thread=audio.split('void audioThread(',1)[1].split('}  // namespace',1)[0]
    assert thread.index('publishService()')<thread.index('startAudioPd()')<thread.index('waitUp(60000)')
    assert 'if (!startAudioPd()) {' in thread and 'native_audio_pd[0] = -12' not in thread and 'fail(49)' not in thread
    # The executable startup/failure paths are exercised by check-audio-init-flow.py.
    assert 'gAudio.failed, 1u' in thread and 'gAudio.sharedReady, 1u' in audio
    assert 'reqSeq' in audio and 'if (nextAnswer(a, gAudio.running || gAudio.capturing ? 100 : 1000, &seenReq))' in audio
    assert 'NUWA_CS35L41_ERROR_MASK' in audio
    assert 'volatile int32_t native_audio_pd[10]' in audio and 'volatile int32_t native_audio_pd[10]' in boot
    row=re.search(r'snprintf\(row, sizeof row, "\[audio-pd\].*?;',boot,re.S).group(0)
    run('pd-log-row',r'''#include <assert.h>
#include <stdio.h>
#include <stdint.h>
int main(void){char row[240];int32_t values[10];for(unsigned i=0;i<10;i++)values[i]=INT32_MIN;
const volatile int32_t *p=values;int n=ROW
assert(n>0 && n<(int)sizeof row);puts("audio-pd row bounded PASS");}
'''.replace('ROW',row),'c11',a.cc)
    report=dict(passed=True,hardware_verified=False,transport_substituted=True,cases=cases,
                source_sha256={n:hashlib.sha256((pkg/n).read_bytes()).hexdigest() for n in ('AudioProbe.cpp','ShengAudioService.cpp','NuwaAudioPd.h','BootLog.c')})
    (a.work_dir/'report.json').write_text(json.dumps(report,indent=2)+'\n')


if __name__=='__main__':main()
