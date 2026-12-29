// SPDX-License-Identifier: BSD-2-Clause-Patent
// Y700 opt-in diagnostic. Runs synchronously at most once, with the sensor RPC
// listener already active. DMA mode shares only a dedicated data descriptor.
// Only the broker can bind a wired data arena. RPC control stays private.
#include "Query.h"
#include "DmaRange.h"
#ifdef ELDEN_MIX_ENABLED
#include "UserPd.h"
#include "ModuleImage.h"
extern "C" {
int native_ufs_part_find(const char *, uint32_t *, uint64_t *, uint64_t *);
int native_ufs_part_read(uint32_t, uint64_t, uint32_t, void *);
// XNU libkern/crypto/sha2.h. The diagnostics use aligned opaque storage.
void SHA256_Init(void *);
void SHA256_Update(void *,const void *,size_t);
void SHA256_Final(void *,void *);
}
#endif
#include "CdspHardware.inc" // selected hardware routines from the checksum-pinned upstream diff

namespace {
static_assert(SM8750_DSP_MEMORY_CDSP_EXCLUSIVE == 1 && kCdspBase == 0x9d200000 &&
              kCdspSize == 0x1900000 && kCdspBase + kCdspSize == kDtbBase);
#ifdef ELDEN_MIX_ENABLED
static_assert(kInvokeBytes == elden_pd::total);
#else
static_assert(kInvokePages == elden_query::pages);
#endif

uint32_t claimed;
bool (*healthy)();
elden_query::Reply *awaited;
uint8_t storage[8 * 4096];
Image dtb, cdsp;
bool dtbStarted, cdspStarted, lostLink;
const char *phase = "sensor health";

bool step(const char *name) {
    phase = name;
    say("begin %s",name);
    return healthy();
}

bool reserved(uint64_t base, uint64_t size) {
    for (uint64_t off = 0; off < size; off += 4096)
        if (pmap_valid_address(base+off)) {
            say("refused XNU-owned page at offset %#llx", (unsigned long long)off);
            return false;
        }
    return true;
}

bool firmware(Image &image, const char *path, uint64_t base, uint64_t capacity, uint64_t span, unsigned segments) {
    if (!openImage(image,path)) return false;
    say("%s: span %#llx meta %llu relocatable %u elf64 %u", path,
        (unsigned long long)qcom_mdt_span(&image.mdt), (unsigned long long)qcom_mdt_metadata_size(&image.mdt),
        unsigned(image.mdt.relocatable),unsigned(image.mdt.elf64));
    if (!image.mdt.relocatable || image.mdt.elf64 ||
        qcom_mdt_span(&image.mdt) != span || qcom_mdt_metadata_size(&image.mdt) > 65536) return false;
    uint64_t end = 0;
    unsigned count = 0;
    for (unsigned i = 0; i < image.mdt.count; ++i) {
        const auto &s = image.mdt.segment[i];
        if (!s.load) continue;
        uint64_t at;
        if (qcom_mdt_place(&image.mdt,i,base,capacity,&at) || at < end ||
            s.file_size > s.memory_size || at >= span || s.memory_size > span-at) return false;
        end = at + s.memory_size;
        ++count;
    }
    return count == segments;
}

void state(void *, QcomGlinkChannel *, int up) { if (!up) lostLink = true; }
#ifdef ELDEN_MIX_ENABLED
bool poll();
#include "UserTransport.inc"
#endif
void receive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t n) {
    if (awaited) awaited->receive(data,n);
#ifdef ELDEN_MIX_ENABLED
    if (activePd) activePd->receive(data,n);
#endif
}

bool poll() {
    if (!healthy()) return false;
    serviceSmp2p();
    return !gFatalCount && !(gSlave & kFatal) && (gSlave & kReady) &&
           qcom_glink_poll(&gGlink) >= 0 && !lostLink;
}

