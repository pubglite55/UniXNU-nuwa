// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// One live UserClient owns the shared DMA pair. A successful grab represents
// a completed, stable IRQ frame, not a user-space polling tick.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <string.h>

#include "../camera/NuwaCameraLive.h"

extern "C" {
// [0] 1 = service published, negative = publish failure
// [1] after publish: CAMSS probe rc if probe failed, else the latest phase2 open rc
//     (0 only when a stream is actually streaming; -6 = sensor/table failure)
// [2] last torch level (0..1000), [3] last torch rc
volatile int32_t native_camera_service[4];
extern volatile int32_t native_camera_stats[24];
int qcom_camera_probe(void);
int qcom_camera_phase2_open(uint32_t idx, int32_t *out_probe, int32_t *out_start,
                            uint32_t *out_probe_err, uint32_t *out_sensor_err);
void qcom_camera_stop(uint32_t idx);
int qcom_camera_copy_raw_new(uint32_t idx, uint8_t *dst, uint32_t dst_cap,
                         uint32_t *out_width, uint32_t *out_height,
                         uint32_t *out_stride, uint32_t *out_bayer,
                         uint32_t *out_bytes, uint64_t *seq);
uint32_t qcom_cam_sensor_dma_bytes(void);
int nuwa_flash_torch_set(uint32_t current_ma) __attribute__((weak_import));
int nuwa_flash_strobe(uint32_t ma, uint32_t ms) __attribute__((weak_import));
bool nuwa_flash_strobe_available(void) __attribute__((weak_import));
bool nuwa_flash_available(void) __attribute__((weak_import));
}

namespace {

/* The CAMSS backend is global, including across provider instances. */
IOUserClient *captureOwner = nullptr;

uint32_t halBayer(uint32_t qcomFmt)
{
    switch (qcomFmt) {
    case 0u: return NUWA_BAYER_GRBG; /* QCOM_CAM_BAYER_GRBG */
    case 1u: return NUWA_BAYER_BGGR;
    case 2u: return NUWA_BAYER_RGGB;
    case 3u: return NUWA_BAYER_GBRG;
    default: return 0xffffffffu;
    }
}

IOReturn applyFlash(uint64_t ms, uint64_t level)
{
    if (ms > 200u || (ms && ms < 10u) || level > 1000u || (level && level < 50u)) return kIOReturnBadArgument;
    if (!nuwa_flash_strobe) return kIOReturnUnsupported;
    const int rc = nuwa_flash_strobe(static_cast<uint32_t>(level / 2u), static_cast<uint32_t>(ms));
    return !rc ? kIOReturnSuccess : rc == -16 ? kIOReturnBusy : rc == -19 ? kIOReturnNotReady : kIOReturnIOError;
}

int applyTorchLevel(uint32_t level)
{
    if (level > 1000u) level = 1000u;
    uint32_t ma = 0u;
    if (level > 0u) {
        ma = (level * 500u + 500u) / 1000u;
        if (ma < 25u) ma = 25u;
        if (ma > 500u) ma = 500u;
    }
    const int rc = nuwa_flash_torch_set ? nuwa_flash_torch_set(ma) : -19;
    native_camera_service[2] = static_cast<int32_t>(level);
    native_camera_service[3] = rc;
    return rc;
}

} // namespace

class AppleH16CamIn : public IOService {
    OSDeclareDefaultStructors(AppleH16CamIn)
public:
    bool startCamera();
    IOReturn setProperties(OSObject *properties) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler) override;
    void noteOpen(int open_rc, int probe_rc, int start_rc, uint32_t probe_err, uint32_t sensor_err);
};

