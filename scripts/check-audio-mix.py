#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Run the HAL output callbacks with synthetic PCM and a local control page."""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

DECL = r'''
#include <assert.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "ShengAudioAbi.h"
typedef uint32_t UInt32, AudioObjectID;
typedef int OSStatus;
typedef float Float32;
typedef double Float64;
typedef void *AudioServerPlugInDriverRef;
typedef struct { double mSampleTime; } Stamp;
typedef struct { Stamp mOutputTime, mCurrentTime, mInputTime; } AudioServerPlugInIOCycleInfo;
enum {kSpeakerDevice=2,kOutStream=3,kInStream=4,kMicDevice=6,kActuatorDevice=7,kActuatorStream=8,
      kSpeakerTelemetryStream=9,kSpeakerTapStream=10,kMicChannels=1,
      kAudioServerPlugInIOOperationWriteMix=1,kAudioServerPlugInIOOperationReadInput=2,
      kAudioHardwareIllegalOperationError=-1};
static _Alignas(8) unsigned char page[4096];
static ShengAudioControl *gControl;
static int16_t gOut[SHENG_AUDIO_RING_FRAMES*2],gIn[SHENG_AUDIO_RING_FRAMES];
static atomic_uint gMicMute;
static double gHostTicksPerFrame=400, kRate=48000;
static unsigned previews;
static Float32 gVolume=1;
static Float32 gain(void){return gVolume;}
static uint64_t mach_absolute_time(void){return 400000;}
static void noteThread(ShengAudioDiag *d){(void)d;}
static bool gActStreaming;
static UInt32 gActSilentFrames, haptic_calls, haptic_last_amp, haptic_last_dur;
static inline void sendHaptic(uint32_t amp, uint32_t dur_ms){haptic_calls++; haptic_last_amp=amp; haptic_last_dur=dur_ms;}
#define os_log_info(...) ((void)++previews)
#define os_log_error(...) ((void)0)
'''

