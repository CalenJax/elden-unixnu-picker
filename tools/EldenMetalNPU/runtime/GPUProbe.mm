// SPDX-License-Identifier: BSD-2-Clause-Patent
// Identical non-matrix workloads on the installed driver and a separate,
// reference build from verified upstream sources. Each driver executes in a fresh process.
#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#include <objc/runtime.h>
#include <dlfcn.h>
#include <sys/sysctl.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

@interface NSObject(EldenDriver)
- (id)initWithAcceleratorPort:(io_service_t)port;
@end
static id<MTLDevice> isolatedDevice(const char *path) {
    if(!dlopen(path,RTLD_LOCAL|RTLD_NOW)) { fprintf(stderr,"%s\n",dlerror());return nil; }
    auto cls=NSClassFromString(@"ExperimentTurnipMetalDevice");
    char local[PATH_MAX],loaded[PATH_MAX];
    if(!cls || !class_getImageName(cls) || !realpath(path,local) ||
       !realpath(class_getImageName(cls),loaded) || strcmp(local,loaded)) return nil;
    auto port=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("AGXAccelerator"));
    if(!port)return nil;
    id<MTLDevice> device=[[cls alloc] initWithAcceleratorPort:port];
    IOObjectRelease(port);
    return device;
}
static NSString *const kernels=@R"metal(
#include <metal_stdlib>
using namespace metal;
kernel void arithmetic(device const float4 *x [[buffer(0)]],device float4 *out [[buffer(1)]],
                       constant float4 &scale [[buffer(2)]],uint t [[thread_position_in_grid]]) {
    float4 a=x[t], b=a*0.5f, c=a*0.25f, d=a*0.125f;
    for (uint i=0;i<384;++i) {
        a=fma(a,scale,0.00390625f);
        b=fma(b,scale,0.001953125f);
        c=fma(c,scale,0.0078125f);
        d=fma(d,scale,0.015625f);
    }
    out[t]=a+b+c+d;
}
kernel void memory_pass(device const float4 *x [[buffer(0)]],device float4 *out [[buffer(1)]],
                         constant float4 &scale [[buffer(2)]],uint t [[thread_position_in_grid]]) {
    out[t]=x[t]*scale;
}
kernel void image_pass(device const float4 *x [[buffer(0)]],device float4 *out [[buffer(1)]],
                        uint t [[thread_position_in_grid]]) {
    // A cyclic 2048 x 1024 image. Wrap both axes independently.
    float4 sum(0);
    for(uint i=0;i<5;++i)for(uint j=0;j<5;++j) {
        uint p=(((t/2048+i-2)&1023)*2048)+((t+j-2)&2047);
        sum+=x[p];
    }
    out[t]=sum*(1.0f/25.0f);
}
kernel void scale2d(device const float4 *x [[buffer(0)]],device float4 *out [[buffer(1)]],
                    constant float4 &scale [[buffer(2)]],uint2 q [[thread_position_in_grid]]) {
    uint t=q.y*2048+q.x;
    out[t]=x[t]*scale;
}
kernel void blur2d(device const float4 *x [[buffer(0)]],device float4 *out [[buffer(1)]],
                   uint2 q [[thread_position_in_grid]]) {
    float4 sum(0);
    for(uint i=0;i<5;++i)for(uint j=0;j<5;++j)
        sum+=x[((q.y+i-2)&1023)*2048+((q.x+j-2)&2047)];
    out[q.y*2048+q.x]=sum*(1.0f/25.0f);
}
kernel void accumulate(device const uint *x [[buffer(0)]],device uint *y [[buffer(1)]],
                       uint t [[thread_position_in_grid]]) {
    y[t]=y[t]*33u+x[t];
}
)metal";
using Clock=std::chrono::steady_clock;
static bool test(id<MTLDevice> dev,id<MTLCommandQueue> q,id<MTLLibrary> lib,NSString *kernel,
                 id<MTLBuffer> a,id<MTLBuffer> b,int passes,unsigned width=0) {
    NSError *err=nil;
    auto pipeline=[dev newComputePipelineStateWithFunction:[lib newFunctionWithName:kernel] error:&err];
    unsigned height=width ? (width==8 ? 8 : 256/width) : 1;
    if (!pipeline || pipeline.maxTotalThreadsPerThreadgroup<(width ? width*height : 128)) {
        fprintf(stderr,"pipeline %s threads=%lu error=%s\n",kernel.UTF8String,
                (unsigned long)pipeline.maxTotalThreadsPerThreadgroup,err.localizedDescription.UTF8String);
        return false;
    }
    bool image=[kernel isEqual:@"image_pass"] || [kernel isEqual:@"blur2d"],compute=[kernel isEqual:@"arithmetic"];
    unsigned n=compute?262144:2097152;
    auto x=static_cast<float *>(a.contents),y=static_cast<float *>(b.contents);
    std::fill(y,y+4*n,-1.f);
    float scale[4]={0.984375f,0.9375f,0.96875f,0.9921875f};
    std::vector<long long> timings;
    for(int round=0;round<passes+2;round++) @autoreleasepool {
        auto start=Clock::now();
        auto cmd=[q commandBuffer];
        auto enc=[cmd computeCommandEncoder];
        [enc setComputePipelineState:pipeline];
        [enc setBuffer:a offset:0 atIndex:0];
        [enc setBuffer:b offset:0 atIndex:1];
        if (!image) [enc setBytes:scale length:sizeof scale atIndex:2];
        if (width)
            [enc dispatchThreadgroups:MTLSizeMake(2048/width,1024/height,1)
                threadsPerThreadgroup:MTLSizeMake(width,height,1)];
        else
            [enc dispatchThreadgroups:MTLSizeMake(n/128,1,1) threadsPerThreadgroup:MTLSizeMake(128,1,1)];
        [enc endEncoding];
        [cmd commit];[cmd waitUntilCompleted];
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        if(cmd.status!=MTLCommandBufferStatusCompleted) {
            fprintf(stderr,"submit %s status=%lu error=%s\n",kernel.UTF8String,
                    (unsigned long)cmd.status,cmd.error.localizedDescription.UTF8String);
            return false;
        }
        if(round>=2)timings.push_back(us);
    }
    unsigned bad=0;
    for(unsigned sample=0;sample<8192;++sample) {
        unsigned idx=(sample*2654435761u)%(4*n);
        float v=x[idx],f=scale[idx%4],want=v*f;
        if(compute) {
            float a0=v,b0=v/2,c0=v/4,d0=v/8;
            for(unsigned k=0;k<384;k++) {
                a0=std::fma(a0,f,1.f/256);b0=std::fma(b0,f,1.f/512);
                c0=std::fma(c0,f,1.f/128);d0=std::fma(d0,f,1.f/64);
            }
            want=a0+b0+c0+d0;
        }
        if(image) {
            unsigned t=idx/4;
            float sum=0;
            for(unsigned i=0;i<5;i++)for(unsigned j=0;j<5;j++)
                sum+=x[((((t/2048+i-2)&1023)*2048)+((t+j-2)&2047))*4+idx%4];
            want=sum/25;
        }
        if(!std::isfinite(y[idx]) || fabsf(y[idx]-want)>1.e-5f)++bad;
    }
    std::sort(timings.begin(),timings.end());
    int cap=-1;
    size_t len=sizeof cap;
    sysctlbyname("machdep.sm8750_gpu_max_mhz",&cap,&len,nullptr,0);
    if(width)printf("grid=%ux%u ",width,height);
    printf("gpu op=%s median_us=%lld p90_us=%lld cap=%d bad=%u\n",kernel.UTF8String,
           timings[passes/2],timings[passes*9/10],cap,bad);
    return !bad;
}
// Rebinding the same resource must preserve the serial read-after-write
// dependency. Change both the object and its offset inside the encoder.
static bool repeated(id<MTLDevice> dev,id<MTLCommandQueue> q,id<MTLLibrary> lib,int passes) {
    constexpr unsigned n=4096, count=128, bytes=n*sizeof(uint32_t);
    auto x=[dev newBufferWithLength:bytes*2 options:MTLResourceStorageModeShared];
    auto b=[dev newBufferWithLength:bytes*2 options:MTLResourceStorageModeShared];
    auto y=[dev newBufferWithLength:bytes*2 options:MTLResourceStorageModeShared];
    NSError *error=nil;
    auto p=[dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"accumulate"] error:&error];
    if(!p || !x || !b || !y)return false;
    auto first=static_cast<uint32_t *>(x.contents),other=static_cast<uint32_t *>(b.contents);
    auto out=static_cast<uint32_t *>(y.contents);
    std::vector<uint32_t> ref(2*n);
    std::vector<long long> encoding,total;
    for(unsigned i=0;i<2*n;++i) {
        first[i]=i+3;
        other[i]=i*23u+1;
        ref[i]=out[i]=i;
    }
    for(int r=0;r<passes+2;r++) @autoreleasepool {
        auto start=Clock::now();
        auto cmd=[q commandBuffer];
        auto enc=[cmd computeCommandEncoder];
        [enc setComputePipelineState:p];
        for(unsigned k=0;k<count;++k) {
            unsigned src=k/16%2, dst=k/32%2;
            [enc setBuffer:(k/64 ? b : x) offset:src*bytes atIndex:0];
            [enc setBuffer:y offset:dst*bytes atIndex:1];
            [enc setBufferOffset:(src^(k%16==15))*bytes atIndex:0];
            [enc dispatchThreadgroups:MTLSizeMake(n/128,1,1) threadsPerThreadgroup:MTLSizeMake(128,1,1)];
        }
        [enc endEncoding];
        auto encoded=Clock::now();
        [cmd commit];[cmd waitUntilCompleted];
        auto end=Clock::now();
        if(cmd.status!=MTLCommandBufferStatusCompleted)return false;
        if(r>=2) {
            encoding.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(encoded-start).count());
            total.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end-start).count());
        }
        for(unsigned k=0;k<count;++k) {
            auto src=(k/64 ? other : first)+n*((k/16%2)^(k%16==15));
            auto dst=ref.data()+n*(k/32%2);
            for(unsigned i=0;i<n;++i)dst[i]=dst[i]*33u+src[i];
        }
        if(memcmp(ref.data(),out,2*bytes))return false;
    }
    std::sort(encoding.begin(),encoding.end());
    std::sort(total.begin(),total.end());
    printf("serial count=%u encode_ns=%lld total_ns=%lld checked=%u bad=0\n",
           count,encoding[passes/2],total[passes/2],2*n*unsigned(passes+2));
    return true;
}

