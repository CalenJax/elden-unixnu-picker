// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included only for the opt-in TB322FC capability build, in Sm8750Sensors.cpp.
extern "C" int elden_cdsp_caps(uint64_t *, bool (*)(void), const void *, void *, bool);

#ifdef ELDEN_HMX_ENABLED
extern "C" int elden_stream(bool *,bool (*)(void),unsigned,IOMemoryDescriptor *,IOMemoryDescriptor *);
#endif
#ifdef ELDEN_SHARED_DMA
extern "C" IOMemoryDescriptor *elden_panel_memory();
extern "C" unsigned elden_panel_count();
extern "C" void elden_panel_clear();
// One privileged benchmark principal per boot. The lease spans all
// submissions and mappings on its connection. Between leases only the
// existing PD stays alive. Never permit concurrent access via the broker.
#ifdef ELDEN_RESIDENT_QUEUE
extern "C" int elden_queue(unsigned,uint64_t *,uint64_t);
#endif
static unsigned dmaBusy;
static bool dmaLive;
#ifdef ELDEN_NPU_RELEASE
extern "C" bool elden_bind_arena(uint64_t);
static bool dmaFault;
#endif
#endif
static bool sensorReady() {
    if (!__atomic_load_n(&gMappedBank, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&gSensorRpcReady, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&gChannelUp, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gAsleep, __ATOMIC_ACQUIRE) || guardState() != SG_RUN) return false;
    Sm8750AdspHealth h{};
    sm8750_adsp_health(&h);
    return h.version == SM8750_ADSP_HEALTH_VERSION && h.dsp_up && !h.fatal;
}

