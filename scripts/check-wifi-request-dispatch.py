#!/usr/bin/env python3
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
static bool allocation_failure;
static unsigned outstanding;
static void *IOMallocData(size_t n){if(allocation_failure)return nullptr;++outstanding;return std::malloc(n);}
static void IOFreeData(void *p,size_t){assert(outstanding);--outstanding;std::free(p);}
static int copyout(const void *src,user_addr_t dst,size_t n){if(copy_fault)return EFAULT;std::memcpy(reinterpret_cast<void*>(dst),src,n);return 0;}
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
static void checked(bool set,apple80211req &r,int result=0){assert(apple80211(set,r)==result);assert(!outstanding);++cases;}
static nw_bss_info bss(const char *cc,int rssi){
 nw_bss_info b{};b.signal_dbm=static_cast<int8_t>(rssi);b.freq_mhz=2437;
 b.ssid_len=3;std::memcpy(b.ssid,"902",3);b.ie_len=5;b.ie[0]=7;b.ie[1]=3;
 b.ie[2]=cc[0];b.ie[3]=cc[1];b.ie[4]=' ';return b;
}
int main(){
 physical.state=NW_STA_IDLE;
 for(bool kernel:{false,true}){
  bsses={bss("US",-80),bss("CN",-60)};
  uint32_t value[3]={0,0,0xfeedface};auto r=request(kLocale,value,8,kernel);checked(false,r);
  assert(value[0]==1 && value[1]==5 && value[2]==0xfeedface);
  char cc[4]={};r=request(kCountryCode,cc,3,kernel);checked(false,r);assert(!std::memcmp(cc,"CN\0",3) && r.req_len==3 && cc[3]==0);
  r=request(kLocale,nullptr,0,kernel);checked(false,r);assert(r.req_val==5);
  value[0]=0;value[1]=0x11223344;r=request(kLocale,value,4,kernel);checked(false,r);
  assert(value[0]==1 && value[1]==0x11223344); // bounded partial copy
  copy_fault=true;r=request(kLocale,value,8,kernel);checked(false,r,kernel?0:EFAULT);copy_fault=false;
  for(int type:{kSupportedChannels,kHwSupportedChannels}){
   channels_list list{};r=request(type,&list,sizeof list,kernel);checked(false,r);
   assert(list.version==1 && list.count==26);
   bool ch6=false,ch44=false,ch13=false;
   for(unsigned i=0;i<list.count;i++){
    const auto &c=list.list[i];assert(c.version==1);assert((c.flags&0x80)!=0);
    ch6|=c.channel==6 && (c.flags&8);ch44|=c.channel==44 && (c.flags&16);ch13|=c.channel==13 && (c.flags&8);
   }
   assert(ch6 && ch44 && ch13);
  }
 }
 // Invalid/malformed Country IEs do not override a valid weaker AP.
 bsses={bss("US",-80),bss("CN",-40)};bsses[1].ie_len=3;
 auto r=request(kLocale,nullptr,0);checked(false,r);assert(r.req_val==1);
 bsses.clear();r=request(kLocale,nullptr,0);checked(false,r);assert(r.req_val==6); // current candidate ROW policy only
 char cc[3]={};r=request(kCountryCode,cc,3);checked(false,r);assert(!std::memcmp(cc,"XX\0",3));
 // Existing production reply contract, not the earlier value-only substitute.
 uint32_t state[2]={99,99};r=request(kState,state,sizeof state);checked(false,r);assert(state[0]==1 && state[1]==0);
 r=request(999,nullptr,0);checked(false,r,EOPNOTSUPP);
 allocation_failure=true;r=request(kLocale,nullptr,0);checked(false,r,ENOMEM);allocation_failure=false;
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
 // Wi-Fi 6 (11ax) HE IE detection, kPhyMode active mode, baudrate sync, kCurrentNetwork fallback, kCountryCode SET.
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
  // Persist country code SET when no BSS announces 802.11d.
  char setcc[3]="CN"; auto scc=request(kCountryCode,setcc,3); checked(true,scc);
  char gotcc[3]={}; auto gcc=request(kCountryCode,gotcc,3); checked(false,gcc);
  assert(!std::memcmp(gotcc,"CN\0",3));
  gLastCountry[0]=0;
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
  // kChannelsInfo (207, 10016B), kHeartbeat (481 SET), kExternalPowerState (483 SET/GET).
  {
   bsses={bss("CN",-60)};
   channels_info_native ci{}; auto cir=request(kChannelsInfo,&ci,sizeof ci); checked(false,cir);
   assert(sizeof(ci)==10016 && ci.count==26 && ci.country[0]=='C' && ci.country[1]=='N');
   assert(ci.channel[0]==1 && ci.channelSpec[0]==0x1001 && ci.supports40MHz[0]==1 && ci.supports80MHz[0]==0);
   assert(ci.channel[13]==36 && ci.channelSpec[13]==0xd024 && ci.supports80MHz[13]==1 && ci.dfs[13]==0);
   assert(ci.channel[17]==52 && ci.dfs[17]==1 && ci.passive[17]==1);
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
 std::printf("PASS: %u production dispatcher cases; locale, country, channels, channels_info, heartbeat/ext-power, rssi_bounds/set-property, reply ABI, errors, simulated legacy and 900-byte joins with result GET, 11ax phy, and fallback current-network (hardware substituted)\n",cases);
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
