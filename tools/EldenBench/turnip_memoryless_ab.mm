// SPDX-License-Identifier: BSD-2-Clause-Patent
// turnip_memoryless_ab.mm — Live on-device A/B benchmark for TurnipMetal's Memoryless pool
// retention policy (Device.mm memorylessIdle = 2s vs extended idle + memory-pressure trim).
//
// Runs directly against /System/Library/Extensions/TurnipMetal.bundle and Sm8750Gpu.kext on
// Lenovo Legion Y700 Gen 4 (Adreno 830 / macOS 27.3), using in-process ObjC method interposition
// on -[AdrenoDevice takeMemoryless:] and -[AdrenoDevice giveMemoryless:] to compare:
//   - Variant A (Stock):    idleMs = 2000,  kept = 4
//   - Variant B (Extended): idleMs = 15000, kept = 4 + DISPATCH_SOURCE_TYPE_MEMORYPRESSURE drain
//
// Build:
//   clang++ -std=c++20 -O2 -fobjc-arc -arch arm64e -mmacosx-version-min=26.0 \
//     -framework Foundation -framework Metal -framework QuartzCore \
//     tools/EldenBench/turnip_memoryless_ab.mm -o turnip_memoryless_ab
//
// Usage:
//   ./turnip_memoryless_ab [--rounds 3] [--pauses 1000,2600,5000] [--b-idle-ms 15000] [--b-kept 4]

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <mach/mach.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using SteadyClock = std::chrono::steady_clock;

namespace {

struct PoolEntry {
    __strong id memory;
    uint64_t bytes;
    SteadyClock::time_point since;
};

struct PoolStats {
    uint64_t takes = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;
    uint64_t gives = 0;
    uint64_t trims = 0;
    uint64_t pressureDrains = 0;
    double takeWallMs = 0.0;
    double missWallMs = 0.0;
};

class HarnessPool {
public:
    void configure(int64_t idleMs, size_t kept, bool pressureDrain, bool expiryRelative) {
        std::lock_guard lock(mu_);
        entries_.clear();
        idleMs_ = idleMs;
        kept_ = kept;
        pressureDrain_ = pressureDrain;
        expiryRelative_ = expiryRelative;
        ++generation_;
        trimming_ = false;
        stats_ = {};
    }

    void resetStats() {
        std::lock_guard lock(mu_);
        stats_ = {};
    }

    void drainNow(bool isPressure) {
        std::vector<PoolEntry> dropped;
        {
            std::lock_guard lock(mu_);
            dropped.swap(entries_);
            if (isPressure && !dropped.empty()) stats_.pressureDrains += dropped.size();
        }
        dropped.clear();
    }

    void drainOnPressure() {
        std::vector<PoolEntry> dropped;
        {
            std::lock_guard lock(mu_);
            if (!pressureDrain_) return;
            dropped.swap(entries_);
            if (!dropped.empty()) stats_.pressureDrains += dropped.size();
        }
        dropped.clear();
    }

    PoolStats snapshotStats() {
        std::lock_guard lock(mu_);
        return stats_;
    }

    size_t pooledCount() {
        std::lock_guard lock(mu_);
        return entries_.size();
    }

    uint64_t pooledBytes() {
        std::lock_guard lock(mu_);
        uint64_t total = 0;
        for (const auto &e : entries_) total += e.bytes;
        return total;
    }

    id take(id device, MTLSizeAndAlign size, id (*origTake)(id, SEL, MTLSizeAndAlign), SEL sel) {
        const auto t0 = SteadyClock::now();
        {
            std::lock_guard lock(mu_);
            stats_.takes++;
            auto best = entries_.end();
            for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                if (it->bytes >= size.size && it->bytes <= 2 * size.size &&
                    (best == entries_.end() || it->bytes < best->bytes)) {
                    best = it;
                }
            }
            if (best != entries_.end()) {
                id mem = best->memory;
                entries_.erase(best);
                stats_.hits++;
                const double ms = std::chrono::duration<double, std::milli>(SteadyClock::now() - t0).count();
                stats_.takeWallMs += ms;
                return mem;
            }
            stats_.misses++;
        }
        // True cache miss: delegate to TurnipMetal's real takeMemoryless: (stock pool is kept empty
        // because giveMemoryless: is intercepted, so origTake always allocates a fresh AdrenoMemory
        // backed by Sm8750Gpu lazy BO).
        id mem = origTake(device, sel, size);
        const double ms = std::chrono::duration<double, std::milli>(SteadyClock::now() - t0).count();
        std::lock_guard lock(mu_);
        stats_.takeWallMs += ms;
        stats_.missWallMs += ms;
        return mem;
    }

