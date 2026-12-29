// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "Transport.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <cstdlib>
#include <cstdio>

namespace elden {
// Darwin POSIX shared memory is sized once. The client unlinks it before
// sending a descriptor. No user-selected file name enters the daemon.
struct Arena {
    int fd=-1;
    uint8_t *bytes=nullptr;
    Arena()=default;
    Arena(const Arena&)=delete;
    Arena &operator=(const Arena&)=delete;
    ~Arena(){clear();}
    void clear() {
        if (bytes) munmap(bytes,ELDEN_QBYTES);
        if (fd>=0) close(fd);
        fd=-1;
        bytes=nullptr;
    }
    bool map() {
        void *p=mmap(nullptr,ELDEN_QBYTES,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
        if (p==MAP_FAILED) {clear();return false;}
        bytes=static_cast<uint8_t *>(p);
        return true;
    }
    bool create() {
        char name[32];
        snprintf(name,sizeof name,"/el-%08x%08x%08x",arc4random(),arc4random(),arc4random());
        fd=shm_open(name,O_CREAT|O_EXCL|O_RDWR,0600);
        if (fd<0) return false;
        if (shm_unlink(name) || fcntl(fd,F_SETFD,FD_CLOEXEC) || ftruncate(fd,ELDEN_QBYTES)) {
            clear();
            return false;
        }
        return map();
    }
    bool publish(int sock) const {
        char byte='Q';
        alignas(cmsghdr) unsigned char control[CMSG_SPACE(sizeof(int))]{};
        iovec vec{&byte,1};
        msghdr msg{nullptr,0,&vec,1,control,sizeof control,0};
        auto *h=CMSG_FIRSTHDR(&msg);
        h->cmsg_level=SOL_SOCKET;
        h->cmsg_type=SCM_RIGHTS;
        h->cmsg_len=CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(h),&fd,sizeof fd);
        return sendmsg(sock,&msg,0)==1;
    }
    bool receive(int sock,uid_t uid) {
        char byte=0;
        alignas(cmsghdr) unsigned char control[CMSG_SPACE(8*sizeof(int))]{};
        iovec vec{&byte,1};
        msghdr msg{nullptr,0,&vec,1,control,sizeof control,0};
        if (recvmsg(sock,&msg,0)!=1) return false;
        bool ok=byte=='Q' && !(msg.msg_flags&MSG_CTRUNC) && fd<0;
        for (auto *h=CMSG_FIRSTHDR(&msg); h; h=CMSG_NXTHDR(&msg,h)) {
            if (h->cmsg_level!=SOL_SOCKET || h->cmsg_type!=SCM_RIGHTS) {ok=false;continue;}
            for (unsigned i=0;CMSG_LEN((i+1)*sizeof(int))<=h->cmsg_len;++i) {
                int d;
                memcpy(&d,CMSG_DATA(h)+i*sizeof(int),sizeof d);
                if (fd<0) fd=d;
                else {close(d);ok=false;}
            }
        }
        // Darwin shm descriptors have permission bits but no vnode type.
        // Regular files (including truncatable and sparse files) are refused.
        struct stat st{};
        if (!ok || fd<0 || fstat(fd,&st) || st.st_uid!=uid || st.st_size!=ELDEN_QBYTES ||
            (st.st_mode&S_IFMT) || (st.st_mode&077) || fcntl(fd,F_SETFD,FD_CLOEXEC)) {
            clear();
            return false;
        }
        return map();
    }
};
} // namespace elden
