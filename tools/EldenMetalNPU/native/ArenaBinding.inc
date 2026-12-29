// SPDX-License-Identifier: BSD-2-Clause-Patent
// Called with the privileged lease lock held. The only supplied address is
// the broker's own mapping of an unlinked, fixed-length POSIX memory object.
// No task port, physical address, range, stream, slot or IOVA crosses IPC.
namespace {
using namespace sm8750cdsp::smmu;
constexpr unsigned dataPages=ELDEN_QBYTES/kPage, dataFirst=ELDEN_QOFFSET/kPage;
static_assert(dataFirst+dataPages==kTotalPages && ELDEN_MAP_LENGTH==ELDEN_QBYTES);
IOMemoryDescriptor *boundArena;
IOMemoryDescriptor *quarantinedArena;
bool bindingLost;
unsigned bindings;

bool dataWindowOwned() {
    auto &p=gSmmuPlan;
    return gPtVa && gPtPa && gSmmuVa && !p.error && p.bank<p.banks &&
        smmuRead(p.cb+kCbTtbr0Lo)==uint32_t(gPtPa) &&
        smmuRead(p.cb+kCbTtbr0Hi)==ttbrHi(gPtPa,p.bank) &&
        (smmuRead(p.cb+kCbSctlr)&kSctlrRequired)==kSctlrRequired;
}
bool syncDataWindow(uint64_t *entries) {
    cleanToPoc(entries,dataPages*sizeof(*entries));
    const auto deadline=sm8750_adsp_now_ms()+50;
    return syncContextTlb(gSmmuPlan,smmuRead,smmuWrite,
                          [deadline]{return sm8750_adsp_now_ms()>=deadline;});
}
bool makeEntries(IOMemoryDescriptor *buffer,uint64_t *next) {
    if (!buffer || buffer->getLength()!=ELDEN_QBYTES || gSmmuPlan.pasize!=1) return false;
    for (unsigned i=0;i<dataPages;) {
        IOByteCount n=0;
        uint64_t pa=buffer->getPhysicalSegment(i*kPage,&n,kIOMemoryMapperNone);
        if (!pa || n<kPage || (pa&(kPage-1)) || n%kPage) return false;
        for (;n>=kPage && i<dataPages;n-=kPage,pa+=kPage,i++) {
            if (!elden_dma::owned(pa,36,pmap_valid_address)) return false;
            next[i]=(pa&kOutMask)|elden_pd::attributes((dataFirst+i)*kPage,kDescPageCoherent);
        }
    }
    return true;
}
void releaseWired(IOMemoryDescriptor *buffer) {
    if (buffer) {buffer->complete();buffer->release();}
}
bool installArena(IOMemoryDescriptor *next,uint64_t *entries) {
    if ((next && !makeEntries(next,entries)) || ring.busy || !ring.close()) return false;
    Sm8750AppsSmmuGuard guard(0x43445350u);
    if (!guard.held || !dataWindowOwned()) return false;
    auto *pt=gPtVa+1024+dataFirst;
    // Break before make. Invalidate only our context, never a sibling bank.
    // On uncertain translation keep BOTH descriptors wired until reboot.
    memset(pt,0,dataPages*sizeof(*pt));
    bool ok=syncDataWindow(pt);
    if (ok && next) {
        memcpy(pt,entries,dataPages*sizeof(*pt));
        ok=syncDataWindow(pt);
    }
    if (!ok) {
        quarantinedArena=next;
        bindingLost=true;
        gError=-1;
        say("DMA arena TLB sync failed; mappings quarantined");
    }
    return ok;
}
} // namespace
extern "C" bool elden_bind_arena(uint64_t address) {
    if (bindingLost) return false;
    if (!address && !boundArena) return true;
    if (ring.busy || !healthy || !healthy() || gError || !resident.moduleHandle) return false;
    IOMemoryDescriptor *next=nullptr;
    if (address) {
        if ((address&16383) || address>(1ull<<48)-ELDEN_QBYTES ||
            !current_task() || current_task()==kernel_task) return false;
        next=IOMemoryDescriptor::withAddressRange(address,ELDEN_QBYTES,kIODirectionInOut,current_task());
        if (!next) return false;
        if (next->prepare()!=kIOReturnSuccess) {next->release();return false;}
    }
    constexpr auto tableBytes=dataPages*sizeof(uint64_t);
    auto *entries=next ? static_cast<uint64_t *>(IOMallocZeroData(tableBytes)) : nullptr;
    const bool ok=(!next || entries) && installArena(next,entries);
    if (entries) IOFreeData(entries,tableBytes);
    if (!ok) {
        if (!bindingLost) releaseWired(next);
        return false;
    }
    auto *old=boundArena;
    boundArena=next;
    releaseWired(old);
    if (++bindings<=8 || !(bindings%64))
        say("queue arena=%s pages=%u bind=%u seq=%u",next ? "shared" : "unmapped",dataPages,bindings,resident.completed);
    return true;
}
