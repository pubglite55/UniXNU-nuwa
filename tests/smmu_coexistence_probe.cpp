// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Read-only host probe for the UFS + Wi-Fi + sensor SMMU coexistence gate.
//
// It calls only the pure planners over synthetic register snapshots:
//   planUfsSmmu / configureUfsSmmu      (pinned ShengUfs SmmuTakeover.h)
//   smmu_plan_bypass* / smmu_configure_bypass (package/SmmuBypass.h)
// No MMIO, no controller, no device. Historical hardware inputs (slot 2 / SID 0x60 /
// S2CR 2, DMA base 0x8cb5e9000) are planner inputs, not claims about live state.
#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <vector>
#include "RootTransportLayout.h"
#include <SmmuTakeover.h>
#include <SmmuBypass.h>

struct Snapshot {
  std::array<uint32_t, 0xd0000 / 4> reg{};
  unsigned writes = 0;
  void put(unsigned off, uint32_t v) { reg.at(off / 4) = v; writes++; }
};

struct Entry {
  unsigned slot;
  uint32_t smr, s2cr;
  int bankState;  // -1: leave the bank registers zero (unobserved); else raw SCTLR (CBAR/CBA2R set)
};

// SMR: valid | (mask << 16) | SID; S2CR: TYPE=TRANSLATE(0) | CBNDX=bank.
static Entry stream(unsigned slot, uint32_t sid, uint32_t bank, int mask = -1, int bankState = -1) {
  uint32_t smr = 0x80000000u | (sid & 0xffffu);
  if (mask >= 0) smr |= (uint32_t(mask) & 0x7fffu) << 16;
  return Entry{slot, smr, bank & 0xffu, bankState};
}
static Entry raw(unsigned slot, uint32_t smr, uint32_t s2cr, int bankState = -1) {
  return Entry{slot, smr, s2cr, bankState};
}

static void base(Snapshot &s) {
  s.reg.fill(0);
  s.writes = 0;
  s.reg.at(0x20 / 4) = 0x40000080u;  // IDR0: S1TS, 128 stream-match groups
  s.reg.at(0x24 / 4) = 0x60000046u;  // IDR1: 70 context banks, 128 pages
  s.reg.at(0x28 / 4) = 0x5111u;      // IDR2: 36-bit IAS/OAS/UBS, VA64
}

static void bind(Snapshot &s, std::initializer_list<Entry> items) {
  for (const Entry &b : items) {
    s.reg.at((0x800 + 4 * b.slot) / 4) = b.smr;
    s.reg.at((0xc00 + 4 * b.slot) / 4) = b.s2cr;
    if (b.bankState >= 0) {
      const unsigned bank = b.s2cr & 0xffu;
      s.reg.at((0x1000 + 4 * bank) / 4) = 0x10000u;   // CBAR: S1_TRANS_S2_BYPASS
      s.reg.at((0x1800 + 4 * bank) / 4) = 1u;         // CBA2R: VA64
      s.reg.at((128 + bank) * 4096 / 4) = uint32_t(b.bankState);
    }
  }
}

static uint32_t rd(Snapshot &s, unsigned off) { return s.reg.at(off / 4); }
static void wr(Snapshot &s, unsigned off, uint32_t v) { s.put(off, v); }

struct Result {
  const char *name = "";
  const char *error = nullptr;
  unsigned bank = 0, slot = 0;
  int adopt = 0, move = 0, reuse = 0;
  unsigned writes = 0;
};

static void emit(const char *scenario, const char *order, const Result &r, uint16_t stream,
                 unsigned start, unsigned long long bytes, unsigned long long addr) {
  std::printf("plan,%s,%s,%s,%u,%u,%llu,%llx,%s,%u,%u,adopt=%d,move=%d,reuse=%d,writes=%u\n",
              scenario, order, r.name, unsigned(stream), start, bytes, addr,
              r.error ? r.error : "ok", r.error ? 0u : r.bank, r.error ? 0u : r.slot,
              r.error ? 0 : r.adopt, r.error ? 0 : r.move, r.error ? 0 : r.reuse, r.writes);
}

