#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Exercise the full production Apple80211 dispatcher and reply serialization.

OS copy operations and the Wi-Fi station are substituted. No firmware, RF,
airportd, DHCP or Internet connectivity is verified by this host gate.
"""
import argparse
import ast
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def between(text, start, end):
    return start + text.split(start, 1)[1].split(end, 1)[0]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--work-dir', type=Path, required=True)
    p.add_argument('--cxx', default='clang++')
    p.add_argument('--standard', choices=('c++17', 'gnu++2b'), default='c++17')
    p.add_argument('--no-sanitize', action='store_true')
    p.add_argument('--wifi-source', type=Path, default=ROOT/'package/WifiNet.cpp')
    a = p.parse_args()
    source = a.wifi_source.read_text(encoding='utf-8')
    # Auto-join compatibility surface: wifid needs RSSI bounds (106) and property sets (383), and
    # gets a kEvPowerChanged nudge when the radio is ready but no join request has arrived.
    for marker in ('kRssiBounds = 106', 'kSetProperty = 383', 'auto-join nudge at %us'):
        assert marker in source, marker
    # Reuse only the existing substitute declarations, never execute its runner.
    tree = ast.parse((ROOT/'scripts/check-wifi-association.py').read_text(encoding='utf-8'))
    prefix = next(ast.literal_eval(n.value) for n in tree.body if isinstance(n, ast.Assign)
                  and any(isinstance(t, ast.Name) and t.id == 'prefix' for t in n.targets))
    prefix = prefix.replace('#include "WifiScanPolicy.h"', '#include "WifiScanPolicy.h"\n#include "WifiScanResult.h"\n#include <cstdlib>\n#include <initializer_list>')
    request = between(source, 'struct apple80211req {', '\n// request types')
    prefix = prefix.replace('struct apple80211req { uint32_t req_len; user_addr_t req_data; uint32_t req_kernel = 0; };', request)
    prefix = prefix.replace('static constexpr uint32_t kScanReq = 10, kScanTypeCached = 3;', '')
    start = prefix.index('static int map_state(')
    prefix = prefix[:start] + prefix[prefix.index('\n', start):]
    prefix = prefix.replace('static int mock_bss_count = 0;\nstatic int nw_wifi_bss_count_mock() { return mock_bss_count; }', '''static std::vector<nw_bss_info> bsses;
static int nw_wifi_bss_count_mock() { return static_cast<int>(bsses.size()); }
static int nw_wifi_bss_get_mock(int i,nw_bss_info *b){if(i<0 || i>=static_cast<int>(bsses.size()))return -1;*b=bsses[i];return 0;}
#define nw_wifi_bss_get nw_wifi_bss_get_mock''')
    start = prefix.index('static int copy_out(')
    end = prefix.index('static int nw_wifi_connect_mock(', start)
    prefix = prefix[:start] + prefix[end:]
    substitutes = r'''
static bool reg_locked;
static bool *gLock=&reg_locked;
static void lck_mtx_lock(bool *lock){assert(lock && !*lock);*lock=true;}
static void lck_mtx_unlock(bool *lock){assert(lock && *lock);*lock=false;}
static struct {
 const char *cc;
 std::vector<nw_wifi_channel> rows;
} snapshot;
static unsigned snapshot_reads;
// Implement the declared driver ABI: country and rows are copied together, never pre-filtered.
extern "C" int nw_wifi_channels_get(nw_wifi_channel *out,int capacity,char *cc){
 assert(reg_locked && out && cc && capacity==NW_WIFI_CHANNELS_MAX);
 assert(snapshot.rows.size()<=static_cast<size_t>(capacity));
 ++snapshot_reads;
 std::memcpy(cc,snapshot.cc,3);
 if(!snapshot.rows.empty()) std::memcpy(out,snapshot.rows.data(),snapshot.rows.size()*sizeof(*out));
 return static_cast<int>(snapshot.rows.size());
}
static unsigned fail_allocation, outstanding;
static void *IOMallocData(size_t n){
 assert(!reg_locked);
 if(fail_allocation && !--fail_allocation) return nullptr;
 ++outstanding;return std::malloc(n);
}
static void IOFreeData(void *p,size_t){assert(!reg_locked && outstanding);--outstanding;std::free(p);}
static int copyout(const void *src,user_addr_t dst,size_t n){assert(!reg_locked);if(copy_fault)return EFAULT;std::memcpy(reinterpret_cast<void*>(dst),src,n);return 0;}
static uint64_t mach_continuous_time(){return 100000000000ull;}
static void absolutetime_to_nanoseconds(uint64_t value,uint64_t *out){*out=value;}
// Darwin's libc already declares strlcpy. Keep the substitute private; expose
// the same declaration on Windows so this host catches a future name collision.
#if defined(_WIN32)
extern "C" size_t strlcpy(char *,const char *,size_t);
#endif
static size_t host_strlcpy(char *dst,const char *src,size_t n){size_t len=std::strlen(src);if(n){size_t count=len<n-1?len:n-1;std::memcpy(dst,src,count);dst[count]=0;}return len;}
#define strlcpy host_strlcpy
'''
    types = between(source, '// request types', '\nifnet_t gIf;')
    notifications = between(source, 'void post_event(', '// ---- what the module tells us ----')
    callbacks = between(source, 'void on_connect_done(', '// What the address configuration exchanges')
    helpers = between(source, 'void fill_channel(', 'unsigned gResultsShown;')
    dispatch = between(source, '// The regulatory country as', "// if_ioctl's interface argument")
    test = r'''
static unsigned cases;
static apple80211req request(int type,void *data,uint32_t bytes,bool kernel=false){
 apple80211req r{};r.req_type=type;r.req_len=bytes;r.req_data=reinterpret_cast<user_addr_t>(data);r.req_kernel=kernel?1:0;return r;
}
static void checked(bool set,apple80211req &r,int result=0){assert(apple80211(set,r)==result);assert(!outstanding && !reg_locked);++cases;}
static nw_bss_info bss(const char *cc,int rssi){
 nw_bss_info b{};b.signal_dbm=static_cast<int8_t>(rssi);b.freq_mhz=2437;
 b.ssid_len=3;std::memcpy(b.ssid,"902",3);b.ie_len=5;b.ie[0]=7;b.ie[1]=3;
 b.ie[2]=cc[0];b.ie[3]=cc[1];b.ie[4]=' ';return b;
}
static nw_wifi_channel row(uint32_t mhz,uint8_t band,uint32_t flags=0,uint32_t original=0){
 nw_wifi_channel c{};c.freq_mhz=mhz;c.band=band;c.flags=flags;c.orig_flags=original;return c;
}
static void reg_get(apple80211req &r,int result=0){
 const unsigned before=snapshot_reads;
 checked(false,r,result);
 assert(snapshot_reads==before+(gPower && physical.state!=NW_STA_OFF ? 1u : 0u));
}
static void check_bytes(const void *data,size_t size,uint8_t byte){
 const auto *p=static_cast<const uint8_t *>(data);
 for(size_t i=0;i<size;++i) assert(p[i]==byte);
}
struct ExpectedChannel { unsigned number, width; bool indoor=false; };
// Match by channel, not the driver's enumeration order. Successful empty and unavailable differ.
static void check_reg(bool kernel,const char *country,int locale,
                      std::initializer_list<ExpectedChannel> expected,int error=0){
 char cc[4]={'?','?','?','!'};
 auto r=request(kCountryCode,cc,3,kernel);reg_get(r);
 assert(r.req_len==3 && !std::memcmp(cc,country,3) && cc[3]=='!');
 r=request(kLocale,nullptr,0,kernel);reg_get(r);assert(r.req_val==locale);
 for(int type:{kSupportedChannels,kHwSupportedChannels}){
  channels_list list;std::memset(&list,0xa5,sizeof list);
  r=request(type,&list,sizeof list,kernel);reg_get(r,error);
  if(error){check_bytes(&list,sizeof list,0xa5);continue;}
  assert(list.version==1 && list.count==expected.size());
  for(const auto &e:expected){
   unsigned i=0;while(i<list.count && list.list[i].channel!=e.number) ++i;
   assert(i<list.count);
   const auto &c=list.list[i];
   const unsigned band=e.number>14 ? SHENG_WIFI_CHANNEL_5GHZ : SHENG_WIFI_CHANNEL_2GHZ;
   assert(c.version==1 && (c.flags & (SHENG_WIFI_CHANNEL_2GHZ|SHENG_WIFI_CHANNEL_5GHZ))==band);
   assert((c.flags&2u) && bool(c.flags&0x80u)==!e.indoor);
  }
  // The list overlays the raw driver buffer: unused entries must not contain filtered rows.
  check_bytes(list.list+list.count,sizeof list.list-list.count*sizeof(channel),0);
 }
 channels_info_native ci;std::memset(&ci,0xa5,sizeof ci);
 r=request(kChannelsInfo,&ci,sizeof ci,kernel);reg_get(r,error);
 if(error){check_bytes(&ci,sizeof ci,0xa5);return;}
 assert(sizeof(ci)==10016 && ci.count==expected.size() && !std::memcmp(ci.country,country,3));
 for(const auto &e:expected){
  unsigned i=0;while(i<ci.count && ci.channel[i]!=e.number) ++i;
  assert(i<ci.count);
  const unsigned spec=(e.number>14 ? 0xd000u : 0x1000u) | e.number;
  assert(ci.channelSpec[i]==spec && ci.firmwareChannelSpec[i]==spec);
  assert(ci.indoor[i]==e.indoor && !ci.dfs[i] && !ci.passive[i]);
  assert(ci.supports40MHz[i]==(e.width>=40) && ci.supports80MHz[i]==(e.width==80));
  assert(ci.channelBitmap[i]==(e.width==80 ? 7u : e.width==40 ? 3u : 1u));
 }
}
static void regulatory_cases(bool kernel){
 bsses={bss("CN",-80),bss("US",-40)};
 snapshot={"00",{}};
 check_reg(kernel,"XX",6,{},EAGAIN);
 // A populated world domain can bootstrap scanning, without adopting the nearby AP's country.
 snapshot.rows={row(2437,NW_BAND_2GHZ),row(5180,NW_BAND_5GHZ,NW_CHAN_NO_IR),row(5260,NW_BAND_5GHZ,NW_CHAN_RADAR)};
 check_reg(kernel,"XX",6,{{6,20}});
 snapshot.rows={row(5180,NW_BAND_5GHZ,NW_CHAN_NO_IR),row(5260,NW_BAND_5GHZ,NW_CHAN_RADAR)};
 check_reg(kernel,"XX",6,{},EAGAIN);
 snapshot.rows={row(5745,NW_BAND_5GHZ,NW_CHAN_INDOOR)};
 check_reg(kernel,"XX",6,{},EAGAIN);
 snapshot={"CN",{
  row(5220,NW_BAND_5GHZ),row(2412,NW_BAND_2GHZ),row(5180,NW_BAND_5GHZ),
  row(2432,NW_BAND_2GHZ),row(5200,NW_BAND_5GHZ),row(5240,NW_BAND_5GHZ),
  row(2472,NW_BAND_2GHZ),row(5745,NW_BAND_5GHZ,NW_CHAN_INDOOR),
  row(5260,NW_BAND_5GHZ,NW_CHAN_RADAR),row(5280,NW_BAND_5GHZ,NW_CHAN_NO_IR),
  row(5300,NW_BAND_5GHZ,NW_CHAN_DISABLED),row(5320,NW_BAND_5GHZ,NW_CHAN_NO_20MHZ),
  row(5955,NW_BAND_6GHZ),row(5500,NW_BAND_5GHZ),row(5500,NW_BAND_5GHZ,0,NW_CHAN_DISABLED)}};
 char hint[3]="JP";auto r=request(kCountryCode,hint,sizeof hint,kernel);checked(true,r);
 check_reg(kernel,"CN",5,{{1,40},{5,40},{13,20},{36,80},{40,80},{44,80},{48,80},{149,20,true}});
 uint32_t value[3]={0,0,0xfeedface};r=request(kLocale,value,8,kernel);reg_get(r);
 assert(value[0]==1 && value[1]==5 && value[2]==0xfeedface);
 value[0]=0;value[1]=0x11223344;r=request(kLocale,value,4,kernel);reg_get(r);
 assert(value[0]==1 && value[1]==0x11223344); // bounded partial copy
 copy_fault=true;
 r=request(kLocale,value,8,kernel);reg_get(r,kernel?0:EFAULT);
 channels_info_native ci{};r=request(kChannelsInfo,&ci,sizeof ci,kernel);reg_get(r,kernel?0:EFAULT);
 copy_fault=false;
 fail_allocation=2;reg_get(r,ENOMEM); // 207's heap reply, after the driver read

 // Same raw count, new restrictions: no stale widths, no duplicate or previously allowed channel.
 for(auto &c:snapshot.rows){
  if(c.freq_mhz==5220) c.flags=NW_CHAN_NO_80MHZ;
  if(c.freq_mhz==2472) c.flags=NW_CHAN_DISABLED;
 }
 bsses[1].ie_len=3; // malformed stronger Country IE and valid weaker IE still cannot override US
 snapshot.cc="US";
 check_reg(kernel,"US",1,{{1,40},{5,40},{36,40},{40,40},{44,40},{48,40},{149,20,true}});
 snapshot.rows={row(5180,NW_BAND_5GHZ,NW_CHAN_DISABLED),row(2437,NW_BAND_2GHZ,NW_CHAN_NO_20MHZ)};
 check_reg(kernel,"US",1,{}); // authoritative, fully filtered table, not a read failure
 bsses.clear();
 snapshot.rows={row(5745,NW_BAND_5GHZ)};
 check_reg(kernel,"US",1,{{149,20}});
 snapshot.rows.clear();
 mock_now_ms+=3999;check_reg(kernel,"XX",6,{},EAGAIN);
 assert(gLastReg.stale && gLastReg.count==1); // diagnostics only, never copied out
 ++mock_now_ms;check_reg(kernel,"XX",6,{},EAGAIN);
 assert(gLastReg.stale && !gLastReg.count);
 snapshot.rows={row(2437,NW_BAND_2GHZ)};
 for(const char *bad:{"XX","C1"}){snapshot.cc=bad;check_reg(kernel,"XX",6,{},EAGAIN);}
 snapshot.cc="CN";
 for(bool power_off:{false,true}){
  check_reg(kernel,"CN",5,{{6,20}});
  if(power_off) gPower=false;else physical.state=NW_STA_OFF;
  check_reg(kernel,"XX",6,{},EAGAIN); // nonempty driver data must not be read while stopped
  assert(gLastReg.stale && !gLastReg.count);
  gPower=true;physical.state=NW_STA_IDLE;
 }
 check_reg(kernel,"CN",5,{{6,20}});
 gLinkSuppressed=true;physical.state=NW_STA_OFF; // visible_status would disguise OFF as IDLE
 check_reg(kernel,"XX",6,{},EAGAIN);
 assert(gLastReg.stale && !gLastReg.count);
 gLinkSuppressed=false;physical.state=NW_STA_IDLE;
}
int main(){
 physical.state=NW_STA_IDLE;
 for(bool kernel:{false,true}) regulatory_cases(kernel);
 // Existing production reply contract, not the earlier value-only substitute.
 uint32_t state[2]={99,99};auto r=request(kState,state,sizeof state);checked(false,r);assert(state[0]==1 && state[1]==0);
 r=request(999,nullptr,0);checked(false,r,EOPNOTSUPP);
 fail_allocation=1;r=request(kLocale,nullptr,0);checked(false,r,ENOMEM);
 // Full set dispatch still queues to the substitute station, never claims RF authorization.
 for(bool kernel:{false,true}){
  assoc_request join{};join.version=1;join.network.ssid_length=4;std::memcpy(join.network.ssid,"test",4);
  join.network.key_length=8;join.network.key_cipher=10;std::memcpy(join.network.key,"fixture!",8);
  physical.state=NW_STA_IDLE;gPower=true;gLinkSuppressed=false;gJoinPending=false;calls=0;
  r=request(kAssociate,&join,sizeof join,kernel);checked(true,r);assert(calls==1 && gJoinPending && physical.state==NW_STA_AUTH);
  r=request(kState,state,sizeof state,kernel);checked(false,r);assert(state[0]==1 && state[1]==2);
  join.network.key_cipher=99;physical.state=NW_STA_IDLE;calls=0;
  r=request(kAssociate,&join,sizeof join,kernel);checked(true,r,EINVAL);assert(calls==0);
 }
 // 22G100: the daemon submits type 20, then reads type 21 after event 9.
 for(bool kernel : {false,true}) {
  for(bool fixed : {false,true}) {
   assoc_request_900 join{};join.version=1;join.mode=2;join.auth_lower=0x10001;join.auth_upper=0x20010;
   auto &net=join.network;net.ssid_length=3;std::memcpy(net.ssid,"902",3);
   const uint8_t ap[6]={2,17,34,51,68,85};if(fixed)std::memcpy(net.bssid,ap,6);
   net.key_version=1;net.key_length=32;net.key_cipher=6;
   for(unsigned i=0;i<32;++i)net.key[i]=uint8_t(i);
   physical={};physical.state=NW_STA_IDLE;gJoinPending=false;calls=0;sent.clear();
   r=request(kAssociate,&join,900,kernel);
   if(!kernel){copy_fault=true;checked(true,r,EFAULT);copy_fault=false;assert(!calls && !gJoinPending);}
   checked(true,r);assert(calls==1 && gJoinPending && gAssocModern && physical.state==NW_STA_AUTH);
   assert(seen_ssid_length==3 && !std::memcmp(seen_ssid,"902",3) && had_bssid==fixed);
   assert(!fixed || !std::memcmp(seen_bssid,ap,6));
   assert(had_key && seen_key_length==64 && !std::memcmp(seen_key,"0001020304050607",16));
   uint32_t auth[4]{};r=request(kAuthType,auth,sizeof auth,kernel);checked(false,r);
   assert(auth[0]==1 && auth[1]==0x10001 && auth[2]==0x20010);
   r=request(kAssociateResult,nullptr,0,kernel);checked(false,r);assert(r.req_val==kAssocPending);
   net.key_cipher=99;auto bad=request(kAssociate,&join,900,kernel);checked(true,bad,EINVAL);
   assert(calls==1 && gJoinPending && physical.state==NW_STA_AUTH && sent.empty());
   std::memcpy(physical.bssid,ap,6);physical.state=fixed?NW_STA_UP:NW_STA_IDLE;
   on_connect_done(fixed?NW_RES_OK:NW_RES_BAD_KEY);
   const int result=fixed?kAssocOk:kAssocBadKey;
   assert(!gJoinPending && sent.size()>=2 && sent[1].code==kEvAssocDone);
   const auto &data=sent[1].data;assert(data.size()==16+540 && !std::memcmp(data.data()+16+0x10,ap,6));
   checked(false,r);assert(r.req_val==result);
   r=request(kAssociateResult,state,sizeof state,kernel);checked(false,r);
   assert(state[0]==1 && state[1]==static_cast<unsigned>(result));
  }
 }
 // Wi-Fi 6 (11ax) HE IE detection, kPhyMode active mode, baudrate sync, kCurrentNetwork fallback.
 {
  const uint8_t ap6[6]={0x02,0xaa,0xbb,0xcc,0xdd,0xee};
  nw_bss_info he{}; std::memcpy(he.bssid,ap6,6); he.freq_mhz=5220; he.signal_dbm=-54; he.ssid_len=6; std::memcpy(he.ssid,"wifi6a",6);
  he.ie[0]=255; he.ie[1]=2; he.ie[2]=35; he.ie[3]=0; he.ie_len=4; // HE Capabilities (EID 255 ext 35)
  bsses={he};
  physical={}; physical.state=NW_STA_UP; physical.freq_mhz=5220; physical.signal_dbm=-54; physical.tx_rate_100kbps=9607;
  physical.ssid_len=6; std::memcpy(physical.ssid,"wifi6a",6); std::memcpy(physical.bssid,ap6,6);
  gPower=true; gLinkSuppressed=false; gJoinPending=true; gAssocModern=true; gAssoc900=true; gKeyed=false;
  on_connect_done(NW_RES_OK);
  uint32_t phy[3]={}; auto pr=request(kPhyMode,phy,sizeof phy); checked(false,pr);
  assert(phy[0]==1 && phy[1]==WIFI_PHY_SUPPORTED_MASK && phy[2]==WIFI_PHY_11AX);
  assert(if_baudrate==960700000ULL);
  // Evict BSS from scan cache: kCurrentNetwork must still serve cached/synthesized record with negative RSSI.
  bsses.clear(); gConnectedBssValid=false; physical.signal_dbm=0;
  sheng_wifi_scan_result cur{}; auto cr=request(kCurrentNetwork,&cur,sizeof cur); checked(false,cr);
  assert(cur.version==1 && cur.rssi==-54 && cur.ch.channel==44 && (cur.ch.flags&SHENG_WIFI_CHANNEL_5GHZ));
  // kCardCaps advertises WPA3-SAE (bit 75 = byte 9 bit 3) for 22G100 IO80211.
  uint8_t caps[19]={}; auto capr=request(kCardCaps,caps,sizeof caps); checked(false,capr);
  assert(capr.req_len==SHENG_WIFI_CAPS_BYTES && (caps[9]&0x08)!=0);
  // kScanResult clips torn trailing IE TLVs while keeping all complete preceding IEs.
  nw_bss_info torn{}; std::memcpy(torn.bssid,ap6,6); torn.freq_mhz=5220; torn.signal_dbm=-50;
  torn.ssid_len=6; std::memcpy(torn.ssid,"wifi6t",6);
  torn.ie[0]=0; torn.ie[1]=6; std::memcpy(torn.ie+2,"wifi6t",6); // 8B SSID IE
  torn.ie[8]=255; torn.ie[9]=2; torn.ie[10]=35; torn.ie[11]=0;   // 4B HE Cap IE -> offset 12
  torn.ie[12]=221; torn.ie[13]=40; torn.ie[14]=0xaa;             // truncated vendor IE (declares 40B, only 1B left)
  torn.ie_len=15;
  bsses={torn}; gScanCursor=0; gResultsShown=24;
  sheng_wifi_scan_result sr{}; auto sreq=request(kScanResult,&sr,sizeof sr); checked(false,sreq);
  assert(sr.elements_length==12 && wifi_proto_detect_ie_phy_caps(sr.elements,sr.elements_length)==WIFI_PHY_11AX);
  // kHeartbeat (481 SET), kExternalPowerState (483 SET/GET).
  {
   auto hbr=request(kHeartbeat,nullptr,0); checked(true,hbr);
   uint8_t ep=1; auto eps=request(kExternalPowerState,&ep,1); checked(true,eps);
   auto epg=request(kExternalPowerState,nullptr,0); checked(false,epg); assert(epg.req_val==1);
   ep=0; eps=request(kExternalPowerState,&ep,1); checked(true,eps);
   epg=request(kExternalPowerState,nullptr,0); checked(false,epg); assert(epg.req_val==0);
   // kRssiBounds (106): {version, rssi_min, rssi_max, rssi_threshold} in dBm. Without this 22G100 wifid
   // keeps threshold=+7 and rejects every auto-join candidate as "Below minimum RSSI threshold".
   int32_t rb[4]={};
   auto rbr=request(kRssiBounds,rb,sizeof rb); checked(false,rbr);
   assert(rb[0]==1 && rb[1]==-100 && rb[2]==-10 && rb[3]==-85);
   int32_t rbk[4]={};
   auto rbkr=request(kRssiBounds,rbk,sizeof rbk,true); checked(false,rbkr);
   assert(rbk[0]==1 && rbk[1]==-100 && rbk[2]==-10 && rbk[3]==-85);
   // kSetProperty (383): wifid's XML property plist is accepted; the first <key> value is logged once.
   const char prop[]="<plist version=\"1.0\"><dict><key>WifidEnumeratedInfra</key><true/></dict></plist>";
   char propbuf[sizeof prop]; std::memcpy(propbuf,prop,sizeof prop);
   auto setprop=request(kSetProperty,propbuf,sizeof prop-1); checked(true,setprop);
   auto setprop2=request(kSetProperty,propbuf,sizeof prop-1); checked(true,setprop2);
  }
 }
 std::printf("PASS: %u production dispatcher cases; regulatory snapshots (locale, country, channels, channels_info), heartbeat/ext-power, rssi_bounds/set-property, reply ABI, errors, simulated legacy and 900-byte joins with result GET, 11ax phy, and fallback current-network (hardware substituted)\n",cases);
}
'''
    unit = prefix + types + substitutes + notifications + callbacks + helpers + dispatch + test
    a.work_dir.mkdir(parents=True, exist_ok=True)
    cpp = a.work_dir/'wifi-dispatch.cpp'
    cpp.write_text(unit, encoding='utf-8')
    exe = a.work_dir/('wifi-dispatch.exe' if sys.platform=='win32' else 'wifi-dispatch')
    subprocess.run([a.cxx,'-std='+a.standard,'-Wall','-Wextra','-Werror','-O1','-g',
                    *([] if a.no_sanitize else ['-fsanitize=address,undefined']),
                    '-I',str(ROOT/'package'),'-I',str(ROOT/'drivers/Ath12kWifi/include'),str(cpp),'-o',str(exe)],check=True)
    r = subprocess.run([str(exe.resolve())],capture_output=True,text=True)
    if r.returncode:
        print(r.stdout+r.stderr,file=sys.stderr)
        r.check_returncode()
    print(r.stdout,end='')
    (a.work_dir/'report.json').write_text(json.dumps(dict(passed=True,hardware_verified=False,
        full_dispatcher=True,station_and_os_substituted=True,sanitizers=not a.no_sanitize,standard=a.standard,
        source_sha256=hashlib.sha256(source.encode()).hexdigest(),output=r.stdout.strip()),indent=2)+'\n',encoding='utf-8')


if __name__ == '__main__':
    main()
