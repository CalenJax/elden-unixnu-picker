// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../native/ProbeABI.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <chrono>

namespace elden {
#ifdef ELDEN_NPU_RELEASE
constexpr const char socketPath[]="/var/run/elden-npu-v1.sock";
#else
constexpr const char socketPath[]="/var/run/elden-matrix.sock";
#endif
constexpr uint32_t signature=0x454d5801;
struct Request {uint32_t magic,method;};
struct Reply {uint32_t magic,method,us,serial;};

inline sockaddr_un address() {
    sockaddr_un a{};
    static_assert(sizeof socketPath<=sizeof a.sun_path);
    a.sun_family=AF_UNIX;
    a.sun_len=sizeof a;
    memcpy(a.sun_path,socketPath,sizeof socketPath);
    return a;
}
inline bool setup(int fd,int seconds,int micros=0) {
    int yes=1;
    timeval tv{seconds,micros};
    return !setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof yes) &&
           !setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&tv,sizeof tv) &&
           !setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&tv,sizeof tv);
}
inline bool transfer(int fd,void *p,size_t bytes,bool sendData) {
    auto *data=static_cast<uint8_t *>(p);
#ifdef ELDEN_NPU_RELEASE
    // SO_RCVTIMEO alone allows an indefinitely slow writer to delay OFF.
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
#endif
    while(bytes) {
#ifdef ELDEN_NPU_RELEASE
        if (std::chrono::steady_clock::now()>=deadline) return false;
#endif
        ssize_t n=sendData ? send(fd,data,bytes,0) : recv(fd,data,bytes,0);
        if(n<0 && errno==EINTR) continue;
        if(n<=0) return false;
        bytes-=size_t(n);
        data+=n;
    }
    return true;
}
class Client {
    int fd=-1;
public:
    Client()=default;
    int stream() const {return fd;}
    Client(const Client &)=delete;
    Client &operator=(const Client &)=delete;
    ~Client(){reset();}
    Reply last{};
    void reset(){if(fd>=0) close(fd);fd=-1;last={};}
#ifdef ELDEN_SOCKET_PAIR_TEST
    // The host fixture has no access to the system endpoint.
    bool connectLocal(int=0) const { return fd>=0; }
    int openTestPair() {
        reset();
        int pair[2];
        if (socketpair(AF_UNIX,SOCK_STREAM,0,pair)) return -1;
        if (!setup(pair[0],3) || !setup(pair[1],3)) {
            close(pair[0]);close(pair[1]);return -1;
        }
        fd=pair[0];
        return pair[1];
    }
#else
    bool connectLocal(int shortTimeoutUs=0) {
        if (fd>=0) return true;
        fd=socket(AF_UNIX,SOCK_STREAM,0);
        auto a=address();
        uid_t peer;
        gid_t group;
        if (fd<0 || fcntl(fd,F_SETFD,FD_CLOEXEC) || !setup(fd,shortTimeoutUs?0:12,shortTimeoutUs) ||
            connect(fd,reinterpret_cast<sockaddr *>(&a),sizeof a) ||
            getpeereid(fd,&peer,&group) || peer!=0) {reset();return false;}
        // Best effort. Smaller socket limits still work through the transfer loop.
        int size=ELDEN_SIGNAL_BYTES;
        (void)setsockopt(fd,SOL_SOCKET,SO_RCVBUF,&size,sizeof size);
        (void)setsockopt(fd,SOL_SOCKET,SO_SNDBUF,&size,sizeof size);
        return true;
    }
#endif
    bool stillConnected() const {
        char byte;
        return fd>=0 && recv(fd,&byte,1,MSG_PEEK|MSG_DONTWAIT)<0 && errno==EAGAIN;
    }
    bool run(unsigned method,const void *input,void *output) {
        return exchange(method,input,output,[]{return true;});
    }
    // Once the request has been copied to the socket, the input storage
    // can be recycled while the device works. Keep the reply private.
    template<class Prepare> bool exchange(unsigned method,const void *input,void *output,Prepare prepare) {
        if (!input || !output || !eldenInputBytes(method) || !connectLocal()) return false;
        Request req{signature,method};
        Reply reply{};
        if (!transfer(fd,&req,sizeof req,true) ||
            !transfer(fd,const_cast<void *>(input),eldenInputBytes(method),true) || !prepare() ||
            !transfer(fd,&reply,sizeof reply,false) || reply.magic!=signature ||
            reply.method!=method || reply.serial<=last.serial ||
            !transfer(fd,output,eldenOutputBytes(method),false)) {reset();return false;}
        last=reply;
        return true;
    }
};
} // namespace elden