bool exchange(elden_query::Reply &reply, const uint8_t *msg, const uint8_t *pkt) {
    cleanToPoc(pkt,sm8750cdsp::kPageBytes);
    const auto end = sm8750_adsp_now_ms() + 2000;
    bool sent = false, ok = false;
    while (sm8750_adsp_now_ms() < end && poll() && gChannel->up) {
        if (sent && reply.received) { ok = true; break; }
        if (!sent) {
            int rc = qcom_glink_send(&gGlink,gChannel,msg,sm8750cdsp::kMessageBytes);
            if (rc != QcomGlinkOk && rc != QcomGlinkAgain) break;
            if (rc == QcomGlinkOk) { sent = true; awaited = &reply; }
        }
        IOSleep(1);
    }
    awaited = nullptr;
    __asm__ volatile("dsb sy" ::: "memory");
    say("rpc handle=%u sc=%#x sent=%u received=%u result=%d",sm8750cdsp::get32(msg+16),
        sm8750cdsp::get32(msg+20),unsigned(sent),unsigned(reply.received),reply.result);
    return ok;
}

bool connect() {
    if (allocItem(kGlinkDesc,32) || allocItem(kGlinkTx,kGlinkFifo)) return false;
    uint32_t descBytes = 0, txBytes = 0;
    auto *desc = reinterpret_cast<volatile uint32_t *>(item(kGlinkDesc,&descBytes));
    auto *tx = item(kGlinkTx,&txBytes);
    if (!desc || descBytes < 32 || !tx || txBytes != kGlinkFifo) return false;
    qcom_glink_init(&gGlink,{desc+1,desc,tx,txBytes},{desc+3,desc+2,nullptr,0},kick,nullptr);
    static const QcomGlinkClient client = {state,receive};
    gChannel = qcom_glink_channel(&gGlink,"fastrpcglink-apps-dsp",4096,8,storage,&client,nullptr,1);
    if (!gChannel) return false;
    const auto end = sm8750_adsp_now_ms() + 5000;
    while (sm8750_adsp_now_ms() < end && poll()) {
        if (!gGlink.rx.data) {
            uint32_t size = 0;
            auto *rx = item(kGlinkRx,&size);
            if (rx) {
                if (size < 64 || size > 65536 || (size & 7)) return false;
                qcom_glink_set_rx(&gGlink,rx,size);
            }
        }
        if (gChannel->up) return true;
        IOSleep(1);
    }
    return false;
}

