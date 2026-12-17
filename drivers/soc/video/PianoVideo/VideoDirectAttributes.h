// SPDX-License-Identifier: BSD-2-Clause-Patent
// Zero-Copy Direct Output Dpba pixel buffer attribute calculation for SM8635 Iris 3.0 linear NV12 / P010.
#pragma once
#include <stdint.h>
#include "VideoBuffers.h"

namespace pianovideo {
namespace direct {

struct PixelBufferAttrs {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pixelFormat = 0x34323076u; // '420v' or 'x420'
  uint32_t bytesPerRowAlignment = 128u;
  uint32_t planeAlignment = 4096u;
  uint32_t extendedPixelsRight = 0;
  uint32_t extendedPixelsBottom = 0;
  uint32_t expectedStride = 0;
  uint32_t expectedUvOffset = 0;
  uint32_t expectedRawBytes = 0;
};

constexpr PixelBufferAttrs attributesFor(uint32_t width, uint32_t height, uint32_t codedW, uint32_t codedH,
                                         unsigned bitDepth)
{
  PixelBufferAttrs a;
  const bool tenBit = (bitDepth == 10u);
  const uint32_t cw = codedW ? codedW : session::alignUp(width, 16u);
  const uint32_t ch = codedH ? codedH : session::alignUp(height, 16u);
  const uint32_t scanlines = tenBit ? session::p010Scanlines(ch) : session::nv12Scanlines(ch);
  a.width = width;
  a.height = height;
  a.pixelFormat = tenBit ? 0x78343230u /* x420 */ : 0x34323076u /* 420v */;
  a.bytesPerRowAlignment = tenBit ? 256u : 128u;
  a.planeAlignment = 4096u;
  a.extendedPixelsRight = (cw > width) ? (cw - width) : 0u;
  a.extendedPixelsBottom = (scanlines > height) ? (scanlines - height) : 0u;
  a.expectedStride = tenBit ? session::p010Stride(cw) : session::nv12Stride(cw);
  a.expectedUvOffset = tenBit ? session::p010UvOffset(cw, ch) : session::nv12UvOffset(cw, ch);
  a.expectedRawBytes = tenBit ? session::p010Bytes(cw, ch) : session::nv12Bytes(cw, ch);
  return a;
}

}  // namespace direct
}  // namespace pianovideo
