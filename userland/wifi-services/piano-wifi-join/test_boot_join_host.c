/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host unit tests for BootJoin.h state machine and SET20 receipt parser.
 * Build & run:
 *   clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
 *     test_boot_join_host.c -o test_boot_join_host && ./test_boot_join_host
 */
#include "BootJoin.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { MaxSeq = 64 };

struct fake_ctx {
  int ready_seq[MaxSeq];
  unsigned ready_len;
  unsigned ready_calls;

  uint32_t receipt_seq[MaxSeq];
  unsigned receipt_len;
  unsigned receipt_calls;

  int associate_ret;
  unsigned associate_calls;

  unsigned pause_calls;
};

static int fake_ready(void *p)
{
  struct fake_ctx *c = (struct fake_ctx *)p;
  const unsigned idx = c->ready_calls < c->ready_len ? c->ready_calls : (c->ready_len ? c->ready_len - 1u : 0u);
  ++c->ready_calls;
  return c->ready_len ? c->ready_seq[idx] : 0;
}

static uint32_t fake_receipt(void *p)
{
  struct fake_ctx *c = (struct fake_ctx *)p;
  const unsigned idx = c->receipt_calls < c->receipt_len ? c->receipt_calls : (c->receipt_len ? c->receipt_len - 1u : 0u);
  ++c->receipt_calls;
  return c->receipt_len ? c->receipt_seq[idx] : 0;
}

static int fake_associate(void *p)
{
  struct fake_ctx *c = (struct fake_ctx *)p;
  ++c->associate_calls;
  return c->associate_ret;
}

static void fake_pause(void *p)
{
  struct fake_ctx *c = (struct fake_ctx *)p;
  ++c->pause_calls;
}

static struct piano_boot_join_transport make_transport(struct fake_ctx *c)
{
  struct piano_boot_join_transport t = { c, fake_ready, fake_receipt, fake_associate, fake_pause };
  return t;
}

static void test_null_transport_and_callbacks(void)
{
  struct fake_ctx c = { 0 };
  struct piano_boot_join_transport t = make_transport(&c);
  assert(piano_boot_join(NULL, 5) == PianoBootJoinReadinessTimeout);
  t.ready = NULL;
  assert(piano_boot_join(&t, 5) == PianoBootJoinReadinessTimeout);
  t = make_transport(&c);
  t.receipt = NULL;
  assert(piano_boot_join(&t, 5) == PianoBootJoinReadinessTimeout);
  t = make_transport(&c);
  t.associate = NULL;
  assert(piano_boot_join(&t, 5) == PianoBootJoinReadinessTimeout);
  t = make_transport(&c);
  t.pause = NULL;
  assert(piano_boot_join(&t, 5) == PianoBootJoinReadinessTimeout);
  assert(c.associate_calls == 0);
}

static void test_ready_skip_immediate_and_after_wait(void)
{
  struct fake_ctx c = { .ready_seq = { -1 }, .ready_len = 1, .associate_ret = 1 };
  struct piano_boot_join_transport t = make_transport(&c);
  assert(piano_boot_join(&t, 5) == PianoBootJoinSkipped);
  assert(c.ready_calls == 1 && c.receipt_calls == 0 && c.associate_calls == 0 && c.pause_calls == 0);

  struct fake_ctx c2 = { .ready_seq = { 0, 0, -1 }, .ready_len = 3, .associate_ret = 1 };
  struct piano_boot_join_transport t2 = make_transport(&c2);
  assert(piano_boot_join(&t2, 5) == PianoBootJoinSkipped);
  assert(c2.ready_calls == 3 && c2.pause_calls == 2 && c2.receipt_calls == 0 && c2.associate_calls == 0);
}

static void test_ready_timeout_and_zero_limit(void)
{
  struct fake_ctx c = { .ready_seq = { 0 }, .ready_len = 1, .associate_ret = 1 };
  struct piano_boot_join_transport t = make_transport(&c);
  assert(piano_boot_join(&t, 4) == PianoBootJoinReadinessTimeout);
  assert(c.ready_calls == 4 && c.pause_calls == 4 && c.receipt_calls == 0 && c.associate_calls == 0);

  struct fake_ctx c0 = { .ready_seq = { 1 }, .ready_len = 1, .associate_ret = 1 };
  struct piano_boot_join_transport t0 = make_transport(&c0);
  assert(piano_boot_join(&t0, 0) == PianoBootJoinReadinessTimeout);
  assert(c0.ready_calls == 0 && c0.pause_calls == 0 && c0.receipt_calls == 0 && c0.associate_calls == 0);
}