bool runQuery(uint64_t *out) {
    if (!step("sync reservation") || !reserved(kGlobalSyncBase,kGlobalSyncSize) ||
        !step("cdsp reservation") || !reserved(kCdspBase,kCdspSize) ||
        !step("dtb reservation") || !reserved(kDtbBase,kDtbSize) ||
        !step("read DTB") || !firmware(dtb,"modem:cdsp_dtb",kDtbBase,kDtbSize,0x8000,1) ||
        !step("read CDSP") ||
        !firmware(cdsp,"modem:cdsp",kCdspBase,kCdspSize,kCdspSize,14)) return false;
    if (!step("shared windows")) return false;
    gScmLock = IOLockAlloc();
    if (!gScmLock) return false;
    Sm8750ScmInit(&gScm,&gScmOps);
    gScm.budget_us = 5000000;
    if (!mapWindow(gSmemW,kSmem,kSmemSize) || !mapWindow(gMutexW,kMutex,0x1000) ||
        !mapWindow(gIpccW,kIpcc,0x1000) || !mapWindow(gAossW,kAoss,0x1000)) return false;
    gSmem = {gSmemW.va,(uint32_t)kSmemSize};
    int part = qcom_smem_partition(&gSmem,QCOM_SMEM_HOST_APPS,kRemotePid,&gPart);
    if (part) { say("SMEM partition error %d",part); return false; }
    gPartReady = true;
    // Reject a pre-existing remote endpoint. Do not take over somebody else's CDSP.
    if (!step("endpoint check")) return false;
    const uint16_t ids[] = {kItemIn,kItemOut,kGlinkDesc,kGlinkTx,kGlinkRx};
    uint32_t descSize=0, txSize=0;
    const volatile uint32_t *desc=nullptr;
    bool busy = false;
    for (auto id : ids) {
        uint32_t offset=0, bytes=0;
        int rc = qcom_smem_find(&gSmem,&gPart,id,&offset,&bytes);
        if (rc == QcomSmemMissing) continue;
        say("SMEM %u rc=%d length=%u",id,rc,bytes);
        if (rc || !bytes || offset >= kSmemSize || bytes > kSmemSize-offset || (offset & 3)) return false;
        if (id == kGlinkDesc) {
            descSize = bytes;
            desc = reinterpret_cast<const volatile uint32_t *>(gSmemW.va+offset);
            if (bytes==32) say("AP descriptor tail/head tx=%u/%u rx=%u/%u",desc[0],desc[1],desc[2],desc[3]);
        } else if (id == kGlinkTx) txSize = bytes;
        else busy = true;
    }
    if (!elden_query::idleEndpoint(busy,descSize,txSize,desc) || !step("SMMU") || !prepareSmmu() ||
        item(kItemIn) || item(kItemOut) || item(kGlinkRx) ||
        !elden_query::idleEndpoint(false,descSize,txSize,desc) ||
        !step("master-kernel") || allocItem(kItemOut,QCOM_SMP2P_ITEM_BYTES)) return false;
    uint32_t size = 0;
    auto *p = reinterpret_cast<volatile uint32_t *>(item(kItemOut,&size));
    if (!p || size < QCOM_SMP2P_ITEM_BYTES) return false;
    qcom_smp2p_init_out(&gP2p,p,0,kRemotePid);
    if (qcom_smp2p_add_entry(&gP2p,"master-kernel") < 0) return false;
    kickSmp2p();
    if (!step("sync assignment") || !assignGlobalSync() || !step("power") ||
        !preparePower() || !step("DTB PAS")) return false;
    dtbStarted = startImage(dtb,"CDSP-DTB",kPasDtb,kDtbBase,kDtbSize);
    if (!dtbStarted || !step("CDSP PAS")) return false;
    cdspStarted = startImage(cdsp,"CDSP",kPasCdsp,kCdspBase,kCdspSize);
    if (!cdspStarted || !step("SMP2P ready")) return false;
    const auto end = sm8750_adsp_now_ms() + 5000;
    while (sm8750_adsp_now_ms() < end && healthy()) {
        serviceSmp2p();
        if (gFatalCount || (gSlave & kFatal)) break;
        if (gSlave & kReady)
            return step("GLINK") && connect() && step("FastRPC") &&
                   elden_query::capabilities(gInvokeVa,sm8750cdsp::smmu::kIovaBase,out,exchange);
        IOSleep(1);
    }
    return false;
}
int finishHardware(bool ok) {
    if (gSmmuVa && gSmmuPlan.bank != ~0u && !gSmmuPlan.error) {
        const auto f = sm8750cdsp::smmu::readFault(gSmmuPlan,smmuRead);
        say("bank %u fsr=%#x global=%#x",gSmmuPlan.bank,f.fsr,f.gfsr);
        if (f.fsr & sm8750cdsp::smmu::kFsrFaults)
            say("DMA fault far=%#x:%#x fsynr=%#x",f.farHi,f.farLo,f.fsynr0);
        if (f.fsr & sm8750cdsp::smmu::kFsrFaults) ok = false;
    }
    if (cdspStarted) shutdownPas(kPasCdsp);
    if (dtbStarted) shutdownPas(kPasDtb);
    releaseProxyPower("one-shot complete");
    sendLoadStateOff();
    release(cdsp);
    release(dtb);
    unmapWindow(gAossW);
    unmapWindow(gIpccW);
    unmapWindow(gMutexW);
    unmapWindow(gSmemW);
    // SMMU descriptors, DMA pages and shared sync assignment are boot-lifetime.
    // Never reassign their pages or issue another query after an uncertain reply.
    if (!ok || gError) say("diagnostic failed at %s: %s",phase,gText);
    return ok && !gError ? 0 : -1;
}

#ifdef ELDEN_HMX_ENABLED
// Only the IOUserClient that atomically claimed this boot can drive the
// transport. Its per-connection lock serializes submissions and teardown.
PdTransport residentTransport{};
elden_pd::Session<PdTransport> resident{nullptr,sm8750cdsp::smmu::kIovaBase,
    {kEldenModule,sizeof kEldenModule},nullptr,residentTransport};
