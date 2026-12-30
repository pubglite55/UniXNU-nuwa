#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Execute production audioThread/waitUp with substituted hardware dependencies.

This verifies initialization control flow, not DSP firmware or audible output.
A non-zero FastRPC result must remain diagnosable and must never bypass readiness.
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PREFIX = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#define NUWA_AUDIO_CS35L41 1
using wait_result_t = int;
using thread_t = int;
static constexpr unsigned kBusCount=2, kIntentSize=2048, kIntentCount=4;
static constexpr unsigned ShengAudioOutputReady=2, KERN_SUCCESS=0;
struct Control { unsigned state; } control;
struct ShengAdspChannel {} channel;
struct ShengAdspClient { void (*state)(void *,int); void (*receive)(void *,const uint8_t *,uint32_t); };
struct { unsigned serving,failed,want,up,toneMs,mode; ShengAdspChannel *channel; Control *ctl; } gAudio;
static volatile int32_t native_audio_pd[10], native_audio_stats[16];
static int failure, pd_stage, pd_calls, ready_calls, graph_calls, serve_calls, published;
static bool pd_ok, remote_up;
static uint64_t ticks;
static void thread_set_thread_name(int,const char*){}
static int current_thread(){return 1;}
static uint64_t nowMs(){return ticks;}
static void IOSleep(unsigned ms){ticks+=ms;if(remote_up && ticks>=30)gAudio.up=1;}
static void stage(int n){native_audio_stats[0]=n;}
static void fail(int n){stage(-n);}
static bool setupBuffer(){return failure!=10;}
static bool setupShared(){return failure!=12;}
static bool publishService(){published++;return failure!=58;}
static bool setupSmmu(){return failure!=11;}
static bool setupPins(){return failure!=20;}
static bool setupClocks(){return failure!=30;}
static bool setupBus(unsigned){return failure!=31;}
static bool setupAmps(){return failure!=40;}
static void dspState(void*,int){}
static void dspReceive(void*,const uint8_t*,uint32_t){}
static ShengAdspChannel *sheng_adsp_channel(const char *name,unsigned,unsigned,int,const ShengAdspClient*,void*){
 assert(!strcmp(name,"adsp_apps"));return failure==50?nullptr:&channel;
}
static bool startAudioPd(){assert(published==1);++pd_calls;native_audio_pd[0]=pd_stage;
 native_audio_pd[4]=pd_ok?0:static_cast<int32_t>(0x80000484u);return pd_ok;}
static void IOLog(const char*,...){}
static bool dspReady(){assert(gAudio.up);++ready_calls;if(failure==51){fail(51);return false;}return true;}
static bool openGraphs(){assert(ready_calls==1);++graph_calls;if(failure==52){fail(52);return false;}return true;}
static void playTone(){}
static bool micBringUp(){return true;}
static void lockSoundThread(void*,wait_result_t){}
static unsigned kernel_thread_start(void(*)(void*,wait_result_t),void*,thread_t *t){*t=1;return 0;}
static void thread_deallocate(thread_t){}
static void serve(unsigned){++serve_calls;}
'''
MAIN = r'''
static unsigned cases;
static void reset(int f=0,bool pd=true,bool up=true,int diagnostic=5){
 gAudio={};control={};gAudio.ctl=&control;gAudio.want=1;
 for(auto &v:native_audio_pd){v=0;}
 for(auto &v:native_audio_stats){v=0;}
 failure=f;pd_ok=pd;remote_up=up;pd_stage=diagnostic;ticks=0;
 pd_calls=ready_calls=graph_calls=serve_calls=published=0;
}
static void expect_ready(){
 assert(native_audio_stats[0]==60 && gAudio.serving && !gAudio.failed);
 assert(control.state & ShengAudioOutputReady);assert(ready_calls==1 && graph_calls==1 && serve_calls==1);++cases;
}
static void expect_failed(int expected){
 assert(native_audio_stats[0]==-expected && gAudio.failed && !gAudio.serving && !gAudio.want);
 assert(!(control.state & ShengAudioOutputReady) && !serve_calls);++cases;
}
int main(){
 reset();audioThread(nullptr,0);expect_ready();
 // The exact failing c4cb514 RPC result may fall back only through real waitUp.
 for(int diagnostic=-1;diagnostic>=-11;--diagnostic){
   reset(0,false,true,diagnostic);audioThread(nullptr,0);expect_ready();
   assert(native_audio_pd[0]==diagnostic); // do not erase the original error stage
   assert(static_cast<uint32_t>(native_audio_pd[4])==0x80000484u);
 }
 reset(0,false,false,-11);audioThread(nullptr,0);expect_failed(51);
 assert(ticks==60000 && !ready_calls && !graph_calls && pd_calls==1 && native_audio_pd[0]==-11);
 reset(0,true,false);audioThread(nullptr,0);expect_failed(51);
 assert(!ready_calls && !graph_calls);
 reset(51,false,true,-11);audioThread(nullptr,0);expect_failed(51);assert(ready_calls==1 && !graph_calls);
 reset(52,false,true,-11);audioThread(nullptr,0);expect_failed(52);assert(graph_calls==1);
 for(int f:{10,12,58,11,20,30,31,40,50}){
   reset(f);audioThread(nullptr,0);expect_failed(f==12?10:f);assert(!pd_calls && !ready_calls && !graph_calls);
 }
 std::printf("PASS: %u audioThread cases; original RPC diagnostics, readiness and InitGuard gates (hardware substituted)\n",cases);
}
'''


def function(text, name):
    match = re.search(r'^(?:void|bool) ' + name + r'\(.*?\n}', text, re.M | re.S)
    if not match:
        raise ValueError('Missing production function: ' + name)
    return match.group(0)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--work-dir', type=Path, required=True)
    p.add_argument('--audio-source', type=Path, default=ROOT/'package/AudioProbe.cpp')
    p.add_argument('--cxx', default='clang++')
    a = p.parse_args()
    source = a.audio_source.read_text(encoding='utf-8')
    unit = PREFIX + function(source, 'waitUp') + '\n' + function(source, 'audioThread') + '\n' + MAIN
    a.work_dir.mkdir(parents=True, exist_ok=True)
    cpp = a.work_dir/'audio-init.cpp'
    cpp.write_text(unit, encoding='utf-8')
    results = []
    for standard in ('c++17', 'gnu++2b'):
        exe = a.work_dir/('audio-init-'+standard+('.exe' if sys.platform=='win32' else ''))
        subprocess.run([a.cxx, '-std='+standard, '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(exe)], check=True)
        r = subprocess.run([str(exe.resolve())], capture_output=True, text=True)
        if r.returncode:
            print(r.stdout+r.stderr, file=sys.stderr)
            r.check_returncode()
        print(standard+': '+r.stdout.strip())
        results.append(dict(standard=standard, output=r.stdout.strip()))
    report = dict(passed=True, hardware_verified=False, hardware_dependencies_substituted=True,
                  source_sha256=hashlib.sha256(source.encode()).hexdigest(), results=results)
    (a.work_dir/'report.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')


if __name__ == '__main__':
    main()