    void give(id memory) {
        if (!memory) return;
        const uint64_t bytes = readAllocationBytes(memory);
        PoolEntry evicted{nil, 0, {}};
        bool armTimer = false;
        uint64_t gen = 0;
        int64_t delayMs = 2000;
        {
            std::lock_guard lock(mu_);
            stats_.gives++;
            entries_.push_back({memory, bytes, SteadyClock::now()});
            if (entries_.size() > kept_) {
                evicted = std::move(entries_.front());
                entries_.erase(entries_.begin());
            }
            if (!trimming_) {
                trimming_ = true;
                armTimer = true;
                gen = generation_;
                delayMs = idleMs_;
            }
        }
        evicted.memory = nil;
        if (armTimer) scheduleTrim(gen, delayMs);
    }

    void installMemoryPressureHandler() {
        if (pressureSource_) return;
        pressureSource_ = dispatch_source_create(
            DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
            DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL,
            dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
        dispatch_source_set_event_handler(pressureSource_, ^{
            drainOnPressure();
        });
        dispatch_resume(pressureSource_);
    }

private:
    static uint64_t readAllocationBytes(id memory) {
        // Read AdrenoMemory->_allocation.bytes via ObjC runtime ivar layout:
        // struct Allocation { VkDeviceMemory memory (8); VkDeviceSize offset (8); VkDeviceSize bytes (8); ... }
        static ptrdiff_t allocOffset = -1;
        if (allocOffset < 0) {
            Ivar iv = class_getInstanceVariable(object_getClass(memory), "_allocation");
            allocOffset = iv ? ivar_getOffset(iv) : 0;
        }
        if (allocOffset <= 0) return 0;
        const auto *base = reinterpret_cast<const uint8_t *>((__bridge const void *)memory) + allocOffset;
        uint64_t bytes = 0;
        std::memcpy(&bytes, base + 16, sizeof(bytes));
        return bytes;
    }

    void scheduleTrim(uint64_t gen, int64_t delayMs) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delayMs * NSEC_PER_MSEC),
                       dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            std::vector<PoolEntry> expired;
            bool rearm = false;
            int64_t nextDelay = 2000;
            {
                std::lock_guard lock(mu_);
                if (gen != generation_) return;
                const auto now = SteadyClock::now();
                const auto cutoff = std::chrono::milliseconds(idleMs_);
                auto it = entries_.begin();
                while (it != entries_.end()) {
                    if (now - it->since >= cutoff) {
                        expired.push_back(std::move(*it));
                        it = entries_.erase(it);
                    } else {
                        ++it;
                    }
                }
                stats_.trims += expired.size();
                trimming_ = false;
                if (!entries_.empty()) {
                    trimming_ = true;
                    rearm = true;
                    if (expiryRelative_) {
                        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now - entries_.front().since).count();
                        nextDelay = std::max<int64_t>(0, idleMs_ - std::max<int64_t>(0, elapsedMs));
                    } else {
                        nextDelay = idleMs_;
                    }
                }
            }
            expired.clear();
            if (rearm) scheduleTrim(gen, nextDelay);
        });
    }

    std::mutex mu_;
    std::vector<PoolEntry> entries_;
    int64_t idleMs_ = 2000;
    size_t kept_ = 4;
    bool pressureDrain_ = false;
    bool expiryRelative_ = false;
    bool trimming_ = false;
    uint64_t generation_ = 0;
    PoolStats stats_{};
    dispatch_source_t pressureSource_ = nullptr;
};

HarnessPool gPool;
using TakeIMP = id (*)(id, SEL, MTLSizeAndAlign);
using GiveIMP = void (*)(id, SEL, id);
TakeIMP gOrigTake = nullptr;
GiveIMP gOrigGive = nullptr;

