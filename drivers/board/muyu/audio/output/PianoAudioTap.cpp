// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (c) 2026 Leo Zhang.
// Adapted for MuyuAudioBackend / MuyuAudioOutput (Xiaomi Pad 7 Pro, muyu).
// The microphone tap (AudioTap.h): the service "piano-mic-tap" (class PianoMicTap, on
// IOResources) and its user client PianoMicTapUserClient, through which the "Mic (noise reduced)"
// AudioServerPlugIn (userland/audio-mic-ns) maps the tap read-only. Published once Mic is
// published in MuyuAudioOutput (zero kernel ABI changes).
//   open     IOServiceOpen type 0, only from a task holding com.apple.private.audio.driver-host;
//            any other caller gets kIOReturnNotPermitted (counted in header->refused). Each open
//            client holds capture up via muyu_audio_tap_client(+1/-1).
//   memory   type PIANO_TAP_MEMORY: the header and the ring, mapped read-only (kIOMapReadOnly).
//   methods  none: the reader needs nothing but the mapping.
// The plug-in names PIANO_TAP_USER_CLIENT in its Info.plist's AudioServerPlugIn_IOKitUserClients,
// and PianoMicTapUserClient is also linked under IOAudio2DeviceUserClient via the existing
// piano_audio_reparent_user_client() helper in PianoAudioDevice.cpp.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSMetaClass.h>
#include "AudioTap.h"

extern "C" int piano_audio_reparent_user_client(const OSMetaClass *meta);  // PianoAudioDevice.cpp
extern "C" void muyu_audio_tap_set_header(PianoTapHeader *header);         // MuyuAudioBackend.cpp
extern "C" int muyu_audio_tap_client(int delta);                           // MuyuAudioBackend.cpp

namespace {
PianoTapHeader *gTapHeader = nullptr;
IOBufferMemoryDescriptor *gTapMemory = nullptr;
bool gTapPublished = false;
}  // namespace

class PianoMicTap : public IOService {
    OSDeclareDefaultStructors(PianoMicTap)
    typedef IOService super;
public:
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) override;
};

class PianoMicTapUserClient : public IOUserClient {
    OSDeclareDefaultStructors(PianoMicTapUserClient)
    typedef IOUserClient super;
    bool counted = false;
public:
    bool start(IOService *provider) override;
    IOReturn clientClose() override;
    void stop(IOService *provider) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
                                 IOMemoryDescriptor **memory) override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *dispatch, OSObject *target,
                            void *reference) override;
    void releaseHold();
};

OSDefineMetaClassAndStructors(PianoMicTap, IOService)
OSDefineMetaClassAndStructors(PianoMicTapUserClient, IOUserClient)

IOReturn PianoMicTap::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                    OSDictionary *properties, IOUserClient **handler)
{
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    if (type != 0) return kIOReturnBadArgument;
    if (!gTapHeader) return kIOReturnNotReady;
    OSObject *entitled = IOUserClient::copyClientEntitlement(owningTask, PIANO_TAP_ENTITLEMENT);
    const bool allowed = entitled == kOSBooleanTrue;
    if (entitled) entitled->release();
    if (!allowed) {
        const uint32_t n = __atomic_add_fetch(&gTapHeader->refused, 1u, __ATOMIC_ACQ_REL);
        if (n <= 8)
            IOLog("PianoMicTap: open refused (no %s), %u so far\n", PIANO_TAP_ENTITLEMENT, n);
        return kIOReturnNotPermitted;
    }
    PianoMicTapUserClient *client = OSTypeAlloc(PianoMicTapUserClient);
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(owningTask, securityID, type, properties)) {
        client->release();
        return kIOReturnBadArgument;
    }
    if (!client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }
    *handler = client;
    return kIOReturnSuccess;
}

bool PianoMicTapUserClient::start(IOService *provider)
{
    if (!OSDynamicCast(PianoMicTap, provider) || !super::start(provider)) return false;
    const int open = muyu_audio_tap_client(1);
    __atomic_store_n(&counted, true, __ATOMIC_RELEASE);
    IOLog("PianoMicTap: open: %d client(s); capture held up\n", open);
    return true;
}

void PianoMicTapUserClient::releaseHold()
{
    if (!__atomic_exchange_n(&counted, false, __ATOMIC_ACQ_REL)) return;
    const int open = muyu_audio_tap_client(-1);
    IOLog("PianoMicTap: close: %d client(s) left\n", open);
}

IOReturn PianoMicTapUserClient::clientClose()
{
    releaseHold();
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}

void PianoMicTapUserClient::stop(IOService *provider)
{
    releaseHold();
    super::stop(provider);
}

IOReturn PianoMicTapUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
                                                    IOMemoryDescriptor **memory)
{
    if (type != PIANO_TAP_MEMORY || !gTapMemory) return kIOReturnBadArgument;
    gTapMemory->retain();
    *memory = gTapMemory;
    *options = kIOMapReadOnly;
    return kIOReturnSuccess;
}

IOReturn PianoMicTapUserClient::externalMethod(uint32_t, IOExternalMethodArguments *,
                                               IOExternalMethodDispatch *, OSObject *, void *)
{
    return kIOReturnUnsupported;
}

static int muyu_audio_tap_publish(void)
{
    if (gTapPublished) return 0;
    IOService *resources = IOService::getResourceService();
    if (!resources) return -1;
    const int linked = piano_audio_reparent_user_client(PianoMicTapUserClient::metaClass);
    IOLog("PianoMicTap: %s %s IOAudio2DeviceUserClient\n", PIANO_TAP_USER_CLIENT,
          linked ? "NOT linked under" : "linked under");
    const IOOptionBits sharedOptions =
        IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryKernelUserShared);
    const vm_size_t bytes = (PIANO_TAP_BYTES + page_size - 1) & ~(vm_size_t)(page_size - 1);
    IOBufferMemoryDescriptor *mem =
        IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, sharedOptions, bytes, page_size);
    if (!mem) return -1;
    auto *header = static_cast<PianoTapHeader *>(mem->getBytesNoCopy());
    if (!header) {
        mem->release();
        return -1;
    }
    bzero(header, bytes);
    audio_tap_init(header);
    PianoMicTap *service = OSTypeAlloc(PianoMicTap);
    if (!service || !service->init()) {
        OSSafeReleaseNULL(service);
        mem->release();
        return -1;
    }
    service->setName(PIANO_TAP_SERVICE);
    service->setProperty("piano-tap-contract",
                         "tap1:s16-48k-layout-1|2|4:ring16384:read-only:entitlement-driver-host");
    service->setProperty("piano-tap-user-client", PIANO_TAP_USER_CLIENT);
    gTapMemory = mem;
    gTapHeader = header;
    muyu_audio_tap_set_header(header);
    if (!service->attach(resources)) {
        muyu_audio_tap_set_header(nullptr);
        gTapHeader = nullptr;
        gTapMemory = nullptr;
        service->release();
        mem->release();
        return -1;
    }
    if (!service->start(resources)) {
        muyu_audio_tap_set_header(nullptr);
        gTapHeader = nullptr;
        gTapMemory = nullptr;
        service->detach(resources);
        service->release();
        mem->release();
        return -1;
    }
    gTapPublished = true;
    service->registerService();
    return 0;
}
