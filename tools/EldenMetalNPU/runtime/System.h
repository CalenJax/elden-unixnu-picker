// SPDX-License-Identifier: BSD-2-Clause-Patent
// Optional project-volume service. Activation is deliberately separate from
// installation. A failed session leaves a persistent stop marker across boots.
#pragma once
#include <CoreFoundation/CoreFoundation.h>
#include <CommonCrypto/CommonDigest.h>
#include <sys/mman.h>
#include <initializer_list>
#include <IOKit/IOKitLib.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <ctime>
namespace elden {
constexpr const char enableFile[]="/private/var/db/org.elden.matrixd.enabled";
constexpr const char pendingFile[]="/private/var/db/org.elden.matrixd.pending";
inline bool enabled() {
    struct stat st{};
    return !lstat(enableFile,&st) && S_ISREG(st.st_mode) && st.st_uid==0 &&
           st.st_nlink==1 && st.st_size==65 && (st.st_mode&0777)==0600;
}
inline bool matchingDriver() {
    if (!enabled()) return false;
    int pin=open(enableFile,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (pin<0) return false;
    char target[65];
    auto n=read(pin,target,sizeof target);
    close(pin);
    if (n!=sizeof target || target[64]!='\n') return false;
    int fd=open("/System/Library/Extensions/TurnipMetal.bundle/Contents/MacOS/TurnipMetal",
                O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if (fd<0) return false;
    struct stat st{};
    if (fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_uid || (st.st_mode&022) ||
        st.st_size<=0 || st.st_size>16*1024*1024) {close(fd);return false;}
    auto bytes=static_cast<size_t>(st.st_size);
    void *data=mmap(nullptr,bytes,PROT_READ,MAP_PRIVATE,fd,0);
    close(fd);
    if (data==MAP_FAILED) return false;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data,static_cast<CC_LONG>(bytes),digest);
    munmap(data,bytes);
    constexpr char hex[]="0123456789abcdef";
    for (unsigned i=0;i<sizeof digest;++i)
        if (hex[digest[i]>>4]!=target[i*2] || hex[digest[i]&15]!=target[i*2+1]) return false;
    return true;
}
inline bool beginGuard() {
    if (!enabled()) return false;
    int fd=open(pendingFile,O_WRONLY|O_CLOEXEC|O_CREAT|O_EXCL|O_NOFOLLOW,0600);
    if (fd<0) return false;
    bool ok=write(fd,"pending\n",8)==8 && !fsync(fd);
    close(fd);
    if (ok) sync();
    return ok;
}
inline bool property(io_service_t sensor,CFStringRef key,CFTypeRef value) {
    auto v=IORegistryEntryCreateCFProperty(sensor,key,nullptr,0);
    if (!v) return false;
    bool ok=CFEqual(v,value);
    CFRelease(v);
    return ok;
}
inline bool fourHealthyStreams() {
    char report[8192]={};
    size_t bytes=sizeof report-1;
    if (sysctlbyname("machdep.sm8750_sensors_faults",report,&bytes,nullptr,0) ||
        !strstr(report,"global gfsr=0 ")) return false;
    for (auto key:{"status=ok","stable=1"," fsr=0x400 "}) {
        unsigned n=0;
        const char *p=report;
        while ((p=strstr(p,key))) {++n;++p;}
        if (n!=4) return false;
    }
    return true;
}
inline bool ready(io_service_t sensor) {
    return property(sensor,CFSTR(ELDEN_SENSOR_READY),kCFBooleanTrue) &&
        property(sensor,CFSTR("sm8750-sensors-guard"),CFSTR("run")) &&
        property(sensor,CFSTR("sm8750-sensors-light-sample-valid"),kCFBooleanTrue) &&
        fourHealthyStreams();
}
inline bool armOnce(io_service_t sensor,io_connect_t device) {
    if (!property(sensor,CFSTR(ELDEN_SENSOR_WAITING),kCFBooleanTrue)) return false;
    uint64_t fields[ELDEN_CAPS_FIELDS]={};
    uint32_t count=ELDEN_CAPS_FIELDS;
    return IOConnectCallScalarMethod(device,ELDEN_SENSOR_ARM,nullptr,0,fields,&count)==KERN_SUCCESS &&
           count==ELDEN_CAPS_FIELDS && fields[0]==1;
}
} // namespace elden