id swizzledTake(id self, SEL _cmd, MTLSizeAndAlign size) {
    return gPool.take(self, size, gOrigTake, _cmd);
}

void swizzledGive(id self, SEL _cmd, id memory) {
    (void)self;
    (void)_cmd;
    gPool.give(memory);
}

double physFootprintMiB() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) {
        return -1.0;
    }
    return static_cast<double>(info.phys_footprint) / (1024.0 * 1024.0);
}

struct Pipelines {
    id<MTLRenderPipelineState> tileRenderPSO = nil;
    id<MTLRenderPipelineState> tileKernelPSO = nil;
    id<MTLRenderPipelineState> spillPSO = nil;
    id<MTLRenderPipelineState> plainUnusedPSO = nil;
};

bool buildPipelines(id<MTLDevice> device, Pipelines &p) {
    NSError *err = nil;

    // 1. Tile / imageblock + threadgroup memory pass (directly triggers RenderPass::describeTiles
    //    -> [device takeMemoryless:] + adreno::givePages() -> real physical RAM alloc & zero in Sm8750Gpu!)
    NSString *tileSrc = @R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        struct TilePixel {
            half4 color [[color(0)]];
        };
        struct VOut { float4 pos [[position]]; float2 uv; };
        vertex VOut vs_quad(uint vid [[vertex_id]]) {
            float2 pts[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
            VOut o; o.pos = float4(pts[vid], 0, 1); o.uv = pts[vid]*0.5 + 0.5; return o;
        }
        fragment half4 fs_seed(VOut in [[stage_in]]) {
            return half4(half(in.uv.x), half(in.uv.y), 0.25h, 1.0h);
        }
        kernel void tile_mix(imageblock<TilePixel, imageblock_layout_implicit> ib,
                             ushort2 tid [[thread_position_in_threadgroup]],
                             threadgroup float4 *tg [[threadgroup(0)]]) {
            ushort idx = tid.y * 16 + tid.x;
            TilePixel px = ib.read(tid);
            tg[idx] = float4(px.color);
            threadgroup_barrier(mem_flags::mem_threadgroup);
            float4 other = tg[255 - idx];
            px.color = half4(mix(float4(px.color), other, 0.25f));
            ib.write(px, tid);
        }
    )MSL";
    id<MTLLibrary> tileLib = [device newLibraryWithSource:tileSrc options:nil error:&err];
    if (!tileLib) {
        std::fprintf(stderr, "WARN: tileLib compile failed: %s\n", err.localizedDescription.UTF8String);
    } else {
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        rd.vertexFunction = [tileLib newFunctionWithName:@"vs_quad"];
        rd.fragmentFunction = [tileLib newFunctionWithName:@"fs_seed"];
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        p.tileRenderPSO = [device newRenderPipelineStateWithDescriptor:rd error:&err];
        if (!p.tileRenderPSO) {
            std::fprintf(stderr, "WARN: tileRenderPSO failed: %s\n", err.localizedDescription.UTF8String);
        }

        MTLTileRenderPipelineDescriptor *td = [MTLTileRenderPipelineDescriptor new];
        td.tileFunction = [tileLib newFunctionWithName:@"tile_mix"];
        td.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        td.threadgroupSizeMatchesTileSize = YES;
        p.tileKernelPSO = [device newRenderPipelineStateWithTileDescriptor:td options:0 reflection:nil error:&err];
        if (!p.tileKernelPSO) {
            std::fprintf(stderr, "WARN: tileKernelPSO failed: %s\n", err.localizedDescription.UTF8String);
        }
    }

    // 2. Heavy multi-attachment Memoryless pass (writes color0 + reads/writes memoryless RGBA16F color1 + RGBA16F color2)
    // At 1904x3040 with 4x MSAA or 3 attachments (~65+ MiB), exceeds GMEM and allocates real backing pages via takeMemoryless!
    NSString *spillSrc = @R"MSL(
        #include <metal_stdlib>
        using namespace metal;
        struct VOut { float4 pos [[position]]; float2 uv; };
        struct FOut {
            half4 c0 [[color(0)]];
            half4 c1 [[color(1)]];
            half4 c2 [[color(2)]];
        };
        vertex VOut vs_full(uint vid [[vertex_id]]) {
            float2 pts[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };
            VOut o; o.pos = float4(pts[vid], 0, 1); o.uv = pts[vid]*0.5 + 0.5; return o;
        }
        fragment FOut fs_spill(VOut in [[stage_in]], half4 prev1 [[color(1)]], half4 prev2 [[color(2)]]) {
            FOut o;
            o.c1 = prev1 * 0.5h + half4(half(in.uv.x), half(in.uv.y), 0.4h, 1.0h);
            o.c2 = prev2 * 0.5h + half4(0.3h, half(in.uv.x), half(in.uv.y), 1.0h);
            o.c0 = (o.c1 + o.c2) * 0.5h;
            return o;
        }
        fragment half4 fs_plain(VOut in [[stage_in]]) {
            return half4(half(in.uv.x), half(in.uv.y), 0.25h, 1.0h);
        }
    )MSL";
    id<MTLLibrary> spillLib = [device newLibraryWithSource:spillSrc options:nil error:&err];
    if (!spillLib) {
        std::fprintf(stderr, "ERROR: spillLib compile failed: %s\n", err.localizedDescription.UTF8String);
        return false;
    }
    {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [spillLib newFunctionWithName:@"vs_full"];
        d.fragmentFunction = [spillLib newFunctionWithName:@"fs_spill"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        d.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;
        d.colorAttachments[2].pixelFormat = MTLPixelFormatRGBA16Float;
        p.spillPSO = [device newRenderPipelineStateWithDescriptor:d error:&err];
        if (!p.spillPSO) {
            std::fprintf(stderr, "ERROR: spillPSO failed: %s\n", err.localizedDescription.UTF8String);
            return false;
        }
    }
    {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [spillLib newFunctionWithName:@"vs_full"];
        d.fragmentFunction = [spillLib newFunctionWithName:@"fs_plain"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        d.colorAttachments[1].pixelFormat = MTLPixelFormatRGBA16Float;
        p.plainUnusedPSO = [device newRenderPipelineStateWithDescriptor:d error:&err];
        if (!p.plainUnusedPSO) {
            std::fprintf(stderr, "ERROR: plainUnusedPSO failed: %s\n", err.localizedDescription.UTF8String);
            return false;
        }
    }
    return true;
}

// Run one frame of the chosen workload; creates fresh MTLStorageModeMemoryless targets per frame
// (matching CoreAnimation creating per-frame memoryless scratch textures) and destroys them on scope exit.
// Returns negative on GPU command-buffer failure so failed work is never recorded as a timing sample.
double runOneFrame(id<MTLDevice> device, id<MTLCommandQueue> queue, const Pipelines &p,
                   id<MTLTexture> dstColor, const std::string &workload, uint32_t width, uint32_t height) {
    const auto t0 = SteadyClock::now();
    bool ok = false;
    @autoreleasepool {
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
        rp.colorAttachments[0].texture = dstColor;
        rp.colorAttachments[0].loadAction = MTLLoadActionClear;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;

        if (workload == "tile-imageblock" && p.tileRenderPSO && p.tileKernelPSO) {
            rp.tileWidth = 16;
            rp.tileHeight = 16;
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            [enc setRenderPipelineState:p.tileRenderPSO];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc setRenderPipelineState:p.tileKernelPSO];
            [enc setThreadgroupMemoryLength:4096 offset:0 atIndex:0];
            [enc dispatchThreadsPerTile:MTLSizeMake(16, 16, 1)];
            [enc endEncoding];
        } else if (workload == "gmem-memoryless-3att") {
            MTLTextureDescriptor *md = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                          width:width
                                                                                         height:height
                                                                                      mipmapped:NO];
            md.storageMode = MTLStorageModeMemoryless;
            md.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            id<MTLTexture> m1 = [device newTextureWithDescriptor:md];
            id<MTLTexture> m2 = [device newTextureWithDescriptor:md];
            rp.colorAttachments[1].texture = m1;
            rp.colorAttachments[1].loadAction = MTLLoadActionClear;
            rp.colorAttachments[1].storeAction = MTLStoreActionDontCare;
            rp.colorAttachments[2].texture = m2;
            rp.colorAttachments[2].loadAction = MTLLoadActionClear;
            rp.colorAttachments[2].storeAction = MTLStoreActionDontCare;
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            [enc setRenderPipelineState:p.spillPSO];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
        } else if (workload == "ca-unused-memoryless" && p.plainUnusedPSO) {
            MTLTextureDescriptor *md = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                          width:width
                                                                                         height:height
                                                                                      mipmapped:NO];
            md.storageMode = MTLStorageModeMemoryless;
            md.usage = MTLTextureUsageRenderTarget;
            id<MTLTexture> m1 = [device newTextureWithDescriptor:md];
            rp.colorAttachments[1].texture = m1;
            rp.colorAttachments[1].loadAction = MTLLoadActionDontCare;
            rp.colorAttachments[1].storeAction = MTLStoreActionDontCare;
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            [enc setRenderPipelineState:p.plainUnusedPSO];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [enc endEncoding];
        }
        [cb commit];
        [cb waitUntilCompleted];
        ok = (cb.status == MTLCommandBufferStatusCompleted);
        if (!ok) {
            std::fprintf(stderr, "ERROR: command buffer failed (workload=%s status=%lu err=%s)\n",
                         workload.c_str(), static_cast<unsigned long>(cb.status),
                         cb.error ? cb.error.localizedDescription.UTF8String : "none");
        }
    }
    if (!ok) return -1.0;
    return std::chrono::duration<double, std::milli>(SteadyClock::now() - t0).count();
}

