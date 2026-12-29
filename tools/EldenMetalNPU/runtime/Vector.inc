// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno row reduction for contiguous Q8, FP16 and FP32 vector products.
// One 32-thread group per row, contained in a single hardware SIMD group.
static NSString *dotSource=@R"metal(
#include <metal_stdlib>
using namespace metal;
struct Block { half scale; packed_char4 q[8]; };
kernel void block_vector(constant uint &depth [[buffer(0)]],
                         device const Block *w [[buffer(1)]],
                         device const float *x [[buffer(2)]],
                         device float *y [[buffer(3)]],
                         uint row [[threadgroup_position_in_grid]],
                         uint lane [[thread_index_in_threadgroup]]) {
    float sum=0;
    for (uint k=lane;k<depth/4;k+=32) {
        device const Block &b=w[row*(depth/32)+k/8];
        float4 a=float4(char4(b.q[k%8]));
        float4 v=((device const packed_float4 *)x)[k];
        sum+=dot(a,v)*float(b.scale);
    }
    sum=simd_sum(sum);
    if (!lane) y[row]=sum;
}
kernel void half_vector(constant uint &depth [[buffer(0)]], device const half *w [[buffer(1)]],
                        device const float *x [[buffer(2)]],device float *y [[buffer(3)]],
                        uint row [[threadgroup_position_in_grid]], uint lane [[thread_index_in_threadgroup]]) {
    float sum=0;
    for (uint k=lane;k<depth;k+=32) sum+=float(w[row*depth+k])*x[k];
    sum=simd_sum(sum);
    if (!lane) y[row]=sum;
}
kernel void float_vector(constant uint &depth [[buffer(0)]], device const float *w [[buffer(1)]],
                        device const float *x [[buffer(2)]],device float *y [[buffer(3)]],
                        uint row [[threadgroup_position_in_grid]], uint lane [[thread_index_in_threadgroup]]) {
    float sum=0;
    for (uint k=lane;k<depth;k+=32) sum+=float(w[row*depth+k])*x[k];
    sum=simd_sum(sum);
    if (!lane) y[row]=sum;
}
kernel void row_sum(constant uint &depth [[buffer(0)]],device const float *x [[buffer(1)]],
                    device float *y [[buffer(2)]],uint row [[threadgroup_position_in_grid]],
                    uint lane [[thread_index_in_threadgroup]]) {
    float sum=0;
    for (uint i=lane;i<depth;i+=32) sum+=x[row*depth+i];
    sum=simd_sum(sum);
    if (!lane) y[row]=sum;
}
)metal";
static bool vectorProduct(Recording &rec,AdrenoComputePipeline *pipeline,const StageArguments &args,
                          const adreno::Dispatch &job) {
    using namespace elden::compute;
    auto &u=pipeline->_kernel.arguments;
    const auto &c=args.buffer(0);
    const bool reduce=c.bytes()==8 && u.buffers==7 && u.writtenBuffers==4;
    if (!args.vectorAddress || args.vectorAddress!=c.address() || c.memory ||
        (!reduce && (u.buffers!=15 || u.writtenBuffers!=8)) || u.buffersApart || u.threadgroupBuffers>1 ||
        u.textures[0] || u.textures[1] || u.samplers || job.threadsPerGrid[0] ||
        job.threadgroups[1]!=1 || job.threadgroups[2]!=1) return false;
    auto a=args.vectorArgs;
    uint64_t depth=a[0],rows=a[1];
    if (!depth || depth>65536 || !rows || rows>1048576 || rows*depth>UINT32_MAX) return false;
    auto wide=[&](unsigned i){return uint64_t(a[i])+(uint64_t(a[i+1])<<32);};
    uint64_t stride=0;
    if (reduce) {
        // Two inline extents, row major FP32 input and one output per row.
        if (job.threadgroups[0]!=rows) return false;
        stride=depth*4;
    } else if (c.bytes()==16) {
        // Compact, versioned row projection: depth, outputs, byte stride, tag.
        if (a[3]!=0x31564d45 || job.threadgroups[0]!=rows) return false;
        stride=a[2];
    } else if (c.bytes()==112) {
        stride=wide(6);
        if (a[2]!=1 || wide(8)!=rows*stride || wide(10)!=rows*stride ||
            a[12]!=depth || a[13]!=1 || a[14]!=1 || wide(16)!=4 || wide(18)!=4*depth ||
            wide(20)!=4*depth || wide(22)!=4*depth || a[24]!=rows || a[25]!=1 ||
            !a[26] || a[26]>32 || a[27]!=65537 || job.threadgroups[0]!=(rows+a[26]-1)/a[26]) return false;
    } else return false;
    unsigned fmt=depth%32==0 && stride==depth/32*34 ? 0 : stride==depth*2 ? 1 : stride==depth*4 ? 2 : 3;
    if (fmt>2 || (c.bytes()==112 && wide(4)!=(fmt==0 ? 34u : fmt*2))) return false;
    if (reduce) fmt=3;
    auto &state=pipeline->_dotState[fmt];
    int status=state.load();
    if (status<0 || status==2) return false;
    auto w=sharedSpan(args.buffer(1)),y=sharedSpan(args.buffer(reduce ? 2 : 3));
    auto x=reduce ? Span{} : sharedSpan(args.buffer(2));
    if (!w.covers(rows*stride) || !y.covers(4*rows) ||
        uintptr_t(w.base)%(fmt>=2 ? 4 : 2) || uintptr_t(x.base)%4 || uintptr_t(y.base)%4 ||
        !apart(w.base,rows*stride,y.base,4*rows) ||
        (!reduce && (!x.covers(4*depth) || !apart(x.base,4*depth,y.base,4*rows)))) return false;
    AdrenoComputePipeline *dot=nil;
    @synchronized(pipeline) {
        if (!pipeline->_dots[fmt]) {
            NSError *error=nil;
            auto lib=[rec.device newLibraryWithSource:dotSource options:nil error:&error];
            auto fun=[lib newFunctionWithName:(fmt==0 ? @"block_vector" : fmt==1 ? @"half_vector" : reduce ? @"row_sum" : @"float_vector")];
            if (fun) pipeline->_dots[fmt]=(AdrenoComputePipeline *)[rec.device newComputePipelineStateWithFunction:fun error:&error];
            if (!pipeline->_dots[fmt]) {state=-1;return false;}
        }
        dot=pipeline->_dots[fmt];
    }
    if (!dot || dot.threadExecutionWidth<32 || dot.maxTotalThreadsPerThreadgroup<32) return false;
#ifdef ELDEN_NPU_RELEASE
    auto &decision=pipeline->_vectorDecision;
    const bool selected=status==1 && fmt==0 && decision.choice(unsigned(depth),unsigned(rows)) &&
                        mode()==Mode::Parallel;
    // Split only for a measured winner. Preserve an independently
    // executable full GPU command for disconnects and validation failures.
    if (selected) rec.nextSegment();
#endif
    auto cmd=rec.commands();
    rec.upkeep.retain(dot);
    StageArguments candidate=args;
    Slice clocks{};
    if (!status) {
        if (!state.compare_exchange_strong(status,2)) return false;
        auto tmp=rec.upkeep.allocate(4*rows,64);
        candidate.setAddress(tmp.address,4*rows,reduce ? 2 : 3);
        clocks=rec.upkeep.allocate(24);
        rec.upkeep.retain(pipeline);
        rec.vectorCheck()={&state,static_cast<const uint8_t *>(y.base),
                           static_cast<const uint8_t *>(tmp.contents),clocks.contents,unsigned(rows),unsigned(depth),fmt};
        adreno::writeTimestamp(cmd,clocks.address,false);
        adreno::dispatch(cmd,job);
        adreno::writeTimestamp(cmd,clocks.address+8,true);
    }
    shader::Grid grid{};
    uint32_t shared[shader::imageblockMemory+1]={};
    const StageArguments::Rest kernel={.grid=&grid,.threadgroup=shared};
    uint64_t table=candidate.write(rec.upkeep,dot->_kernel,kernel);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,dot->_pipeline);
    vkCmdPushConstants(cmd,rec.device->_gpu->layout,VK_SHADER_STAGE_ALL,shader::recordAddressOffset(shader::Stage::Compute),sizeof table,&table);
    adreno::Dispatch d{};
    d.threadgroups[0]=uint32_t(rows);
    d.threadgroups[1]=d.threadgroups[2]=1;
    d.threadsPerThreadgroup[0]=32;
    d.threadsPerThreadgroup[1]=d.threadsPerThreadgroup[2]=1;
    d.threadgroupBytes=(dot->_threadgroupBytes+15)&~15u;
    adreno::dispatch(cmd,d);
    if (clocks.contents) adreno::writeTimestamp(cmd,clocks.address+16,true);