TEST = r'''
static AudioServerPlugInIOCycleInfo info;
static int writeBlock(float *p, unsigned frames, unsigned stream, unsigned pos){
    info.mOutputTime.mSampleTime=pos;
    return DoIOOperation(NULL,stream==kOutStream?kSpeakerDevice:kActuatorDevice,stream,42,
                         kAudioServerPlugInIOOperationWriteMix,frames,&info,p,NULL);
}
int main(void){
    gControl=(ShengAudioControl*)page;
    ShengAudioDiag *diag=(ShengAudioDiag*)(page+SHENG_AUDIO_DIAG_OFFSET);
    ShengAudioRoute *r=audioRoute();
    noteRoute(kSpeakerDevice,0,true); noteRoute(kSpeakerDevice,0,true);
    noteRoute(kSpeakerDevice,UINT32_MAX,true); noteRoute(kSpeakerDevice,0,false);
    noteRoute(kActuatorDevice,77,true);noteRoute(kMicDevice,9,false);
    assert(r->out_clients==2 && r->starts[0]==3 && r->stops[0]==1 && r->starts[2]==1 && r->stops[1]==1);
    for(unsigned i=1;i<=SHENG_AUDIO_CLIENT_SLOTS;i++)noteRoute(kSpeakerDevice,i,true);
    assert(r->out_clients==SHENG_AUDIO_CLIENT_SLOTS && r->clients_full);
    float zero[]={0,-0.0f}, tiny[]={0x1p-149f,0}, invalid[]={NAN,INFINITY}, block[]={0.5f,-0.5f,1,-1};
    assert(!writeBlock(NULL,0,kOutStream,0));
    assert(writeBlock(NULL,1,kOutStream,0)==kAudioHardwareIllegalOperationError && !diag->writes);
    assert(!writeBlock(zero,1,kOutStream,0) && r->silent_writes==1);
    assert(gControl->volume_gain_q24 == (1u << 24));
    assert(!writeBlock(tiny,1,kOutStream,1) && r->tiny_writes==1 && r->peak_bits==1);
    assert(!writeBlock(invalid,1,kOutStream,2) && r->invalid_writes==1 && !gOut[4] && !gOut[5]);
    assert(!diag->mix_peak && r->last_client==42 && r->last_stream==kOutStream);
    gVolume=0; assert(!writeBlock(block,2,kOutStream,3) && diag->mix_peak==32767 && !gOut[6] && !gOut[9]);
    assert(gControl->volume_gain_q24 == 0);
    gVolume=1; assert(!writeBlock(block,2,kOutStream,SHENG_AUDIO_RING_FRAMES-1));
    assert(gControl->volume_gain_q24 == (1u << 24));
    assert(gOut[SHENG_AUDIO_RING_FRAMES*2-2]==16383 && gOut[SHENG_AUDIO_RING_FRAMES*2-1]==-16383);
    assert(gOut[0]==32767 && gOut[1]==-32767 && gControl->out_written==SHENG_AUDIO_RING_FRAMES+1);
    for(unsigned i=0;i<8;i++) assert(!writeBlock(zero,1,kOutStream,100+i));
    assert(previews==8 && diag->writes==13 && r->silent_writes==9 && r->peak_bits==0x3f800000u);
    assert(!writeBlock(block,1,kActuatorStream,0) && r->actuator_signal==1 && r->actuator_writes==1);
    assert(haptic_calls==1 && haptic_last_amp>36u && haptic_last_amp<=0x7fu && haptic_last_dur>=8u);
    float act_silent[192]={0};
    assert(!writeBlock(act_silent,192,kActuatorStream,1) && haptic_calls==2 && haptic_last_amp==0u && haptic_last_dur==0u);
    assert(diag->writes==13 && gOut[0]==32767);
    float tap[]={1,1,7.5f};
    assert(streamChannels(kSpeakerTelemetryStream)==4u && streamChannels(kSpeakerTapStream)==2u && streamChannels(kOutStream)==2u);
    assert(!DoIOOperation(NULL,2,kSpeakerTapStream,42,kAudioServerPlugInIOOperationReadInput,1,&info,tap,NULL));
    assert(!tap[0] && !tap[1] && tap[2]==7.5f && diag->writes==13 && previews==8);
    float telem[]={1,2,3,4,5,6,7,8,9.25f};
    assert(!DoIOOperation(NULL,2,kSpeakerTelemetryStream,42,kAudioServerPlugInIOOperationReadInput,2,&info,telem,NULL));
    for(unsigned i=0;i<8;i++) assert(telem[i]==0.0f);
    assert(telem[8]==9.25f && diag->writes==13 && previews==8);
    char row[240]; const ShengAudioRoute *route=r;
    memset(r,0xff,sizeof *r);
    LOG_ROWS
    puts("PASS: HAL routing, exact silence, tiny/nonfinite PCM, bounded preview, gain, wrap, actuator and SHLOG rows (synthetic)");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--work-dir', type=Path, required=True)
    parser.add_argument('--cc', default='clang')
    args = parser.parse_args()
    hal = (ROOT/'hal/ShengAudioPlugIn.c').read_text(encoding='utf-8')
    boot = (ROOT/'package/BootLog.c').read_text(encoding='utf-8')
    channels_fn = hal[hal.index('static inline UInt32 streamChannels('):hal.index('// ---- Kernel service')]
    routes = hal[hal.index('static ShengAudioRoute *audioRoute('):hal.index('static OSStatus StartIO(')]
    callback = hal[hal.index('static inline int16_t toS16('):hal.index('static OSStatus EndIOOperation(')]
    rows = re.findall(r'snprintf\(row, sizeof row, "\[audio-(?:route|mix)\].*?\);', boot, re.S)
    assert len(rows) == 2
    checks = '\n'.join('assert((size_t)' + row[:-1] + ' < sizeof row);' for row in rows)
    assert 'if (!r) noteRoute(o, client, true);' in hal and 'noteRoute(o, client, false);' in hal
    assert '(a->mScope == kAudioObjectPropertyScopeInput) ? 6u : 2u' in hal
    assert 'o == kSpeakerTapStream ? 5u : 1u' in hal
    args.work_dir.mkdir(parents=True, exist_ok=True)
    source = args.work_dir/'hal-mix.c'
    source.write_text(DECL + channels_fn + routes + callback + TEST.replace('LOG_ROWS', checks), encoding='utf-8')
    binary = source.with_suffix('.exe' if sys.platform == 'win32' else '')
    flags = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']
    subprocess.run([args.cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', *flags,
                    '-I', str(ROOT/'package'), str(source), '-o', str(binary), '-lm'], check=True)
    subprocess.run([str(binary.resolve())], check=True)
    dsp = ROOT / 'scripts/check-audio-dsp-host.py'
    if dsp.is_file():
        cc_name = Path(args.cc).name.lower()
        cxx = 'g++' if cc_name.startswith('gcc') else 'clang++' if cc_name.startswith('clang') else 'c++'
        subprocess.run([sys.executable, str(dsp), '--cc', args.cc, '--cxx', cxx], check=True)
    for name in ('check-audioreach-host.py', 'check-cs35l43-host.py'):
        script = ROOT / 'scripts' / name
        if script.is_file():
            subprocess.run([sys.executable, str(script), '--cc', args.cc], check=True)


if __name__ == '__main__':
    main()