static Result ufsCall(Snapshot &s, const char *name, uint16_t stream, unsigned long long dma,
                      unsigned long long bytes, unsigned start) {
  Result r; r.name = name;
  UfsSmmuPlan p = planUfsSmmu(stream, dma, bytes, [&](unsigned o) { return rd(s, o); }, start);
  r.bank = p.bank; r.slot = p.slot;
  if (p.error) { r.error = p.error; return r; }
  const unsigned before = s.writes;
  const char *failure = configureUfsSmmu(p, stream, [&](unsigned o) { return rd(s, o); },
                                         [&](unsigned o, uint32_t v) { wr(s, o, v); });
  r.writes = s.writes - before;
#ifdef GATE_PATCHED
  r.adopt = p.adopt ? 1 : 0;
#endif
  r.move = p.move ? 1 : 0;
  r.reuse = p.reuse ? 1 : 0;
  r.error = failure;
  return r;
}

static smmu_io ioFor(Snapshot &s) {
  smmu_io io{&s, [](void *c, unsigned o) { return rd(*static_cast<Snapshot *>(c), o); },
             [](void *c, unsigned o, uint32_t v) { wr(*static_cast<Snapshot *>(c), o, v); }};
  return io;
}

static Result sensorCall(Snapshot &s, uint16_t stream, unsigned long long dma, unsigned long long bytes) {
  Result r; r.name = "sensor";
  smmu_io io = ioFor(s);
  smmu_plan p = smmu_plan_bypass(&io, stream, dma, bytes);
  if (p.error) { r.error = p.error; return r; }
  const unsigned before = s.writes;
  r.error = smmu_configure_bypass(&io, &p, stream);
  r.writes = s.writes - before;
  r.bank = p.bank; r.slot = p.slot; r.reuse = p.reuse;
  return r;
}

static Result audioCall(Snapshot &s, uint16_t stream, unsigned long long dma, unsigned long long bytes) {
  Result r; r.name = "audio";
  smmu_io io = ioFor(s);
  smmu_bypass_diag diag{};
  smmu_plan p = smmu_plan_bypass_scan(&io, stream, dma, bytes, &diag);
  if (p.error) { r.error = p.error; return r; }
  const unsigned before = s.writes;
  r.error = smmu_configure_bypass(&io, &p, stream);
  r.writes = s.writes - before;
  r.bank = p.bank; r.slot = p.slot; r.reuse = p.reuse;
  return r;
}

// Real caller inputs read from the pinned sources:
//   UFS main path (NativeUfs.cpp hostBringUp): stream 0x60, start=1, bytes = gHost.dmaBytes
//     in {kDmaBytes, kDmaBytesEightSlots, kDmaBytesOneSlot}; historical hardware base 0x8cb5e9000.
//   Wi-Fi (NativeUfs.cpp hostBringUp, wifi>=2): stream 0x1401, 0x9c900000, 8 MiB, start=1.
//   Diagnostic UFS (NativeUfs.cpp adoptAndRead): stream 0x60, default start=0, bytes 16384.
//   Sensor FastRPC (package/NuwaSensorsFastRpc.cpp prepare): {0x1004, 0x1084, 0x1064}, 0xd0800000,
//     SSR_ARENA_BYTES 0x800000, smmu_plan_bypass.
//   AudioProbe (package/AudioProbe.cpp setupSmmu): {0x1001, 0x1081, 0x1061}, kBufferBytes 0x10000,
//     smmu_plan_bypass_scan (0xd0000000 is a representative buffer base, the allocation is runtime).
static constexpr unsigned long long kUfsHistDma = 0x8cb5e9000ULL;
static constexpr unsigned long long kWifiDma = 0x9c900000ULL, kWifiBytes = 8ULL << 20;
static constexpr unsigned long long kSensorDma = 0xd0800000ULL, kSensorBytes = 0x800000ULL;
static constexpr unsigned long long kAudioDma = 0xd0000000ULL, kAudioBytes = 0x10000ULL;
static const uint16_t kSensorStreams[] = {0x1004u, 0x1084u, 0x1064u};
static const uint16_t kAudioStreams[] = {0x1001u, 0x1081u, 0x1061u};
static const uint32_t kUfsSizes[] = {kDmaBytes, kDmaBytesEightSlots, kDmaBytesOneSlot};

