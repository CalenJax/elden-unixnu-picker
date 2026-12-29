// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../native/ProbeABI.h"
#ifdef ELDEN_NPU_RELEASE
#include "Wave.h"
#endif
#include <IOKit/IOKitLib.h>
#include <unistd.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>

namespace elden {
// Only a trusted, root-owned lab process may opt into direct IOKit. No
// unprivileged sharing, inherited handles, or fall-through to socket IPC.
struct Dma {
    io_connect_t client=0;
    mach_vm_address_t address=0;
    uint64_t serial=0;
    pid_t pid=0;
    bool queued=false;
    uint64_t pushed=0;
    unsigned pending=0;
    mach_vm_size_t length=0;
    unsigned mapping() const {return queued ? ELDEN_QMEMORY : ELDEN_DMA_MEMORY;}
    Dma()=default;
    Dma(const Dma &)=delete;
    Dma &operator=(const Dma &)=delete;
    ~Dma(){close();}
    void close() {
        if (client && pid==getpid()) {
#ifdef ELDEN_NPU_RELEASE
            if (!queued)
#endif
            if (address) IOConnectUnmapMemory64(client,mapping(),mach_task_self(),address);
            IOServiceClose(client);
        }
        client=0; address=0; serial=pushed=0; pending=0; pid=0;
    }
    static kern_return_t command(io_connect_t c,unsigned op,uint64_t &v) {
        uint32_t count=1;
        auto kr=IOConnectCallScalarMethod(c,op,nullptr,0,&v,&count);
        return !kr && count!=1 ? KERN_FAILURE : kr;
    }
    bool open(bool resident=false) {
        if (geteuid()) return false;
        if (client) return pid==getpid() && (address || queued);
        pid=getpid();
        auto service=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("Sm8750Sensors"));
        if (!service) return false;
        auto rc=IOServiceOpen(service,mach_task_self(),ELDEN_CAPS_TYPE,&client);
        IOObjectRelease(service);
        if (!rc) rc=command(client,ELDEN_DMA_BEGIN,serial);
        length=0;
        const char *env=getenv("ELDEN_RESIDENT");
        queued=resident || (env && !strcmp(env,"1"));
#ifdef ELDEN_NPU_RELEASE
        // Opening owns only the lease. No IOBuffer is exported by this
        // kernel. A successful bind supplies the actual queue payload.
        if (!rc && queued) return true;
#endif
        if (!rc) rc=IOConnectMapMemory64(client,mapping(),mach_task_self(),&address,&length,kIOMapAnywhere);
        if (rc || length!=(queued ? ELDEN_QBYTES : ELDEN_DMA_BYTES) || !address || address%16384) {
            fprintf(stderr,"DMA refused %#x bytes=%llu\n",rc,(unsigned long long)length);
            close();
            return false;
        }
        fprintf(stderr,"DMA mapped bytes=%u prior=%llu\n",unsigned(length),(unsigned long long)serial);
        return true;
    }
    uint8_t *payload(unsigned index=0) const {
        return reinterpret_cast<uint8_t *>(address)+(queued ? index*ELDEN_DMA_BYTES : 0);
    }
    // A new window cannot inherit the previous owner's HMX state.
    bool bindWindow(uint8_t *base) {
        if (!queued || !client || pid!=getpid() || pending) return false;
        uint64_t arg=uintptr_t(base),sequence=0;
        uint32_t count=1;
        if ((arg&16383) || IOConnectCallScalarMethod(client,ELDEN_QBIND,&arg,1,&sequence,&count) ||
            count!=1 || sequence!=serial) return false;
        address=arg;
        return true;
    }
    bool post(unsigned slot,unsigned plan) {
        if (!queued || !address || pid!=getpid() || slot>=ELDEN_QSLOTS ||
            pending>=ELDEN_QSLOTS || (plan>65535 && (slot || pending || !eldenVectorValid(plan)))) return false;
        uint64_t arg=(slot<<16)|plan,seq=0;
        uint32_t count=1;
        if (IOConnectCallScalarMethod(client,eldenVectorValid(plan) ? ELDEN_QVECTOR : ELDEN_QTILES,&arg,1,&seq,&count) ||
            count!=1 || seq!=serial+pending+1) return false;
        ++pending; pushed=seq;
        return true;
    }
    bool push(unsigned slot) {
        if (!queued || !address || pid!=getpid() || slot>=ELDEN_QSLOTS || pending>=ELDEN_QSLOTS) return false;
        uint64_t seq=0;
        if (command(client,ELDEN_QPUSH+slot,seq) || seq!=serial+pending+1) return false;
        ++pending;
        pushed=seq;
        return true;
    }
    bool stats(unsigned op,uint64_t (&v)[ELDEN_QFIELDS]) {
        uint32_t n=ELDEN_QFIELDS;
        return queued && address && pid==getpid() &&
            !IOConnectCallScalarMethod(client,op,nullptr,0,v,&n) && n==ELDEN_QFIELDS;
    }
    bool pop(uint64_t (&v)[ELDEN_QFIELDS]) {
        if (!pending || !stats(ELDEN_QWAIT,v) || v[0]!=serial+1) return false;
        ++serial;--pending;
        return true;
    }
    bool drain() {
        uint64_t seq=0;
        if (!queued || !client || pid!=getpid() || command(client,ELDEN_QDRAIN,seq)) return false;
        pending=0;serial=pushed=seq;
        return true;
    }
    bool run() {
        uint64_t v=0;
        if (!address || pid!=getpid() || command(client,ELDEN_DMA_EXEC,v) || v!=serial+1) return false;
        serial=v; pushed=v;
        return true;
    }
};
inline Dma &dmaSession() {static Dma dma;return dma;}
#ifdef ELDEN_NPU_RELEASE
inline Relay &queueSession() {static Relay q;return q;}
inline bool dmaRequested() {return true;}
inline bool ringRequested() {return true;}
inline bool repack() {return false;}
inline bool batchAllowed() {return true;}
#else
inline Dma &queueSession() {return dmaSession();}
inline bool repack() {return std::getenv("ELDEN_REPACK");}
inline bool batchAllowed() {return !std::getenv("ELDEN_NO_BATCH");}
inline bool dmaRequested() {
    static const bool requested=[]{
        const char *v=getenv("ELDEN_SHARED_DMA");
        return v && !strcmp(v,"1");
    }();
    return requested;
}
inline bool ringRequested() {
    static const bool active=[]{
        const char *v=getenv("ELDEN_RESIDENT");
        return v && !strcmp(v,"1") && dmaRequested();
    }();
    return active;
}
#endif
} // namespace elden
