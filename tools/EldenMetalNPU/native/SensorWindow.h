// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB322FC ADSP compute-cb@1, DMA coherent. The table maps only the wired sensor pages.
// Reuse the existing SM8750 register/descriptor definitions. No CDSP or physical bypass mapping.
#pragma once
#include <SmmuAsid.h>
#include "../../wifi/Sm8750Wifi/WifiSmmuWindow.h"
#include <Sm8750DspMemory.h>

namespace elden_sensor {
namespace hw = sm8750wifi::iova;
constexpr unsigned page = 4096, pages = SM8750_SENSOR_IOVA_BYTES / page;
constexpr unsigned tableBytes = (2 + pages / 512) * page;
constexpr uint32_t base = SM8750_SENSOR_IOVA;
constexpr uint64_t limit = 1ull << 36; // IDR2.OAS=1 on TB322FC
static_assert(!(base & ((1u << 21) - 1)) && pages == 2048 && (base >> 30) == ((base + pages*page - 1) >> 30));

inline bool high(uint64_t pa, unsigned bytes) {
    return pa >= (1ull << 32) && !(pa % page) && pa <= limit - bytes;
}

template<class Physical>
bool populate(uint64_t *pt, uint64_t root, Physical physical) {
    if (!pt || !high(root, tableBytes)) return false;
    for (unsigned i = 0; i < tableBytes/8; ++i) pt[i] = 0;
    for (unsigned i = 0; i < pages; ++i) {
        uint64_t pa = physical(i * page);
        if (!high(pa, page) || (pa >= root && pa < root + tableBytes)) return false;
        pt[1024 + i] = pa | hw::kLeafRwCoherent | 3;
    }
    for (unsigned i = 0; i < pages/512; ++i)
        pt[512 + ((base >> 21) & 511) + i] = hw::tableDesc(root + (2 + i) * page);
    pt[base >> 30] = hw::tableDesc(root + page);
    return true;
}

struct Route { unsigned slot; uint32_t old, control, desired; };
struct Plan {
    unsigned bank, cb, oas;
    Route routes[4];
};

// Revalidate the published mapping under the same lock before starting another remote.
template<class Read>
bool active(const Plan &p, uint64_t root, Read rd) {
    if (!p.bank || !high(root,tableBytes) || (rd(p.cb) & hw::kSctlrRequired) != hw::kSctlrRequired ||
        rd(p.cb+hw::kCbTtbr0Lo) != uint32_t(root) ||
        rd(p.cb+hw::kCbTtbr0Hi) != hw::ttbr0Hi(root,p.bank) ||
        (rd(p.cb+hw::kCbFsr) & hw::kFsrFaults)) return false;
    for (auto r : p.routes) {
        if (rd(hw::smrOffset(r.slot)) != r.desired ||
            (rd(hw::s2crOffset(r.slot)) & 0x300ff) != p.bank) return false;
    }
    return true;
}

// Called under the shared apps SMMU lock. No widening a masked match or taking an active context.
template<class Read>
bool plan(Plan &p, const uint16_t (&sids)[4], uint64_t bytes, Read read) {
    if (bytes < 0x2000) return false;
    const unsigned a = read(hw::kIdr0), b = read(hw::kIdr1), c = read(hw::kIdr2);
    unsigned groups = a & 255, banks = b & 255, global = 2u << ((b >> 28) & 7);
    p.oas = hw::idr2Oas(c);
    // Same 128 architectural groups as Sm8750SmmuStream.h. The tablet reports 132.
    if (groups > 128) groups = 128;
    if ((read(0) & 8) || !(a & hw::kIdr0S1ts) || !(c & hw::kIdr2Ptfs4k) ||
        !p.oas || p.oas > 5 || (b >> 31) || banks < 3 || banks > 128 || global > 128 ||
        (global + banks) * page > bytes) return false;
    bool used[128] = {}, found[4] = {};
    unsigned free[4] = {}, n = 0;
    for (unsigned j = 0; j < 4; ++j) {
        if (sids[j] & 0x8000) return false;
        for (unsigned k = 0; k < j; ++k) if (sids[j] == sids[k]) return false;
    }
    for (unsigned i = 0; i < groups; ++i) {
        uint32_t sm = read(hw::smrOffset(i)), cr = read(hw::s2crOffset(i));
        if (!(sm >> 31)) { if (n < 4) free[n++] = i; continue; }
        unsigned kind = (cr >> 16) & 3, bank = cr & 255;
        if (!kind && bank < banks) used[bank] = true;
        for (unsigned j = 0; j < 4; ++j) {
            unsigned mask = (sm >> 16) & 0x7fff;
            if ((sids[j] ^ sm) & 0x7fff & ~mask) continue;
            if (mask || found[j] || kind == 3 || (!kind && (bank >= banks ||
                (read((global + bank) * page) & hw::kSctlrM)))) return false;
            p.routes[j] = {i, sm, cr, sm};
            found[j] = true;
        }
    }
    for (unsigned j = 0; j < 4; ++j) if (!found[j]) {
        if (!n) return false;
        unsigned slot = free[--n];
        uint32_t sm = read(hw::smrOffset(slot));
        if (sm >> 31) return false;
        p.routes[j] = {slot, sm, read(hw::s2crOffset(slot)), 0x80000000u | sids[j]};
    }
    for (unsigned k = banks - 1; k-- > ((b >> 16) & 255);) {
        unsigned cb = (global + k) * page;
        if (!k || used[k] || (read(cb) & hw::kSctlrM) ||
            sm8750smmu::smmuAsidInUse(global, banks, k, k, read)) continue;
        p.bank = k;
        p.cb = cb;
        return true;
    }
    return false;
}

// An uncertain rollback must keep all backing memory pinned. No attach on any failed readback.
enum class Result { installed, refused, pinned };
struct Readback { unsigned offset, expected, observed; };

// A failed bind is permanent for this boot, including across an ADSP link change.
// Only the RPC thread calls prepare. The client can only open the initial gate.
class Attempt {
    bool attempted = false;
public:
    template<class Init> int prepare(Init init) {
        if (attempted) return -5;
        attempted = true;
        return init();
    }
};

template<class Read, class Write, class Now>
Result bind(const Plan &p, uint64_t root, Read rd, Write wr, Now now, Readback *error = nullptr) {
    if (!high(root, tableBytes) || (rd(p.cb) & hw::kSctlrM)) return Result::refused;
    auto unchanged = [&](Route r) {
        return rd(hw::smrOffset(r.slot)) == r.old && rd(hw::s2crOffset(r.slot)) == r.control;
    };
    for (auto r : p.routes) if (!unchanged(r)) return Result::refused;
    const unsigned cb = p.cb, b = p.bank;
    auto flush = [&](unsigned invalidate, unsigned sync, unsigned status) {
        wr(invalidate, ~0u);
        wr(sync, ~0u);
        const auto start = now();
        while (rd(status) & 1) if (now() - start >= 100) return false;
        return true;
    };
    auto globalFlush = [&] { return flush(hw::kTlbiAllNsNh, hw::kTlbGSync, hw::kTlbGStatus); };
    const struct Reg { unsigned offset, value; } regs[] = {
        {hw::cba2rOffset(b), 1}, {hw::cbarOffset(b), hw::kCbarStage1},
        {cb+hw::kCbTcr2, hw::tcr2Window(p.oas)}, {cb+hw::kCbTcr, hw::kTcrCoherent},
        {cb+hw::kCbTtbr0Lo, uint32_t(root)}, {cb+hw::kCbTtbr0Hi, hw::ttbr0Hi(root,b)},
        {cb+hw::kCbTtbr1Lo, 0}, {cb+hw::kCbTtbr1Lo+4, 0}, {cb+hw::kCbContextIdr, 0},
        {cb+hw::kCbMair0, hw::kMair0Coherent}, {cb+hw::kCbMair1, 0}
    };
    uint32_t old[sizeof(regs)/sizeof(regs[0])];
    auto ctl = rd(cb);
    unsigned written = 0;
    for (unsigned i = 0; i < sizeof(old)/sizeof(old[0]); ++i) old[i] = rd(regs[i].offset);
    auto rollback = [&] {
        const bool routed = written != 0;
        while (written) {
            Route r = p.routes[--written];
            wr(hw::smrOffset(r.slot), r.old);
            wr(hw::s2crOffset(r.slot), r.control);
            if (!unchanged(r)) return Result::pinned;
        }
        if (routed && !globalFlush()) return Result::pinned;
        wr(cb, ctl);
        if (rd(cb) & hw::kSctlrM) return Result::pinned;
        for (unsigned i = sizeof(old)/sizeof(old[0]); i--;) wr(regs[i].offset, old[i]);
        return Result::refused;
    };
    wr(cb, 0);
    if (rd(cb) & hw::kSctlrM) return Result::pinned;
    // The TB322FC DPU reads 0x38061 after writing 0x38001. TCR2[6:5]
    // read as 1 even at reset. Still require PASize, SEP and all other bits.
    auto valid = [&](Reg reg) {
        const uint32_t got = rd(reg.offset);
        uint32_t ignore = reg.offset == cb+hw::kCbTcr2 ? 0x60u : 0;
        if (((got ^ reg.value) & ~ignore) == 0) return true;
        if (error) *error = {reg.offset, reg.value, got};
        return false;
    };
    for (auto reg : regs) wr(reg.offset, reg.value);
    for (auto reg : regs) if (!valid(reg)) return rollback();
    if (!flush(cb+hw::kCbTlbiAll, cb+hw::kCbTlbSync, cb+hw::kCbTlbStatus)) return rollback();
    const unsigned faults = rd(cb+hw::kCbFsr) & hw::kFsrFaults;
    if (faults) wr(cb+hw::kCbFsr, faults);
    if (rd(cb+hw::kCbFsr) & hw::kFsrFaults) return rollback();
    wr(cb, hw::kSctlrWindow);
    if ((rd(cb) & hw::kSctlrRequired) != hw::kSctlrRequired) return rollback();
    for (auto reg : regs) if (!valid(reg)) return rollback();
    for (auto r : p.routes) {
        if (!unchanged(r)) return rollback();
        ++written;
        wr(hw::s2crOffset(r.slot), b);
        if ((rd(hw::s2crOffset(r.slot)) & 0x300ff) != b) return rollback();
        if (r.desired != r.old) wr(hw::smrOffset(r.slot), r.desired);
        if (rd(hw::smrOffset(r.slot)) != r.desired) return rollback();
    }
    return globalFlush() ? Result::installed : rollback();
}
} // namespace elden_sensor