class EldenCapsClient final : public IOUserClient {
    OSDeclareDefaultStructors(EldenCapsClient)
#ifdef ELDEN_HMX_ENABLED
    IOLock *lock=nullptr;
    bool live=false, closed=false;
#ifdef ELDEN_SHARED_DMA
    bool lease=false;
    task_t owner=nullptr;
    void dropLease(bool stop) {
        if (!lease) return;
        if (dmaLive && !stop && elden_stream(&dmaLive,sensorReady,ELDEN_MATRIX_IDLE,nullptr,nullptr))
            stop=true;
#ifdef ELDEN_NPU_RELEASE
        if (!elden_bind_arena(0)) {dmaFault=true;stop=true;}
#endif
        if (stop && dmaLive) elden_stream(&dmaLive,sensorReady,0,nullptr,nullptr);
        elden_panel_clear();
        lease=false;
        __atomic_store_n(&dmaBusy,0u,__ATOMIC_RELEASE);
    }
    IOReturn shared(unsigned selector,IOExternalMethodArguments *a) {
        if (!lock || owner!=current_task() || a->structureInputSize || a->structureOutputSize ||
            a->structureInputDescriptor || a->structureOutputDescriptor ||
#ifdef ELDEN_RESIDENT_QUEUE
            a->scalarOutputCount!=((selector==ELDEN_QWAIT || selector==ELDEN_QPROFILE) ? ELDEN_QFIELDS : 1u) ||
#else
            a->scalarOutputCount!=1 ||
#endif
            !a->scalarOutput) return kIOReturnBadArgument;
        if (!sensorReady()) return kIOReturnNotReady;
        {
            Sm8750AppsSmmuGuard guard(0x53454e31u);
            if (!guard.held || !elden_sensor::active(gSensorPlan,gRoot,smmuRead)) return kIOReturnNotReady;
        }
        IOLockLock(lock);
        IOReturn rc=kIOReturnNotReady;
        if (!closed && !live && sensorReady()) {
            if (selector==ELDEN_DMA_BEGIN && !lease) {
                if (!__atomic_exchange_n(&dmaBusy,1u,__ATOMIC_ACQ_REL)) {
#ifdef ELDEN_NPU_RELEASE
                    if (dmaFault) {
                        __atomic_store_n(&dmaBusy,0u,__ATOMIC_RELEASE);
                        rc=kIOReturnIOError;
                    } else
#endif
                    if (dmaLive || !elden_stream(&dmaLive,sensorReady,selector,nullptr,nullptr)) {
                        lease=true;
                        rc=kIOReturnSuccess;
                    } else {
                        __atomic_store_n(&dmaBusy,0u,__ATOMIC_RELEASE);
                        rc=kIOReturnIOError;
                    }
                } else rc=kIOReturnBusy;
#ifdef ELDEN_RESIDENT_QUEUE
#ifdef ELDEN_NPU_RELEASE
            } else if (lease && dmaLive && selector==ELDEN_QVECTOR) {
                rc=elden_queue(selector,a->scalarOutput,a->scalarInput[0]) ? kIOReturnIOError : kIOReturnSuccess;
                IOLockUnlock(lock);
                return rc;
            } else if (lease && dmaLive && selector==ELDEN_QBIND) {
                rc=elden_bind_arena(a->scalarInput[0]) ? kIOReturnSuccess : kIOReturnIOError;
#endif
            } else if (lease && dmaLive && selector>=ELDEN_QPUSH && selector<=ELDEN_QTILES) {
                rc=elden_queue(selector,a->scalarOutput,selector==ELDEN_QTILES ? a->scalarInput[0] : 0) ? kIOReturnIOError : kIOReturnSuccess;
                IOLockUnlock(lock);
                return rc;
#endif
            } else if (lease && dmaLive && selector==ELDEN_DMA_EXEC) {
                rc=elden_stream(&dmaLive,sensorReady,selector,nullptr,nullptr) ? kIOReturnIOError : kIOReturnSuccess;
            } else if (lease && dmaLive && selector==ELDEN_DMA_STOP) {
                elden_stream(&dmaLive,sensorReady,0,nullptr,nullptr);
                rc=kIOReturnSuccess;
            }
            if (rc==kIOReturnSuccess) a->scalarOutput[0]=elden_panel_count();
        }
        IOLockUnlock(lock);
        return rc;
    }
#endif
    void closeStream() {
        if (!lock) return;
        IOLockLock(lock);
        closed=true;
#ifdef ELDEN_SHARED_DMA
        dropLease(false);
#endif
        if (live) elden_stream(&live,sensorReady,0,nullptr,nullptr);
        IOLockUnlock(lock);
    }
    IOReturn submit(unsigned selector,IOExternalMethodArguments *a) {
        unsigned n=eldenInputBytes(selector), m=eldenOutputBytes(selector);
        auto *in=a->structureInputDescriptor, *out=a->structureOutputDescriptor;
        if (!lock || !n || !m || !in || !out || in->getLength()!=n || out->getLength()!=m ||
            a->scalarOutputCount || n>3*ELDEN_PANEL_MAX || m>ELDEN_PANEL_MAX) return kIOReturnBadArgument;
        a->structureOutputDescriptorSize=0;
        IOLockLock(lock);
        IOReturn rc=kIOReturnNotReady;
        if (!closed && sensorReady()) {
            rc=elden_stream(&live,sensorReady,selector,in,out) ? kIOReturnIOError : kIOReturnSuccess;
            if (rc==kIOReturnSuccess) a->structureOutputDescriptorSize=m;
        }
        IOLockUnlock(lock);
        return rc;
    }
public:
#ifdef ELDEN_SHARED_DMA
    void setOwner(task_t t) {owner=t;}
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) override {
        if (!lock || !memory || !options || type!=ELDEN_MAP_TYPE) return kIOReturnBadArgument;
        *memory=nullptr;
        if (owner!=current_task() ||
            clientHasPrivilege(current_task(),kIOClientPrivilegeAdministrator)!=kIOReturnSuccess)
            return kIOReturnNotPrivileged;
        IOLockLock(lock);
        if (!closed && lease && dmaLive && sensorReady()) {
            auto *buffer=elden_panel_memory();
            if (buffer && buffer->getLength()==ELDEN_MAP_LENGTH) {
                buffer->retain();
                *memory=buffer;
                *options=kIOMapAnywhere;
            }
        }
        IOLockUnlock(lock);
        return *memory ? kIOReturnSuccess : kIOReturnNotReady;
    }
