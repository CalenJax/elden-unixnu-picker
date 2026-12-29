// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by the isolated --shared-dma build before prepareSmmu().
// Only isolated diagnostics allocate an IOBuffer for direct mapping.
// Release kernels have no private DMA panel and no user mapping to export.
IOBufferMemoryDescriptor *panelBuffer;
uint8_t *panelBytes;
static_assert(kInvokeBytes==28u*1024*1024);
static_assert(ELDEN_MAP_OFFSET+ELDEN_MAP_LENGTH==sm8750cdsp::smmu::kWindowBytes);
static_assert((elden_pd::attributes(ELDEN_MAP_OFFSET,sm8750cdsp::smmu::kDescPageCoherent)&
               elden_pd::xn)==elden_pd::xn);

#ifndef ELDEN_NPU_RELEASE
bool preparePanel() {
    // Only the IOVA must be contiguous. Request page-aligned wired storage,
    // then check each physical segment against the SMMU and RAM allowlist
    // in mapDescriptorToL3 before installing any stream.
    auto *buffer=IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task,IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryKernelUserShared),
        ELDEN_MAP_LENGTH,16384);
    if (!buffer) { say("DMA arena unavailable bytes=%u",ELDEN_MAP_LENGTH); return false; }
    auto rc=buffer->prepare();
    if (rc!=kIOReturnSuccess) {
        say("DMA prepare failed %#x",rc);
        buffer->release();
        return false;
    }
    auto *bytes=static_cast<uint8_t *>(buffer->getBytesNoCopy());
    if (buffer->getLength()!=ELDEN_MAP_LENGTH || !bytes || (uintptr_t(bytes)&16383)) {
        say("DMA arena length=%u aligned=%u",unsigned(buffer->getLength()),unsigned(bytes && !(uintptr_t(bytes)&16383)));
        buffer->complete();
        buffer->release();
        return false;
    }
    panelBuffer=buffer;
    panelBytes=bytes;
    memset(panelBytes,0,ELDEN_MAP_LENGTH);
    cleanToPoc(panelBytes,ELDEN_MAP_LENGTH);
    return true;
}
#endif
