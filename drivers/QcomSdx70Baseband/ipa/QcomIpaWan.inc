/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * SM8550 IPA v5.5 WAN GSI ring engine (all DMA and callbacks run on the unified
 * MPSS worker outside bb_lock; mux 1..4 -> pdp_ip0..3, mux 5..6 -> DSDS IMS DCM).
 */
struct MwPipe { uint64_t produced, reclaimed; };
struct {
    MwPipe tx, rx;
    uint64_t epoch;
    uint32_t deadline, lastCheck;
    bool published;
    int error;
    uint32_t rx_bad, rx_packets;
    decltype(gDataReceiver) receiver;
} baseband;

static bool mwControl() {
    return xiguaAdmitted && xiguaOwner && gBasebandConfigured && ipaDma.owner &&
        native_ipa_dma[6] == MwArena && native_ipa_gsi[0] == 3 &&
        native_ipa_ap[0] == 6 && !native_ipa_ap[11] && !native_ipa_ap[12] &&
        native_ipa_notify[7] && !native_ipa_publish[2] && !native_ipa_publish[11] &&
        native_ipa_publish[10] > 0 &&
        unsigned(native_ipa_notify[4]) <= ipaFilters.generation &&
        unsigned(native_ipa_publish[10]) <= ipaFilters.generation &&
        mwReady(native_xigua_data) && !(gSlave & kFatal);
}

static int baseband_admit(unsigned) {
    return !baseband.error && baseband.epoch == xiguaEpoch && mwControl() ? 0 : ENETDOWN;
}

static int baseband_input(const uint8_t *data, unsigned bytes) {
    if (!baseband.published || !baseband.receiver || baseband_admit(1)) return 0;
    size_t offset = 0;
    QmQmapFrame frame = {};
    int rc;
    while ((rc = qm_qmap_next(data, bytes, &offset, &frame)) == 0) {
        if (frame.command) { ++baseband.rx_bad; baseband.error = ENOTSUP; return 0; }
        if (frame.mux == 5u || frame.mux == 6u) {
            const unsigned sub = frame.mux - 5u;
            qcomIms::Dispatch scope(sub);
            if (qcom_wan_dedicated_ims(frame, qcomIms::imsdcm_pdp[sub], baseband.epoch,
                                       qcomIms::imsdcm_packet_epoch(),
                                       qcomIms::client(sub).current,
                                       radioPeers[3].node, radioPeers[3].port)) {
                native_xigua_ims_excluded = native_xigua_ims_excluded + 1;
                continue;
            }
            ++baseband.rx_bad;
            continue;
        }
        if (frame.mux < 1u || frame.mux > 4u || frame.bytes > 1500u) {
            ++baseband.rx_bad;
            continue;
        }
        baseband.receiver(frame.mux, frame.data, (uint32_t)frame.bytes, frame.family);
        ++baseband.rx_packets;
    }
    if (rc != QmQmapDone) ++baseband.rx_bad;
    return 0;
}

static void mwRejected(const uint8_t *buf, unsigned n) {
    auto *s = native_xigua_ingress;
    s[0] = s[0] + 1;
    size_t pos = 0;
    QmQmapFrame f = {};
    while (pos < n) {
        if (qm_qmap_next(buf, n, &pos, &f)) {
            s[1] = s[1] + 1;
            if (n - pos >= 4 && (buf[pos] & 0x40)) s[2] = s[2] + 1;
            if (n - pos >= 4 && (buf[pos + 1] == 5 || buf[pos + 1] == 6)) s[3] = s[3] + 1;
            return;
        }
        const unsigned j = f.command ? 4u : ((f.mux == 5 || f.mux == 6) ? (f.family == 6 ? 5u : 6u) : 7u);
        if (j != 7 || f.mux < 1 || f.mux > 4) s[j] = s[j] + 1;
    }
}

static uint8_t *mwBuffer(uint32_t offset) {
    return static_cast<uint8_t *>(ipaDma.owner->getBytesNoCopy()) + offset;
}

static int mwProgram(const QcomGsiRing &r, const MwRegister *regs, unsigned count) {
    auto *v = native_xigua_wan;
    const unsigned ep = QCOM_IPA_REG_ENDP_BASE + QCOM_IPA_REG_ENDP_STRIDE * r.endpoint;
    if (qcom_gsi_state(rd(ipaGsi, r.ch_context)) != 1 ||
        qcom_gsi_state(rd(ipaGsi, r.ev_context)) != 1 ||
        rd(ipaGsi, r.ch_context + 8) != r.transfer[2] ||
        rd(ipaGsi, r.ev_context + 8) != r.completion[2] ||
        rd(ipaGsi, r.ch_context + 0x48) != qcom_gsi_qos(&r))
        return EBUSY;
    for (unsigned i = 0; i < count; ++i) {
        const auto &op = regs[i];
        wr(ipaConfig, ep + op.offset, op.value);
        const unsigned got = rd(ipaConfig, ep + op.offset);
        if (got != op.value) {
            v[4] = ep + op.offset; v[5] = op.value; v[6] = got;
            return EIO;
        }
        v[3] = v[3] + 1;
    }
    return observeIpaAp() ? EIO : 0;
}

