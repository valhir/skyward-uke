// SPDX-License-Identifier: BSD-2-Clause-Patent
// GopLayerRoles.h: IOMFB swap slots -> composition roles (layer 0 the desktop, layer 1 the cursor). Portable (gop_host.cpp).
//
// QuartzCore 27.3 (CA::WindowServer::AppleDisplay::update_display_limits) reads IOMFBNumLayers.MaxNumLayers as "> 1"
// to enable cursor layer detachment onto its own swap slot. When MaxNumLayers == 2, CA can also place desktops or
// other layers on non-zero slots; LayerRoles maps swap slots dynamically back to logical layer 0 (desktop) and
// layer 1 (cursor), while slots 2..3 pass through for lifetime tracking without silent mis-composition.
#pragma once
#include <stdint.h>
#include "GopCompose.h"

namespace gopcompose {

enum class SlotKind : uint8_t { none = 0, base = 1, cursor = 2, other = 3 };

inline SlotKind slotKind(unsigned slot, uint32_t format, uint64_t width, uint64_t height, uint64_t panelWidth,
                         uint64_t panelHeight)
{
  (void)slot;
  const bool rgb = baseFormat(format) || format == kFormatBGRALossless;
  if (rgb && width == panelWidth && height == panelHeight)
    return SlotKind::base;
  if ((format == kFormatBGRA || format == kFormatBGRALossless) && width > 0 && height > 0 && width <= 512 &&
      height <= 512)
    return SlotKind::cursor;
  // Scaled HiDPI desktops (e.g. 2844x1898 -> 3200x2136) do not equal native panel dimensions;
  // treat them as SlotKind::base so LayerRoles does not clear layer 0 to nullptr and freeze scanout.
  if (rgb && width > 0 && height > 0 && (width > 512 || height > 512) && width <= 8192 && height <= 8192)
    return SlotKind::base;
  return SlotKind::other;
}

inline unsigned cursorKindSlot(const SlotKind kinds[kLayers])
{
  unsigned pick = kLayers;
  for (unsigned i = 0; i < kLayers; ++i)
    if (kinds[i] == SlotKind::cursor)
      pick = i;  // CA's later slot is the upper glyph when more than one is present
  return pick;
}

inline uint32_t roleReadySlots(uint32_t ready, unsigned baseSlot, unsigned cursorSlot = 1)
{
  return (baseSlot < kLayers ? (ready >> baseSlot & 1u) : 0u) |
         (cursorSlot < kLayers ? ((ready >> cursorSlot & 1u) << 1) : 0u);
}

struct LayerRoles {
  static constexpr unsigned kNoSlot = kLayers;
  static constexpr uint8_t kReady = 0x80;
  SlotKind kind[kLayers] = {};
  uint8_t baseSlot = 0;

  SlotKind role(unsigned slot) const { return SlotKind(uint8_t(kind[slot]) & ~kReady); }

  unsigned cursorSlot() const
  {
    unsigned pick = kNoSlot;
    for (unsigned i = 0; i < kLayers; ++i)
      if (role(i) == SlotKind::cursor)
        pick = i;
    return pick;
  }

  uint32_t readyRoles() const
  {
    uint32_t ready = 0;
    for (unsigned i = 0; i < kLayers; ++i)
      if (uint8_t(kind[i]) & kReady)
        ready |= 1u << i;
    return roleReadySlots(ready, baseSlot, cursorSlot());
  }

  // `in`: raw IOMFB swap. `kinds`: classification of each changed slot.
  // `retained`: current Pipeline::layers (slot 2 retains a second pending low-slot desktop behind active base).
  SwapLayers resolve(const SwapLayers &in, const SlotKind kinds[kLayers], const LayerState *retained = nullptr,
                     uint32_t ready = 0)
  {
    const unsigned previousCursor = cursorSlot();
    for (unsigned i = 0; i < kLayers; ++i) {
      if (in.mask >> i & 1)
        kind[i] = in.surface[i] ? kinds[i] : SlotKind::none;
      if ((ready >> i & 1) && role(i) != SlotKind::none)
        kind[i] = SlotKind(uint8_t(kind[i]) | kReady);
    }
    SwapLayers out;
    out.cursor = in.cursor;
    unsigned pick = kNoSlot;
    if (baseSlot < kLayers && role(baseSlot) == SlotKind::base)
      pick = baseSlot;  // a second desktop stays pending until the active base's slot clears
    else
      for (unsigned i = 0; i < kLayers && pick == kNoSlot; ++i)
        if (role(i) == SlotKind::base)
          pick = i;
    if (pick != kNoSlot) {
      const bool moved = pick != baseSlot;
      const void *surface = nullptr;
      if (in.mask >> pick & 1)
        surface = in.surface[pick];
      else if (moved && retained)
        surface = pick < 2 ? retained->surface[2] : retained->surface[pick];
      if (surface && (moved || (in.mask >> pick & 1))) {
        out.mask |= 1;
        out.surface[0] = surface;
        if (pick == 0 && (in.mask & 1)) {
          out.geometry = in.geometry;
          out.dirty = in.dirty;
        }
        // else: promoted/pending frame has no slot-0 damage or scaler geometry: compose whole.
      }
      baseSlot = uint8_t(pick);
    } else if (in.mask >> baseSlot & 1) {  // active desktop slot cleared and no other slot holds a desktop: layer 0 off
      out.mask |= 1;
      baseSlot = 0;
    }
    const unsigned cursor = cursorSlot();
    if (cursor != previousCursor || (cursor != kNoSlot && (in.mask >> cursor & 1))) {
      out.mask |= 2;
      if (cursor != kNoSlot) {
        out.surface[1] = in.surface[cursor];
        if (cursor != 1 && (in.geometryMask >> cursor & 1)) {
          out.cursor.source = in.source[cursor];
          out.cursor.destination = in.destination[cursor];
        }
      }
    }
    for (unsigned i = 2; i < kLayers; ++i)
      if (in.mask >> i & 1) {
        out.mask |= 1u << i;
        out.surface[i] = in.surface[i];
      }
    // Retain a second low-slot desktop in unused role-2 so clears of active slot promote cleanly even if unchanged.
    if (role(2) == SlotKind::none)
      for (unsigned i = 0; i < 2; ++i)
        if (in.mask >> i & 1) {
          out.mask |= 4;
          out.surface[2] = role(i) == SlotKind::base ? in.surface[i] : nullptr;
        }
    return out;
  }
};

static_assert(sizeof(LayerRoles) == 5 && alignof(LayerRoles) == 1, "LayerRoles must stay byte-packed");

}  // namespace gopcompose
