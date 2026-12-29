// SPDX-License-Identifier: BSD-2-Clause-Patent
namespace elden::compute {
static NSString *batchSource=@R"msl(
#include <metal_stdlib>
using namespace metal;
struct Config { uint rows,cols,k,first,repeat,scalar,sw,pw,sx,px,kt,nt,xt,audit; };
kernel void prepare_batch(constant Config &a [[buffer(0)]],
                      device const half *w [[buffer(1)]], device const half *x [[buffer(2)]],
                      device half *panels [[buffer(3)]], uint2 g [[thread_position_in_grid]]) {
    uint i=g.x,j=i/1024,r=i%1024/64*2+i%2,c=i%64/2;
    uint z=g.y+a.first;
    half value=0;
    if (j<a.xt) {
        uint row=j/a.kt*32+r, ix=z*a.px+row*a.sx+j%a.kt*32+c;
        if (row<a.rows) value=a.scalar==2 ? x[ix] : half(((device const float *)x)[ix]);
    } else {
        j-=a.xt;
        uint col=j/a.kt*32+c;
        if (col<a.cols) value=w[(z/a.repeat)*a.pw+col*a.sw+j%a.kt*32+r];
        i+=524288-a.xt*1024;
    }
    panels[g.y*2097152+i]=value;
}
kernel void store_batch(constant Config &a [[buffer(0)]],device const half *panels [[buffer(1)]],
                        device float *y [[buffer(2)]],device float4 *stats [[buffer(3)]],
                        uint2 g [[threadgroup_position_in_grid]],uint lane [[thread_index_in_threadgroup]]) {
    uint r=g.x;
    float error=0,norm=0,peak=0;
    uint bad=0;
    for (uint col=lane;col<a.cols;col+=32) {
        uint slot=g.y*2097152+1572864+(r/32*a.nt+col/32)*1024+(r&30)*32+(col&31)*2+(r&1);
        half h=panels[slot];
        bad|=uint((as_type<ushort>(h)&0x7c00)==0x7c00);
        uint ix=((a.first+g.y)*a.rows+r)*a.cols+col;
        if (a.audit==1 || (g.y==0 && a.audit==0)) {
            float ref=y[ix],delta=abs(float(h)-ref);
            bad|=uint((as_type<uint>(ref)&0x7f800000)==0x7f800000);
            error+=delta*delta; norm+=ref*ref; peak=max(peak,delta);
        } else y[ix]=float(h);
    }
    float4 v=float4(simd_sum(norm),simd_sum(error),simd_max(peak),simd_sum(float(bad)));
    if (!lane) stats[g.y*a.rows+r]=v;
}
)msl";
struct BatchKernels {
    AdrenoComputePipeline *pack=nil,*store=nil;
    explicit BatchKernels(AdrenoDevice *d) {
        NSError *error=nil;
        auto lib=[d newLibraryWithSource:batchSource options:nil error:&error];
        auto build=[&](NSString *name) -> AdrenoComputePipeline * {
            auto f=[lib newFunctionWithName:name];
            return f ? (AdrenoComputePipeline *)[d newComputePipelineStateWithFunction:f error:nil] : nil;
        };
        pack=build(@"prepare_batch");store=build(@"store_batch");
        if constexpr (traceQueue) fprintf(stderr,"BATCH kernels=%u,%u %.150s\n",!!pack,!!store,error.localizedDescription.UTF8String?:"");
    }
};
static void recordPlanes(Recording &rec,Segment &s,const StageArguments &original) {
    auto &transfer=conversion(rec.device);
    if (!transfer.pack || rec.device!=transfer.device || !elden::queueSession().queued) return;
    static BatchKernels kernels(rec.device);
    if (!kernels.pack || !kernels.store || kernels.store.threadExecutionWidth<32) return;
    auto &p=s.planes;
    s.conversion=rec.upkeep.allocate(p.remote*p.rows*16+16);
    auto gpu=rec.device->_gpu;
    for (unsigned wave=0;wave<p.waves();wave++) {
        const unsigned count=p.width(wave),kt=p.depth/32,nt=(p.cols+31)/32,xt=(p.rows+31)/32*kt;
        auto encode=[&](bool write,bool audit) {
            uint32_t values[]={p.rows,p.cols,p.depth,p.batches-p.remote+4*wave,p.repeat,p.scalar,p.sw,p.pw,
                p.sx,p.px,kt,nt,xt,audit ? 1u : wave ? 2u : 0u};
            auto config=rec.upkeep.copy(values,sizeof values);
            auto pipe=write ? kernels.store : kernels.pack;
            auto cb=adreno::begin(gpu,VK_COMMAND_BUFFER_LEVEL_PRIMARY,nullptr);
            if (!cb) {rec.failWithoutMemoryFor(@"batch conversion");return cb;}
            rec.upkeep.retain(cb);
            StageArguments args=original;
            args.setAddress(config.address,sizeof values,0);
            args.setAddress(transfer.packet.gpuAddress,ELDEN_DMA_BYTES*count,write ? 1 : 3);
            if (write) {
                args.setAddress(original.buffer(3).address(),original.buffer(3).bytes(),2);
                args.setAddress(s.conversion.address+wave*4*p.rows*16,count*p.rows*16,3);
            }
            shader::Grid grid{};
            uint32_t shared[shader::imageblockMemory+1]={};
            const StageArguments::Rest kernel={.grid=&grid,.threadgroup=shared};
            uint64_t table=args.write(rec.upkeep,pipe->_kernel,kernel);
            vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,pipe->_pipeline);
            vkCmdPushConstants(cb,gpu->layout,VK_SHADER_STAGE_ALL,shader::recordAddressOffset(shader::Stage::Compute),sizeof table,&table);
            adreno::Dispatch d{};
            d.threadgroups[0]=write ? p.rows : (xt+nt*kt)*8;
            d.threadgroups[1]=count;d.threadgroups[2]=1;
            d.threadsPerThreadgroup[0]=write ? 32 : 128;
            d.threadsPerThreadgroup[1]=d.threadsPerThreadgroup[2]=1;
            if (!write && !wave)
                adreno::writeTimestamp(cb,s.conversion.address+p.remote*p.rows*16,false);
            adreno::dispatch(cb,d);
            Barrier all;all.add(everyUnit,everyUnit);record(cb,all);
            if (vkEndCommandBuffer(cb)!=VK_SUCCESS) rec.failWithoutMemoryFor(@"batch commands");
            return cb;
        };
        s.prepares[wave]=encode(false,false);
        s.stores[wave]=encode(true,false);
        s.checks[wave]=encode(true,true);
    }
    s.batchReady=true;
}
} // namespace elden::compute