int main(int argc,char **argv) {
    @autoreleasepool {
        setbuf(stdout,nullptr);
        bool grids=argc==5 && !strcmp(argv[4],"2d");
        bool serial=argc==5 && !strcmp(argv[4],"serial");
        if((!grids && !serial && argc!=4) || (strcmp(argv[1],"reference") && strcmp(argv[1],"installed") &&
                                    strcmp(argv[1],"candidate")))return 64;
        int passes=atoi(argv[2]),rounds=atoi(argv[3]);
        if(passes<5 || passes>100 || rounds<1 || rounds>80)return 64;
        auto dev=!strcmp(argv[1],"installed") ? MTLCreateSystemDefaultDevice() :
            isolatedDevice(!strcmp(argv[1],"reference")?"./refdriver":"./trialdriver");
        if(!dev)return 2;
        auto queue=[dev newCommandQueue];
        NSError *e=nil;
        auto lib=[dev newLibraryWithSource:kernels options:nil error:&e];
        if(!lib) { fprintf(stderr,"compile %s\n",e.localizedDescription.UTF8String);return 3; }
        printf("device %s driver=%s\n",dev.name.UTF8String,argv[1]);
        if (serial) {
            if (!queue) return 4;
            for(int r=0;r<rounds;r++) if(!repeated(dev,queue,lib,passes))return 5;
            return 0;
        }
        auto x=[dev newBufferWithLength:32u<<20 options:MTLResourceStorageModeShared];
        auto y=[dev newBufferWithLength:32u<<20 options:MTLResourceStorageModeShared];
        if(!queue || !x || !y)return 4;
        for(unsigned i=0;i<8388608;i++)static_cast<float *>(x.contents)[i]=float((i*1834361u+23987u)>>20)/4096;
        for(int r=0;r<rounds;r++) @autoreleasepool {
            if (grids) {
                for(NSString *name in @[@"scale2d",@"blur2d"])
                    for(unsigned w:{8u,16u,32u,64u})
                        if(!test(dev,queue,lib,name,x,y,passes,w))return 5;
                continue;
            }
            for(NSString *name in @[@"arithmetic",@"memory_pass",@"image_pass"])
                if(!test(dev,queue,lib,name,x,y,passes))return 5;
        }
        return 0;
    }
}
