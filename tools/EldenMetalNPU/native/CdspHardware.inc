// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hardware helpers from snwct #510 (BSD-2-Clause-Patent).
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include <string.h>
#include <stdarg.h>
#include <LogLine.h>
#include "Sm8750CdspSmmu.h"
#include "Sm8750CdspWire.h"
#include "Sm8750Adsp.h"
#include "Sm8750DspMemory.h"
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "Sm8750Scm.h"
#define SM8750_SCM_LOCK_KERNEL 1
#include "Sm8750ScmLock.h"
#include "Sm8750SmmuLock.h"

extern "C" {
boolean_t pmap_valid_address(uint64_t addr);
struct sm8750_rpmh_cmd { uint32_t addr; uint32_t data; uint32_t wait; };
int sm8750_rpmh_write_batch(uint32_t state, const struct sm8750_rpmh_cmd *cmds, uint32_t count);
kern_return_t sm8750_rpmh_proxy_arc(uint32_t voter, uint32_t addr, uint32_t level);
}

namespace {
// Hardware facts from linux-sm8750 (sm8750.dtsi, qcom-ipcc.h, qcom_q6v5_pas.c):
// - SMEM 0x81d00000 + 0x200000 with TCSR hwlock 3 (0x1f40000 + 3 * 0x1000 = 0x1f43000)
// - smp2p-cdsp: SMEM items 94 (in), 432 (out), remote_pid 5, IPCC_CLIENT_CDSP = 6
// - remoteproc@32300000: PAS 18 (cdsp.mdt), DTB PAS 0x25 (cdsp_dtb.mdt), crash SMEM 601
// - memory-region: cdsp@9d200000 (25 MiB), q6-cdsp-dtb@9eb00000 (512 KiB), global-sync@82600000 (1 MiB)
// - interconnects: nsp_noc MASTER_CDSP_PROC -> mc_virt SLAVE_EBI1 (BCM CO0 enable_mask BIT(0))
// - proxy power domains: cx.lvl, mxc.lvl, nsp.lvl; AOSS QMP load_state "cdsp"
constexpr uint64_t kSmem = 0x81d00000ull, kSmemSize = 0x200000ull;
constexpr uint64_t kMutex = 0x1f43000ull, kIpcc = 0x406000ull, kAoss = 0xc300000ull;
constexpr uint64_t kCmdDb = 0x81c60000ull, kCmdDbSize = 0x20000ull;
constexpr uint64_t kCdspBase = SM8750_DSP_MEMORY_BASE, kCdspSize = SM8750_DSP_MEMORY_BYTES;
constexpr uint64_t kDtbBase = 0x9eb00000ull, kDtbSize = 0x80000ull;
constexpr uint64_t kGlobalSyncBase = 0x82600000ull, kGlobalSyncSize = 0x100000ull;
constexpr uint32_t kPasCdsp = 18u, kPasDtb = 0x25u, kRemotePid = 5u;
constexpr uint16_t kItemIn = 94u, kItemOut = 432u, kItemCrash = 601u;
constexpr uint16_t kGlinkDesc = 478u, kGlinkTx = 479u, kGlinkRx = 480u;
constexpr uint32_t kGlinkFifo = 0x4000u;
constexpr uint32_t kIpccSend = 0x0cu;
constexpr uint32_t kClientCdsp = 6u, kSignalGlink = 0u, kSignalSmp2p = 2u;
constexpr uint32_t kFatal = 1u << 0, kReady = 1u << 1, kHandover = 1u << 2;
constexpr uint32_t kSmmu = 0x15000000u, kSmmuBytes = 0x100000u;
constexpr uint32_t kBcmCo0On = 0x60000001u, kBcmCo0Off = 0x40000000u;

constexpr uint32_t kInvokePages = elden_query::pages;
constexpr uint32_t kInvokeBytes = kInvokePages * sm8750cdsp::smmu::kPage;
constexpr uint32_t ipccId(uint32_t client, uint32_t signal) { return client << 16 | signal; }

struct Window { IOMemoryMap *map = nullptr; volatile uint8_t *va = nullptr; };
Window gSmemW, gMutexW, gIpccW, gAossW;

/* APPS SMMU stage-1 context bank state. */
IOMemoryMap *gSmmuMap;
uintptr_t gSmmuVa;
sm8750cdsp::smmu::Plan gSmmuPlan;
IOBufferMemoryDescriptor *gPtBuf;
uint64_t *gPtVa;
uint64_t gPtPa;
IOBufferMemoryDescriptor *gInvokeBuf;
uint8_t *gInvokeVa;
QcomSmem gSmem;
QcomSmemPartition gPart;
QcomSmp2p gP2p;
QcomGlink gGlink;
QcomQmp gQmp;
QcomGlinkChannel *gChannel;
bool gCo0Voted, gArcsVoted, gQmpOn;
uint32_t gCo0Addr, gArcAddrs[3];
bool gPartReady, gHandedOver;
uint32_t gSlave, gFatalCount;
int32_t gError;
SM8750_SCM_KERNEL_LOCK(gScmShared, Sm8750ScmTagCdsp, "Sm8750Cdsp");
Sm8750Scm gScm;
IOLock *gScmLock;
IOLock *gPowerLock;
char gText[96];
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char *fmt, ...) { va_list ap; va_start(ap, fmt); erhai_log::vlogf("Sm8750Cdsp: ", fmt, ap); va_end(ap); }
void wr(const Window &w, uint64_t at, uint32_t value) { *reinterpret_cast<volatile uint32_t *>(w.va + at) = value; __asm__ volatile("dsb sy" ::: "memory"); }
uint32_t rd(const Window &w, uint64_t at) { return *reinterpret_cast<volatile uint32_t *>(w.va + at); }
void cleanToPoc(const void *start, size_t length) {
    if (!start || !length) return;
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = static_cast<uintptr_t>(4) << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(start) & ~(line - 1);
         a < reinterpret_cast<uintptr_t>(start) + length; a += line)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