static void runScenario(const char *scenario, std::initializer_list<Entry> items) {
  // Order "main": the real bring-up order (hostBringUp): UFS (start=1) -> Wi-Fi (start=1)
  // -> sensors (FastRPC prepare) -> audio probe. Each DMA size is planned on its own snapshot.
  Snapshot main;
  for (unsigned i = 0; i < 3; ++i) {
    Snapshot s; base(s); bind(s, items);
    Result r = ufsCall(s, "ufs-main", 0x60, kUfsHistDma, kUfsSizes[i], 1);
    emit(scenario, "main", r, 0x60, 1, kUfsSizes[i], kUfsHistDma);
    if (kUfsSizes[i] == kDmaBytes) main = s;
  }
  {
    Snapshot &s = main;
    Result w = ufsCall(s, "wifi", 0x1401, kWifiDma, kWifiBytes, 1);
    emit(scenario, "main", w, 0x1401, 1, kWifiBytes, kWifiDma);
    for (uint16_t sid : kSensorStreams) {
      Result r = sensorCall(s, sid, kSensorDma, kSensorBytes);
      emit(scenario, "main", r, sid, 0, kSensorBytes, kSensorDma);
    }
    for (uint16_t sid : kAudioStreams) {
      Result r = audioCall(s, sid, kAudioDma, kAudioBytes);
      emit(scenario, "main", r, sid, 0, kAudioBytes, kAudioDma);
    }
  }
  // Order "diag": the real diagnostic order (adoptAndRead): UFS (default start=0, 16 KiB)
  // -> sensors -> audio. This path sets up no Wi-Fi stream.
  {
    Snapshot s; base(s); bind(s, items);
    Result r = ufsCall(s, "ufs-diag", 0x60, kUfsHistDma, 16384, 0);
    emit(scenario, "diag", r, 0x60, 0, 16384, kUfsHistDma);
    for (uint16_t sid : kSensorStreams) {
      Result q = sensorCall(s, sid, kSensorDma, kSensorBytes);
      emit(scenario, "diag", q, sid, 0, kSensorBytes, kSensorDma);
    }
    for (uint16_t sid : kAudioStreams) {
      Result q = audioCall(s, sid, kAudioDma, kAudioBytes);
      emit(scenario, "diag", q, sid, 0, kAudioBytes, kAudioDma);
    }
  }
}

// What the UFS planner writes on the chosen bank, recorded verbatim: the gate states what
// the code programs without inventing the bank's prior state.
static void traceUfsWrites(const char *scenario, std::initializer_list<Entry> items, unsigned start) {
  Snapshot s; base(s); bind(s, items);
  UfsSmmuPlan p = planUfsSmmu(0x60, kUfsHistDma, kDmaBytes, [&](unsigned o) { return rd(s, o); }, start);
  if (p.error) {
    std::printf("trace,%s,start=%u,plan-error=%s\n", scenario, start, p.error);
    return;
  }
  const uint32_t preCbar = rd(s, 0x1000 + 4 * p.bank);
  const uint32_t preCba2r = rd(s, 0x1800 + 4 * p.bank);
  const uint32_t preSctlr = rd(s, (128 + p.bank) * 4096);
  struct W { unsigned off; uint32_t val; };
  std::vector<W> log;
  configureUfsSmmu(p, 0x60, [&](unsigned o) { return rd(s, o); },
                   [&](unsigned o, uint32_t v) { s.put(o, v); log.push_back(W{o, v}); });
  std::printf("trace,%s,start=%u,bank=%u,slot=%u,pre-cbar=%x,pre-cba2r=%x,pre-sctlr=%x\n",
              scenario, start, p.bank, p.slot, preCbar, preCba2r, preSctlr);
  for (const W &w : log) {
    std::printf("write,%s,start=%u,bank=%u,offset=%x,value=%x\n", scenario, start, p.bank, w.off, w.val);
  }
}