struct Summary {
    double mean = 0, p50 = 0, p95 = 0, max = 0;
};

Summary summarize(std::vector<double> vals) {
    if (vals.empty()) return {};
    std::sort(vals.begin(), vals.end());
    double sum = 0;
    for (double v : vals) sum += v;
    const size_t n = vals.size();
    Summary s;
    s.mean = sum / double(n);
    s.p50 = vals[n / 2];
    s.p95 = vals[std::min(n - 1, size_t(std::ceil(n * 0.95) - 1))];
    s.max = vals.back();
    return s;
}

}  // namespace

int main(int argc, char **argv) {
    int rounds = 3;
    int64_t bIdleMs = 15000;
    size_t bKept = 4;
    std::vector<int> pausesMs = {1000, 2600, 5000};
    uint32_t width = 1904, height = 3040;

    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--rounds") && i + 1 < argc) {
            rounds = std::max(1, std::atoi(argv[++i]));
        } else if (!std::strcmp(argv[i], "--b-idle-ms") && i + 1 < argc) {
            bIdleMs = std::max<int64_t>(2000, std::atoll(argv[++i]));
        } else if (!std::strcmp(argv[i], "--b-kept") && i + 1 < argc) {
            bKept = std::max<size_t>(1, size_t(std::atoi(argv[++i])));
        } else if (!std::strcmp(argv[i], "--pauses") && i + 1 < argc) {
            pausesMs.clear();
            std::string s = argv[++i];
            size_t pos = 0;
            while (pos < s.size()) {
                size_t comma = s.find(',', pos);
                std::string tok = s.substr(pos, comma == std::string::npos ? comma : comma - pos);
                if (!tok.empty()) pausesMs.push_back(std::atoi(tok.c_str()));
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        }
    }

    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) {
            std::fprintf(stderr, "ERROR: no Metal device\n");
            return 1;
        }
        Class devCls = object_getClass(device);
        Method mTake = class_getInstanceMethod(devCls, sel_registerName("takeMemoryless:"));
        Method mGive = class_getInstanceMethod(devCls, sel_registerName("giveMemoryless:"));
        if (!mTake || !mGive) {
            std::fprintf(stderr, "ERROR: Metal device (%s) is not TurnipMetal AdrenoDevice (missing takeMemoryless:/giveMemoryless:)\n",
                         class_getName(devCls));
            return 2;
        }
        gOrigTake = reinterpret_cast<TakeIMP>(method_setImplementation(mTake, reinterpret_cast<IMP>(swizzledTake)));
        gOrigGive = reinterpret_cast<GiveIMP>(method_setImplementation(mGive, reinterpret_cast<IMP>(swizzledGive)));
        gPool.installMemoryPressureHandler();

        std::printf("=== TurnipMetal Memoryless Pool Live A/B Benchmark ===\n");
        std::printf("Device : %s (%s)\n", device.name.UTF8String, class_getName(devCls));
        std::printf("Canvas : %ux%u | Rounds: %d (interleaved A-B) | Variant A: 2000ms/4 | Variant B: %lldms/%zu + MemPressure\n\n",
                    width, height, rounds, bIdleMs, bKept);

        Pipelines pipes;
        if (!buildPipelines(device, pipes)) return 3;
        id<MTLCommandQueue> queue = [device newCommandQueue];
        MTLTextureDescriptor *cd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:width
                                                                                     height:height
                                                                                  mipmapped:NO];
        cd.storageMode = MTLStorageModePrivate;
        cd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        id<MTLTexture> dstColor = [device newTextureWithDescriptor:cd];

        // Control check: verify CoreAnimation unused trailing memoryless attachment triggers 0 takeMemoryless calls!
        gPool.configure(2000, 4, false, false);
        const double ctrlMs = runOneFrame(device, queue, pipes, dstColor, "ca-unused-memoryless", width, height);
        if (ctrlMs < 0.0) return 4;
        const PoolStats ctrlStats = gPool.snapshotStats();
        std::printf("[CONTROL] ca-unused-memoryless (leaveOutUnused check): %.2f ms, takes=%llu (expected 0)\n\n",
                    ctrlMs, ctrlStats.takes);

        // Tiny 16x16 warmup texture to wake Adreno IFPC before timed frame so we isolate
        // pure memoryless pool hit vs Sm8750Gpu alloc+givePages cost without IFPC clock jitter.
        MTLTextureDescriptor *wd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:16
                                                                                     height:16
                                                                                  mipmapped:NO];
        wd.storageMode = MTLStorageModePrivate;
        wd.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> wakeTex = [device newTextureWithDescriptor:wd];
        auto wakeGpu = [&]() -> bool {
            bool ok = false;
            @autoreleasepool {
                id<MTLCommandBuffer> cb = [queue commandBuffer];
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
                rp.colorAttachments[0].texture = wakeTex;
                rp.colorAttachments[0].loadAction = MTLLoadActionClear;
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
                [enc endEncoding];
                [cb commit];
                [cb waitUntilCompleted];
                ok = (cb.status == MTLCommandBufferStatusCompleted);
                if (!ok) {
                    std::fprintf(stderr, "ERROR: wakeGpu command buffer failed (status=%lu err=%s)\n",
                                 static_cast<unsigned long>(cb.status),
                                 cb.error ? cb.error.localizedDescription.UTF8String : "none");
                }
            }
            return ok;
        };

        std::vector<std::string> workloads = {"gmem-memoryless-3att"};
        if (pipes.tileRenderPSO && pipes.tileKernelPSO) workloads.push_back("tile-imageblock");

        for (const auto &wl : workloads) {
            std::printf("--- Workload: %s ---\n", wl.c_str());
            for (int pauseMs : pausesMs) {
                std::vector<double> firstA, firstB, steadyA, steadyB;
                uint64_t hitsA = 0, missesA = 0, hitsB = 0, missesB = 0;
                double takeMsA = 0, takeMsB = 0, footIdleA = 0, footIdleB = 0;

                for (int r = 0; r < rounds; ++r) {
                    // Alternate order (AB on even rounds, BA on odd rounds) to eliminate thermal/clock drift bias!
                    const bool bFirst = (r % 2) == 1;
                    for (int step = 0; step < 2; ++step) {
                        const bool isB = bFirst ? (step == 0) : (step == 1);
                        gPool.configure(isB ? bIdleMs : 2000, isB ? bKept : 4, isB, isB);
                        // Prime pool with 2 frames so textures are allocated, backed, and returned to pool.
                        if (runOneFrame(device, queue, pipes, dstColor, wl, width, height) < 0.0) return 4;
                        if (runOneFrame(device, queue, pipes, dstColor, wl, width, height) < 0.0) return 4;
                        gPool.resetStats();

                        // Reading pause!
                        std::this_thread::sleep_for(std::chrono::milliseconds(pauseMs));
                        const double idleFoot = physFootprintMiB();
                        // Wake GPU out of IFPC so clock-ramp jitter doesn't confound pool alloc/givePages latency.
                        if (!wakeGpu()) return 4;

                        // Resume burst: frame 0 is first-frame resume; frames 1..5 are steady-state.
                        const double f0 = runOneFrame(device, queue, pipes, dstColor, wl, width, height);
                        if (f0 < 0.0) return 4;
                        const PoolStats stFirst = gPool.snapshotStats();
                        double steadySum = 0;
                        constexpr int kSteady = 5;
                        for (int k = 0; k < kSteady; ++k) {
                            const double fk = runOneFrame(device, queue, pipes, dstColor, wl, width, height);
                            if (fk < 0.0) return 4;
                            steadySum += fk;
                        }
                        if (isB) {
                            firstB.push_back(f0);
                            steadyB.push_back(steadySum / kSteady);
                            hitsB += stFirst.hits;
                            missesB += stFirst.misses;
                            takeMsB += stFirst.takeWallMs;
                            footIdleB += idleFoot;
                        } else {
                            firstA.push_back(f0);
                            steadyA.push_back(steadySum / kSteady);
                            hitsA += stFirst.hits;
                            missesA += stFirst.misses;
                            takeMsA += stFirst.takeWallMs;
                            footIdleA += idleFoot;
                        }
                        gPool.drainNow(false);
                        std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    }
                }

                const Summary sA = summarize(firstA), sB = summarize(firstB);
                const Summary stA = summarize(steadyA), stB = summarize(steadyB);
                const double deltaMs = sB.mean - sA.mean;
                const double deltaPct = sA.mean > 0 ? (deltaMs / sA.mean) * 100.0 : 0.0;
                std::printf("  Pause %4d ms:\n", pauseMs);
                std::printf("    A (stock 2s)  : first mean=%.2f ms (p50=%.2f max=%.2f) | steady=%.2f ms | take=%.2f ms | hit=%llu miss=%llu | idle_rss=%.1f MiB\n",
                            sA.mean, sA.p50, sA.max, stA.mean, takeMsA / rounds, hitsA, missesA, footIdleA / rounds);
                std::printf("    B (ext %2llds)  : first mean=%.2f ms (p50=%.2f max=%.2f) | steady=%.2f ms | take=%.2f ms | hit=%llu miss=%llu | idle_rss=%.1f MiB\n",
                            bIdleMs / 1000, sB.mean, sB.p50, sB.max, stB.mean, takeMsB / rounds, hitsB, missesB, footIdleB / rounds);
                std::printf("    Delta (B - A) : %+.2f ms (%+.1f%%)\n", deltaMs, deltaPct);
            }
            std::printf("\n");
        }

        // Manual harness drain measurement on BOTH workloads (lazy IOVA vs backed givePages physical RAM):
        // invokes gPool.drainNow(true) directly to time synchronous HarnessPool eviction + AdrenoMemory release;
        // does NOT measure OS DISPATCH_SOURCE_TYPE_MEMORYPRESSURE signal delivery or dispatch callback latency.
        for (const auto &drainWl : workloads) {
            gPool.configure(bIdleMs, bKept, true, true);
            if (runOneFrame(device, queue, pipes, dstColor, drainWl, width, height) < 0.0) return 4;
            const size_t beforeCnt = gPool.pooledCount();
            const uint64_t beforeBytes = gPool.pooledBytes();
            const double footBefore = physFootprintMiB();
            const auto td0 = SteadyClock::now();
            gPool.drainNow(true);
            const double drainMs = std::chrono::duration<double, std::milli>(SteadyClock::now() - td0).count();
            const size_t afterCnt = gPool.pooledCount();
            const double footAfter = physFootprintMiB();
            std::printf("[MANUAL HARNESS DRAIN %s] pooled %zu -> %zu (%.1f MiB -> 0.0 MiB) in %.3f ms | phys_footprint %.1f -> %.1f MiB\n",
                        drainWl.c_str(), beforeCnt, afterCnt, double(beforeBytes) / (1024.0 * 1024.0), drainMs, footBefore, footAfter);
        }
    }
    return 0;
}