uint64_t residentTime, residentDsp;
#ifdef ELDEN_RESIDENT_QUEUE
#include "ResidentQueue.inc"
#endif
void endStream(bool clean) {
    if (clean) {
        residentTransport.renew();
        clean=healthy() && resident.close();
    }
    activePd=nullptr;
    if (resident.scratch) {
        IOFreeData(resident.scratch,2*elden_pd::capacity);
        resident.scratch=nullptr;
    }
    say("stream end clean=%u calls=%u rpc_us=%llu dsp_us=%llu reads=%u",
        unsigned(clean),resident.completed,(unsigned long long)residentTime,
        (unsigned long long)residentDsp,resident.file.reads);
    finishHardware(clean);
}
#endif
} // namespace

#ifdef ELDEN_HMX_ENABLED
extern "C" int elden_stream(bool *live,bool (*canRun)(),unsigned method,IOMemoryDescriptor *x,IOMemoryDescriptor *y) {
#ifdef ELDEN_RESIDENT_QUEUE
    if (*live && (method==0 || method==ELDEN_MATRIX_IDLE) && !ring.close()) {
        *live=false;
        endStream(false);
        return -1;
    }
    if (eldenPanelSide(method) || (method==ELDEN_DMA_EXEC && ring.active)) return -1;
#endif
    if (!method) {
        if (*live) { *live=false; endStream(true); }
        return 0;
    }
#ifdef ELDEN_SHARED_DMA
    const bool begin=method==ELDEN_DMA_BEGIN, shared=method==ELDEN_DMA_EXEC;
#ifdef ELDEN_NPU_RELEASE
    if (shared) return -1; // No direct user IOBuffer in a brokered build.
#endif
    if ((begin || shared) && (x || y || (shared && !*live) || (begin && *live))) return -1;
#else
    constexpr bool begin=false,shared=false;
#endif
    const bool idle=method==ELDEN_MATRIX_IDLE;
    if (!canRun() || (begin || shared ? false : idle ? (!*live || x || y) :
        (!eldenInputBytes(method) || !x || !y || (!*live && eldenUsesWeights(method)))))
        return -1;
    if (!*live) {
        if (__atomic_exchange_n(&claimed,1u,__ATOMIC_ACQ_REL)) return -1;
        healthy=canRun;
        uint64_t caps[ELDEN_CAPS_FIELDS]={};
        if (!runQuery(caps) || (caps[0]&255)!=0x79 || !caps[1] || caps[2]<524288 ||
            !step("matrix PD") || !loadFactoryShell()) {
            endStream(false);
            return -1;
        }
        resident.dma=gInvokeVa;
        resident.scratch=static_cast<uint8_t *>(IOMallocZeroData(2*elden_pd::capacity));
        residentTransport.renew();
        activePd=&residentTransport;
        if (!resident.scratch || !resident.open()) { endStream(false); return -1; }
        *live=true;
        say("stream started arch=%#llx vtcm=%llu",(unsigned long long)caps[0],(unsigned long long)caps[2]);
    }
    if (begin) return 0;
    uint32_t dsp=0;
    residentTransport.renew();
    const uint64_t start=nowUs(nullptr);
    // The descriptor is copied straight to the fixed staging area. Never
    // mix legacy panel submission with a broker-bound queue.
    bool ok=false;
    if (idle) {
        ok=resident.idle();
#ifdef ELDEN_SHARED_DMA
    } else if (shared) {
        ok=resident.processShared(panelBytes+ELDEN_MAP_LENGTH-ELDEN_DMA_BYTES,dsp);
#ifdef ELDEN_RESIDENT_QUEUE
        if (ok) ring.profile(start,dsp);
#endif
#endif
    } else {
        const unsigned n=eldenInputBytes(method), m=eldenOutputBytes(method);
        const bool panel=eldenPanelSide(method)!=0;
        uint8_t *input=gInvokeVa+(panel ? elden_pd::wide : elden_pd::stream);
        uint8_t *output=gInvokeVa+(panel ? elden_pd::wideOut : elden_pd::streamOut);
        if (n==x->getLength() && m==y->getLength() && x->prepare()==kIOReturnSuccess) {
            bool copied=x->readBytes(0,input,n)==n;
            x->complete();
            if (copied && resident.process(method,input,output,dsp) && y->prepare()==kIOReturnSuccess) {
                ok=y->writeBytes(0,output,m)==m;
                y->complete();
            }
        }
    }
    const uint64_t elapsed=nowUs(nullptr)-start;
    const auto f=sm8750cdsp::smmu::readFault(gSmmuPlan,smmuRead);
    if (!ok || gError || !healthy() || (f.fsr & sm8750cdsp::smmu::kFsrFaults) || f.gfsr) {
        say("stream failed method=%u fsr=%#x global=%#x",method,f.fsr,f.gfsr);
        *live=false;
        endStream(false);
        return -1;
    }
    if (idle) {
        say("matrix idle after %u requests, VTCM and HMX vote released",resident.completed);
        return 0;
    }
    residentTime+=elapsed;
    residentDsp+=dsp;
    if (resident.completed<=4 || !(resident.completed%64) || (eldenPanelSide(method) && resident.completed<=32))
        say("stream seq=%u method=%u rpc_us=%llu dsp_us=%u",resident.completed,method,(unsigned long long)elapsed,dsp);
    return 0;
}
#endif