static void test_associate_single_attempt_no_retry(void)
{
  struct fake_ctx c_fail = {
    .ready_seq = { 0, 1 }, .ready_len = 2,
    .receipt_seq = { 5, 6 }, .receipt_len = 2,
    .associate_ret = 0
  };
  struct piano_boot_join_transport t_fail = make_transport(&c_fail);
  assert(piano_boot_join(&t_fail, 5) == PianoBootJoinAssociateFailed);
  assert(c_fail.ready_calls == 2 && c_fail.pause_calls == 1);
  assert(c_fail.receipt_calls == 1 && c_fail.associate_calls == 1);

  struct fake_ctx c_skip = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { 5, 6 }, .receipt_len = 2,
    .associate_ret = -1
  };
  struct piano_boot_join_transport t_skip = make_transport(&c_skip);
  assert(piano_boot_join(&t_skip, 5) == PianoBootJoinSkipped);
  assert(c_skip.receipt_calls == 1 && c_skip.associate_calls == 1 && c_skip.pause_calls == 0);
}

static void test_set20_unchanged_and_changed_boundaries(void)
{
  /* Unchanged generation returns 3 with single associate(). */
  struct fake_ctx c_same = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { 7 }, .receipt_len = 1,
    .associate_ret = 1
  };
  struct piano_boot_join_transport t_same = make_transport(&c_same);
  assert(piano_boot_join(&t_same, 3) == PianoBootJoinNoSet20Receipt);
  assert(c_same.associate_calls == 1 && c_same.receipt_calls == 1 + PianoBootJoinReceiptPolls);
  assert(c_same.pause_calls == PianoBootJoinReceiptPolls);

  /* Immediate fresh SET20 on first post-poll (0 -> 1). */
  struct fake_ctx c_fast = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { 0, 1 }, .receipt_len = 2,
    .associate_ret = 1
  };
  struct piano_boot_join_transport t_fast = make_transport(&c_fast);
  assert(piano_boot_join(&t_fast, 3) == PianoBootJoinOk);
  assert(c_fast.associate_calls == 1 && c_fast.receipt_calls == 2 && c_fast.pause_calls == 0);

  /* Fresh SET20 on the 30th (last allowed) poll succeeds. */
  struct fake_ctx c_last = { .ready_seq = { 1 }, .ready_len = 1, .associate_ret = 1 };
  c_last.receipt_len = 1 + PianoBootJoinReceiptPolls;
  for (unsigned i = 0; i < PianoBootJoinReceiptPolls; ++i) c_last.receipt_seq[i] = 9;
  c_last.receipt_seq[PianoBootJoinReceiptPolls] = 10;
  struct piano_boot_join_transport t_last = make_transport(&c_last);
  assert(piano_boot_join(&t_last, 3) == PianoBootJoinOk);
  assert(c_last.associate_calls == 1 && c_last.receipt_calls == 1 + PianoBootJoinReceiptPolls);
  assert(c_last.pause_calls == PianoBootJoinReceiptPolls - 1);

  /* Fresh SET20 on the 31st poll is too late -> returns 3. */
  struct fake_ctx c_late = { .ready_seq = { 1 }, .ready_len = 1, .associate_ret = 1 };
  c_late.receipt_len = 2 + PianoBootJoinReceiptPolls;
  for (unsigned i = 0; i <= PianoBootJoinReceiptPolls; ++i) c_late.receipt_seq[i] = 9;
  c_late.receipt_seq[1 + PianoBootJoinReceiptPolls] = 10;
  struct piano_boot_join_transport t_late = make_transport(&c_late);
  assert(piano_boot_join(&t_late, 3) == PianoBootJoinNoSet20Receipt);
  assert(c_late.associate_calls == 1 && c_late.receipt_calls == 1 + PianoBootJoinReceiptPolls);
  assert(c_late.pause_calls == PianoBootJoinReceiptPolls);
}