static int mwStartChannel(const QcomGsiRing &r) {
    const uint32_t mask = rd(ipaGsi, 0x25088), bit = 1u << r.channel;
    wr(ipaGsi, 0x25088, mask & ~1u);
    wr(ipaGsi, QcomGsiChClear, bit);
    wr(ipaGsi, QcomGsiChCmd, (1u << 24) | r.channel);
    bool ok = false;
    for (unsigned i = 0; i < 500; ++i) {
        if ((rd(ipaGsi, 0x25090) & bit) && qcom_gsi_state(rd(ipaGsi, r.ch_context)) == 2) {
            ok = true;
            break;
        }
        IOSleep(1);
    }
    wr(ipaGsi, QcomGsiChClear, bit);
    wr(ipaGsi, 0x25088, mask);
    if (!ok) return ETIMEDOUT;
    wr(ipaGsi, r.ch_db + 4, 0);
    return observeIpaAp() || rd(ipaGsi, r.ev_context + 0x10) != r.completion[2] ? EIO : 0;
}

static void mwPostRx() {
    auto &p = baseband.rx;
    const auto &r = ipaRings[3];
    const uint64_t start = p.produced;
    while (p.produced - p.reclaimed < MwRxCount) {
        const unsigned off = mwOffset(0, p.produced);
        auto *slot = mwBuffer(off);
        auto *tre = reinterpret_cast<uint32_t *>(mwBuffer(mwRing(r.transfer[2] - MwIova, p.produced)));
        slot[MwRxBytes] = MwGuard;
        cleanToPoc(slot, MwRxStride);
        tre[0] = MwIova + off; tre[1] = 0; tre[2] = MwRxBytes; tre[3] = MwRxFlags;
        cleanToPoc(tre, 16);
        ++p.produced;
    }
    if (start != p.produced)
        wr(ipaGsi, r.ch_db, mwRing(r.transfer[2], p.produced));
}

static int mwOpen() {
    auto *v = native_xigua_wan;
    auto &tx = ipaRings[2];
    auto &rx = ipaRings[3];
    v[1] = 1;
    if (tx.channel != 11 || tx.endpoint != QCOM_IPA_V55_EP_WAN_TX || tx.event != 2 || !tx.tx ||
        rx.channel != 1 || rx.endpoint != QCOM_IPA_V55_EP_WAN_RX || rx.event != 3 || rx.tx ||
        observeIpaAp())
        return EINVAL;
    baseband.epoch = xiguaEpoch;
    int rc = mwProgram(tx, mwProducer, sizeof(mwProducer) / sizeof(*mwProducer));
    if (!rc) rc = mwProgram(rx, mwConsumer, sizeof(mwConsumer) / sizeof(*mwConsumer));
    if (!rc && native_xigua_timers[0]) {
        const unsigned ep = QCOM_IPA_REG_ENDP_BASE + QCOM_IPA_REG_ENDP_STRIDE * rx.endpoint;
        auto *timer = native_xigua_timers;
        timer[8] = rd(ipaConfig, ep + 0x30);
        rc = mwProgram(rx, mwHolb, sizeof(mwHolb) / sizeof(*mwHolb));
        timer[9] = rd(ipaConfig, ep + 0x30);
        timer[10] = rd(ipaConfig, ep + 0x2c);
        timer[11] = !rc && timer[10] == 1 && timer[9] == mwHolb[1].value;
        if (!timer[11]) return EIO;
    }
    if (rc) return rc;
    v[1] = 2;
    rc = mwStartChannel(rx);
    v[7] = qcom_gsi_state(rd(ipaGsi, rx.ch_context));
    if (rc) return rc;
    v[1] = 3;
    rc = mwStartChannel(tx);
    v[8] = qcom_gsi_state(rd(ipaGsi, tx.ch_context));
    if (rc) return rc;
    v[1] = 4;
    if (baseband_admit(1)) return ENETDOWN;
    mwPostRx();
    v[1] = 5;
    return 0;
}

