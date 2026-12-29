// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "Inputs.h"
#if !defined(ELDEN_SYSTEM_ONLY)
#include "Transport.h"
#endif
#include <chrono>
#include <cstring>
#include <cstdio>
#include <vector>
#if defined(ELDEN_ISOLATED_DRIVER)
#include <dlfcn.h>
#include <IOKit/IOKitLib.h>
@interface NSObject(EldenDriver)
- (id)initWithAcceleratorPort:(io_service_t)port;
@end
// Load a separate build with distinct Objective-C classes in this process only.
// The stock driver and compiler on the tablet remain installed.
static id<MTLDevice> isolated() {
    if (!dlopen("./trialdriver",RTLD_LOCAL|RTLD_NOW)) {
        fprintf(stderr,"LOAD %s\n",dlerror());
        return nil;
    }
    Class entry=NSClassFromString(@"ExperimentTurnipMetalDevice");
    auto service=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("AGXAccelerator"));
    if (!service) return nil;
    id<MTLDevice> gpu=[[entry alloc] initWithAcceleratorPort:service];
    IOObjectRelease(service);
    if (![NSStringFromClass([gpu class]) isEqual:@"ExperimentAdrenoDevice"]) return nil;
    return gpu;
}
#endif

#include "ProductShader.h"
static NSString *const helpers=@R"metal(
inline int input_value(uint r,uint c,uint seed) {
    uint z=(r+1)*0x7f4a7c15u+(c+2)*0x91e10da5u+(seed+1)*0x41c64e6du;
    z=(z^(z>>16))*0x85ebca6bu;
    return int((z^(z>>13))%5)-2;
}
kernel void pack_inputs(device half *x [[buffer(0)]],constant uint2 &key [[buffer(2)]],
                        uint2 id [[thread_position_in_grid]]) {
    uint r=id.y,c=id.x;
    x[index32(r,c,false)]=half(input_value(r,c,key.x));
    x[65536+index32(r,c,true)]=half(input_value(r,c,key.y));
}
kernel void unpack_product(device const half *y [[buffer(0)]],device float *z [[buffer(1)]],
                            uint2 id [[thread_position_in_grid]]) {
    z[id.y*256+id.x]=float(y[index32(id.y,id.x,false)]);
}
)metal";
using Clock=std::chrono::steady_clock;
int main(int argc,char **argv) {
    @autoreleasepool {
        setbuf(stdout,nullptr);
        if (argc!=2) return 64;
        NSString *src=[elden::productSource stringByAppendingString:helpers];
#if defined(ELDEN_ISOLATED_DRIVER) || defined(ELDEN_SYSTEM_ONLY)
        bool altered=!strcmp(argv[1],"same-name");
        bool two=!strcmp(argv[1],"two");
        bool outside=!strcmp(argv[1],"outside");
        if (altered) src=[src stringByReplacingOccurrencesOfString:@"=half(a);" withString:@"=half(a+3);"];
        if (strcmp(argv[1],"metal") && !altered && !two && !outside) return 64;
#if defined(ELDEN_ISOLATED_DRIVER)
        auto gpu=isolated();
#else
        auto gpu=MTLCreateSystemDefaultDevice();
#endif
#else
        constexpr bool altered=false,two=false,outside=false;
        if (strcmp(argv[1],"metal") && strcmp(argv[1],"hmx")) return 64;
        auto gpu=MTLCreateSystemDefaultDevice();
#endif
#ifndef ELDEN_SYSTEM_ONLY
        bool hardware=!strcmp(argv[1],"hmx");
#endif
        if (![gpu.name containsString:@"Adreno 830"]) return 2;
        NSError *error=nil;
        auto lib=[gpu newLibraryWithSource:src options:nil error:&error];
        if (!lib) {printf("compile %s\n",error.localizedDescription.UTF8String);return 3;}
        auto pipe=[&](NSString *name){
            auto f=[lib newFunctionWithName:name];
            return [gpu newComputePipelineStateWithFunction:f error:nullptr];
        };
        auto pack=pipe(@"pack_inputs"), unpack=pipe(@"unpack_product"), gemm=pipe(@"gpu_mm");
        auto q=[gpu newCommandQueue];
        auto buffer=[&](size_t n){return [gpu newBufferWithLength:n options:MTLResourceStorageModeShared];};
        auto x=buffer(2*ELDEN_MATRIX_BYTES), y=buffer(ELDEN_MATRIX_BYTES), z=buffer(2*ELDEN_MATRIX_BYTES);
        if (!q || !pack || !gemm || !unpack || !x || !y || !z) return 4;
        unsigned key[2]={};
        auto dispatch=[&](id<MTLComputePipelineState> p,id<MTLBuffer> a,id<MTLBuffer> b) {
            auto cb=[q commandBuffer];
            auto e=[cb computeCommandEncoder];
            [e setComputePipelineState:p];
            [e setBuffer:a offset:0 atIndex:0];
            if (b) [e setBuffer:b offset:0 atIndex:1];
            if (!b) [e setBytes:key length:sizeof key atIndex:2];
            [e dispatchThreadgroups:MTLSizeMake(16,16,1) threadsPerThreadgroup:MTLSizeMake(16,16,1)];
            if (two && p==gemm)
                [e dispatchThreadgroups:MTLSizeMake(16,16,1) threadsPerThreadgroup:MTLSizeMake(16,16,1)];
            [e endEncoding];[cb commit];[cb waitUntilCompleted];
            return cb.status==MTLCommandBufferStatusCompleted;
        };
#ifndef ELDEN_SYSTEM_ONLY
        elden::Client client;
#endif
        printf("start %s metal=%s\n",argv[1],gpu.name.UTF8String);
        long long warm=0;
        for (unsigned frame=0;frame<17;++frame) @autoreleasepool {
            key[0]=frame+10;key[1]=71+frame/8;
            if (!dispatch(pack,x,nil)) return 5;
            if (outside) static_cast<_Float16 *>(x.contents)[0]=4;
            memset(y.contents,0x55,y.length);
            memset(z.contents,0x55,z.length);
            auto start=Clock::now();
#ifdef ELDEN_SYSTEM_ONLY
            if (!dispatch(gemm,x,y)) return 7;
#else
            unsigned mode=frame%8==0?ELDEN_MATRIX:ELDEN_MATRIX_REUSE;
            if (hardware) {
                if (!client.run(mode,x.contents,y.contents)) {printf("FAIL HMX request %u\n",frame);return 6;}
            } else if (!dispatch(gemm,x,y)) return 7;
#endif
            long long us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
            if (!dispatch(unpack,y,z)) return 8;
            const float *values=static_cast<const float *>(z.contents);
            unsigned errors=0;
            for (unsigned i=0;i<256;++i)
                for (unsigned j=0;j<256;++j) {
                    int expected=oracle(i,j,key[0],key[1])+(altered?3:0);
                    if (outside && !i) expected+=(4-element(0,0,key[0]))*element(0,j,key[1]);
                    if (values[i*256+j]!=expected && ++errors<=3)
                        printf("wrong (%u,%u) %.2f vs %d\n",i,j,values[i*256+j],expected);
                }
            if (errors) {printf("FAIL errors=%u frame=%u\n",errors,frame);return 9;}
            if (frame) warm+=us;
#ifdef ELDEN_SYSTEM_ONLY
            printf("frame=%u wall_us=%lld correct=65536\n",frame,us);
#else
            printf("frame=%u seq=%u method=%u io_us=%u wall_us=%lld correct=65536\n",frame,
                   client.last.serial,client.last.method,client.last.us,us);
#endif
        }
        printf("PASS mode=%s frames=17 matched=1114112 warm_total_us=%lld\n",argv[1],warm);
    }
}