#endif
    bool allocateLock() {lock=IOLockAlloc();return lock!=nullptr;}
    void free() override {
        closeStream();
        if (lock) IOLockFree(lock);
        IOUserClient::free();
    }
#endif
public:
    IOReturn clientClose() override {
#ifdef ELDEN_HMX_ENABLED
        closeStream();
#endif
        if (!isInactive()) terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (isInactive() || !a || a->asyncWakePort) return kIOReturnBadArgument;
#ifdef ELDEN_RESIDENT_QUEUE
#ifdef ELDEN_NPU_RELEASE
        if (selector==ELDEN_QVECTOR) {
            if (a->scalarInputCount!=1 || !a->scalarInput || a->scalarInput[0]>0x13fffu ||
                !eldenVectorValid(unsigned(a->scalarInput[0]))) return kIOReturnBadArgument;
        } else if (selector==ELDEN_QBIND) {
            if (a->scalarInputCount!=1 || !a->scalarInput || (a->scalarInput[0]&16383)) return kIOReturnBadArgument;
        } else
#endif
        if (selector==ELDEN_QTILES) {
            if (a->scalarInputCount!=1 || !a->scalarInput || a->scalarInput[0]>=4ull*65536) return kIOReturnBadArgument;
        } else
#endif
        if (a->scalarInputCount)
            return kIOReturnBadArgument;
        if (clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
            return kIOReturnNotPrivileged;
#ifdef ELDEN_MIX_ENABLED
#ifdef ELDEN_HMX_ENABLED
#ifdef ELDEN_SHARED_DMA
#ifdef ELDEN_RESIDENT_QUEUE
        if (selector>=ELDEN_QPUSH && selector<=ELDEN_QTILES) return shared(selector,a);
#ifdef ELDEN_NPU_RELEASE
        if (selector==ELDEN_QVECTOR || selector==ELDEN_QBIND || selector==ELDEN_DMA_BEGIN || selector==ELDEN_DMA_STOP) return shared(selector,a);
        // Do not let diagnostic selectors claim the one-shot PD or arm sensors.
        return kIOReturnUnsupported;
#endif
        // The tail of the legacy wide range now belongs to the ring.
        if (eldenPanelSide(selector)) return kIOReturnUnsupported;
#endif
        if (selector==ELDEN_DMA_BEGIN || selector==ELDEN_DMA_EXEC || selector==ELDEN_DMA_STOP)
            return shared(selector,a);
#endif
        if (selector==ELDEN_MATRIX_IDLE) {
            if (!lock || a->scalarOutputCount || a->structureInputSize || a->structureOutputSize ||
                a->structureInputDescriptor || a->structureOutputDescriptor) return kIOReturnBadArgument;
            IOLockLock(lock);
            IOReturn rc=kIOReturnNotReady;
            if (live && !closed && sensorReady()) {
                rc=elden_stream(&live,sensorReady,selector,nullptr,nullptr) ? kIOReturnIOError : kIOReturnSuccess;
            }
            IOLockUnlock(lock);
            return rc;
        }
        if (eldenInputBytes(selector)) {
            if (!sensorReady()) return kIOReturnNotReady;
            {
                Sm8750AppsSmmuGuard guard(0x53454e31u);
                if (!guard.held || !elden_sensor::active(gSensorPlan,gRoot,smmuRead)) return kIOReturnNotReady;
            }
            return submit(selector,a);
        }
#endif
        const bool compare = selector == ELDEN_COMPARE;
        const unsigned n = compare ? ELDEN_COMPARE_BYTES : ELDEN_TENSOR_BYTES;
        if (selector == ELDEN_TENSOR || compare) {
            if (a->scalarOutputCount || !a->structureInputDescriptor || !a->structureOutputDescriptor ||
                a->structureInputDescriptor->getLength()!=n ||
                a->structureOutputDescriptor->getLength()!=n) return kIOReturnBadArgument;
        } else
#endif
        if ((selector && selector != ELDEN_SENSOR_ARM) || a->structureInputSize || a->structureInputDescriptor ||
            a->structureOutputSize || a->structureOutputDescriptor || !a->scalarOutput ||
            a->scalarOutputCount != ELDEN_CAPS_FIELDS) return kIOReturnBadArgument;
        if (selector == ELDEN_SENSOR_ARM) {
            if (!gGuardLock || !gCore || !gRoot || !gChannel ||
                !__atomic_load_n(&gChannelUp, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&gAsleep, __ATOMIC_ACQUIRE) || guardState() != SG_RUN ||
                __atomic_exchange_n(&gSensorArmed, 1u, __ATOMIC_ACQ_REL))
                return kIOReturnNotReady;
            wake(&gRpcEvents, kEvChannel);
            a->scalarOutput[0] = 1;
            a->scalarOutput[1] = a->scalarOutput[2] = 0;
            return kIOReturnSuccess;
        }
        if (!sensorReady()) return kIOReturnNotReady;
        {
            Sm8750AppsSmmuGuard guard(0x53454e31u);
            if (!guard.held || !elden_sensor::active(gSensorPlan,gRoot,smmuRead)) return kIOReturnNotReady;
        }
        uint64_t fields[ELDEN_CAPS_FIELDS] = {};
#ifdef ELDEN_MIX_ENABLED
        if (selector == ELDEN_TENSOR || selector == ELDEN_COMPARE) {
            auto *in = a->structureInputDescriptor;
            auto *out = a->structureOutputDescriptor;
            a->structureOutputDescriptorSize = 0;
            auto *buf = static_cast<uint8_t *>(IOMallocZeroData(2*n));
            if (!buf) return kIOReturnNoMemory;
            IOReturn ret = in->prepare();
            if (ret == kIOReturnSuccess) {
                auto count = in->readBytes(0,buf,n);
                in->complete();
                if (count != n) ret = kIOReturnVMError;
                else if (elden_cdsp_caps(fields,sensorReady,buf,buf+n,compare)) ret = kIOReturnIOError;
                else if ((ret=out->prepare()) == kIOReturnSuccess) {
                    count = out->writeBytes(0,buf+n,n);
                    out->complete();
                    if (count == n) a->structureOutputDescriptorSize = n;
                    else ret = kIOReturnVMError;
                }
            }
            IOFreeData(buf,2*n);
            return ret;
        }
#endif
        int rc = elden_cdsp_caps(fields, sensorReady, nullptr, nullptr, false);
        if (rc) return kIOReturnIOError;
        memcpy(a->scalarOutput, fields, sizeof fields);
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(EldenCapsClient, IOUserClient)

IOReturn Sm8750Sensors::newUserClient(task_t task, void *security, UInt32 type,
                                     OSDictionary *properties, IOUserClient **handler) {
    if (type != ELDEN_CAPS_TYPE)
        return IOService::newUserClient(task, security, type, properties, handler);
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    if (IOUserClient::clientHasPrivilege(security, kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
        return kIOReturnNotPrivileged;
    if (!gGuardLock || !gCore) return kIOReturnNotReady;
    auto *c = OSTypeAlloc(EldenCapsClient);
    if (!c) return kIOReturnNoMemory;
#ifdef ELDEN_HMX_ENABLED
#ifdef ELDEN_SHARED_DMA
    c->setOwner(task);
#endif
    if (!c->allocateLock()) { c->release(); return kIOReturnNoMemory; }
#endif
    bool attached = c->initWithTask(task, security, type, properties) && c->attach(this);
    if (!attached || !c->start(this)) {
        if (attached) c->detach(this);
        c->release();
        return kIOReturnNotReady;
    }
    *handler = c;
    return kIOReturnSuccess;
}