class AppleH16CamInUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleH16CamInUserClient)
    struct Slot {
        uint32_t stream_id;
        uint32_t role;
        int active;
        uint64_t seq;
    };
    IOBufferMemoryDescriptor *ring = nullptr;
    void *ringVA = nullptr;
    uint32_t ringBytes = 0;
    Slot stream = {};

    AppleH16CamIn *providerCam()
    {
        return OSDynamicCast(AppleH16CamIn, getProvider());
    }
    bool ensureRing()
    {
        if (ring && ringVA && ringBytes >= 1024u) return true;
        const uint32_t bytes = qcom_cam_sensor_dma_bytes();
        if (bytes < 1024u) return false;
        IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithOptions(
            kernel_task,
            static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPageable),
            bytes, 4096);
        if (!buf) return false;
        void *va = buf->getBytesNoCopy();
        if (!va) {
            buf->release();
            return false;
        }
        memset(va, 0, bytes);
        ring = buf;
        ringVA = va;
        ringBytes = bytes;
        return true;
    }
    Slot *findSlot(uint32_t stream_id)
    {
        return stream.active && stream.stream_id == stream_id ? &stream : nullptr;
    }
    void note(int open_rc, int probe_rc, int start_rc, uint32_t probe_err, uint32_t sensor_err)
    {
        if (AppleH16CamIn *cam = providerCam()) cam->noteOpen(open_rc, probe_rc, start_rc, probe_err, sensor_err);
        else native_camera_service[1] = open_rc;
        printf("[nuwa-camera] phase2 start rc=%d probe=%d start=%d probe_err=0x%x sensor_err=0x%x\n",
               open_rc, probe_rc, start_rc, probe_err, sensor_err);
        IOLog("[nuwa-camera] phase2 start rc=%d probe=%d start=%d probe_err=0x%x sensor_err=0x%x\n",
              open_rc, probe_rc, start_rc, probe_err, sensor_err);
    }
