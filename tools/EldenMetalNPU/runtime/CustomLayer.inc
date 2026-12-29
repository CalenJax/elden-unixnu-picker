// SPDX-License-Identifier: BSD-2-Clause-Patent
// Core ML custom layer using a fixed HMX contract. CPU callback packs and
// unpacks data, but never computes the matrix product. An unavailable
// service or incompatible tensor fails the custom model explicitly.
#include "Transport.h"
#include <mutex>
#include <vector>
#include <cmath>
#include <atomic>
static std::atomic<unsigned> layerInvocations;
@interface EldenHMXProduct : NSObject <MLCustomLayer>
@end
@implementation EldenHMXProduct {
    std::mutex mutex;
    elden::Client client;
    std::vector<_Float16> packet, result, previous;
}
- (instancetype)initWithParameterDictionary:(NSDictionary<NSString *,id> *)params error:(NSError **)error {
    // Core ML supplies engineName on macOS 27 even with no layer parameters.
    for (NSString *key in params) if (![key isEqualToString:@"engineName"]) return nil;
    if ((self=[super init])) {
        packet.resize(2*ELDEN_MATRIX_VALUES);
        result.resize(ELDEN_MATRIX_VALUES);
    }
    return self;
}
- (BOOL)setWeightData:(NSArray<NSData *> *)data error:(NSError **)err { return data.count==0; }
- (NSArray<NSArray<NSNumber *> *> *)outputShapesForInputShapes:(NSArray<NSArray<NSNumber *> *> *)shapes
                                                                  error:(NSError **)err {
    NSArray *shape=@[@256,@256];
    if (shapes.count!=2 || ![shapes[0] isEqual:shape] || ![shapes[1] isEqual:shape]) return nil;
    return @[shape];
}
- (BOOL)evaluateOnCPUWithInputs:(NSArray<MLMultiArray *> *)inputs
                        outputs:(NSArray<MLMultiArray *> *)outputs error:(NSError **)err {
    std::lock_guard<std::mutex> guard(mutex);
    if (inputs.count!=2 || outputs.count!=1) return NO;
    for (unsigned p=0;p<3;++p) {
        MLMultiArray *arr=p<2 ? inputs[p] : outputs[0];
        // At evaluation time the runtime can insert leading singleton axes.
        if (arr.dataType!=MLMultiArrayDataTypeFloat32 ||
            (![arr.shape isEqual:@[@256,@256]] && ![arr.shape isEqual:@[@1,@1,@1,@256,@256]])) return NO;
        if (p==2) break;
        auto rank=arr.shape.count;
        size_t row=arr.strides[rank-2].unsignedLongValue, col=arr.strides[rank-1].unsignedLongValue;
        const auto *src=static_cast<const float *>(arr.dataPointer);
        for (unsigned i=0;i<256;++i)
            for (unsigned j=0;j<256;++j) {
                float v=src[i*row+j*col];
                if (!std::isfinite(v) || std::fabs(v)>2 || std::trunc(v)!=v) return NO;
                packet[p*ELDEN_MATRIX_VALUES+elden_tile(i,j,p==1)]=(_Float16)v;
            }
    }
    auto weights=packet.data()+ELDEN_MATRIX_VALUES;
    if (!client.stillConnected()) {client.reset();previous.clear();}
    bool reuse=previous.size()==ELDEN_MATRIX_VALUES && !memcmp(previous.data(),weights,ELDEN_MATRIX_BYTES);
    if (!client.run(reuse ? ELDEN_MATRIX_REUSE : ELDEN_MATRIX,packet.data(),result.data())) {
        previous.clear();
        if (err) *err=[NSError errorWithDomain:@"EldenMatrix" code:1 userInfo:nil];
        return NO;
    }
    if (!reuse) previous.assign(weights,weights+ELDEN_MATRIX_VALUES);
    ++layerInvocations;
    auto *dst=static_cast<float *>(outputs[0].dataPointer);
    auto rank=outputs[0].shape.count;
    size_t row=outputs[0].strides[rank-2].unsignedLongValue, col=outputs[0].strides[rank-1].unsignedLongValue;
    for (unsigned i=0;i<256;++i)
        for (unsigned j=0;j<256;++j) dst[i*row+j*col]=result[elden_tile(i,j,false)];
    printf("custom HMX seq=%u method=%u io_us=%u\n",client.last.serial,client.last.method,client.last.us);
    return YES;
}
@end
