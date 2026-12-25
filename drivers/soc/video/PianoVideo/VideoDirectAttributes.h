// SPDX-License-Identifier: BSD-2-Clause-Patent
// Zero-Copy Direct Output Dpba pixel buffer attribute calculation for SM8635 Iris 3.0 linear NV12 / P010,
// including HDR10 PQ / HLG / BT.2020 / Display P3 CICP IOSurfaceProperties passthrough.
#pragma once
#include <stdint.h>
#include "VideoBuffers.h"
#include "VideoColor.h"

namespace pianovideo {
namespace direct {

struct PixelBufferAttrs {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pixelFormat = 0x34323076u; // '420v'/'420f' (8-bit) or 'x420'/'xf20' (10-bit)
  uint32_t bytesPerRowAlignment = 128u;
  uint32_t planeAlignment = 4096u;
  uint32_t extendedPixelsRight = 0;
  uint32_t extendedPixelsBottom = 0;
  uint32_t expectedStride = 0;
  uint32_t expectedUvOffset = 0;
  uint32_t expectedRawBytes = 0;
  const char *ycbcrMatrix = nullptr;
  const char *colorPrimaries = nullptr;
  const char *transferFunction = nullptr;
  bool fullRange = false;
};

constexpr PixelBufferAttrs attributesFor(uint32_t width, uint32_t height, uint32_t codedW, uint32_t codedH,
                                         unsigned bitDepth, const color::Cicp *cicp = nullptr)
{
  PixelBufferAttrs a;
  const bool tenBit = (bitDepth == 10u);
  const uint32_t cw = codedW ? codedW : session::alignUp(width, 16u);
  const uint32_t ch = codedH ? codedH : session::alignUp(height, 16u);
  const uint32_t scanlines = tenBit ? session::p010Scanlines(ch) : session::nv12Scanlines(ch);
  const color::AppleColor ac = (cicp && cicp->valid) ? color::toAppleColor(*cicp) : color::AppleColor{};
  a.width = width;
  a.height = height;
  a.fullRange = ac.fullRange;
  a.pixelFormat = color::applePixelFormat(tenBit, ac.fullRange);
  a.bytesPerRowAlignment = tenBit ? 256u : 128u;
  a.planeAlignment = 4096u;
  a.extendedPixelsRight = (cw > width) ? (cw - width) : 0u;
  a.extendedPixelsBottom = (scanlines > height) ? (scanlines - height) : 0u;
  a.expectedStride = tenBit ? session::p010Stride(cw) : session::nv12Stride(cw);
  a.expectedUvOffset = tenBit ? session::p010UvOffset(cw, ch) : session::nv12UvOffset(cw, ch);
  a.expectedRawBytes = tenBit ? session::p010Bytes(cw, ch) : session::nv12Bytes(cw, ch);
  a.ycbcrMatrix = ac.ycbcrMatrix;
  a.colorPrimaries = ac.colorPrimaries;
  a.transferFunction = ac.transferFunction;
  return a;
}

template <class PlistT>
inline int buildIosurfacePropertiesDict(PlistT &p, const PixelBufferAttrs &a)
{
  int k[3] = {};
  int v[3] = {};
  unsigned n = 0u;
  if (a.ycbcrMatrix) {
    k[n] = p.string("IOSurfaceYCbCrMatrix");
    v[n] = p.string(a.ycbcrMatrix);
    ++n;
  }
  if (a.colorPrimaries) {
    k[n] = p.string("IOSurfaceColorPrimaries");
    v[n] = p.string(a.colorPrimaries);
    ++n;
  }
  if (a.transferFunction) {
    k[n] = p.string("IOSurfaceTransferFunction");
    v[n] = p.string(a.transferFunction);
    ++n;
  }
  return p.dict(n ? k : nullptr, n ? v : nullptr, n);
}

}  // namespace direct
}  // namespace pianovideo
