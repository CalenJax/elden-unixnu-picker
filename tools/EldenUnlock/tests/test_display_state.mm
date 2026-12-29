// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "EldenDisplayState.h"
#include "EldenFaceStartup.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

static void testLoginFaceStartup() {
    using namespace elden_unlock;
    int scans, pauses;
    auto run = [&](int first, int second, double duration, int cancelAt, int blockedAt, double delay=0.1) {
        scans = pauses = 0;
        double now = 0;
        return loginFaceScan([&] {
            now += duration;
            return ++scans == 1 ? first : second;
        }, [&] { return pauses < cancelAt; }, [&] { return scans + pauses >= blockedAt; },
        [&] { return now; }, [&] { ++pauses; now += delay; });
    };
    for (int rc : {20,21}) {
        assert(run(rc,0,0.2,9,9)==0 && scans==2 && pauses==4);
        assert(run(rc,rc,0.2,9,9)==rc && scans==2);
        assert(run(rc,24,0.2,9,9)==24 && scans==2);
        assert(run(rc,0,3.0,9,9)==rc && scans==1 && !pauses);
        assert(run(rc,0,0.2,9,9,0.6)==rc && scans==1);
        assert(run(rc,0,0.2,0,9)==26 && !scans);
        assert(run(rc,0,0.2,2,9)==26 && scans==1 && pauses==2);
        assert(run(rc,0,0.2,4,9)==26 && scans==1 && pauses==4);
        assert(run(rc,0,0.2,9,0)==kCameraBlocked && !scans);
        assert(run(rc,0,3.0,9,1)==kCameraBlocked && scans==1 && !pauses);
        assert(run(rc,0,0.2,9,3)==kCameraBlocked && scans==1);
        assert(run(rc,rc,0.2,9,6)==kCameraBlocked && scans==2);
    }
    for (int rc : {0,22,23,24,25,26,99})
        assert(run(rc,0,0.2,9,9)==rc && scans==1 && !pauses);
    puts("PASS: bounded login face startup, cancellation, driver quarantine and recognition results");
}

int main() { @autoreleasepool {
    testLoginFaceStartup();
    using elden_unlock::displayReady;
    NSString *hold=@"sm8750-policy-usb-sleep-hold";
    NSString *pending=@"sm8750-policy-power-sleep-pending";
    NSString *seq=@"sm8750-policy-power-sleep-seq";
    NSDictionary *boot=@{hold:@NO};
    assert(displayReady(@YES,boot));
    assert(displayReady(@1,@{hold:@YES}));
    assert(!displayReady(@NO,boot));
    assert(!displayReady(nil,boot));
    assert(!displayReady(@YES,nil));
    assert(!displayReady(@YES,@{}));
    assert(!displayReady(@YES,@{hold:@"0"}));
    assert(!displayReady(@YES,@{hold:@NO,pending:@1}));
    assert(!displayReady(@YES,@{hold:@NO,pending:@7,seq:@7}));
    assert(!displayReady(@YES,@{hold:@NO,seq:@7}));
    assert(!displayReady(@YES,@{hold:@NO,pending:@"0"}));
    assert(!displayReady(@NO,@{pending:@0,seq:@7}));
    assert(displayReady(@YES,@{pending:@0,seq:@7}));
    puts("PASS: first login, sleep pending, wake, display off and incomplete policy");
} }
