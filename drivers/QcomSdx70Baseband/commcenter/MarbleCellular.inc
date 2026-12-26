// SPDX-License-Identifier: BSD-2-Clause-Patent
// Socket KPI setup adapted from breezeczz/unixnu-xigua cba129f,
// board/package/ios27-usb/wifi/XiguaWifiStation27.cpp (address, assignAddress,
// stationTest). Only the observed WDS settings of pdp_ip0 may be used here.
// The MPSS owner calls this without the bridge lock; never block awaiting RX.
#include <sys/kpi_socket.h>
#include <sys/uio.h>
#include <net/route.h>
#include "MarbleCellularProbe.h"
#include "MarbleLinkSchedule.h"
#include "MarbleCellularService.h"
extern "C" {
extern volatile int32_t native_xigua_link[32],native_xigua_recheck[20];
extern volatile uint64_t marble_system_sleep[24];
extern volatile int32_t native_xigua_service[28];
void marble_cell_config_set(const MarbleCellConfig *);
}
namespace MarbleLink {
struct Link {
    socket_t udp,tcp;
    unsigned index,next,deadline,attempts,used,sent;
    bool assigned,routed,live,announced,verified;
    uint16_t id;
    uint32_t target;
    QmWdsNetwork net;
    uint8_t *buffer;
};
static Link link;
static MarbleLinkSchedule schedule;
static bool checking;
static uint32_t seenWake,seenSample;
static bool awaitingNas;

sockaddr_in address(uint32_t ip, uint16_t port = 0)
{
    sockaddr_in result = {};
    result.sin_len = sizeof result;
    result.sin_family = AF_INET;
    result.sin_addr.s_addr = ip;
    result.sin_port = htons(port);
    return result;
}

static int assignAddress(socket_t socket) {
    ifaliasreq alias = {};
    strlcpy(alias.ifra_name, "pdp_ip0", sizeof alias.ifra_name);
    const sockaddr_in local = address(htonl(link.net.address));
    const sockaddr_in subnet = address(htonl(link.net.mask));
    const sockaddr_in peer = address(htonl(link.net.gateway));
    static_assert(sizeof local == sizeof alias.ifra_addr);
    memcpy(&alias.ifra_addr, &local, sizeof local);
    memcpy(&alias.ifra_mask, &subnet, sizeof subnet);
    memcpy(&alias.ifra_broadaddr, &peer, sizeof peer);
    return sock_ioctl(socket, SIOCAIFADDR, &alias);
}
static int route(bool add) {
    if (!link.index || link.index>UINT16_MAX) return EINVAL;
    socket_t so=nullptr;
    int rc=sock_socket(PF_ROUTE,SOCK_RAW,0,nullptr,nullptr,&so);
    if (rc) return rc;
    struct { rt_msghdr h; sockaddr_in dst,gw,mask; } msg={};
    msg.h.rtm_msglen=sizeof msg;msg.h.rtm_version=RTM_VERSION;
    msg.h.rtm_type=add?RTM_ADD:RTM_DELETE;
    msg.h.rtm_index=(uint16_t)link.index;
    msg.h.rtm_flags=RTF_UP|RTF_GATEWAY|RTF_STATIC|RTF_IFSCOPE;
    msg.h.rtm_addrs=RTA_DST|RTA_GATEWAY|RTA_NETMASK;
    msg.h.rtm_seq=1;
    msg.dst=address(0);msg.gw=address(htonl(link.net.gateway));msg.mask=address(0);
    iovec io={&msg,sizeof msg};msghdr hdr={};hdr.msg_iov=&io;hdr.msg_iovlen=1;
    size_t sent=0;
    rc=sock_send(so,&hdr,MSG_DONTWAIT,&sent);sock_close(so);
    return rc?rc:(sent==sizeof msg?0:EIO);
}
static void closeSocket(socket_t &s) { if (s) {sock_close(s);s=nullptr;} }
static void closeTest() {
    closeSocket(link.udp);closeSocket(link.tcp);
    if (link.buffer) {IOFreeData(link.buffer,2048);link.buffer=nullptr;}
}
static void withdraw() {
    auto *v=native_xigua_link;
    if (link.announced) marble_cell_config_set(nullptr);
    closeTest();checking=false;
    if (link.routed) v[24]=route(false);
    if (link.assigned) {
        socket_t so=nullptr;
        int rc=sock_socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP,nullptr,nullptr,&so);
        if (!rc) {
            ifreq req={};strlcpy(req.ifr_name,"pdp_ip0",sizeof req.ifr_name);
            auto ip=address(htonl(link.net.address));memcpy(&req.ifr_addr,&ip,sizeof ip);
            rc=sock_ioctl(so,SIOCDIFADDR,&req);sock_close(so);
        }
        v[25]=rc;
    }
    v[26]=v[26]+1;v[27]=0;
    // A replacement bearer has its own route, probes and publication.
    link={};schedule={};awaitingNas=false;
    v[20]=0;
}
static int scoped(socket_t socket) {
    const int index=static_cast<int>(link.index);
    int rc=sock_setsockopt(socket,IPPROTO_IP,IP_BOUND_IF,&index,sizeof index);
    int actual=0,bytes=sizeof actual;
    if (!rc) rc=sock_getsockopt(socket,IPPROTO_IP,IP_BOUND_IF,&actual,&bytes);
    if (!rc && (actual!=index || bytes!=sizeof actual)) rc=ENXIO;
    const sockaddr_in local=address(htonl(link.net.address));
    if (!rc) rc=sock_bind(socket,reinterpret_cast<const sockaddr *>(&local));
    sockaddr_in got={};
    if (!rc) rc=sock_getsockname(socket,reinterpret_cast<sockaddr *>(&got),sizeof got);
    if (!rc && (got.sin_family!=AF_INET || got.sin_addr.s_addr!=local.sin_addr.s_addr)) rc=EADDRNOTAVAIL;
    return rc;
}
static int sendBytes(socket_t so,const void *p,size_t n,size_t &sent) {
    iovec io={const_cast<void *>(p),n};msghdr msg={};msg.msg_iov=&io;msg.msg_iovlen=1;sent=0;
    return sock_send(so,&msg,MSG_DONTWAIT,&sent);
}
static int receive(socket_t so,uint8_t *p,size_t n,size_t &received) {
    iovec io={p,n};msghdr msg={};msg.msg_iov=&io;msg.msg_iovlen=1;received=0;
    return sock_receive(so,&msg,MSG_DONTWAIT,&received);
}
static int dnsStart(unsigned now) {
    auto *v=native_xigua_link;
    closeSocket(link.udp);
    const uint32_t dns=link.attempts && mwds_unicast(link.net.dns2)?link.net.dns2:link.net.dns1;
    int rc=sock_socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP,nullptr,nullptr,&link.udp);
    if (!rc) rc=scoped(link.udp);
    if (rc) return rc;
    v[8]=link.index;
    auto peer=address(htonl(dns),53);
    rc=sock_connect(link.udp,reinterpret_cast<const sockaddr *>(&peer),0);
    if (rc) return rc;
    link.id=(uint16_t)((mach_absolute_time()^now)|1);
    const size_t n=mcpQuery(link.buffer,2048,link.id);size_t sent=0;
    if (!n) return EINVAL;
    rc=sendBytes(link.udp,link.buffer,n,sent);
    v[9]=int(++link.attempts);v[10]=(int)sent;
    if (rc || sent!=n) return rc?rc:EIO;
    v[1]=5;link.deadline=now+3500;return 0;
}
static int begin(ifnet_t ifp,const QmWdsNetwork &net) {
    auto *v=native_xigua_link;
    link.live=true;link.index=ifnet_index(ifp);link.net=net;
    v[1]=1;v[3]=int(link.index);v[4]=int(net.mtu);
    if (!link.index || link.index>UINT16_MAX || ifnet_unit(ifp)!=0 ||
        (ifnet_flags(ifp)&(IFF_UP|IFF_RUNNING))!=(IFF_UP|IFF_RUNNING)) return ENETDOWN;
    if (ifnet_mtu(ifp)!=net.mtu && ifnet_set_mtu(ifp,net.mtu)) return EINVAL;
    socket_t so=nullptr;
    int rc=sock_socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP,nullptr,nullptr,&so);
    if (rc) return rc;
    ifreq req={};strlcpy(req.ifr_name,"pdp_ip0",sizeof req.ifr_name);
    rc=sock_ioctl(so,SIOCGIFADDR,&req);
    if (!rc) {sock_close(so);return EADDRINUSE;}
    if (rc!=EADDRNOTAVAIL && rc!=ENXIO) {sock_close(so);return rc;}
    v[1]=2;
    rc=assignAddress(so);v[5]=rc;
    if (!rc) {
        link.assigned=true;
        rc=sock_ioctl(so,SIOCGIFADDR,&req);
        sockaddr_in assigned={};memcpy(&assigned,&req.ifr_addr,sizeof assigned);
        if (!rc && (assigned.sin_family!=AF_INET || assigned.sin_addr.s_addr!=htonl(net.address))) rc=EADDRNOTAVAIL;
        v[6]=!rc;
    }
    sock_close(so);
    if (rc) return rc;
    v[1]=3;
    rc=route(true);v[7]=rc;
    if (rc) return rc;
    link.routed=true;v[27]=1;v[1]=4;
    return 0;
}
static int startTest(unsigned now,unsigned reason,unsigned wake,unsigned user,unsigned rat) {
    auto *v=native_xigua_link;
    auto *r=native_xigua_recheck;
    marbleLinkRecord(schedule,reason,now,wake,user,rat);
    r[1]=schedule.count;r[4]=reason;r[5]=rat;r[6]=wake;r[7]=user;r[8]=now;
    checking=true;
    link.sent=link.used=link.attempts=link.target=0;
    for (unsigned i=8;i<=22;++i) v[i]=0;
    v[1]=4;v[2]=0;
    link.buffer=static_cast<uint8_t *>(IOMallocData(2048));
    if (!link.buffer) return ENOMEM;
    v[21]=int(native_xigua_wan[16]);v[22]=int(native_xigua_wan[14]);
    return dnsStart(now);
}
static int advance(unsigned now) {
    auto *v=native_xigua_link;
    const bool timeout=int32_t(now-link.deadline)>=0;
    size_t n=0;int rc=0;
    if (v[1]==5) {
        rc=receive(link.udp,link.buffer,2048,n);
        if (rc==EWOULDBLOCK && !timeout) return 0;
        if (rc || !n) {
            if (link.attempts<3) return dnsStart(now);
            return timeout?ETIMEDOUT:(rc?rc:EIO);
        }
        v[11]=(int)n;
        link.target=mcpAnswer(link.buffer,n,link.id);
        if (!link.target) return EPROTO;
        v[12]=1;v[1]=6;
        closeSocket(link.udp);
        rc=sock_socket(AF_INET,SOCK_STREAM,IPPROTO_TCP,nullptr,nullptr,&link.tcp);
        if (!rc) rc=scoped(link.tcp);
        if (rc) return rc;
        v[13]=int(link.index);
        auto dst=address(htonl(link.target),80);
        rc=sock_connect(link.tcp,reinterpret_cast<const sockaddr *>(&dst),MSG_DONTWAIT);
        if (rc && rc!=EINPROGRESS) return rc;
        link.deadline=now+8000;return 0;
    }
    if (timeout) return ETIMEDOUT;
    if (v[1]==6) {
        if (!sock_isconnected(link.tcp)) {
            int err=0,len=sizeof err;rc=sock_getsockopt(link.tcp,SOL_SOCKET,SO_ERROR,&err,&len);
            return rc?rc:err;
        }
        v[14]=1;v[1]=7;
    }
    if (v[1]==7) {
        rc=sendBytes(link.tcp,mcpGet+link.sent,sizeof mcpGet-1-link.sent,n);
        if (rc) return rc==EWOULDBLOCK?0:rc;
        if (n>sizeof mcpGet-1-link.sent) return EOVERFLOW;
        link.sent+=(unsigned)n;v[15]=int(link.sent);
        if (link.sent<sizeof mcpGet-1) return 0;
        link.deadline=now+8000;v[1]=8;return 0;
    }
    if (v[1]==8) {
        rc=receive(link.tcp,link.buffer+link.used,2048-link.used,n);
        if (rc) return rc==EWOULDBLOCK?0:rc;
        if (!n || n>2048-link.used) return EPROTO;
        link.used+=(unsigned)n;v[16]=int(link.used);
        if (!mcpSuccess(link.buffer,link.used)) return link.used<2048?0:EPROTO;
        v[17]=1;v[1]=9;closeTest();
        v[18]=int(native_xigua_wan[16])-v[21];v[19]=int(native_xigua_wan[14])-v[22];
        v[20]=v[18]>0 && v[19]>0 && v[8]==v[3] && v[13]==v[3];
    }
    return 0;
}
static void poll(ifnet_t ifp) {
    auto *v=native_xigua_link;
    if (!v[0]) return;
    if (!ifp || !bb_embedded_active() || !native_xigua_wan[28]) {
        if (link.live) withdraw();
        return;
    }
    const unsigned now=bb_now_ms();
    if (link.live && int32_t(now-link.next)<0) return;
    link.next=now+20;
    auto *r=native_xigua_recheck;
    const unsigned wake=unsigned(marble_system_sleep[2]),user=unsigned(marble_system_sleep[23]);
    const bool secondary=bb_embedded.session.config.subscription==2;
    const unsigned rat=unsigned(secondary?native_xigua_nas_routes[1][6]:native_radio_status[2][7]);
    const unsigned sample=unsigned(secondary?native_xigua_nas2[2]:native_radio_status[2][1]);
    if (wake!=seenWake) {
        seenWake=wake;seenSample=sample;awaitingNas=schedule.count!=0;
    }
    if (seenSample!=sample) awaitingNas=false;
    r[16]=wake;r[17]=user;r[18]=awaitingNas;r[19]=sample;
    if (!link.live) {
        const int rc=begin(ifp,bb_embedded.session.settings);
        if (rc) { v[2]=rc;return; }
    }
    if (!link.routed) return;
    // Like xigua bb_embedded_publish, use only an active WDS owner. Do not
    // publish while an unconfirmed handle or an untested interface exists.
    if (!link.announced && native_xigua_service[0]==1 && link.verified &&
        native_xigua_wds[24]>=2 && marbleDataLive(bb_embedded.session.config.subscription)) {
        const auto &n=link.net;
        MarbleCellConfig c={};
        c.active=1;c.index=link.index;c.mtu=n.mtu;c.address=n.address;c.mask=n.mask;
        c.gateway=n.gateway;c.dns1=n.dns1;c.dns2=mwds_unicast(n.dns2)?n.dns2:0;
        marble_cell_config_set(&c);
        link.announced=true;
    }
    int rc=0;
    if (!checking) {
        if (schedule.count && !r[0]) return;
        const unsigned reason=marbleLinkDue(schedule,now,wake,user,rat,marbleDataLive(bb_embedded.session.config.subscription) && !awaitingNas);
        if (!reason) return;
        rc=startTest(now,reason,wake,user,rat);
    } else rc=advance(now);
    if (rc || v[1]==9) {
        checking=false;
        if (!rc && !v[20]) rc=EIO;
        if (rc) {
            v[2]=rc;r[3]=r[3]+1;r[13]=v[1];r[14]=rc;r[15]=schedule.count;closeTest();
        } else {
            link.verified=true;r[2]=r[2]+1;
            if (rat && rat==schedule.rat && rat<31 && marbleDataLive(bb_embedded.session.config.subscription)) r[9]=r[9]|(1<<rat);
            if (r[4]&MLinkResume) r[10]=r[10]+1;
            if (r[4]&MLinkRat) r[11]=r[11]+1;
            if (r[4]&MLinkUser) r[12]=r[12]+1;
        }
    }
}
}
