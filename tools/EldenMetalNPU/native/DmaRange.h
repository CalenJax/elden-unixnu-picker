// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace elden_dma {
// Each address must come from the prepared IOBufferMemoryDescriptor. XNU
// on TB322FC also adopts RAM below 4 GiB. Only allow low pages *both*
// adopted by this boot and in the measured RAM spans, never carveouts.
template<class Managed>
bool owned(uint64_t pa, unsigned bits, Managed managed) {
    if ((pa&4095) || bits!=36 || pa>=(1ull<<36)) return false;
    if (pa>=0x880000000ull) return managed(pa);
    constexpr struct Interval { uint32_t start, end; } low[] = {
        {0x81960000,0x81a00000}, {0x81a40000,0x81c00000}, {0x81cf4000,0x81d00000},
        {0x82460000,0x824a0000}, {0x84800000,0x84a00000}, {0x89d80000,0x8ba00000},
        {0xa2880000,0xa7600000}, {0xa7602000,0xa7605000}, {0xa760d000,0xb8000000},
        {0xb81c0000,0xc1b5c000}, {0xc1b6e000,0xc1b90000}, {0xc1c00000,0xc1c07000},
        {0xc1c0b000,0xc1cf1000}, {0xc1eb3000,0xc2000000}, {0xc2400000,0xd4e23000},
        {0xd5100000,0xd8000000}, {0xe3720000,0xf3800000}, {0xff300000,0xff800000}
    };
    for (auto r:low) if (pa>=r.start && pa<r.end) return managed(pa);
    return false;
}
} // namespace elden_dma