bool mapWindow(Window &w, uint64_t base, uint64_t size, IOOptionBits cache = kIOMapInhibitCache) {
    if (w.va) return true;
    IODeviceMemory *m = IODeviceMemory::withRange(base, size);
    w.map = m ? m->map(kIOMapAnywhere | cache) : nullptr;
    if (m) m->release();
    w.va = w.map ? reinterpret_cast<volatile uint8_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}
void unmapWindow(Window &w) { if (w.map) w.map->release(); w = {}; }
uint32_t smmuRead(uint32_t off) { return *reinterpret_cast<volatile uint32_t *>(gSmmuVa + off); }
void smmuWrite(uint32_t off, uint32_t value) { *reinterpret_cast<volatile uint32_t *>(gSmmuVa + off) = value; __asm__ volatile("dsb sy" ::: "memory"); }

bool mapDescriptorToL3(IOBufferMemoryDescriptor *desc, uint32_t firstPage, uint32_t pageCount, unsigned pasize) {
    using namespace sm8750cdsp::smmu;
    if (!desc || !gPtVa || !pageCount || firstPage >= kTotalPages || pageCount > kTotalPages - firstPage) return false;
    uint64_t *l3 = gPtVa + 1024;
    const unsigned bits = pasize > 5u ? 48u : kPaBits[pasize];
    uint32_t mapped = 0, adopted = 0;
    IOByteCount off = 0;
    const IOByteCount total = IOByteCount(pageCount) * kPage;
    while (off < total && mapped < pageCount) {
        IOByteCount segLen = 0;
        const uint64_t pa = desc->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
        if (!pa || (pa & (kPage - 1)) || segLen < kPage) {
            unmapPages(gPtVa, firstPage, mapped);
            return false;
        }
        const uint64_t rem = total - off;
        if (segLen > rem) segLen = rem;
        const uint32_t segPages = uint32_t(segLen / kPage);
        for (uint32_t i = 0; i < segPages && mapped < pageCount; ++i) {
            const uint64_t p = pa + uint64_t(i) * kPage;
            if (!elden_dma::owned(p,bits,pmap_valid_address)) {
                say("DMA page rejected index=%u high=%u managed=%u bits=%u",mapped,
                    unsigned(p>>32),unsigned(pmap_valid_address(p)),bits);
                unmapPages(gPtVa, firstPage, mapped);
                return false;
            }
            if (p < (1ull<<32)) ++adopted;
            l3[firstPage + mapped++] = (p & kOutMask) | kDescPageCoherent;
        }
        off += IOByteCount(segPages) * kPage;
    }
    if (mapped != pageCount) {
        unmapPages(gPtVa, firstPage, mapped);
        return false;
    }
    say("DMA pages mapped=%u adopted=%u",mapped,adopted);
    cleanToPoc(l3 + firstPage, size_t(pageCount) * sizeof(uint64_t));
    return true;
}

