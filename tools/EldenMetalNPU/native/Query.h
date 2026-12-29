// SPDX-License-Identifier: BSD-2-Clause-Patent
// One fixed root-domain operation. No client-supplied handles, addresses or payloads.
#pragma once
#include "Sm8750CdspWire.h"
#include "ProbeABI.h"

namespace elden_query {
// The Y700 can reserve *both* AP-side GLINK objects before CDSP boots.
// qcom_glink_init resets only our head/tail, so refuse even a drained
// descriptor whose peer indexes are nonzero. Never reset peer data.
inline bool idleEndpoint(bool peer, unsigned desc, unsigned tx, const volatile uint32_t *d) {
    if (peer) return false;
    if (!desc && !tx && !d) return true;
    return desc == 32 && tx == 16384 && d && !d[0] && !d[1] && !d[2] && !d[3];
}

struct Reply {
    uint64_t expected = 0;
    int32_t result = -1;
    bool received = false;
    void receive(const uint8_t *data, uint32_t length) {
        uint64_t ctx;
        int32_t value;
        if (expected && !received && sm8750cdsp::response(data,length,&ctx,&value) && ctx == expected) {
            result = value;
            received = true;
        }
    }
};

// Each request has a fresh page, even on a successful reply. Any transport error
// aborts the entire attempt. The owner retains all three pages until reboot.
constexpr unsigned pages = 3;
template<class Exchange>
bool capabilities(uint8_t *arena, uint32_t io, uint64_t *out, Exchange exchange) {
    using namespace sm8750cdsp;
    if (!arena || !out || (io & (kPageBytes-1)) || io > UINT32_MAX - (pages*kPageBytes-1)) return false;
    constexpr uint32_t pid = 1, cap = 255;
    uint64_t pending[ELDEN_CAPS_FIELDS] = {};
    bool valid = false;
    for (unsigned i = 0; i < pages; ++i) {
        bool info = i == 1;
        uint32_t handle = info ? kHandleDspUtilities : kHandleInit;
        uint32_t sc = makeScalars(0, i == 2 ? kRmidInitRelease : 0, 1, info);
        uint64_t ctx = makeCtx(i+1, i+1, kPdRoot);
        uint8_t *pkt = arena + i*kPageBytes;
        uint8_t msg[kMessageBytes];
        uint32_t offsets[kMaxArgs], bytes;
        WireArg args[2] = {};
        args[0].inData = reinterpret_cast<const uint8_t *>(info ? &cap : &pid);
        args[0].length = sizeof pid;
        args[1].length = sizeof(uint32_t) * cap;
        if (!buildInvoke(pkt,kPageBytes,io+i*kPageBytes,0,pid,ctx,handle,sc,args,info ? 2 : 1,msg,offsets,&bytes) ||
            bytes != kPageBytes) return false;
        Reply reply{ctx};
        if (!exchange(reply, msg, pkt) || !reply.received) return false;
        if (info) {
            // Result starts at attrs[1]. ARCH_VER, HVX_128B and VTCM_PAGE.
            const auto *attr = pkt + offsets[1];
            pending[0] = get32(attr+20);
            pending[1] = get32(attr+8);
            pending[2] = get32(attr+12);
            valid = !reply.result && pending[0] && pending[0] != UINT32_MAX;
        } else if (reply.result) return false;
    }
    if (!valid) return false;
    memcpy(out,pending,sizeof pending);
    return true;
}
} // namespace elden_query
