// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <vector>
#include <SensorWindow.h>
#include <ErhaiSensorsBoard.h>
#include <Sm8750CdspSmmu.h>

using namespace elden_sensor;
constexpr uint16_t streams[] = {PS_STREAM_A, PS_STREAM_A | PS_STREAM_A_MASK, PS_STREAM_B, PS_STREAM_B | PS_STREAM_B_MASK};
constexpr uint64_t root = 0x8c0000000ull;
static uint64_t backing(unsigned o) { return root + 0x200000 + 2ull * o; }
static unsigned checked;
struct Registers {
    std::vector<uint32_t> v = std::vector<uint32_t>(PS_SMMU_BYTES/4);
    Registers() {
        // Read-only TB322FC machdep.sm8750_sensors_faults survey.
        v[8] = 0x4c017e84; v[9] = 0x60000053; v[10] = 0x5111;
        v[hw::smrOffset(0)/4] = 0x80001001; // audio remains mapped
        v[hw::s2crOffset(0)/4] = 81;
        v[(128+81)*1024] = 1;
        v[hw::cbarOffset(81)/4] = 0x10000;
        v[(128+81)*1024+9] = 80u << 16; // ASID in use
    }
    unsigned dropped = ~0u, writes = 0, time = 0, tcr2Set = 0x60;
    Readback error{};
    uint32_t read(unsigned off) { assert(off < PS_SMMU_BYTES && off % 4 == 0); return v[off/4]; }
    bool get(Plan &p) { return plan(p, streams, PS_SMMU_BYTES, [&](unsigned o){return read(o);}); }
    Result install(Plan &p) {
        return elden_sensor::bind(p,root,[&](unsigned o){return read(o);},[&](unsigned o, unsigned n){
            assert(o < PS_SMMU_BYTES && o % 4 == 0);
            ++writes;
            if (o == dropped) return;
            if (o == p.cb+hw::kCbTcr2) n |= tcr2Set;
            if (o == p.cb) n &= ~hw::kSctlrAsidpne;
            v[o/4] = n;
        },[&]{return time++;},&error);
    }
};

int main() {
    std::vector<uint64_t> pt(tableBytes/8);
    assert(!populate(pt.data(), 0x9d200000, backing));
    assert(!populate(pt.data(), root, [](unsigned){return root;}));
    assert(!populate(pt.data(), root, [](unsigned){return limit;}));
    assert(!populate(pt.data(), root, [](unsigned o){return o == page ? 0x9d200000ull : backing(o);}));
    assert(populate(pt.data(), root, backing));
    for (unsigned i=0; i<pt.size(); ++i) {
        uint64_t expected = 0;
        if (i == base >> 30) expected = (root + page) | 3;
        const unsigned second = 512 + ((base >> 21) & 511);
        if (i >= second && i < second + 4) expected = (root+(2+i-second)*page) | 3;
        if (i >= 1024) expected = backing((i-1024)*page) | hw::kLeafRwCoherent | 3;
        assert(pt[i] == expected);
        ++checked;
    }
    Plan p{};
    Registers m;
    assert(m.get(p) && p.bank == 79 && p.oas == 1);
    assert(m.install(p) == Result::installed);
    assert(m.read(p.cb+hw::kCbTcr2) == 0x38061);
    Registers badOas;
    badOas.tcr2Set |= 2;
    assert(badOas.get(p));
    Attempt once;
    unsigned count = 0;
    for (unsigned retry=0; retry<16; ++retry) {
        assert(once.prepare([&] {
            ++count;
            assert(badOas.install(p) == Result::refused);
            return -5;
        }) == -5);
    }
    assert(count == 1 && !badOas.read(hw::kTlbGSync) && !badOas.read(hw::kTlbiAllNsNh));
    assert(badOas.error.offset == p.cb+hw::kCbTcr2 && badOas.error.observed == 0x38063);
    for (unsigned i=0; i<4; ++i) {
        assert(m.read(hw::smrOffset(p.routes[i].slot)) == (0x80000000u | streams[i]));
        assert(m.read(hw::s2crOffset(p.routes[i].slot)) == p.bank);
    }
    // Resolve both drivers against the *same* register file in boot order.
    namespace cd = sm8750cdsp::smmu;
    auto rd = [&](unsigned o){return m.read(o);};
    assert(active(p,root,rd) && !active(p,root+page,rd));
    m.v[(p.cb+hw::kCbFsr)/4] = 2;
    assert(!active(p,root,rd));
    m.v[(p.cb+hw::kCbFsr)/4] = 0;
    auto dsp = cd::plan(PS_SMMU_BYTES,rd);
    assert(!dsp.error && dsp.bank != p.bank && dsp.bank != 81 && dsp.matchCount == 5);
    for (auto r : p.routes) for (unsigned i=0; i<dsp.matchCount; ++i)
        assert(dsp.matches[i].slot != r.slot);
    constexpr uint64_t cdRoot = root + 0x4000000;
    std::vector<uint64_t> cdTables(cd::kTableBytes/8);
    const uint64_t pagesPA[] = {cdRoot+0x20000,cdRoot+0x23000,cdRoot+0x25000};
    assert(cd::initPageTables(cdTables.data(),cdRoot));
    assert(cd::mapPages(cdTables.data(),0,pagesPA,3));
    assert(!cd::apply(dsp,cdRoot,rd,[&](unsigned o,unsigned v){m.v.at(o/4)=v;},[]{return false;}));
    for (unsigned i=0; i<cd::kTotalPages; ++i)
        assert(cd::walk(cdTables.data(),cdRoot,cd::kIovaBase+page*i) == (i<3 ? pagesPA[i] : 0));
    for (auto r : p.routes) {
        assert(rd(hw::smrOffset(r.slot)) == r.desired && rd(hw::s2crOffset(r.slot)) == p.bank);
    }
    assert(active(p,root,rd));
    assert(m.read(hw::s2crOffset(0)) == 81 && !m.get(p));
    printf("PASS simultaneous sensor and CDSP banks, 3 CDSP pages, remaining %u unmapped\n",cd::kTotalPages-3);
    for (uint32_t smr : {0x80801003u, 0x80001003u}) {
        Registers busy;
        busy.v[hw::smrOffset(1)/4] = smr;
        busy.v[hw::s2crOffset(1)/4] = 81;
        assert(!busy.get(p) && !busy.writes);
    }
    Registers stale;
    assert(stale.get(p));
    stale.v[hw::smrOffset(p.routes[2].slot)/4] = 0x80001001;
    assert(stale.install(p) == Result::refused && stale.writes == 0);
    Registers drop;
    assert(drop.get(p));
    drop.dropped = hw::smrOffset(p.routes[2].slot);
    assert(drop.install(p) == Result::refused);
    for (auto r : p.routes) assert(!drop.read(hw::smrOffset(r.slot)) && !drop.read(hw::s2crOffset(r.slot)));
    assert(!drop.read(p.cb) && !drop.read(p.cb + hw::kCbTtbr0Hi));
    Registers timeout;
    assert(timeout.get(p));
    timeout.v[hw::kTlbGStatus/4] = 1;
    assert(timeout.install(p) == Result::pinned && timeout.time < 250);
    printf("PASS sensor window: %u entries, %u pages, ASID, isolation, rollback, timeout\n", checked, pages);
}
