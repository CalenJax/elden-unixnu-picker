// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

namespace elden_unlock {
constexpr int kCameraBlocked = -1;

// Login only. Preserve the same cancellation token and stay within the plug-in's
// 16 s RPC timeout (a worker may take 11.5 s). Never retry a recognition result.
template<class Scan, class Active, class Blocked, class Uptime, class Pause>
int loginFaceScan(Scan scan, Active active, Blocked blocked, Uptime uptime, Pause pause) {
    const double start = uptime();
    if (!active()) return 26;
    if (blocked()) return kCameraBlocked;
    int rc = scan();
    if (rc != 20 && rc != 21) return rc;
    if (blocked()) return kCameraBlocked;
    if (uptime() - start > 1.5) return rc;
    for (int i = 0; i < 4; ++i) {
        if (!active()) return 26;
        pause();
    }
    if (!active()) return 26;
    if (blocked()) return kCameraBlocked;
    if (uptime() - start > 2.0) return rc;
    rc = scan();
    return (rc == 20 || rc == 21) && blocked() ? kCameraBlocked : rc;
}
}
