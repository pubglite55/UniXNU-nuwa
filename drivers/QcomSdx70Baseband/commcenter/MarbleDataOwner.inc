// SPDX-License-Identifier: BSD-2-Clause-Patent
// xigua DPM/WDA state machine, driven only by the MPSS worker under bb_lock.
// A protocol match is necessary but does not establish RX DMA readiness.
extern "C" {
extern volatile uint32_t native_xigua_data[22];
extern volatile int32_t native_ipa_init[20] __attribute__((weak));
extern volatile int32_t native_ipa_complete[18] __attribute__((weak));
}
static QmDataFormat marble_format;
static uint32_t marble_setup_deadline;
static uint64_t marble_setup_epoch;
static bool marble_setup_with_ipa;

static bool marble_data_ipa_enabled()
{
  volatile int32_t *const init = native_ipa_init;
  volatile int32_t *const complete = native_ipa_complete;
  return init && (!complete || complete[0] != 0);
}

static bool marble_data_ipa_deferring()
{
  if (!marble_data_ipa_enabled()) return false;
  const int stage = native_ipa_init[0];
  const unsigned ok = native_ipa_init[17] == 1 ? 1u : 0u;
  return !ok && stage >= 1 && stage <= 4;
}

static void marble_data_retire()
{
  const unsigned txn=bb_data.txn;
  for (auto &slot:bb_data_slot) {
    if (slot>=0) cbq_client_free(&bb_qmux,unsigned(slot));
    slot=-1;
  }
  bb_data={}; bb_data.txn=txn;
  marble_format={};
  marble_setup_epoch=0; marble_setup_deadline=0;
  marble_setup_with_ipa=false;
  native_xigua_data[10]=0; native_xigua_data[11]=0;
}

static void marble_data_answer(unsigned service,const uint8_t *p,unsigned n)
{
  if (bb_data.step==CBD_IDLE || bb_data.step==CBD_DONE || !cbd_sdu_ok(p,n)) return;
  if (marble_setup_epoch && (marble_setup_epoch!=bb_native_control.epoch ||
      !xigua_baseband_control_context_ready(bb_native_control,bb_now_ms()) ||
      (marble_setup_deadline && bb_now_ms()>=marble_setup_deadline))) return;
  if (bb_data.step==CBD_WDA_READBACK && service==CBD_SVC_WDA) {
    QmDataFormat fresh={};
    if (!qm_data_port_response(service,QmWdaGet,(uint16_t)bb_data.txn,p,n,&fresh))
      marble_format=fresh;
  }
  if (!cbd_answer(&bb_data,service,p,n)) return;
  native_xigua_data[20]=native_xigua_data[20]+1;
  if (bb_data.step==CBD_DPM && bb_data.dpm_error) bb_data.step=CBD_DONE;
  else bb_data_step();
  marble_setup_deadline=bb_now_ms()+5000;
}

static void marble_data_poll()
{
  auto *v=native_xigua_data;
  const unsigned now=bb_now_ms();
  if (!xigua_baseband_control_context_ready(bb_native_control,now) ||
      (marble_setup_epoch && marble_setup_epoch!=bb_native_control.epoch)) {
    if (marble_setup_epoch) marble_data_retire();
    return;
  }
  if (v[0]) {
    const unsigned ipa_enabled = marble_data_ipa_enabled() ? 1u : 0u;
    const int ipa_stage = ipa_enabled ? int(native_ipa_init[0]) : 0;
    const unsigned ipa_ok = (ipa_enabled && native_ipa_init[17] == 1) ? 1u : 0u;
    const unsigned has_setup = (marble_setup_epoch != 0 || bb_data.step != CBD_IDLE) ? 1u : 0u;
    const unsigned setup_done = (bb_data.step == CBD_DONE) ? 1u : 0u;
    const unsigned action = xigua_baseband_data_ipa_action(
        ipa_enabled, ipa_stage, ipa_ok, has_setup, setup_done, marble_setup_with_ipa ? 1u : 0u);
    if (action) {
      const auto *dpm=cbq_server_find(&bb_qmux,CBD_SVC_DPM);
      const auto *wda=cbq_server_find(&bb_qmux,CBD_SVC_WDA);
      if (dpm && wda && dpm->version==1 && wda->version==1 && dpm->node==wda->node) {
        if (action == 2u) {
          printf("COACHZ baseband: data port: re-negotiating DPM/WDA after IPA INIT_DRIVER completion\n");
          marble_data_retire();
        }
        marble_setup_epoch=bb_native_control.epoch;
        marble_setup_deadline=now+5000;
        marble_setup_with_ipa=(ipa_ok != 0u);
        bb_data_start();
      }
    }
  }
  if (marble_setup_epoch && bb_data.step!=CBD_DONE && now>=marble_setup_deadline) {
    bb_data.step=CBD_DONE; bb_data.get_verified=0;
    v[21]=v[21]+1;
  }
  v[1]=bb_data.step; v[2]=bb_data.dpm_error; v[3]=bb_data.wda_error;
  v[4]=bb_data.llp; v[5]=bb_data.ul_dap; v[6]=bb_data.dl_dap;
  v[7]=bb_data.dl_datagrams; v[8]=bb_data.dl_size; v[9]=bb_data.get_error;
  v[10]=cbd_format_ready(&bb_data);
  v[11]=v[10] && marble_wda_rx_limits(&marble_format);
  v[12]=marble_format.present; v[13]=marble_format.link;
  v[14]=marble_format.ul; v[15]=marble_format.dl;
  v[16]=marble_format.dl_count; v[17]=marble_format.dl_bytes;
  v[18]=marble_format.ul_count; v[19]=marble_format.ul_bytes;
}
