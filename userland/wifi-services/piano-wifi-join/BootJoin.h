/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Adapted from UniXNU/onepluspad-2pro-macos BootJoin.h (Copyright (c) 2026, Leo Zhang).
 * One boot transaction. Transport readiness may repeat; an association never does.
 * Status: OFFLINE DRAFT — host-tested only; NOT wired into image/ or verified on hardware.
 */
#pragma once
#include <stdint.h>
#include <string.h>

struct piano_boot_join_transport {
  void *context;
  int (*ready)(void *);
  uint32_t (*receipt)(void *);
  int (*associate)(void *);
  void (*pause)(void *);
};

enum {
  PianoBootJoinOk = 0,
  PianoBootJoinReadinessTimeout = 1,
  PianoBootJoinAssociateFailed = 2,
  PianoBootJoinNoSet20Receipt = 3,
  PianoBootJoinSkipped = 4,
  PianoBootJoinReceiptPolls = 30
};

/* Parse a machdep.piano_wifi_join status line produced by PianoWifi.cpp:4935-4939:
 *   "set (generation %u): ..., source apple-set20"
 * Returns a non-zero generation only when source is literally "apple-set20" and
 * the decimal generation fits in 1..UINT32_MAX; returns 0 otherwise.
 */
static inline uint32_t piano_boot_join_parse_set20_line(const char *line)
{
  static const char prefix[] = "set (generation ";
  static const char source_tag[] = ", source apple-set20";
  const size_t prefix_len = sizeof(prefix) - 1u;
  const size_t tag_len = sizeof(source_tag) - 1u;
  if (!line || strncmp(line, prefix, prefix_len) != 0) return 0;

  const char *p = line + prefix_len;
  if (*p < '1' || *p > '9') return 0;
  uint64_t gen = 0;
  while (*p >= '0' && *p <= '9') {
    gen = gen * 10u + (uint64_t)(*p - '0');
    if (gen > UINT32_MAX) return 0;
    ++p;
  }
  if (*p != ')' || p[1] != ':' || p[2] != ' ' || gen == 0) return 0;

  const char *tag = strstr(p + 3, source_tag);
  if (!tag || tag[tag_len] != '\0') return 0;
  return (uint32_t)gen;
}

/* Execute one boot join attempt:
 *   - poll ready() up to `limit` times; negative skips (4), zero times out (1).
 *   - snapshot `before = receipt()` and call associate() exactly ONCE.
 *   - negative associate() skips (4); zero returns failure (2) without retry.
 *   - require a non-zero SET20 receipt different from `before` within 30 polls;
 *     otherwise return 3. Zero is always invalid (including after uint32 wrap).
 */
static inline int piano_boot_join(struct piano_boot_join_transport *t, unsigned limit)
{
  if (!t || !t->ready || !t->receipt || !t->associate || !t->pause) {
    return PianoBootJoinReadinessTimeout;
  }
  int ready = 0;
  for (unsigned n = 0; n < limit; ++n) {
    ready = t->ready(t->context);
    if (ready) break;
    t->pause(t->context);
  }
  if (ready < 0) return PianoBootJoinSkipped;
  if (!ready) return PianoBootJoinReadinessTimeout;
  const uint32_t before = t->receipt(t->context);
  const int joined = t->associate(t->context);
  if (joined < 0) return PianoBootJoinSkipped;
  if (!joined) return PianoBootJoinAssociateFailed;
  /* A successful Apple API return alone is insufficient: require a new SET20. */
  for (unsigned n = 0; n < PianoBootJoinReceiptPolls; ++n) {
    const uint32_t after = t->receipt(t->context);
    if (after && after != before) return PianoBootJoinOk;
    t->pause(t->context);
  }
  return PianoBootJoinNoSet20Receipt;
}
