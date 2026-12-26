// SPDX-License-Identifier: BSD-2-Clause
static uint8_t bb_iccid[2][CBD_ICCID_BYTES], bb_imsi[2][CBD_IMSI_BYTES];
static uint8_t bb_iccid_known[2], bb_imsi_known[2];
static uint8_t bb_slot_prov_ready[2];
static uint32_t bb_iccid_time[2];
// The activation indication (coachz_bb_data.h) to the BSP client that registered, with slot 1 & slot 2 ICCID/IMSI.
// When include_sim_identity is false, emit only the base activation + DSDS capability TLVs (no 0x4f/0x50/0x51/ICCID/IMSI)
// so CommCenter transitions isBasebandActivated() to true first before receiving 0 -> kProvisioned per-slot transitions.
static void bb_activation_indicate(bool include_sim_identity = true)
{
  if (!mcRegistered()) return;
  uint8_t tlvs[CBD_ACTIVATION_DUAL_TLVS];
  const bool p0 = include_sim_identity && mcCurrent(0);
  const bool p1 = include_sim_identity && mcCurrent(1);
  // marble has two removable sockets. Never advertise a virtual eUICC.
  const uint8_t emb0 = 0, emb1 = 0;
  const bool s0_ok = p0 && bb_iccid_known[0] && bb_slot_prov_ready[0];
  const bool s1_ok = p1 && bb_iccid_known[1] && bb_slot_prov_ready[1];
  uint32_t t = cbd_activation_state_dual(tlvs, sizeof tlvs,
      p0, s0_ok ? bb_iccid[0] : nullptr,
          (s0_ok && bb_imsi_known[0]) ? bb_imsi[0] : nullptr,
      p1, s1_ok ? bb_iccid[1] : nullptr,
          (s1_ok && bb_imsi_known[1]) ? bb_imsi[1] : nullptr,
      emb0, emb1);
  if (!t) return;
  const uint32_t n = cbq_private_indication(CBD_BSP_ACTIVATION_REGISTER, CBD_SVC_BSP, bb_act_cid, tlvs, t, bb_out, sizeof bb_out);
  if (n) {
    bb_push(bb_act_channel, bb_out, n);
    mcCount(include_sim_identity ? 2 : 1);
    native_xigua_carrier[3] = unsigned(s0_ok) | (unsigned(s1_ok) << 1);
  }
}

static void bb_activation_prov_poll(uint32_t now)
{
  bool release = false;
  for (unsigned s = 0; s < 2; ++s) {
    if (!mcCurrent(s) || !bb_iccid_known[s] || bb_slot_prov_ready[s]) continue;
    if (bb_nas_slot_registered(s) || (now - bb_iccid_time[s] >= 4000u)) {
      bb_slot_prov_ready[s] = 1;
      mcCount(10 + s);
      release = true;
    }
  }
  if (release) bb_activation_indicate(true);
}

// CommCenter's own EF_ICCID and EF_IMSI reads: client, transaction, file and slot (0 or 1). Never logged.
struct bb_sim_read {
  uint8_t used, channel, cid, sim_slot;
  uint16_t txn, file;
  uint32_t client, generation, route, sent;
};
static bb_sim_read bb_sim_reads[16];
static uint32_t bb_sim_next;
static void bb_sim_request(const struct cbq_result &r, const uint8_t *sdu)
{
  mlObserve(r,sdu,r.len);
  if (r.service != CBD_SVC_UIM || r.channel >= CBQ_CHANNELS || !sdu ||
      r.len < 7 || cbd_rd16(sdu+5) != r.len-7 || !mcClient(r)) return;
  const uint16_t txn=cbd_rd16(sdu+1);
  for (auto &q : bb_sim_reads)
    if (q.used && q.channel == r.channel && q.cid == r.cid && q.txn == txn) q.used=0;
  const uint32_t file = cbd_uim_read_file(sdu, r.len);
  if (file != CBD_EF_ICCID && file != CBD_EF_IMSI) return;
  const int slot = mcSubscription(sdu, r.len);
  if (slot < 0 || !mcCurrent(unsigned(slot))) { mcCount(8); return; }
  const unsigned index = r.local_port - CBQ_PORT_BASE;
  bb_sim_reads[bb_sim_next++ % 16] = { 1, r.channel, r.cid, uint8_t(slot), txn, uint16_t(file),
      index, bb_qmux.generation[index], mcRoute[slot], bb_now_ms() };
  mcCount(4 + unsigned(slot));
}
static void bb_sim_answer(const struct cbq_result &r, const uint8_t *sdu, uint32_t n)
{
  mlObserve(r,sdu,n);
  if (r.service != CBD_SVC_UIM || !sdu || n < 7u || sdu[0] != 2u ||
      cbd_rd16(sdu + 3) != CBD_UIM_READ_TRANSPARENT || cbd_rd16(sdu+5) != n-7) return;
  for (auto &q : bb_sim_reads) {
    if (!q.used || q.channel != r.channel || q.cid != r.cid || q.txn != cbd_rd16(sdu + 1)) continue;
    q.used = 0;
    const unsigned s = q.sim_slot;
    if (s >= 2 || !mcClient(r) || q.client != r.local_port - CBQ_PORT_BASE ||
        bb_qmux.generation[q.client] != q.generation || !mcCurrent(s) ||
        q.route != mcRoute[s] || bb_now_ms() - q.sent >= 10000u) { mcCount(9); return; }
    uint8_t ef[16], value[CBD_ICCID_BYTES];
    const uint32_t len = cbd_uim_read_content(sdu, n, ef, sizeof ef);
    const bool iccid = q.file == CBD_EF_ICCID;
    if (iccid ? !cbd_iccid_from_ef(ef, len, value) : !cbd_imsi_from_ef(ef, len, value)) return;
    uint8_t *have = iccid ? bb_iccid[s] : bb_imsi[s];
    uint8_t *known = iccid ? &bb_iccid_known[s] : &bb_imsi_known[s];
    const uint32_t size = iccid ? CBD_ICCID_BYTES : CBD_IMSI_BYTES;
    if (*known && !memcmp(value, have, size)) return;
    if (iccid && *known) mcForget(s);
    memcpy(have, value, size); *known = 1;
    mcCount(6 + s);
    if (iccid) {
      bb_iccid_time[s] = bb_now_ms();
      if (bb_nas_slot_registered(s)) bb_slot_prov_ready[s] = 1;
    }
    if (bb_slot_prov_ready[s]) bb_activation_indicate();
    return;
  }
}