#ifdef ELDEN_SHARED_DMA
// Called only under the active lease. Do not hand out gInvokeBuf.
extern "C" IOMemoryDescriptor *elden_panel_memory() {
    return panelBuffer;
}
extern "C" void elden_panel_clear() {
    if (panelBytes) {
        memset(panelBytes,0,ELDEN_MAP_LENGTH);
        cleanToPoc(panelBytes,ELDEN_MAP_LENGTH);
    }
}
#ifdef ELDEN_RESIDENT_QUEUE
#ifdef ELDEN_NPU_RELEASE
#include "ArenaBinding.inc"
#endif
extern "C" int elden_queue(unsigned method,uint64_t *stats,uint64_t arg) {
    if (!stats || !healthy || !healthy() || !resident.moduleHandle || gError) return -1;
    if (method==ELDEN_QPROFILE) return ring.readProfile(stats) ? 0 : -1;
    if (method==ELDEN_QDRAIN) { *stats=resident.completed; return ring.close() ? 0 : -1; }
#ifdef ELDEN_NPU_RELEASE
    if (!boundArena || bindingLost) return -1;
    if (method==ELDEN_QVECTOR)
        return arg<=0x13fffu && eldenVectorValid(unsigned(arg)) && ring.submit(0,stats,unsigned(arg)) ? 0 : -1;
#endif
    if (method==ELDEN_QWAIT) return ring.take(stats) ? 0 : -1;
    if (method==ELDEN_QTILES)
        return arg<4ull*65536 && ring.submit(unsigned(arg>>16),stats,unsigned(arg)&65535) ? 0 : -1;
    return ring.submit(method-ELDEN_QPUSH,stats) ? 0 : -1;
}
#endif
extern "C" unsigned elden_panel_count() {return resident.completed;}
#endif

extern "C" int elden_cdsp_caps(uint64_t *out, bool (*canRun)(), const void *x, void *y, bool compare) {
    (void)compare;
    if (!out || !canRun || !canRun() || __atomic_exchange_n(&claimed,1u,__ATOMIC_ACQ_REL)) return -1;
    healthy = canRun;
    bool ok = runQuery(out);
    if (ok) say("capabilities arch=%#llx hvx=%llu vtcm=%llu",
                (unsigned long long)out[0],(unsigned long long)out[1],(unsigned long long)out[2]);
#ifdef ELDEN_MIX_ENABLED
    if (ok && x && y)
        ok = step("V79 tensor") && (out[0]&0xff)==0x79 && out[1] && runTensor(x,y,compare);
#endif
    return finishHardware(ok);
}