static void test_set20_zero_invalid_and_uint32_wrap(void)
{
  /* 0 -> 0 must fail with 3 (0 is invalid). */
  struct fake_ctx c_zz = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { 0 }, .receipt_len = 1,
    .associate_ret = 1
  };
  struct piano_boot_join_transport t_zz = make_transport(&c_zz);
  assert(piano_boot_join(&t_zz, 2) == PianoBootJoinNoSet20Receipt);
  assert(c_zz.associate_calls == 1);

  /* 5 -> 0 regression must fail with 3. */
  struct fake_ctx c_reg = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { 5, 0 }, .receipt_len = 2,
    .associate_ret = 1
  };
  struct piano_boot_join_transport t_reg = make_transport(&c_reg);
  assert(piano_boot_join(&t_reg, 2) == PianoBootJoinNoSet20Receipt);
  assert(c_reg.associate_calls == 1);

  /* 5 -> 0 -> 6 ignores transient invalid 0 and succeeds. */
  struct fake_ctx c_rec = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { 5, 0, 6 }, .receipt_len = 3,
    .associate_ret = 1
  };
  struct piano_boot_join_transport t_rec = make_transport(&c_rec);
  assert(piano_boot_join(&t_rec, 2) == PianoBootJoinOk);
  assert(c_rec.associate_calls == 1 && c_rec.receipt_calls == 3 && c_rec.pause_calls == 1);

  /* uint32_t wrap UINT32_MAX -> 0 is invalid (returns 3). */
  struct fake_ctx c_wrap0 = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { UINT32_MAX, 0 }, .receipt_len = 2,
    .associate_ret = 1
  };
  struct piano_boot_join_transport t_wrap0 = make_transport(&c_wrap0);
  assert(piano_boot_join(&t_wrap0, 2) == PianoBootJoinNoSet20Receipt);
  assert(c_wrap0.associate_calls == 1);

  /* uint32_t wrap UINT32_MAX -> 1 succeeds (mirrors ++gProfileGeneration). */
  struct fake_ctx c_wrap1 = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { UINT32_MAX, 1 }, .receipt_len = 2,
    .associate_ret = 1
  };
  struct piano_boot_join_transport t_wrap1 = make_transport(&c_wrap1);
  assert(piano_boot_join(&t_wrap1, 2) == PianoBootJoinOk);
  assert(c_wrap1.associate_calls == 1 && c_wrap1.receipt_calls == 2);

  /* uint32_t wrap UINT32_MAX -> 0 -> 1 skips 0 and accepts 1. */
  struct fake_ctx c_wrap01 = {
    .ready_seq = { 1 }, .ready_len = 1,
    .receipt_seq = { UINT32_MAX, 0, 1 }, .receipt_len = 3,
    .associate_ret = 1
  };
  struct piano_boot_join_transport t_wrap01 = make_transport(&c_wrap01);
  assert(piano_boot_join(&t_wrap01, 2) == PianoBootJoinOk);
  assert(c_wrap01.associate_calls == 1 && c_wrap01.receipt_calls == 3 && c_wrap01.pause_calls == 1);
}

static void test_set20_receipt_parser(void)
{
  /* Exact format produced by PianoWifi.cpp:4935-4939. */
  assert(piano_boot_join_parse_set20_line(
             "set (generation 42): a network name of 8 byte(s), WPA2-PSK with a passphrase, "
             "the access point not given, the station's address not given, source apple-set20") == 42u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 4294967295): a network name of 4 byte(s), open, "
             "the access point given, the station's address not given, source apple-set20") == UINT32_MAX);

  /* Rejected cases: NULL, unset, non-SET20 source, zero, negative, overflow, spoofing. */
  assert(piano_boot_join_parse_set20_line(NULL) == 0u);
  assert(piano_boot_join_parse_set20_line("") == 0u);
  assert(piano_boot_join_parse_set20_line("not set") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 0): a network name of 4 byte(s), open, "
             "the access point not given, the station's address not given, source apple-set20") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation -1): a network name of 4 byte(s), open, "
             "the access point not given, the station's address not given, source apple-set20") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 4294967296): a network name of 4 byte(s), open, "
             "the access point not given, the station's address not given, source apple-set20") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 12abc): a network name of 4 byte(s), open, "
             "the access point not given, the station's address not given, source apple-set20") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 12): a network name of 4 byte(s), open, "
             "the access point not given, the station's address not given, source file") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 12): a network name of 4 byte(s), open, "
             "the access point not given, the station's address not given, source sysctl") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 12): a network name of 4 byte(s), open, "
             "the access point not given, the station's address not given, source apple-set20-fake") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 012): a network name of 4 byte(s), open, "
             "the access point not given, the station's address not given, source apple-set20") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 12)bogus, source apple-set20") == 0u);
  assert(piano_boot_join_parse_set20_line(
             "set (generation 12): bogus, source apple-set20\n") == 0u);
}

int main(void)
{
  test_null_transport_and_callbacks();
  test_ready_skip_immediate_and_after_wait();
  test_ready_timeout_and_zero_limit();
  test_associate_single_attempt_no_retry();
  test_set20_unchanged_and_changed_boundaries();
  test_set20_zero_invalid_and_uint32_wrap();
  test_set20_receipt_parser();
  puts("test_boot_join_host: all checks passed");
  return 0;
}
