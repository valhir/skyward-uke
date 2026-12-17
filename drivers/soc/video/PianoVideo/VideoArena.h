// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 Leo Zhang. The same V3 bank, with independent backed session pages and invalid guards.
#pragma once
#include "VideoOps.h"
#include "VideoBuffers.h"
#include "VideoSmmu.h"
namespace pianovideo
{
namespace session
{
inline bool buildArena(vsmmu::Tables &t, const Layout &layout, const uint64_t *pages)
{
  const unsigned l3Count = layout.arenaBytes / (2u * 1024u * 1024u);
  const unsigned needL2Hi = (l3Count > 510u) ? 1u : 0u;
  if (!l3Count || t.pageCount < 4u + l3Count + needL2Hi || layout.arenaPages != layout.arenaBytes / 4096u)
    return false;
  uint64_t *l2 = t.cpu + 512;
  const unsigned loCount = needL2Hi ? 510u : l3Count;
  for (unsigned i = 0; i < loCount; ++i)
    l2[((kArenaBase >> 21) & 511u) + i] = vsmmu::tableDesc(t.pagePa(4u + i));
  if (needL2Hi) {
    const unsigned l2HiPage = 4u + l3Count;
    t.cpu[3] = vsmmu::tableDesc(t.pagePa(l2HiPage));
    uint64_t *l2Hi = t.cpu + l2HiPage * 512u;
    for (unsigned i = 510u; i < l3Count; ++i)
      l2Hi[i - 510u] = vsmmu::tableDesc(t.pagePa(4u + i));
  }
  for (unsigned i = 0; i < layout.arenaPages; ++i) {
    if (!layout.mapped(i))
      continue;
    if (!isXnuDramPage(pages[i]))
      return false;
    t.cpu[4u * 512u + i] = vsmmu::pageDesc(pages[i]);
  }
  for (unsigned i = 0; i < layout.arenaPages; ++i)
    if (vsmmu::walk(t, kArenaBase + 4096u * i) != (layout.mapped(i) ? pages[i] : 0))
      return false;
  return vsmmu::walk(t, kArenaBase + layout.arenaBytes) == 0;
}
} // namespace session
} // namespace pianovideo
