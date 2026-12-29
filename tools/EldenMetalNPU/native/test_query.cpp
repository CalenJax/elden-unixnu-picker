// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include "Query.h"
#include "DmaRange.h"
#include "mix.h"
using namespace sm8750cdsp;

int main() {
    auto ok = [](uint64_t) {return true;};
    auto no = [](uint64_t) {return false;};
    assert(elden_dma::owned(0xc2400000,36,ok) && !elden_dma::owned(0xc2400000,36,no));
    assert(elden_dma::owned(0x931000000,36,ok) && !elden_dma::owned(0x931000000,36,no));
    const uint64_t denied[]={0,0x82600000,0x9d200000,0x9eb00000,0x9ee00000,0xc2000000,
                             0xc23ff000,0xd4e23000,0xd8000000,0xff800000,0x1000000000,0x980000001};
    for (auto addr:denied) assert(!elden_dma::owned(addr,36,ok));
    uint32_t d[8] = {};
    assert(elden_query::idleEndpoint(false,0,0,nullptr));
    assert(elden_query::idleEndpoint(false,32,16384,d));
    assert(!elden_query::idleEndpoint(true,32,16384,d));
    assert(!elden_query::idleEndpoint(false,32,8192,d));
    assert(!elden_query::idleEndpoint(false,0,16384,nullptr));
    for (int i=0; i<4; ++i) {
        d[i] = 8;
        assert(!elden_query::idleEndpoint(false,32,16384,d));
        d[i] = 0;
    }
    constexpr uint32_t io = 0x40000000;
    alignas(128) uint8_t frames[elden_query::pages*kPageBytes];
    for (unsigned fault = 0; fault <= 9; ++fault) {
        unsigned calls = 0;
        uint64_t out[3] = {};
        auto exchange = [&](elden_query::Reply &reply, uint8_t *m, uint8_t *p) {
            unsigned n = calls++;
            assert(n < 3 && p == frames+n*kPageBytes);
            assert(get32(m) == 0 && get32(m+4) == 1 && get64(m+8) == makeCtx(n+1,n+1,0));
            assert(get32(m+16) == (n == 1 ? 2u : 1u));
            assert(get32(m+20) == (n == 0 ? 0x10000u : n == 1 ? 0x10100u : 0x1010000u));
            assert(get64(m+24) == bus(io+n*kPageBytes) && get64(m+32) == kPageBytes);
            assert(get32(p+512) == (n == 1 ? 255u : 1u));
            if (n == 1) {
                if (fault == 1) return false;
                assert(get64(p+16) == io+kPageBytes+640 && get64(p+24) == 1020);
                put32(p+640+20, fault == 9 ? 0 : 0x79);
                put32(p+640+8, 4);
                put32(p+640+12, 0x800000);
            }
            uint8_t data[12] = {};
            put64(data,kPdNotifyCtx);
            reply.receive(data,sizeof data);
            assert(!reply.received);
            put64(data,get64(m+8)+(n == 1 && fault == 2 ? 1 : 0));
            if (fault == 4+n) put32(data+8,1);
            if (fault == 7 && n == 2) return false;
            reply.receive(data, n == 1 && fault == 3 ? 11 : 12);
            if (fault == 8) { put32(data+8,42); reply.receive(data,12); }
            return true;
        };
        bool ok = elden_query::capabilities(frames, io, out, exchange);
        assert(ok == (!fault || fault == 8));
        if (ok) assert(out[0] == 0x79 && out[1] == 4 && out[2] == 0x800000);
        else assert(!(out[0] | out[1] | out[2]));
        assert(calls == (fault == 4 ? 1u : fault && fault <= 3 ? 2u : 3u));
    }
    alignas(128) int16_t x[ELDEN_MIX_COUNT], y[ELDEN_MIX_COUNT];
    EldenArg args[2] = {};
    args[0].buf = {x, sizeof x};
    args[1].buf = {y, sizeof y};
    for (unsigned i=0; i<ELDEN_MIX_COUNT; ++i) x[i] = int((i*47u)%129) - 64;
    assert(!elden_mix_skel_invoke(0,ELDEN_MIX_SC,args));
    for (unsigned i=0; i<ELDEN_MIX_COUNT; ++i)
        assert(y[i] == 2*x[i] - x[(i+1024)%ELDEN_MIX_COUNT] + 2*int(i/1024));
    assert(!elden_mix_skel_invoke(0,0,nullptr));
    assert(!elden_mix_skel_invoke(0,0x01000000u,nullptr));
    assert(elden_mix_skel_invoke(0,0x02000000u,args));
    args[1].buf.pv = x;
    assert(elden_mix_skel_invoke(0,ELDEN_MIX_SC,args));
    args[1].buf.pv = y+1;
    assert(elden_mix_skel_invoke(0,ELDEN_MIX_SC,args));
    args[1].buf = {y, sizeof y - 1};
    assert(elden_mix_skel_invoke(0,ELDEN_MIX_SC,args));
    alignas(128) static uint16_t src[ELDEN_FILTER_COUNT], dst[ELDEN_FILTER_COUNT];
    for (unsigned i=0;i<ELDEN_FILTER_COUNT;++i) src[i]=uint16_t(i*1321+7919);
    uint64_t elapsed=1;
    EldenArg stream[3]={};
    stream[0].buf={src,sizeof src};
    stream[1].buf={dst,sizeof dst};
    stream[2].buf={&elapsed,8};
    assert(!elden_mix_skel_invoke(0,ELDEN_FILTER_SC,stream) && !elapsed);
    unsigned state[ELDEN_STAGES][ELDEN_CHANNELS]={};
    for (unsigned i=0;i<ELDEN_FILTER_COUNT;++i) {
        unsigned expected=src[i];
        for (auto &layer:state) {
            auto &v=layer[i%ELDEN_CHANNELS];
            expected=v=(expected+v)/2;
        }
        assert(dst[i]==expected);
    }
    stream[2].buf={dst,8};
    assert(elden_mix_skel_invoke(0,ELDEN_FILTER_SC,stream));
    stream[2].buf={&elapsed,4};
    assert(elden_mix_skel_invoke(0,ELDEN_FILTER_SC,stream));
    puts("PASS fixed FastRPC requests, stale/truncated/failed replies, timeout, loopback and ABI guards");
}
