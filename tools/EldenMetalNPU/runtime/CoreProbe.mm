// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <CoreML/CoreML.h>
#import <Foundation/Foundation.h>
#include "Inputs.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#if defined(ELDEN_CUSTOM_LAYER)
#include "CustomLayer.inc"
#endif

static size_t at(MLMultiArray *a, unsigned i, unsigned j) {
    return a.strides[0].unsignedLongValue*i+a.strides[1].unsignedLongValue*j;
}
static int predict(MLModel *model, unsigned seed) {
    NSError *error=nil;
    NSMutableDictionary *inputs=[NSMutableDictionary dictionary];
    for (NSString *name in @[@"left",@"right"]) {
        MLMultiArray *x=[[MLMultiArray alloc] initWithShape:@[@256,@256] dataType:MLMultiArrayDataTypeFloat32 error:&error];
        if (!x) return 3;
        unsigned key=[name isEqualToString:@"left"]?seed:71;
        float *ptr=(float *)x.dataPointer;
        for (unsigned i=0;i<256;++i)
            for (unsigned j=0;j<256;++j) ptr[i*256+j]=element(i,j,key);
        inputs[name]=[MLFeatureValue featureValueWithMultiArray:x];
    }
    auto features=[[MLDictionaryFeatureProvider alloc] initWithDictionary:inputs error:&error];
    if (!features) return 4;
    using clock=std::chrono::steady_clock;
    auto start=clock::now();
    id<MLFeatureProvider> result=[model predictionFromFeatures:features error:&error];
    auto us=std::chrono::duration_cast<std::chrono::microseconds>(clock::now()-start).count();
    MLMultiArray *y=[result featureValueForName:@"product"].multiArrayValue;
    if (!y || y.dataType!=MLMultiArrayDataTypeFloat32 || ![y.shape isEqual:@[@256,@256]]) {
        fprintf(stderr,"FAIL prediction %s\n",error.localizedDescription.UTF8String); return 5;
    }
    const float *v=(const float *)y.dataPointer;
    for (unsigned i=0;i<256;++i)
        for (unsigned j=0;j<256;++j)
            if (v[at(y,i,j)]!=oracle(i,j,seed,71)) {
                printf("FAIL result row=%u col=%u\n",i,j); return 6;
            }
    printf("seed=%u prediction_us=%lld matched=65536\n",seed,(long long)us);
    return 0;
}
static int runModel(const char *file,const char *policy) {
    @autoreleasepool {
        NSError *err=nil;
        auto url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:file]];
        auto built=[MLModel compileModelAtURL:url error:&err];
        if (!built) {fprintf(stderr,"FAIL compile %s\n",err.localizedDescription.UTF8String);return 1;}
        @try {
            auto config=[MLModelConfiguration new];
            config.computeUnits=!strcmp(policy,"cpu")?MLComputeUnitsCPUOnly:MLComputeUnitsAll;
            auto model=[MLModel modelWithContentsOfURL:built configuration:config error:&err];
            if (!model) {fprintf(stderr,"FAIL load %s\n",err.localizedDescription.UTF8String);return 2;}
#if defined(ELDEN_CUSTOM_LAYER)
            auto before=layerInvocations.load();
#endif
            for (unsigned i=0;i<4;++i) @autoreleasepool {
                int rc=predict(model,10+i);
                if (rc) return rc;
            }
#if defined(ELDEN_CUSTOM_LAYER)
            unsigned calls=layerInvocations.load()-before;
            if (calls!=([url.lastPathComponent isEqual:@"custom.mlmodel"] ? 4u : 0u)) return 9;
            printf("layer_requests=%u\n",calls);
#endif
            printf("PASS CoreML policy=%s predictions=4 model=%s\n",policy,url.lastPathComponent.UTF8String);
            return 0;
        } @finally {
            [[NSFileManager defaultManager] removeItemAtURL:built error:nil];
        }
    }
}
int main(int argc,char **argv) {
    @autoreleasepool {
        setbuf(stdout,nullptr);
        if ((argc!=3 && argc!=4) || (strcmp(argv[2],"cpu") && strcmp(argv[2],"all"))) return 64;
        for (id device in MLModel.availableComputeDevices)
            printf("available=%s\n",NSStringFromClass([device class]).UTF8String);
        int rc=runModel(argv[1],argv[2]);
        // Strict by default. An explicitly supplied ordinary model may handle
        // a service refusal. A wrong numerical result must always fail.
        if (argc==4 && (rc==1 || rc==2 || rc==5)) {
            printf("fallback=standard original_status=%d\n",rc);
            return runModel(argv[3],argv[2]);
        }
        return rc;
    }
}