public:
    bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override
    {
        return IOUserClient::initWithTask(task, security, type, properties);
    }
    bool start(IOService *provider) override
    {
        if (!OSDynamicCast(AppleH16CamIn, provider) || !IOUserClient::start(provider)) return false;
        setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
        return true;
    }
    void stopStreams()
    {
        if (!stream.active) return;
        qcom_camera_stop(stream.role);
        if (AppleH16CamIn *cam = providerCam()) cam->setProperty("NuwaCameraStreaming", kOSBooleanFalse);
        stream = {};
        __atomic_store_n(&captureOwner, nullptr, __ATOMIC_RELEASE);
    }
    IOReturn clientClose() override
    {
        stopStreams();
        terminate();
        return kIOReturnSuccess;
    }
    void free() override
    {
        stopStreams();
        if (ring) {
            ring->release();
            ring = nullptr;
            ringVA = nullptr;
            ringBytes = 0;
        }
        IOUserClient::free();
    }
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override
    {
        if (type != 0u || !memory) return kIOReturnBadArgument;
        if (!ensureRing()) return kIOReturnNoMemory;
        ring->retain();
        *memory = ring;
        if (options) *options = 0;
        return kIOReturnSuccess;
    }
    IOReturn getInfo(NuwaLiveInfo *out)
    {
        if (!out) return kIOReturnBadArgument;
        if (!ensureRing()) {
            native_camera_service[1] = -12;
            printf("[nuwa-camera] phase2 ring alloc failed\n");
            return kIOReturnNoMemory;
        }
        NuwaLiveInfo info;
        memset(&info, 0, sizeof info);
        info.abi_version = NUWA_LIVE_ABI_VERSION;
        info.sensor_count = NUWA_LIVE_MAX_SENSORS;
        for (uint32_t i = 0; i < NUWA_LIVE_MAX_SENSORS; i++) {
            const NuwaLiveSensorDesc *d = nuwa_live_sensor_for_role(static_cast<int>(i));
            if (!d || d->sensor_id == 0u) return kIOReturnIOError;
            info.sensor_ids[i] = d->sensor_id;
        }
        info.max_width = 4096u;
        info.max_height = 2304u;
        info.max_fps = NUWA_LIVE_SENSOR_FPS;
        info.ring_bytes = ringBytes;
        if (!nuwa_live_info_valid(&info)) return kIOReturnIOError;
        memcpy(out, &info, sizeof info);
        return kIOReturnSuccess;
    }
    IOReturn setPower(uint32_t role, uint32_t on)
    {
        if (role >= NUWA_LIVE_MAX_SENSORS) return kIOReturnBadArgument;
        if (on == 0u) {
            if (stream.active && stream.role == role) stopStreams();
            return kIOReturnSuccess;
        }
        const int pr = qcom_camera_probe();
        if (pr != 0) {
            note(pr, pr, pr, 0u, 0u);
            return kIOReturnIOError;
        }
        return kIOReturnSuccess;
    }
    IOReturn configSensor(uint32_t role, uint32_t sensor_id)
    {
        const NuwaLiveSensorDesc *d = nuwa_live_sensor_for_role(static_cast<int>(role));
        if (!d || d->sensor_id != sensor_id) return kIOReturnBadArgument;
        return kIOReturnSuccess;
    }
    IOReturn startStream(const NuwaLiveStreamReq *in, NuwaLiveStreamReq *out)
    {
        if (!in || !out || !nuwa_live_stream_req_valid(in)) return kIOReturnBadArgument;
        const uint32_t role = in->role;
        uint32_t w, h;
        nuwa_live_sensor_dims(static_cast<int>(role), &w, &h);
        if (in->width != w || in->height != h || in->fps != NUWA_LIVE_SENSOR_FPS || in->flags != 0u)
            return kIOReturnBadArgument;
        if (!ensureRing()) return kIOReturnNoMemory;
        if (stream.active) {
            if (!findSlot(in->stream_id) || stream.role != role) return kIOReturnBusy;
            *out = *in;
            return kIOReturnSuccess;
        }
        IOUserClient *expected = nullptr;
        if (!__atomic_compare_exchange_n(&captureOwner, &expected, static_cast<IOUserClient *>(this),
                                         false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return kIOReturnBusy;
        int32_t pr = 0;
        int32_t sr = 0;
        uint32_t pe = 0u;
        uint32_t se = 0u;
        const int rc = qcom_camera_phase2_open(role, &pr, &sr, &pe, &se);
        note(rc, pr, sr, pe, se);
        if (rc != 0) {
            __atomic_store_n(&captureOwner, nullptr, __ATOMIC_RELEASE);
            return kIOReturnIOError;
        }
        stream = {in->stream_id, role, 1, 0u};
        *out = *in;
        return kIOReturnSuccess;
    }
    IOReturn stopStream(uint32_t stream_id)
    {
        if (findSlot(stream_id)) stopStreams();
        return kIOReturnSuccess;
    }
    IOReturn grab(uint32_t stream_id, NuwaLiveFrameDesc *out)
    {
        Slot *slot = findSlot(stream_id);
        if (!slot || !ringVA || ringBytes == 0u || !out) return kIOReturnNotReady;
        uint32_t w = 0u, h = 0u, stride = 0u, bayer = 0u, nbytes = 0u;
        uint64_t seq = slot->seq;
        const int rc = qcom_camera_copy_raw_new(slot->role, static_cast<uint8_t *>(ringVA), ringBytes,
                                            &w, &h, &stride, &bayer, &nbytes, &seq);
        if (rc != 0) return kIOReturnNotReady;
        const uint32_t phase = halBayer(bayer);
        const NuwaLiveSensorDesc *d = nuwa_live_sensor_for_role(static_cast<int>(slot->role));
        if (phase == 0xffffffffu || !d) return kIOReturnNotReady;
        NuwaLiveFrameDesc desc;
        memset(&desc, 0, sizeof desc);
        desc.magic = NUWA_LIVE_FRAME_MAGIC;
        desc.abi_version = NUWA_LIVE_ABI_VERSION;
        desc.role = slot->role;
        desc.sensor_id = d->sensor_id;
        desc.stream_id = stream_id;
        desc.width = w;
        desc.height = h;
        desc.stride = stride;
        desc.dma_offset = 0;
        desc.size = nbytes;
        desc.seq = seq;
        desc.pts_ns = 0;
        desc.pixel_format = NUWA_LIVE_FMT_RAW10;
        desc.bayer_phase = phase;
        uint32_t expectedW, expectedH;
        nuwa_live_sensor_dims(static_cast<int>(slot->role), &expectedW, &expectedH);
        if (!nuwa_live_frame_desc_valid(&desc, ringBytes) || w != expectedW || h != expectedH ||
            seq <= slot->seq) return kIOReturnIOError;
        if (!slot->seq) {
            if (AppleH16CamIn *cam = providerCam()) cam->setProperty("NuwaCameraStreaming", kOSBooleanTrue);
        }
        slot->seq = seq;
        memcpy(out, &desc, sizeof desc);
        return kIOReturnSuccess;
    }
    IOReturn setTorch(uint32_t level)
    {
        const int rc = applyTorchLevel(level);
        if (AppleH16CamIn *cam = providerCam()) {
            const uint32_t shown = level > 1000u ? 1000u : level;
            cam->setProperty("fuxi-torch-level", static_cast<unsigned long long>(shown), 32);
            cam->setProperty("fuxi-torch-available",
                             (nuwa_flash_available && nuwa_flash_available()) ? kOSBooleanTrue : kOSBooleanFalse);
        }
        return (rc == 0) ? kIOReturnSuccess : kIOReturnIOError;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *, OSObject *, void *) override
    {
        if (!args) return kIOReturnBadArgument;
        switch (selector) {
        case NUWA_LIVE_SEL_GET_INFO:
            if (!args->structureOutput || args->structureOutputSize < sizeof(NuwaLiveInfo)) return kIOReturnBadArgument;
            args->structureOutputSize = sizeof(NuwaLiveInfo);
            return getInfo(static_cast<NuwaLiveInfo *>(args->structureOutput));
        case NUWA_LIVE_SEL_SET_POWER:
            if (args->scalarInputCount < 2u) return kIOReturnBadArgument;
            return setPower(static_cast<uint32_t>(args->scalarInput[0]),
                            static_cast<uint32_t>(args->scalarInput[1]));
        case NUWA_LIVE_SEL_CONFIG_SENSOR:
            if (args->scalarInputCount < 2u) return kIOReturnBadArgument;
            return configSensor(static_cast<uint32_t>(args->scalarInput[0]),
                                static_cast<uint32_t>(args->scalarInput[1]));
        case NUWA_LIVE_SEL_START_STREAM: {
            if (!args->structureInput || args->structureInputSize < sizeof(NuwaLiveStreamReq) ||
                !args->structureOutput || args->structureOutputSize < sizeof(NuwaLiveStreamReq)) {
                return kIOReturnBadArgument;
            }
            args->structureOutputSize = sizeof(NuwaLiveStreamReq);
            return startStream(static_cast<const NuwaLiveStreamReq *>(args->structureInput),
                               static_cast<NuwaLiveStreamReq *>(args->structureOutput));
        }
        case NUWA_LIVE_SEL_STOP_STREAM:
            if (args->scalarInputCount < 1u) return kIOReturnBadArgument;
            return stopStream(static_cast<uint32_t>(args->scalarInput[0]));
        case NUWA_LIVE_SEL_GRAB_FRAME:
            if (args->scalarInputCount < 1u || !args->structureOutput ||
                args->structureOutputSize < sizeof(NuwaLiveFrameDesc)) {
                return kIOReturnBadArgument;
            }
            args->structureOutputSize = sizeof(NuwaLiveFrameDesc);
            return grab(static_cast<uint32_t>(args->scalarInput[0]),
                        static_cast<NuwaLiveFrameDesc *>(args->structureOutput));
        case NUWA_LIVE_SEL_RELEASE_FRAME:
            return kIOReturnSuccess;
        case NUWA_LIVE_SEL_TRIGGER_FLASH:
            if (args->scalarInputCount != 2u || !args->scalarInput) return kIOReturnBadArgument;
            return applyFlash(args->scalarInput[0], args->scalarInput[1]);
        case NUWA_LIVE_SEL_SET_TORCH:
            if (args->scalarInputCount < 1u) return kIOReturnBadArgument;
            return setTorch(static_cast<uint32_t>(args->scalarInput[0]));
        default:
            return kIOReturnUnsupported;
        }
    }
};

OSDefineMetaClassAndStructors(AppleH16CamIn, IOService)
OSDefineMetaClassAndStructors(AppleH16CamInUserClient, IOUserClient)

bool AppleH16CamIn::startCamera()
{
    setProperty("NativeSandboxGrantProcess", "cameracaptured,mediaserverd,SpringBoard,backboardd");
    setProperty("NuwaCameraPhase", "2-qcom-camss");
    setProperty("IOUserClientClass", "AppleH16CamInUserClient");
    setProperty("NuwaCameraStreaming", kOSBooleanFalse);
    setProperty("fuxi-flash-available", (nuwa_flash_strobe_available && nuwa_flash_strobe_available()) ? kOSBooleanTrue : kOSBooleanFalse);
    setProperty("fuxi-torch-available", kOSBooleanTrue);
    setProperty("fuxi-torch-level", 0ULL, 32);
    const int pr = qcom_camera_probe();
    setProperty("NuwaCameraProbeRc", static_cast<unsigned long long>(static_cast<uint32_t>(pr)), 32);
    if (pr != 0) native_camera_service[1] = pr;
    printf("[nuwa-camera] phase2 CAMSS probe=%d wide_probe_err=0x%x front_probe_err=0x%x (awaiting UserClient start and first frame)\n",
           pr, static_cast<unsigned>(native_camera_stats[4]), static_cast<unsigned>(native_camera_stats[7]));
    IOLog("[nuwa-camera] phase2 CAMSS probe=%d wide_probe_err=0x%x front_probe_err=0x%x\n",
          pr, static_cast<unsigned>(native_camera_stats[4]), static_cast<unsigned>(native_camera_stats[7]));
    if (IORegistryEntry *armIo = IORegistryEntry::fromPath("/arm-io", gIODTPlane)) {
        const uint32_t one = 1;
        setProperty("camera-front", (void *)&one, sizeof(one));
        setProperty("camera-rear", (void *)&one, sizeof(one));
        setProperty("camera-flash", (void *)&one, sizeof(one));
        setProperty("device_type", (void *)"isp", 4);
        setName("isp", gIODTPlane);
        attachToParent(armIo, gIODTPlane);
        armIo->release();
    }
    registerService();
    return true;
}

void AppleH16CamIn::noteOpen(int open_rc, int probe_rc, int start_rc, uint32_t probe_err, uint32_t sensor_err)
{
    native_camera_service[1] = open_rc;
    setProperty("NuwaCameraOpenRc", static_cast<unsigned long long>(static_cast<uint32_t>(open_rc)), 32);
    setProperty("NuwaCameraStartRc", static_cast<unsigned long long>(static_cast<uint32_t>(start_rc)), 32);
    setProperty("NuwaCameraProbeErr", static_cast<unsigned long long>(probe_err), 32);
    setProperty("NuwaCameraSensorErr", static_cast<unsigned long long>(sensor_err), 32);
    /* Only the first validated GRAB establishes streaming. START is not a frame. */
    (void)probe_rc;
}

IOReturn AppleH16CamIn::setProperties(OSObject *properties)
{
    OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
    if (!dict) return kIOReturnBadArgument;
    if (dict->getObject("fuxi-flash-strobe")) {
        OSNumber *ms = OSDynamicCast(OSNumber, dict->getObject("fuxi-flash-strobe"));
        OSNumber *level = OSDynamicCast(OSNumber, dict->getObject("fuxi-flash-level"));
        if (!ms || !level) return kIOReturnBadArgument;
        setProperty("fuxi-flash-available", (nuwa_flash_strobe_available && nuwa_flash_strobe_available()) ? kOSBooleanTrue : kOSBooleanFalse);
        return applyFlash(ms->unsigned64BitValue(), level->unsigned64BitValue());
    }
    OSNumber *lvl = OSDynamicCast(OSNumber, dict->getObject("fuxi-torch-level"));
    if (!lvl) lvl = OSDynamicCast(OSNumber, dict->getObject("nuwa-torch-level"));
    if (lvl) {
        const uint32_t raw = lvl->unsigned32BitValue();
        const int rc = applyTorchLevel(raw);
        const uint32_t level = raw > 1000u ? 1000u : raw;
        setProperty("fuxi-torch-level", static_cast<unsigned long long>(level), 32);
        setProperty("fuxi-torch-available",
                    (nuwa_flash_available && nuwa_flash_available()) ? kOSBooleanTrue : kOSBooleanFalse);
        return (rc == 0) ? kIOReturnSuccess : kIOReturnIOError;
    }
    return kIOReturnSuccess;
}

IOReturn AppleH16CamIn::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler)
{
    (void)properties;
    if (!handler || type != 0u) return kIOReturnUnsupported;
    AppleH16CamInUserClient *uc = OSTypeAlloc(AppleH16CamInUserClient);
    if (!uc) return kIOReturnNoMemory;
    if (!uc->initWithTask(owningTask, securityID, type, nullptr) || !uc->attach(this) || !uc->start(this)) {
        uc->detach(this);
        uc->release();
        return kIOReturnError;
    }
    *handler = uc;
    return kIOReturnSuccess;
}

extern "C" void nuwa_camera_service_start(void)
{
    AppleH16CamIn *cam = OSTypeAlloc(AppleH16CamIn);
    if (!cam || !cam->init() || !cam->attach(IOService::getPlatform())) {
        if (cam) cam->release();
        native_camera_service[0] = -1;
        IOLog("[nuwa-camera] AppleH16CamIn attach failed\n");
        return;
    }
    if (!cam->start(IOService::getPlatform()) || !cam->startCamera()) {
        native_camera_service[0] = -2;
        cam->detach(IOService::getPlatform());
        cam->release();
        IOLog("[nuwa-camera] AppleH16CamIn start failed\n");
        return;
    }
    native_camera_service[0] = 1;
    cam->release();
    IOLog("[nuwa-camera] AppleH16CamIn service published (phase 2 qcom CAMSS)\n");
}