#ifdef ELDEN_NPU_RELEASE
    if ((clocks.contents || selected) && fmt==0 && mode()==Mode::Parallel) {
        rec.upkeep.retain(pipeline);
        encodeVector(rec,rec.currentSegment(),args,d,dot,table,decision,unsigned(depth),unsigned(rows),!!clocks.contents);
    }
    if (selected) {rec.nextSegment();rec.commands();}
#endif
    if (clocks.contents) {
#ifdef ELDEN_SIMDGROUP_TRIAL
        // Explicit one-off timing audit. Keep the original GPU result.
        if (fmt<=1 && depth%32==0 && depth<=tile && rows<=4*tile &&
            (mode()==Mode::Parallel || mode()==Mode::Audit) && elden::ringRequested() &&
            std::getenv("ELDEN_VECTOR_AUDIT")) {
            auto &s=rec.currentSegment();
            s.product={1,unsigned(rows),unsigned(depth),0,0,fmt ? Format::Half : Format::Q8,
                       4,unsigned(stride),static_cast<uint8_t *>(w.base),static_cast<uint8_t *>(x.base),
                       static_cast<uint8_t *>(y.base),nullptr};
            prepareConversion(rec,s,args,true);
        }
#endif
        rec.nextSegment();
        rec.commands();
    }
    return true;
}