bool prepareSmmu() {
    using namespace sm8750cdsp::smmu;
    IODeviceMemory *m = IODeviceMemory::withRange(kSmmu, kSmmuBytes);
    gSmmuMap = m ? m->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (m) m->release();
    if (!gSmmuMap) { strlcpy(gText, "CDSP SMMU map failed", sizeof gText); return false; }
    gSmmuVa = uintptr_t(gSmmuMap->getVirtualAddress());

    gPtBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        kTableBytes, 0x0000000ffffff000ull);
    if (!gPtBuf || gPtBuf->prepare() != kIOReturnSuccess) {
        strlcpy(gText, "CDSP SMMU page table alloc failed", sizeof gText);
        return false;
    }
    IOByteCount ptLen = 0;
    gPtPa = gPtBuf->getPhysicalSegment(0, &ptLen, kIOMemoryMapperNone);
    gPtVa = static_cast<uint64_t *>(gPtBuf->getBytesNoCopy());
    if (!gPtVa || gPtPa < (1ull << 32) || ptLen < kTableBytes || !initPageTables(gPtVa, gPtPa)) {
        strlcpy(gText, "CDSP SMMU page table init failed", sizeof gText);
        return false;
    }

    gInvokeBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut, kInvokeBytes, 0x0000000ffffff000ull);
    if (!gInvokeBuf || gInvokeBuf->prepare() != kIOReturnSuccess) {
        strlcpy(gText, "CDSP invoke DMA buffer alloc failed", sizeof gText);
        return false;
    }
    gInvokeVa = static_cast<uint8_t *>(gInvokeBuf->getBytesNoCopy());
    if (!gInvokeVa) { strlcpy(gText, "CDSP invoke DMA buffer VA missing", sizeof gText); return false; }
    memset(gInvokeVa, 0, kInvokeBytes);
    cleanToPoc(gInvokeVa, kInvokeBytes);

    uint32_t invokeFirst = 0;
    Sm8750AppsSmmuGuard guard(0x43445350u);
    if (!guard.held) { strlcpy(gText, "CDSP SMMU lock timeout", sizeof gText); return false; }
    gSmmuPlan = plan(kSmmuBytes, smmuRead);
    if (gSmmuPlan.error) {
        snprintf(gText, sizeof gText, "CDSP SMMU plan: %s", gSmmuPlan.error);
        return false;
    }
    if (!mapDescriptorToL3(gInvokeBuf, invokeFirst, kInvokePages, gSmmuPlan.pasize)) {
        strlcpy(gText, "CDSP invoke L3 map failed", sizeof gText);
        return false;
    }
    cleanToPoc(gPtVa, kTableBytes);
    const uint64_t deadline = sm8750_adsp_now_ms() + 100;
    const char *err = apply(gSmmuPlan, gPtPa, smmuRead, smmuWrite,
                            [deadline] { return sm8750_adsp_now_ms() >= deadline; });
    if (err) {
        snprintf(gText, sizeof gText, "CDSP SMMU apply: %s", err);
        return false;
    }
    say("smmu: stage-1 bank=%u matches=%u iova=%#x+%#x pt_pa=%#llx invoke_pa0=%#llx",
        gSmmuPlan.bank, gSmmuPlan.matchCount, kIovaBase, kInvokeBytes,
        (unsigned long long)gPtPa, (unsigned long long)walk(gPtVa, gPtPa, kIovaBase));
    return true;
}

