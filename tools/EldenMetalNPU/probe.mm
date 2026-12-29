// SPDX-License-Identifier: BSD-2-Clause-Patent
// One explicit tensor handoff. No driver hooks or implicit CPU fallback.
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#include <chrono>
#include <vector>
#include "native/mix.h"
#include "native/ProbeABI.h"
#include "Sm8750CdspWire.h"
#import <Metal/Metal.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static constexpr unsigned count = ELDEN_MIX_COUNT;
static_assert(ELDEN_COMPARE_BYTES==ELDEN_MIX_BYTES+ELDEN_FILTER_BYTES);

static void check(bool ok, const char *stage, NSError *error = nil) {
    if (ok) return;
    fprintf(stderr, "FAIL %s %s\n", stage, error ? error.localizedDescription.UTF8String : "");
    exit(1);
}

static NSString *source = @R"metal(
#include <metal_stdlib>
using namespace metal;
kernel void prepare(device short *x [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    x[i] = short(int((i % 1024 + 7 * (i / 1024)) % 31) - 15);
}
kernel void mix_channels(device const short *x [[buffer(0)]], device short *y [[buffer(1)]],
                         uint i [[thread_position_in_grid]]) {
    y[i] = short(2 * int(x[i]) - int(x[(i + 1024) % 16384]) + 2 * int(i / 1024));
}
kernel void prepare_signal(device ushort *x [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    x[i] = ushort((1321u*i + 7919u) & 32767u);
}
kernel void smooth_signal(device const ushort *x [[buffer(0)]], device ushort *y [[buffer(1)]],
                          uint c [[thread_position_in_grid]]) {
    ushort history[16] = {};
    for (uint t=0; t<4096; ++t) {
        uint i=t*64+c;
        ushort v=x[i];
        #pragma unroll
        for (uint k=0; k<16; ++k) {
            v=ushort((uint(v)+uint(history[k])) >> 1);
            history[k]=v;
        }
        y[i]=v;
    }
}
kernel void finish_tensor(device const short *y [[buffer(0)]], device float *z [[buffer(1)]],
                          uint i [[thread_position_in_grid]]) {
    z[i] = float(y[i]) * 0.0625f + 1.0f;
}
)metal";

static long long run(id<MTLCommandQueue> queue, id<MTLLibrary> lib, NSString *name,
                id<MTLBuffer> in, id<MTLBuffer> out = nil, unsigned repeats = 0,
                unsigned threads = count, size_t offset = 0) {
    NSError *error = nil;
    auto fn = [lib newFunctionWithName:name];
    check(fn != nil, name.UTF8String);
    auto pipeline = [queue.device newComputePipelineStateWithFunction:fn error:&error];
    check(pipeline != nil, name.UTF8String, error);
    auto submit = [&] {
        auto cb = [queue commandBuffer];
        auto enc = [cb computeCommandEncoder];
        check(enc && pipeline.maxTotalThreadsPerThreadgroup >= 64, "compute encoder");
        [enc setComputePipelineState:pipeline];
        [enc setBuffer:in offset:offset atIndex:0];
        if (out) [enc setBuffer:out offset:offset atIndex:1];
        [enc dispatchThreadgroups:MTLSizeMake(threads / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        check(cb.status == MTLCommandBufferStatusCompleted, name.UTF8String, cb.error);
    };
    using clock = std::chrono::steady_clock;
    auto start=clock::now();
    submit();
    auto first=std::chrono::duration_cast<std::chrono::microseconds>(clock::now()-start).count();
    if (repeats) {
        // Same shape, input, count and output comparison as the PD replay.
        // Reuse the compute pipeline. Each submit still waits for the GPU.
        size_t n=offset ? ELDEN_FILTER_BYTES : ELDEN_MIX_BYTES;
        check(out && offset+n<=out.length, "Metal replay shape");
        auto *data=static_cast<uint8_t *>(out.contents)+offset;
        std::vector<uint8_t> expected(data,data+n);
        start=clock::now();
        for (unsigned i=0; i<repeats; ++i) {
            memset(data,0,n);
            submit();
            check(!memcmp(data,expected.data(),n), "Metal replay");
        }
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(clock::now()-start).count();
        printf("kernel=%s metal_replays=%u replay_total_us=%lld\n",name.UTF8String,repeats,(long long)us);
    }
    return first;
}

// Explicit test mode. Exercise the same FastRPC metadata and argument sizes and
// the scalar build of the same C source. No mailbox, DSP or hardware inference.
static void loopback(void *x, void *y) {
    using namespace sm8750cdsp;
    alignas(128) static uint8_t frame[17 * kPageBytes];
    uint8_t msg[kMessageBytes];
    uint32_t offsets[kMaxArgs], length;
    WireArg args[2] = {};
    args[0].inData = (const uint8_t *)x;
    args[0].length = args[1].length = ELDEN_MIX_BYTES;
    constexpr uint32_t io = 0x40000000, handle = 42; // synthetic user-PD handle
    constexpr uint64_t ctx = makeCtx(1, 1, kPdUser);
    check(buildInvoke(frame, sizeof frame, io, 1, 1, ctx, handle, ELDEN_MIX_SC, args, 2, msg, offsets, &length)
          && get64(msg+8) == ctx && get32(msg+16) == handle && get64(msg+24) == bus(io)
          && get64(msg+32) == sizeof frame && length == sizeof frame, "FastRPC frame");
    EldenArg call[2] = {};
    for (unsigned i = 0; i < 2; ++i) {
        auto addr = get64(frame+16*i), n = get64(frame+16*i+8);
        check(addr == io + offsets[i] && !(addr % 128) && n == ELDEN_MIX_BYTES &&
              offsets[i] <= length - n, "FastRPC buffer");
        call[i].buf = {frame+offsets[i], (size_t)n};
    }
    check(!elden_mix_skel_invoke(0, get32(msg+20), call), "CPU test kernel");
    memcpy(y, call[1].buf.pv, ELDEN_MIX_BYTES);
    printf("transport=simulated frame=%u compute=tablet-CPU dsp=off\n", length);
}

static io_service_t isolatedSensor() {
    auto s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("Sm8750Sensors"));
    if (!s) return 0;
    auto ready = IORegistryEntryCreateCFProperty(s, CFSTR(ELDEN_SENSOR_READY), nullptr, 0);
    bool ok = ready && CFEqual(ready, kCFBooleanTrue);
    if (ready) CFRelease(ready);
    if (ok) return s;
    IOObjectRelease(s);
    return 0;
}

// Only an administrator on a separately built diagnostic kernel can request this.
// The sensor arm and CDSP capability call are separate fixed operations.
static int caps(io_service_t sensor, bool arm) {
    io_connect_t client = 0;
    auto rc = IOServiceOpen(sensor, mach_task_self(), ELDEN_CAPS_TYPE, &client);
    if (rc) { fprintf(stderr, "BLOCKED capability client %#x\n", rc); return 2; }
    uint64_t fields[ELDEN_CAPS_FIELDS] = {};
    uint32_t n = ELDEN_CAPS_FIELDS;
    rc = IOConnectCallScalarMethod(client, arm ? ELDEN_SENSOR_ARM : 0, nullptr, 0, fields, &n);
    IOServiceClose(client);
    if (rc || n != ELDEN_CAPS_FIELDS || !fields[0]) {
        fprintf(stderr, "FAIL %s %#x\n", arm ? "sensor arm" : "capability read", rc);
        return 1;
    }
    if (arm) {
        printf("Sensor arm accepted. Check RPC stage and DMA faults separately. CDSP untouched.\n");
        return 0;
    }
    printf("CDSP arch=%#llx HVX128=%llu VTCM=%llu capabilities only\n", fields[0], fields[1], fields[2]);
    return 0;
}

// Fixed-size IOKit transfer on the tablet. No fallback or user-supplied executable.
static int invoke(void *x, void *y, bool compare) {
    static_assert(ELDEN_MIX_BYTES == ELDEN_TENSOR_BYTES);
    auto s = isolatedSensor();
    if (!s) return 2;
    io_connect_t client=0;
    auto rc=IOServiceOpen(s,mach_task_self(),ELDEN_CAPS_TYPE,&client);
    IOObjectRelease(s);
    if (rc) { fprintf(stderr,"BLOCKED tensor client %#x\n",rc); return 2; }
    const size_t size=compare ? ELDEN_COMPARE_BYTES : ELDEN_TENSOR_BYTES;
    size_t n=size;
    auto start=std::chrono::steady_clock::now();
    rc=IOConnectCallStructMethod(client,compare ? ELDEN_COMPARE : ELDEN_TENSOR,x,size,y,&n);
    auto us=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
    IOServiceClose(client);
    if (rc || n!=size) {
        fprintf(stderr,"FAIL tablet tensor RPC %#x bytes=%zu\n",rc,n);
        return 1;
    }
    printf("transport=tablet-FastRPC compute=Hexagon-V79-HVX cold_call_us=%lld bytes_each=%zu\n",(long long)us,n);
    return 0;
}

static int sample(unsigned c, unsigned p) { return int((p + 7*c) % 31) - 15; }

int main(int argc, char **argv) {
    @autoreleasepool {
        setbuf(stdout, nullptr);
        const char *mode = argc == 2 ? argv[1] : "";
        bool compare = !strcmp(mode,"compare") || !strcmp(mode,"metal-filter");
        bool metal = !strcmp(mode,"metal-filter") || !strcmp(mode, "metal"), simulated = !strcmp(mode, "loopback");
        bool cdsp = !strcmp(mode,"compare") || !strcmp(mode, "cdsp"), query = !strcmp(mode, "caps");
        bool arm = !strcmp(mode, "arm-sensors");
        if (!metal && !simulated && !cdsp && !query && !arm) {
            fprintf(stderr, "probe metal | metal-filter | loopback | cdsp | compare | caps | arm-sensors\n"); return 64;
        }
        auto gpu = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("Sm8750Gpu"));
        if (!gpu) { fprintf(stderr, "BLOCKED requires SM8750 tablet\n"); return 2; }
        IOObjectRelease(gpu);
        if (arm) {
            auto s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("Sm8750Sensors"));
            if (!s) return 2;
            auto waiting = IORegistryEntryCreateCFProperty(s, CFSTR(ELDEN_SENSOR_WAITING), nullptr, 0);
            int rc = waiting && CFEqual(waiting, kCFBooleanTrue) ? caps(s, true) : 2;
            if (waiting) CFRelease(waiting);
            IOObjectRelease(s);
            return rc;
        }
        if (query || cdsp) {
            auto s = isolatedSensor();
            if (!s) { fprintf(stderr, "BLOCKED no verified sensor migration, CDSP untouched\n"); return 2; }
            int rc = query ? caps(s, false) : 0;
            IOObjectRelease(s);
            if (query) return rc;
        }
        auto device = MTLCreateSystemDefaultDevice();
        check(device != nil, "no Metal device");
        printf("metal=%s\n", device.name.UTF8String);
        NSError *err = nil;
        auto lib = [device newLibraryWithSource:source options:nil error:&err];
        check(lib != nil, "Metal compile", err);
        auto q = [device newCommandQueue];
        unsigned total=count+(compare ? ELDEN_FILTER_COUNT : 0);
        auto x = [device newBufferWithLength:total*sizeof(int16_t) options:MTLResourceStorageModeShared];
        auto y = [device newBufferWithLength:total*sizeof(int16_t) options:MTLResourceStorageModeShared];
        auto z = [device newBufferWithLength:total*sizeof(float) options:MTLResourceStorageModeShared];
        check(q && x && y && z, "queue/buffers");
        for (id<MTLBuffer> b in @[x,y,z]) memset(b.contents, 0x55, b.length);
        run(q, lib, @"prepare", x);
        for (unsigned i = 0; i < count; ++i)
            check(((int16_t *)x.contents)[i] == sample(i/1024, i%1024), "input");
        if (compare) {
            run(q,lib,@"prepare_signal",x,nil,0,ELDEN_FILTER_COUNT,ELDEN_MIX_BYTES);
            auto *src=static_cast<uint16_t *>(x.contents)+count;
            for (unsigned i=0;i<ELDEN_FILTER_COUNT;++i)
                check(src[i]==((1321u*i+7919u)&32767u),"signal input");
        }
        auto verify = [&] {
            run(q,lib,@"finish_tensor",y,z,0,total);
            for (unsigned i = 0; i < count; ++i) {
                unsigned c = i / 1024, p = i % 1024;
                float a = sample(c,p) / 8.f, b = sample((c+1)%16,p) / 8.f;
                float ref = a * 0.5f - b * 0.25f + c/16.f;
                check(((int16_t *)y.contents)[i] == ref * 32.f, "mix");
                check(((float *)z.contents)[i] == ref * 2.f + 1.f, "output");
            }
            if (!compare) return;
            unsigned state[ELDEN_STAGES][ELDEN_CHANNELS]={};
            auto *signal=static_cast<uint16_t *>(y.contents)+count;
            auto *result=static_cast<float *>(z.contents)+count;
            for (unsigned i=0;i<ELDEN_FILTER_COUNT;++i) {
                unsigned v=(1321u*i+7919u)&32767u;
                for (auto &stage:state) {
                    auto &prior=stage[i%ELDEN_CHANNELS];
                    prior=(prior+v)/2;
                    v=prior;
                }
                check(signal[i]==v,"filter");
                check(result[i]==v/16.f+1.f,"filter output");
            }
        };
        if (metal || compare) {
            auto us=run(q,lib,@"mix_channels",x,y,ELDEN_REPLAYS);
            printf("compute=Adreno-Metal mix_submit_to_completion_us=%lld\n",us);
            if (compare) {
                us=run(q,lib,@"smooth_signal",x,y,ELDEN_REPLAYS,ELDEN_CHANNELS,ELDEN_MIX_BYTES);
                printf("compute=Adreno-Metal filter_submit_to_completion_us=%lld\n",us);
            }
            verify();
        }
        if (simulated) {
            loopback(x.contents,y.contents);
            verify();
        } else if (cdsp) {
            // The GPU reference must never survive an absent DSP write.
            memset(y.contents,0x55,y.length);
            memset(z.contents,0x55,z.length);
            int rc=invoke(x.contents,y.contents,compare);
            if (rc) return rc;
            verify();
        }
        printf("PASS mode=%s matched=%u/%u\n",mode,total,total);
        return 0;
    }
}