// S2CR decode cross-check, separate from the scenario matrix. ARM SMMUv2 (ARM IHI 0062D.c)
// S2CR: TYPE = bits [17:16] (0b00 Translation, 0b01 Bypass, 0b10 Fault, 0b11 Reserved),
// CBNDX = bits [7:0]. The pinned SmmuTakeover.h reads exactly these fields
// (translates = ((s2cr >> 16) & 3) == 0; bank = s2cr & 255).
static void decodeTable() {
  struct Case { const char *name; uint32_t s2cr; };
  const Case cases[] = {{"zero", 0u}, {"handoff", 2u}, {"type1-bypass", (1u << 16) | 2u},
                        {"type2-fault", (2u << 16) | 2u}, {"type3-reserved", (3u << 16) | 2u}};
  for (const Case &c : cases) {
    std::printf("decode,%s,%x,type=%u,cbndx=%u\n", c.name, c.s2cr,
                (c.s2cr >> 16) & 3u, c.s2cr & 255u);
  }
}

int main() {
  runScenario("clean", {});
  // Historical hardware handoff (2026-10-23 / 2026-11-28): slot 2, SMR=0x80000060, S2CR=2.
  // The bank-2 register triple at takeover was never observed; it is left zero here.
  runScenario("firmware-handoff", {stream(2, 0x60, 2)});
  // Counterfactual bank-2 triple (CBAR/CBA2R set, SCTLR.M=1): the old patch never reads it,
  // so its plan must not change. This is not an observation of what the firmware left.
  runScenario("firmware-handoff-triple", {stream(2, 0x60, 2, -1, 0x61)});
  runScenario("firmware-bank-out-of-range", {stream(2, 0x60, 80)});
  runScenario("firmware-handoff-shared-first", {stream(0, 0x61, 2), stream(2, 0x60, 2)});
  runScenario("firmware-handoff-shared-last", {stream(2, 0x60, 2), stream(3, 0x61, 2)});
  // Another stream on the same bank whose S2CR TYPE=1 (architectural Bypass; the pinned
  // SmmuBypass.h notes TYPE=BYPASS reads back as FAULT on this firmware). The old patch's
  // share check only counts TYPE=0 entries.
  runScenario("firmware-handoff-shared-type1", {raw(0, 0x80000061u, (1u << 16) | 2u), stream(2, 0x60, 2)});
  // Unobserved handoff shape: SMR matches our SID, S2CR=0 -> TYPE=Translation, CBNDX 0 (not Bypass).
  runScenario("s2cr-zero", {raw(2, 0x80000060u, 0u)});
  // Decode boundary: our own stream with S2CR TYPE=1/2/3 (Bypass/Fault/Reserved, not Translation).
  runScenario("own-type1", {raw(2, 0x80000060u, (1u << 16) | 2u)});
  runScenario("own-type2", {raw(2, 0x80000060u, (2u << 16) | 2u)});
  runScenario("own-type3", {raw(2, 0x80000060u, (3u << 16) | 2u)});
  // Firmware hands over both UFS (bank 2) and the Wi-Fi stream (bank 3): UFS + Wi-Fi coexist.
  runScenario("firmware-handoff-both", {stream(2, 0x60, 2), stream(3, 0x1401, 3)});
  runScenario("top-ours-bypass", {stream(5, 0x60, 69, -1, 0)});
  runScenario("top-ours-stage1", {stream(5, 0x60, 69, -1, 0x61)});
  runScenario("top-shared-clean", {stream(5, 0x60, 69, -1, 0), stream(6, 0x1c00, 69, -1, 0)});
  runScenario("low-bank", {stream(0, 0x60, 1, -1, 0)});
  runScenario("masked", {stream(5, 0x60, 69, 1, 0)});
  runScenario("duplicate", {stream(5, 0x60, 69, -1, 0), stream(6, 0x60, 69, -1, 0)});

  traceUfsWrites("firmware-handoff", {stream(2, 0x60, 2)}, 1);
  traceUfsWrites("firmware-handoff", {stream(2, 0x60, 2)}, 0);
  traceUfsWrites("firmware-handoff-triple", {stream(2, 0x60, 2, -1, 0x61)}, 1);
  traceUfsWrites("firmware-bank-out-of-range", {stream(2, 0x60, 80)}, 1);
  traceUfsWrites("s2cr-zero", {raw(2, 0x80000060u, 0u)}, 1);
  traceUfsWrites("low-bank", {stream(0, 0x60, 1, -1, 0)}, 0);
  traceUfsWrites("top-ours-stage1", {stream(5, 0x60, 69, -1, 0x61)}, 1);
  decodeTable();
  return 0;
}
