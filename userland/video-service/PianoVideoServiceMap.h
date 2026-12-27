// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clean-room mapping from CoreMedia video codec FourCCs to PianoVideo's
// paravirtualized decoder IDs advertised by PianoVideoVTHost.cpp /
// PianoVideoVTEnc.h (buildDecoderInventory).
#pragma once

#include <stdint.h>

namespace pianovideo {
namespace videoservice {

constexpr uint32_t fourcc(const char (&s)[5])
{
    return (uint32_t(uint8_t(s[0])) << 24) |
           (uint32_t(uint8_t(s[1])) << 16) |
           (uint32_t(uint8_t(s[2])) << 8) |
           uint32_t(uint8_t(s[3]));
}

constexpr const char *kDecoderIdAvc  = "com.unixnu.pianovideo.decoder.avc";
constexpr const char *kDecoderIdHevc = "com.unixnu.pianovideo.decoder.hevc";
constexpr const char *kDecoderIdVp9  = "com.unixnu.pianovideo.decoder.vp9";
constexpr const char *kDecoderIdAv1  = "com.unixnu.pianovideo.decoder.av1";

constexpr const char *kParavirtPrefix = "paravirtualized:";

// Strict FourCC lookup: returns nullptr for unsupported codecs rather than
// falling back to AVC.
constexpr const char *vtIdForCodecType(uint32_t codecType)
{
    switch (codecType) {
    case fourcc("avc1"):
        return kDecoderIdAvc;
    case fourcc("hvc1"):
    case fourcc("hev1"):
        return kDecoderIdHevc;
    case fourcc("vp09"):
        return kDecoderIdVp9;
    case fourcc("av01"):
        return kDecoderIdAv1;
    default:
        return nullptr;
    }
}

// Host inventory rating advertised by PianoVideoVTEnc.h::buildDecoderInventory.
// The plug-in advertises a lower rating so in-process clients keep decoding
// directly through AppleVideoToolboxParavirtualizationDriver.
constexpr int kHostDecoderRating = 400;
constexpr int kServiceDecoderRating = 300;

} // namespace videoservice
} // namespace pianovideo