bool lockSmem() {
    for (unsigned i = 0; i < 1000; ++i) {
        wr(gMutexW, 0, 1);
        if (rd(gMutexW, 0) == 1) return true;
        // Linux reference: drivers/soc/power/Sm8750Power/Sm8750Adsp.cpp lockSmem, 10 us retry.
        IODelay(10);
    }
    return false;
}
int allocItem(uint16_t item, uint32_t size) {
    if (!lockSmem()) return -16;
    const int rc = qcom_smem_alloc(&gSmem, &gPart, item, size);
    wr(gMutexW, 0, 0);
    return rc == QcomSmemExists ? 0 : rc;
}
volatile uint8_t *item(uint16_t id, uint32_t *size = nullptr) {
    uint32_t at = 0, bytes = 0;
    if (!gPartReady || qcom_smem_find(&gSmem, &gPart, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return gSmemW.va + at;
}
void readCrashReason(char *out, size_t capacity) {
    out[0] = 0;
    if (!gSmem.base) return;
    QcomSmemPartition global = {};
    uint32_t at = 0, size = 0;
    bool found = !qcom_smem_partition(&gSmem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) &&
                 !qcom_smem_find(&gSmem, &global, kItemCrash, &at, &size) && size;
    if (!found && gPartReady)
        found = !qcom_smem_find(&gSmem, &gPart, kItemCrash, &at, &size) && size;
    if (!found) return;
    size_t n = 0;
    for (; n < capacity - 1 && n < size; ++n) {
        const char c = (char)gSmemW.va[at + n];
        if (!c) break;
        out[n] = c >= 32 && c < 127 ? c : '.';
    }
    out[n] = 0;
}
uint64_t nowUs(void *) { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000; }
// Source: drivers/common/scm/Sm8750Scm.h Sm8750ScmOps::sleep_us (microseconds).
void sleepUs(void *, uint32_t us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); }
void scmLock(void *) { IOLockLock(gScmLock); sm8750_scm_kernel_take(&gScmShared); }
void scmUnlock(void *) { sm8750_scm_kernel_give(&gScmShared); IOLockUnlock(gScmLock); }
const Sm8750ScmOps gScmOps = {nullptr, Sm8750ScmSmcInstruction, nowUs, sleepUs, scmLock, scmUnlock, nullptr, nullptr};

template <typename F> bool secureCall(const char *what, F fn) {
    Sm8750SmcResult result = {};
    const uint64_t t0 = nowUs(nullptr);
    const Sm8750ScmStatus status = fn(&result);
    const uint64_t us = nowUs(nullptr) - t0;
    say("smc: %s: %s (status=%d x0=%lld x1=%#llx calls=%u intr=%u wq=%u busy=%u us=%llu)",
        what, status == Sm8750ScmOk ? "ok" : "FAILED", (int)status,
        (long long)result.x0, (unsigned long long)result.x1,
        result.calls, result.interrupted, result.waitq, result.busy, (unsigned long long)us);
    if (status != Sm8750ScmOk) {
        gError = -5;
        snprintf(gText, sizeof gText, "%s st=%d x0=%lld x1=%#llx", what, (int)status,
                 (long long)result.x0, (unsigned long long)result.x1);
        return false;
    }
    return true;
}
void shutdownPas(uint32_t pas) {
    const uint64_t args[4] = {pas, 0, 0, 0};
    char what[32];
    snprintf(what, sizeof what, "PAS %u shutdown", pas);
    (void)secureCall(what, [&](Sm8750SmcResult *r) {
        return Sm8750ScmCall(&gScm, SM8750_SCM_FID(0, Sm8750ScmSvcPil, 0x06), SM8750_SCM_ARGS(1, 0, 0, 0, 0), args, r);
    });
}
bool assignGlobalSync() {
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        4096, 0xfffffffffffff000ull);
    if (!buf || buf->prepare() != kIOReturnSuccess) {
        if (buf) buf->release();
        strlcpy(gText, "CDSP assign_mem buffer alloc failed", sizeof gText);
        return false;
    }
    uint8_t *va = static_cast<uint8_t *>(buf->getBytesNoCopy());
    const uint64_t phys = buf->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!va || !phys || (phys & 0xfff)) {
        buf->complete();
        buf->release();
        strlcpy(gText, "CDSP assign_mem bad phys", sizeof gText);
        return false;
    }
    uint64_t regArgs[4] = {};
    sm8750cdsp::buildAssignMemSharedPage(va, phys, kGlobalSyncBase, kGlobalSyncSize, sm8750cdsp::kVmidCdsp, regArgs);
    cleanToPoc(va, 4096);
    const bool ok = secureCall("MP assign global_sync", [&](Sm8750SmcResult *r) {
        return Sm8750ScmCallExt(&gScm, SM8750_SCM_MP_ASSIGN, sm8750cdsp::kMpAssignArginfo, regArgs, 1, r);
    });
    buf->complete();
    buf->release();
    return ok;
}

