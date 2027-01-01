/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_NAS_CONTROL_LIFETIME_H
#define XIGUA_NAS_CONTROL_LIFETIME_H
#include <stdint.h>
#include <stddef.h>
/* Supplied by the actual MPSS/GLINK owner, independently of WDS activity. */
typedef struct {uint64_t epoch;uint64_t deadline_ms;unsigned admitted,sim_verified,alias_verified;} XiguaNasControlOwner;
static inline int xigua_nas_control_ready(XiguaNasControlOwner o,uint64_t now){return o.epoch&&o.admitted==1&&o.sim_verified==1&&o.alias_verified==1&&(o.deadline_ms==0||now<o.deadline_ms);}
static inline unsigned xigua_nas_u16(const uint8_t *p){return p[0]|(unsigned)p[1]<<8;}
static inline int xigua_nas_signal_field_valid(unsigned t,const uint8_t *p,unsigned n){
 if(!p||!((t==0x14&&n==6)||(t==0x17&&n==4)))return 0;
 int rsrp=(int16_t)xigua_nas_u16(p+(t==0x14?2:0));return rsrp>=-160&&rsrp<=-40;
}
/* Validate genuine fields, including no-service states; do not infer a RAT
 * from packet connectivity. The caller verifies peer, binding and freshness. */
static inline int xigua_nas_control_indication_valid(const uint8_t *p,size_t n){
 if(!p||n<7||n>2048||p[0]!=4||xigua_nas_u16(p+5)!=n-7)return 0;
 unsigned msg=xigua_nas_u16(p+3),known=0;uint8_t seen[32]={0};if(msg!=0x4e&&msg!=0x51)return 0;
 for(size_t at=7;at<n;){
  if(n-at<3)return 0;
  unsigned t=p[at],z=xigua_nas_u16(p+at+1);at+=3;
  if(z>n-at||(seen[t/8]&(1u<<(t%8))))return 0;
  seen[t/8]|=(uint8_t)(1u<<(t%8));const uint8_t *v=p+at;
  if(msg==0x4e&&(t==0x14||t==0x4c)){if(z!=3||v[2]>1)return 0;known=1;}
  else if(msg==0x4e&&(t==0x19||t==0x4d)){
   if(z<29||v[0]>1||v[2]>1||v[4]>1||v[6]>1||v[8]>1||v[11]>1||v[16]>1||v[19]>1||v[26]>1||(v[6]&&v[7]>1))return 0;
   known=1;
  }else if(msg==0x51&&(t==0x14||t==0x17)){
   if((t==0x14&&z!=6)||(t==0x17&&z!=4))return 0;
   known|=(unsigned)xigua_nas_signal_field_valid(t,v,z);
  }else if(msg==0x51&&t==0x18&&z!=2)return 0;
  at+=z;
 }return known!=0;
}
#endif
