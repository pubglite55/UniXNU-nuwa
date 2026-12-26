// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only CommCenter may originate, answer or end a call.
struct MarbleVoiceReadiness {
    uint64_t binding;
    unsigned generation;
    bool subscribed, registered, voiceAvailable;
    bool signalling() const {
        return binding && generation && subscribed && registered && voiceAvailable;
    }
};
extern "C" { extern volatile int32_t native_xigua_ims2[36]; }
static MarbleVoiceReadiness mtLive(const MarbleTelClient &c,unsigned sub=0) {
    const auto *v=mtStats(sub),*b=sub?native_xigua_ims2:native_xigua_ims;
    return {c.epoch,c.generation,c.allocated && c.bound && c.kind==MTCalls &&
              v[38] && !v[37] && !v[9],
            v[15]==2 && !v[11] && b[15]==int(sub+1) && b[16]==2 && b[23] && b[29]==int(5+sub) &&
              (!sub || (b[0] && c.route==0x202 && b[7] && !b[8])) &&
              !b[26] && !b[34] && !b[35],
            v[18]==2 && v[21]==1};
}
// A packet-only NR domain can still carry ordinary calls. Only expose
// that capability while the same line has fresh cellular IMS voice service.
static bool mtCellularVoice(unsigned sub,unsigned now) {
    const auto &ims=mt[sub][0],&voice=mt[sub][2];
    const auto route=mtRoute(sub);
    return route && ims.route==route && voice.route==route &&
        ims.epoch==bb_native_control.epoch && voice.epoch==ims.epoch &&
        mtOwns(ims,mtQueries[MTAReg].service) && ims.bound &&
        mtOwns(voice,mtQueries[MTCalls].service) && mtStats(sub)[19]==1 &&
        int32_t(now-ims.next)<15000 && mtLive(voice,sub).signalling();
}