struct Image { void *file = nullptr; uint64_t size = 0; QcomMdtImage mdt{}; IOBufferMemoryDescriptor *meta = nullptr; };
void release(Image &i) {
    if (i.file) sm8750_fw_close(i.file);
    if (i.meta) { i.meta->complete(); i.meta->release(); }
    i = {};
}
bool openImage(Image &i, const char *path) {
    int rc = sm8750_fw_open(path, &i.file, &i.size);
    if (rc) { say("%s: open failed %d", path, rc); return false; }
    rc = qcom_mdt_parse(&i.mdt, i.size, sm8750_fw_read, i.file);
    if (rc) say("%s: parse failed %d", path, rc);
    return !rc;
}
bool metadata(Image &i, uint64_t *phys) {
    const uint64_t bytes = qcom_mdt_metadata_size(&i.mdt);
    i.meta = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, (IOOptionBits)kIODirectionInOut | kIOMemoryPhysicallyContiguous,
                                                               bytes, 0xfffffffffffff000ull);
    if (!i.meta) return false;
    if (i.meta->prepare() != kIOReturnSuccess) { i.meta->release(); i.meta = nullptr; return false; }
    uint8_t *va = static_cast<uint8_t *>(i.meta->getBytesNoCopy());
    if (!va || qcom_mdt_metadata(&i.mdt, sm8750_fw_read, i.file, va, bytes)) return false;
    cleanToPoc(va, bytes);
    *phys = i.meta->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    return *phys && !(*phys & 0xfff);
}
void copyOut(volatile uint8_t *to, const uint8_t *from, uint64_t n) {
    while (n && (reinterpret_cast<uintptr_t>(to) & 7)) { *to++ = *from++; --n; }
    for (; n >= 8; n -= 8, to += 8, from += 8) {
        uint64_t v;
        memcpy(&v, from, 8);
        *reinterpret_cast<volatile uint64_t *>(to) = v;
    }
    while (n--) *to++ = *from++;
}
void zeroOut(volatile uint8_t *to, uint64_t n) {
    while (n && (reinterpret_cast<uintptr_t>(to) & 7)) { *to++ = 0; --n; }
    for (; n >= 8; n -= 8, to += 8) *reinterpret_cast<volatile uint64_t *>(to) = 0;
    while (n--) *to++ = 0;
}
bool loadSegments(Image &i, uint64_t base, uint64_t size) {
    const uint64_t span = i.mdt.relocatable ? qcom_mdt_span(&i.mdt) : size;
    if (span < size) size = span;
    for (uint64_t off = 0; off < size; off += 4096) {
        if (pmap_valid_address(base + off)) {
            snprintf(gText, sizeof gText, "CDSP carveout overlaps XNU RAM %#llx", (unsigned long long)(base + off));
            return false;
        }
    }
    IODeviceMemory *m = IODeviceMemory::withRange(base, size);
    IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    if (m) m->release();
    if (!map) return false;
    volatile uint8_t *va = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    uint8_t *bounce = static_cast<uint8_t *>(IOMallocData(256 * 1024));
    bool ok = bounce != nullptr;
    unsigned written = 0;
    for (unsigned n = 0; ok && n < i.mdt.count; ++n) {
        const QcomMdtSegment &s = i.mdt.segment[n];
        if (!s.load) continue;
        uint64_t at = 0;
        if (qcom_mdt_place(&i.mdt, n, base, size, &at)) { ok = false; break; }
        for (uint64_t done = 0; ok && done < s.file_size;) {
            const uint32_t part = (uint32_t)((s.file_size - done) < 256 * 1024 ? s.file_size - done : 256 * 1024);
            if (sm8750_fw_read(i.file, s.file_offset + done, bounce, part)) { ok = false; break; }
            copyOut(va + at + done, bounce, part);
            done += part;
        }
        if (ok && s.memory_size > s.file_size) zeroOut(va + at + s.file_size, s.memory_size - s.file_size);
        ++written;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (bounce) IOFreeData(bounce, 256 * 1024);
    map->release();
    say("carveout %#llx + %#llx: %u segments written (%s)", (unsigned long long)base, (unsigned long long)size,
        written, ok ? "ok" : "FAILED");
    return ok;
}
bool startImage(Image &i, const char *name, uint32_t pas, uint64_t base, uint64_t size) {
    const uint64_t span = qcom_mdt_span(&i.mdt);
    say("image %s: pas=%u reloc=%u segs=%u min=%#llx max=%#llx span=%#llx region=%#llx+%#llx",
        name, pas, i.mdt.relocatable, i.mdt.count, (unsigned long long)i.mdt.min_address,
        (unsigned long long)i.mdt.max_address, (unsigned long long)span,
        (unsigned long long)base, (unsigned long long)size);
    if (span > size) {
        snprintf(gText, sizeof gText, "%s span %#llx > %#llx", name, (unsigned long long)span, (unsigned long long)size);
        return false;
    }
    uint64_t phys = 0;
    if (!metadata(i, &phys)) {
        snprintf(gText, sizeof gText, "%s metadata failed", name);
        return false;
    }
    sm8750_scm_kernel_take(&gScmShared);
    bool ok = secureCall("PAS init_image", [&](Sm8750SmcResult *r) { return Sm8750ScmPasInitImage(&gScm, pas, phys, r); });
    const bool initialized = ok;
    if (ok && i.mdt.relocatable)
        ok = secureCall("PAS mem_setup", [&](Sm8750SmcResult *r) { return Sm8750ScmPasMemSetup(&gScm, pas, base, span, r); });
    if (ok)
        ok = loadSegments(i, base, size);
    if (ok)
        ok = secureCall("PAS auth_and_reset", [&](Sm8750SmcResult *r) { return Sm8750ScmPasAuthAndReset(&gScm, pas, r); });
    sm8750_scm_kernel_give(&gScmShared);
    if (initialized && !ok) shutdownPas(pas);
    if (ok) say("started %s PAS %u", name, pas);
    return ok;
}

void kick(void *) { if (gIpccW.va) wr(gIpccW, kIpccSend, ipccId(kClientCdsp, kSignalGlink)); }
void kickAop(void *) { if (gIpccW.va) wr(gIpccW, kIpccSend, ipccId(0u, 0u)); }
void kickSmp2p() { if (gIpccW.va) wr(gIpccW, kIpccSend, ipccId(kClientCdsp, kSignalSmp2p)); }
bool qmpStepUntil(int wanted, uint32_t timeoutMs) {
    const uint64_t deadline = sm8750_adsp_now_ms() + timeoutMs;
    while (sm8750_adsp_now_ms() < deadline) {
        const int state = qcom_qmp_step(&gQmp);
        if (state == wanted) return true;
        if (state < 0) return false;
        // Source: drivers/soc/qcom/qcom_aoss.c qmp_send 1 ms polling interval.
        IOSleep(1);
    }
    return false;
}
void sendLoadStateOff() {
    if (!gQmpOn || !gPowerLock) return;
    IOLockLock(gPowerLock);
    qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gAossW.va), 0x400, kickAop, nullptr);
    if (qmpStepUntil(QcomQmpOpen, 1000) &&
        qcom_qmp_send(&gQmp, "{class: image, res: load_state, name: cdsp, val: off}") == QcomQmpSending)
        (void)qmpStepUntil(QcomQmpOpen, 1000);
    gQmpOn = false;
    IOLockUnlock(gPowerLock);
}
void releaseProxyPower(const char *why) {
    if (gArcsVoted) {
        for (unsigned i = 0; i < 3; ++i) {
            if (gArcAddrs[i]) {
                const kern_return_t kr = sm8750_rpmh_proxy_arc(kPasCdsp, gArcAddrs[i], 0);
                say("rpmh: release proxy arc[%u] %#x (%s) kr=%d", i, gArcAddrs[i], why, kr);
            }
        }
        gArcsVoted = false;
    }
    if (gCo0Voted && gCo0Addr) {
        const sm8750_rpmh_cmd cmd = {gCo0Addr, kBcmCo0Off, 1u};
        const int kr = sm8750_rpmh_write_batch(0u, &cmd, 1u);
        say("rpmh: release BCM CO0 %#x (%s) kr=%d", gCo0Addr, why, kr);
        gCo0Voted = false;
    }
}
void serviceSmp2p() {
    if (!gP2p.in) {
        uint32_t length = 0;
        volatile uint8_t *in = item(kItemIn, &length);
        if (length < QCOM_SMP2P_ITEM_BYTES) return;
        if (!in) return;
        gP2p.in = reinterpret_cast<volatile uint32_t *>(in);
        say("smp2p: inbound item %u appeared", kItemIn);
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&gP2p, "slave-kernel", &value, &changed)) kickSmp2p();
    if (value != gSlave) say("smp2p: slave-kernel %#x -> %#x", gSlave, value);
    gSlave = value;
    if (changed & value & kFatal) {
        __atomic_add_fetch(&gFatalCount, 1u, __ATOMIC_RELAXED);
        char crash[80];
        readCrashReason(crash, sizeof crash);
        say("smp2p: FATAL (crash=\"%s\")", crash);
    }
    if ((value & kHandover) && !gHandedOver) {
        gHandedOver = true;
        say("smp2p: handover received, releasing proxy votes");
        releaseProxyPower("handover");
    }
}
bool readCmdDb(uint8_t *copy) {
    Window db = {};
    if (!mapWindow(db, kCmdDb, kCmdDbSize)) return false;
    for (uint64_t i = 0; i < kCmdDbSize; i += 4) {
        const uint32_t w = rd(db, i);
        memcpy(copy + i, &w, 4);
    }
    unmapWindow(db);
    return true;
}
bool preparePower() {
    if (!gPowerLock) gPowerLock = IOLockAlloc();
    if (!gPowerLock) { strlcpy(gText, "CDSP power lock allocation failed", sizeof gText); return false; }

    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
    if (!db || !readCmdDb(db)) {
        if (db) IOFreeData(db, kCmdDbSize);
        strlcpy(gText, "CDSP cmd-db read failed", sizeof gText);
        return false;
    }

    QcomRpmhResource co0 = {};
    if (qcom_cmd_db_find(db, kCmdDbSize, "CO0", &co0)) {
        IOFreeData(db, kCmdDbSize);
        strlcpy(gText, "CDSP cmd-db CO0 missing", sizeof gText);
        return false;
    }
    gCo0Addr = co0.address;
    const sm8750_rpmh_cmd co0Cmd = {gCo0Addr, kBcmCo0On, 1u};
    const int co0Kr = sm8750_rpmh_write_batch(0u, &co0Cmd, 1u);
    say("rpmh: BCM CO0 %#x = %#x kr=%d", gCo0Addr, kBcmCo0On, co0Kr);
    if (co0Kr != KERN_SUCCESS) {
        IOFreeData(db, kCmdDbSize);
        snprintf(gText, sizeof gText, "CDSP BCM CO0 vote failed kr=%d", co0Kr);
        return false;
    }
    gCo0Voted = true;

    IOLockLock(gPowerLock);
    qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gAossW.va), 0x400, kickAop, nullptr);
    if (!qmpStepUntil(QcomQmpOpen, 1000)) {
        IOLockUnlock(gPowerLock);
        IOFreeData(db, kCmdDbSize);
        strlcpy(gText, "CDSP AOSS QMP open failed", sizeof gText);
        return false;
    }
    if (qcom_qmp_send(&gQmp, "{class: image, res: load_state, name: cdsp, val: on}") != QcomQmpSending ||
        !qmpStepUntil(QcomQmpOpen, 1000)) {
        qcom_qmp_abandon(&gQmp);
        IOLockUnlock(gPowerLock);
        IOFreeData(db, kCmdDbSize);
        strlcpy(gText, "CDSP AOSS load_state failed", sizeof gText);
        return false;
    }
    gQmpOn = true;
    IOLockUnlock(gPowerLock);
    say("qmp: load_state=cdsp on acked");

    const char *const names[3] = {"cx.lvl", "mxc.lvl", "nsp.lvl"};
    for (unsigned i = 0; i < 3; ++i) {
        QcomRpmhResource resource = {};
        uint32_t index = 0;
        if (qcom_cmd_db_find(db, kCmdDbSize, names[i], &resource) ||
            qcom_rpmh_level_index(&resource, 0xffffffffu, &index)) {
            IOFreeData(db, kCmdDbSize);
            snprintf(gText, sizeof gText, "CDSP cmd-db missing: %s", names[i]);
            return false;
        }
        gArcAddrs[i] = resource.address;
        const kern_return_t kr = sm8750_rpmh_proxy_arc(kPasCdsp, resource.address, index);
        say("rpmh: proxy %s addr=%#x levels=%u idx=%u top=%u kr=%d",
            names[i], resource.address, resource.level_count, index,
            resource.level_count ? resource.levels[resource.level_count - 1] : 0, kr);
        if (kr != kIOReturnSuccess) {
            IOFreeData(db, kCmdDbSize);
            snprintf(gText, sizeof gText, "CDSP proxy vote failed: %s kr=%d", names[i], kr);
            return false;
        }
        gArcsVoted = true;
    }
    IOFreeData(db, kCmdDbSize);
    return true;
}
} // namespace
