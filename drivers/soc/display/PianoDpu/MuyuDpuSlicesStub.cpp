// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal DpuSlices stub for Xiaomi Pad 7 Pro (muyu, SM8635 cliffs): zero-copy flip + hardware VSync
// operate independently of panel power / refresh-rate / PCC writing slices.
#include <IOKit/IOService.h>
#include <IOKit/IOReturn.h>
#include <libkern/c++/OSSymbol.h>

bool dpuSlicesWanted() { return false; }

void dpuSlicesReadArgs() {}

void dpuSlicesStart(IOService *) {}

bool dpuSlicesPlatformFunction(const OSSymbol *, void *, void *, void *, IOReturn *) { return false; }

void dpuSlicesSleepStatus(bool *started, bool *displayOff, bool *panelManaged, const char **panelState, bool *scanout)
{
  if (started) *started = false;
  if (displayOff) *displayOff = false;
  if (panelManaged) *panelManaged = false;
  if (panelState) *panelState = "unmanaged";
  if (scanout) *scanout = true;
}
