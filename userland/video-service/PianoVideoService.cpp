// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room CoreMedia .videodecoder factory enabling sandboxed
// VTDecoderXPCService clients (Safari, WebKit, QuickTime, Photos, TV, etc.) to
// route hardware decode requests through PianoVideo's paravirtualized decoder
// entries.
//
// VideoToolbox skips in-process-only paravirtualized decoders inside
// VTDecoderXPCService unless a decoder specification explicitly names one via
// kVTVideoDecoderSpecification_DecoderID = "paravirtualized:<vtId>".
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CMFormatDescription.h>
#include <VideoToolbox/VTErrors.h>

#include "PianoVideoServiceMap.h"

typedef CFTypeRef VTVideoDecoderRef;

extern "C" {

extern const CFStringRef kVTVideoDecoderSpecification_DecoderID;

OSStatus VTSelectAndCreateVideoDecoderInstance(CMVideoCodecType codecType,
                                               CFAllocatorRef allocator,
                                               CFDictionaryRef specification,
                                               VTVideoDecoderRef *decoderOut);

// CMFactoryFunction referenced by every CMClassImplementations entry in
// PianoVideoService.bundle/Contents/Info.plist.
OSStatus PianoVideoServiceCreateInstance(CMVideoCodecType codecType,
                                         CFAllocatorRef allocator,
                                         VTVideoDecoderRef *decoderOut)
{
    if (!decoderOut) {
        return kVTParameterErr;
    }

    const char *vtId = pianovideo::videoservice::vtIdForCodecType(static_cast<uint32_t>(codecType));
    if (!vtId) {
        return kVTCouldNotFindVideoDecoderErr;
    }

    CFStringRef decoderId = CFStringCreateWithFormat(
        allocator,
        nullptr,
        CFSTR("paravirtualized:%s"),
        vtId);
    if (!decoderId) {
        return kVTAllocationFailedErr;
    }

    const void *keys[1] = { kVTVideoDecoderSpecification_DecoderID };
    const void *values[1] = { decoderId };
    CFDictionaryRef specification = CFDictionaryCreate(
        allocator,
        keys,
        values,
        1,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFRelease(decoderId);
    if (!specification) {
        return kVTAllocationFailedErr;
    }

    const OSStatus status = VTSelectAndCreateVideoDecoderInstance(
        codecType,
        allocator,
        specification,
        decoderOut);
    CFRelease(specification);
    return status;
}

} // extern "C"
