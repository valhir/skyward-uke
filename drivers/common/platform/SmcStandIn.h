// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure freestanding AppleSMC MSHP=1 key protocol codec (type-1 AppleSMCClient subset).
// Clean-room reference: mccding/UniXNU-xiaomipad6spro patches/board/03-smc-standin.patch.
// Note: ARMPlatformStandIn already stands in for com.apple.driver.AppleSMC; wiring an IOService
// publisher requires adding a caller in tools/build-support/drivers.py (opt-in smc-standin=1).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace muyu_smc {

constexpr size_t kSmcKeyAt = 0x00;
constexpr size_t kSmcDataSizeAt = 0x1c;
constexpr size_t kSmcDataTypeAt = 0x20;
constexpr size_t kSmcDataAttrAt = 0x24;
constexpr size_t kSmcResultAt = 0x28;
constexpr size_t kSmcStatusAt = 0x29;
constexpr size_t kSmcCommandAt = 0x2a;
constexpr size_t kSmcBytesAt = 0x30;
constexpr size_t kSmcMinBytes = kSmcBytesAt + 1u;
constexpr size_t kSmcMaxBytes = 0x200u;

constexpr uint8_t kSmcCmdRead = 5u;
constexpr uint8_t kSmcCmdKeyInfo = 9u;
constexpr uint8_t kSmcSuccess = 0x00u;
constexpr uint8_t kSmcKeyNotFound = 0x84u;

constexpr uint32_t kSmcSelOpen = 0u;
constexpr uint32_t kSmcSelClose = 1u;
constexpr uint32_t kSmcSelCall = 2u;

constexpr uint32_t kSmcKeyMshp = 0x4d534850u;  // 'MSHP' (HighPowerMode supported)
constexpr uint32_t kSmcTypeUi8 = 0x75693820u;  // 'ui8 '
constexpr uint8_t kSmcAttrRead = 0x80u;

inline uint32_t getLe32(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline void putLe32(uint8_t *p, uint32_t v)
{
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

// Handles an AppleSMC type-1 client request buffer in place. Returns false on malformed sizes.
inline bool handleSmcKeyCall(const uint8_t *inBuf, size_t inBytes, uint8_t *outBuf, size_t outBytes,
                             bool mshpEnabled = true)
{
    if (!inBuf || !outBuf || inBytes < kSmcMinBytes || inBytes > kSmcMaxBytes ||
        outBytes < kSmcMinBytes || outBytes > kSmcMaxBytes) {
        return false;
    }
    const size_t copyLen = inBytes < outBytes ? inBytes : outBytes;
    for (size_t i = 0; i < copyLen; ++i) outBuf[i] = inBuf[i];
    for (size_t i = copyLen; i < outBytes; ++i) outBuf[i] = 0;
    const uint32_t key = getLe32(outBuf + kSmcKeyAt);
    const uint8_t cmd = outBuf[kSmcCommandAt];
    for (size_t i = kSmcBytesAt; i < outBytes; ++i) outBuf[i] = 0;
    outBuf[kSmcStatusAt] = 0;
    if (mshpEnabled && key == kSmcKeyMshp && (cmd == kSmcCmdKeyInfo || cmd == kSmcCmdRead)) {
        putLe32(outBuf + kSmcDataTypeAt, kSmcTypeUi8);
        outBuf[kSmcDataAttrAt] = kSmcAttrRead;
        putLe32(outBuf + kSmcDataSizeAt, 1u);
        if (cmd == kSmcCmdRead) outBuf[kSmcBytesAt] = 1u;
        outBuf[kSmcResultAt] = kSmcSuccess;
    } else {
        putLe32(outBuf + kSmcDataSizeAt, 0u);
        putLe32(outBuf + kSmcDataTypeAt, 0u);
        outBuf[kSmcDataAttrAt] = 0u;
        outBuf[kSmcResultAt] = kSmcKeyNotFound;
    }
    return true;
}

// Refuse AppleSMC stand-in when ADT /product already declares usb-c-smc-pwr.
inline bool shouldSkipSmcStandIn(bool hasUsbCSmcPwrProp)
{
    return hasUsbCSmcPwrProp;
}

}  // namespace muyu_smc