static int mwDrain(bool tx) {
    auto &p = tx ? baseband.tx : baseband.rx;
    const auto &r = ipaRings[tx ? 2 : 3];
    auto *v = native_xigua_wan;
    const unsigned rp = rd(ipaGsi, r.ev_context + 0x10);
    if (rp == mwRing(r.completion[2], p.reclaimed)) return 0;
    if (rp < r.completion[2] || rp >= r.completion[2] + 4096 || (rp & 15)) return EIO;
    while (rp != mwRing(r.completion[2], p.reclaimed)) {
        if (p.reclaimed >= p.produced) return EOVERFLOW;
        auto *ev = reinterpret_cast<uint32_t *>(mwBuffer(mwRing(r.completion[2] - MwIova, p.reclaimed)));
        cleanToPoc(ev, 16);
        for (unsigned i = 0; i < 4; ++i) v[20 + i] = ev[i];
        if (!mwCompletion(&r, ev, p.reclaimed)) return EIO;
        if (!tx) {
            auto *slot = mwBuffer(mwOffset(0, p.reclaimed));
            const unsigned n = ev[2] & 65535u;
            cleanToPoc(slot, n);
            cleanToPoc(slot + MwRxBytes, 1);
            if (slot[MwRxBytes] != MwGuard) { v[24] = 1; return EOVERFLOW; }
            v[18] = v[18] + n; v[19] = n;
            if (n > unsigned(v[25])) v[25] = n;
            if (baseband.published) {
                const auto before = baseband.rx_bad;
                baseband_input(slot, n);
                if (before != baseband.rx_bad) mwRejected(slot, n);
            } else {
                v[26] = v[26] + 1;
            }
        }
        ++p.reclaimed;
        if (baseband.error) return baseband.error;
    }
    wr(ipaGsi, r.ev_db, mwRing(r.completion[2], p.reclaimed - 1));
    if (tx) baseband.deadline = mft_ms() + 3000;
    return 0;
}

/*
 * The GSI interrupt, as drivers/net/ipa/gsi.c: an event ring's interrupt (IEOB) is masked and cleared when it comes, the worker reads the
 * rings until they are empty, and then turns it on again. The descriptors follow gsi_trans.c: a received packet interrupts at once, a
 * sent one (BEI) within the moderation time.
 */
static constexpr uint32_t kMwRings = (1u << 2) | (1u << 3);
static volatile uint32_t mwIrqOn, mwIrqArmed, mwIrqEmpty;

static void mwIsr(void *) {
    const uint32_t events = rd(ipaGsi, QcomGsiIeobIrq) & kMwRings;
    wr(ipaGsi, QcomGsiTypeIrqMsk, 0);
    wr(ipaGsi, QcomGsiIeobIrqMsk, 0);
    wr(ipaGsi, QcomGsiIeobClear, events);
    native_xigua_wan_irq[events ? 0 : 1] = native_xigua_wan_irq[events ? 0 : 1] + 1;
    mwIrqEmpty = events ? 0 : mwIrqEmpty + 1;
    if (mwIrqEmpty > 100u) {   /* a line that stays up without an event: back to polling */
        if (armcpu_spi_mask) (void)armcpu_spi_mask(QCOM_IPA_V55_GSI_INTID, true);
        __atomic_store_n(&mwIrqOn, 0u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&mwIrqArmed, 0u, __ATOMIC_RELEASE);
    wake(kEvRx);
}

static bool mwInterrupts() { return __atomic_load_n(&mwIrqOn, __ATOMIC_ACQUIRE) != 0u; }

static void mwIrqAttach() {
    if (mwIrqOn || !armcpu_spi_attach || !armcpu_spi_mask || !sdx70BoolFlag("sdx70-wan-irq", true)) return;
    wr(ipaGsi, QcomGsiTypeIrqMsk, 0);
    wr(ipaGsi, QcomGsiIeobIrqMsk, 0);
    const int rc = armcpu_spi_attach(QCOM_IPA_V55_GSI_INTID, false, mwIsr, nullptr, nullptr, nullptr);
    native_xigua_wan_irq[2] = uint32_t(rc);
    IOLog("[sdx70] IPA GSI interrupt %u attach rc=%d\n", QCOM_IPA_V55_GSI_INTID, rc);
    if (!rc) __atomic_store_n(&mwIrqOn, 1u, __ATOMIC_RELEASE);
}

/* Both rings are read: the next event interrupts. One that came meanwhile is latched and interrupts at once. */
static void mwIrqArm() {
    if (!mwInterrupts() || __atomic_load_n(&mwIrqArmed, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&mwIrqArmed, 1u, __ATOMIC_RELEASE);
    wr(ipaGsi, QcomGsiIeobIrqMsk, kMwRings);
    wr(ipaGsi, QcomGsiTypeIrqMsk, QcomGsiTypeIeob);
}

static void mwPoll() {
    auto *v = native_xigua_wan;
    if (!v[0] || v[2]) return;
    if (!v[1]) {
        if (!mwControl() || gTxCount) return;
        if (!native_xigua_uim[3] &&
            !msSecondaryOnly(ms.sockets, ms.cards, native_xigua_uim, native_xigua_nas2[0]))
            return;
        baseband.error = mwOpen();
        if (!baseband.error) mwIrqAttach();
    }
    const unsigned now = mft_ms();
    if (!baseband.error) baseband.error = baseband_admit(1);
    if (!baseband.error) baseband.error = mwDrain(true);
    if (!baseband.error) baseband.error = mwDrain(false);
    if (!baseband.error && baseband.tx.produced != baseband.tx.reclaimed &&
        (int32_t)(now - baseband.deadline) >= 0)
        baseband.error = ETIMEDOUT;
    if (!baseband.error) {
        mwPostRx();
        mwIrqArm();
    }
    if (now - baseband.lastCheck >= 1000 || baseband.error) {
        baseband.lastCheck = now;
        v[9] = rd(ipaGsi, ipaRings[3].ch_context + 0x10);
        v[10] = rd(ipaGsi, ipaRings[3].ch_context + 0x18);
        v[11] = rd(ipaGsi, 0x25200); v[12] = rd(ipaGsi, 0x25240);
        if (!baseband.error && ((v[11] & 1) || observeIpaAp()))
            baseband.error = EIO;
        v[27] = v[27] + 1;
    }
    if (baseband.error) baseband.published = false;
    v[2] = baseband.error;
    v[13] = uint32_t(baseband.rx.produced); v[14] = uint32_t(baseband.rx.reclaimed);
    v[15] = uint32_t(baseband.tx.produced); v[16] = uint32_t(baseband.tx.reclaimed);
    v[17] = baseband.rx_bad;
    v[28] = baseband.published; v[29] = baseband.rx_packets;
}

extern "C" void xigua_baseband_tx_kick(void) { wake(kEvSend); }

extern "C" unsigned xigua_baseband_tx_capacity(void) {
    if (!baseband.published || baseband_admit(1)) return 0;
    const auto &tx = baseband.tx;
    if (tx.produced < tx.reclaimed || tx.produced - tx.reclaimed >= MwTxCount) return 0;
    return MwTxCount - unsigned(tx.produced - tx.reclaimed);
}

extern "C" int xigua_baseband_tx_batch(uint32_t mux, const XiguaBasebandTxPacket *packets, unsigned count) {
    if (mux < 1 || mux > 4 || !packets || !count || count > XiguaBasebandTxBatch) return EINVAL;
    if (count > xigua_baseband_tx_capacity()) return EBUSY;
    auto &p = baseband.tx;
    const auto &r = ipaRings[2];
    for (unsigned i = 0; i < count; ++i) {
        const auto &packet = packets[i];
        if (!packet.ip || packet.bytes > 1500 || !qm_ip_packet_family(packet.ip, packet.bytes))
            return EINVAL;
        const uint64_t ord = p.produced + i;
        const unsigned off = mwOffset(1, ord);
        auto *frame = mwBuffer(off);
        const unsigned bytes = (unsigned)qm_qmap_encode((uint8_t)mux, packet.ip, packet.bytes, frame, MwTxStride);
        if (!bytes) return EMSGSIZE;
        auto *tre = mwBuffer(mwRing(r.transfer[2] - MwIova, ord));
        cim_tx_tre(tre, MwIova + off, bytes);
        cleanToPoc(frame, bytes);
        cleanToPoc(tre, 16);
    }
    if (baseband_admit(1)) return ENETDOWN;
    if (p.produced == p.reclaimed) baseband.deadline = mft_ms() + 3000;
    p.produced += count;
    wr(ipaGsi, r.ch_db, mwRing(r.transfer[2], p.produced));
    return 0;
}

extern "C" int coachz_modem_data_send(uint32_t mux, const uint8_t *ip, uint32_t bytes) {
    const XiguaBasebandTxPacket packet = { ip, bytes };
    return xigua_baseband_tx_batch(mux, &packet, 1);
}

extern "C" void qcom_sdx70_wan_publication(unsigned active) {
    baseband.receiver = gDataReceiver;
    baseband.published = active == 1 && baseband.receiver && !baseband_admit(1);
}
extern "C" void marble_wan_publication(unsigned active) {
    qcom_sdx70_wan_publication(active);
}
