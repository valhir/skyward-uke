// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 xiaomipad7pro-macos contributors.
//
// Host ASan+UBSan unit tests for MuyuSensors (DTB constants, QRTR v1 codec,
// QMI TLV parsing, Protobuf wire helpers, integer orientation hysteresis,
// ALS curve + hysteresis + fault latch, fail-closed guard, and zero-poll
// kern.unixnu_als_diag formatter).
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "SensorsBoardMuyu.h"
#include "SensorsCore.h"

static int gFailures = 0;
#define CHECK(expr)                                                                 \
  do {                                                                              \
    if (!(expr)) {                                                                  \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);               \
      ++gFailures;                                                                  \
    }                                                                               \
  } while (0)

static void testDtbConstants() {
  CHECK(MUYU_ADSP_PAS_BASE == 0x03000000ULL);
  CHECK(MUYU_ADSPSLPI_MEM_PHYS == 0x9d400000ULL);
  CHECK(MUYU_ADSPSLPI_MEM_SIZE == 0x04500000ULL);
  CHECK(MUYU_Q6_ADSP_DTB_PHYS == 0xa1900000ULL);
  CHECK(MUYU_CMD_DB_PHYS == 0x81c60000ULL);
  CHECK(MUYU_SMEM_PHYS == 0x81d00000ULL);
  CHECK(MUYU_IPCC_BASE == 0x00406000ULL);
  CHECK(MUYU_IPCC_CLIENT_ADSP == 3u);
  CHECK(MUYU_IPCC_CLIENT_SLPI == 4u);
  CHECK(MUYU_SENSORS_PD_TYPE == 2u);
  CHECK(MUYU_SENSORS_SMMU_SID_A == 0x1005u);
  CHECK(MUYU_SENSORS_SMMU_SID_B == 0x1045u);
  CHECK(MUYU_QMI_SVC_SNS_CLIENT == 0x0190u);
  CHECK(MUYU_QMI_SVC_TFTP_RFS == 0x1000u);
}

static void wrLe32(uint8_t *p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

static void testQrtr() {
  MuyuQrtrState st;
  muyu_qrtr_init(&st, MUYU_QRTR_NODE_LOCAL);

  uint8_t pkt[128] = {};
  uint32_t n = muyu_qrtr_build_hello(pkt, sizeof(pkt), 2u);
  CHECK(n == MUYU_QRTR_HDR_BYTES + MUYU_QRTR_CTRL_BYTES);

  MuyuQrtrRx rx;
  CHECK(muyu_qrtr_ingest(&st, pkt, n, &rx) == 0);
  CHECK(st.hello_rx == 1u && st.remote_node == 2u && rx.need_hello_reply == 1u);

  // Announce SNS_CLIENT (400) via NEW_SERVER
  uint8_t ns[MUYU_QRTR_HDR_BYTES + MUYU_QRTR_CTRL_BYTES] = {};
  wrLe32(ns + 0, MUYU_QRTR_VERSION_1);
  wrLe32(ns + 4, MUYU_QRTR_NEW_SERVER);
  wrLe32(ns + 8, 2u);
  wrLe32(ns + 12, MUYU_QRTR_PORT_CTRL);
  wrLe32(ns + 20, MUYU_QRTR_CTRL_BYTES);
  wrLe32(ns + 24, MUYU_QRTR_NODE_BCAST);
  wrLe32(ns + 28, MUYU_QRTR_PORT_CTRL);
  wrLe32(ns + 32, MUYU_QRTR_NEW_SERVER);
  wrLe32(ns + 36, MUYU_QMI_SVC_SNS_CLIENT);
  wrLe32(ns + 40, 1u);
  wrLe32(ns + 44, 2u);
  wrLe32(ns + 48, 0x1234u);
  CHECK(muyu_qrtr_ingest(&st, ns, sizeof(ns), &rx) == 0);
  const MuyuQrtrService *svc = muyu_qrtr_find_server(&st, MUYU_QMI_SVC_SNS_CLIENT);
  CHECK(svc != nullptr && svc->node == 2u && svc->port == 0x1234u);

  // Data packet with confirm_rx=1 requests RESUME_TX
  const uint8_t payload[5] = {1, 2, 3, 4, 5};
  n = muyu_qrtr_build_data(pkt, sizeof(pkt), 2u, 0x1234u, 1u, 0x4001u, 1u, payload, sizeof(payload));
  CHECK(n == MUYU_QRTR_HDR_BYTES + 8u); // padded to 4-byte boundary
  CHECK(muyu_qrtr_ingest(&st, pkt, n, &rx) == 0);
  CHECK(rx.need_resume_tx == 1u && rx.payload_len == 5u && memcmp(rx.payload, payload, 5) == 0);

  // RESUME_TX packet builds cleanly
  CHECK(muyu_qrtr_build_resume_tx(pkt, sizeof(pkt), 1u, 2u, 2u, 0x1234u) ==
        MUYU_QRTR_HDR_BYTES + MUYU_QRTR_CTRL_BYTES);

  // Null out pointer guard
  CHECK(muyu_qrtr_build_data(nullptr, 64u, 1u, 1u, 2u, 2u, 0u, payload, 5u) == 0u);

  // Malformed short packet & wrong version rejected
  CHECK(muyu_qrtr_ingest(&st, pkt, 10u, &rx) != 0);
  pkt[0] = 99u;
  CHECK(muyu_qrtr_ingest(&st, pkt, MUYU_QRTR_HDR_BYTES, &rx) != 0);
  CHECK(st.rx_bad == 2u);
}

static void testQmiAndProtobuf() {
  uint8_t msg[32] = {};
  const uint32_t hdr = muyu_qmi_build_hdr(msg, sizeof(msg), MUYU_QMI_REQ, 7u, MUYU_QMI_SNS_CLIENT_REQ, 6u);
  CHECK(hdr == MUYU_QMI_HDR_BYTES);
  msg[7] = 0x01; // TLV type 1
  msg[8] = 0x03; msg[9] = 0x00; // len 3
  msg[10] = 'a'; msg[11] = 'b'; msg[12] = 'c';

  MuyuQmiMsg q;
  CHECK(muyu_qmi_parse(msg, hdr + 6u, &q) == 0);
  CHECK(q.type == MUYU_QMI_REQ && q.txn == 7u && q.msg_id == MUYU_QMI_SNS_CLIENT_REQ);
  uint32_t tlvLen = 0;
  const uint8_t *tlv = muyu_qmi_find_tlv(&q, 0x01, &tlvLen);
  CHECK(tlv != nullptr && tlvLen == 3u && memcmp(tlv, "abc", 3) == 0);
  CHECK(muyu_qmi_find_tlv(&q, 0x99, &tlvLen) == nullptr);

  // Protobuf round-trip
  uint8_t pb[64] = {};
  MuyuPbWriter w = {pb, sizeof(pb), 0, 0};
  const uint8_t inner[3] = {0x11, 0x22, 0x33};
  muyu_pb_write_bytes(&w, 1u, inner, sizeof(inner));
  muyu_pb_write_tag(&w, 2u, 0u);
  muyu_pb_write_varint(&w, 300u);
  CHECK(!w.overflow);

  MuyuPbReader r = {pb, w.pos, 0};
  uint32_t f = 0, wt = 0, blen = 0;
  const uint8_t *bp = nullptr;
  CHECK(muyu_pb_read_tag(&r, &f, &wt) == 0 && f == 1u && wt == 2u);
  CHECK(muyu_pb_read_bytes(&r, &bp, &blen) == 0 && blen == 3u && memcmp(bp, inner, 3) == 0);
  CHECK(muyu_pb_read_tag(&r, &f, &wt) == 0 && f == 2u && wt == 0u);
  uint64_t v = 0;
  CHECK(muyu_pb_read_varint(&r, &v) == 0 && v == 300u);
}

static void testOrientAndAlsAndGuard() {
  MuyuOrientFilter of;
  muyu_orient_init(&of, 300u);
  CHECK(of.current == MUYU_ORIENT_NONE);
  // First sample starts dwell, does not flip immediately
  CHECK(!muyu_orient_update(&of, 0, 980, 100, 1000u, 0));
  CHECK(!muyu_orient_update(&of, 0, 980, 100, 1200u, 0));
  CHECK(muyu_orient_update(&of, 0, 980, 100, 1300u, 0));
  CHECK(of.current == MUYU_ORIENT_TOP);

  // Rotate to RIGHT-UP (ax=+980)
  CHECK(!muyu_orient_update(&of, 980, 0, 50, 2000u, 0));
  CHECK(muyu_orient_update(&of, 980, 0, 50, 2350u, 0));
  CHECK(of.current == MUYU_ORIENT_RIGHT);

  // Flat pose
  CHECK(!muyu_orient_update(&of, 50, 50, 990, 3000u, 0));
  CHECK(muyu_orient_update(&of, 50, 50, 990, 3350u, 0));
  CHECK(of.current == MUYU_ORIENT_FLAT);

  // Keyboard cover locks to TOP immediately
  CHECK(muyu_orient_update(&of, 980, 0, 0, 4000u, 1));
  CHECK(of.current == MUYU_ORIENT_TOP && of.cover_locked == 1u);

  // INT32_MIN regression test (must not trigger UBSan signed integer overflow)
  muyu_orient_init(&of, 0u);
  CHECK(!muyu_orient_update(&of, 0, INT32_MIN, 0, 1000u, 0));
  CHECK(muyu_orient_update(&of, 0, INT32_MIN, 0, 1000u, 0));
  CHECK(of.current == MUYU_ORIENT_BOTTOM);
  CHECK(!muyu_orient_update(&of, INT32_MIN, 0, 0, 2000u, 0));
  CHECK(muyu_orient_update(&of, INT32_MIN, 0, 0, 2000u, 0));
  CHECK(of.current == MUYU_ORIENT_LEFT);
  CHECK(!muyu_orient_update(&of, 0, 0, INT32_MIN, 3000u, 0));
  CHECK(muyu_orient_update(&of, 0, 0, INT32_MIN, 3000u, 0));
  CHECK(of.current == MUYU_ORIENT_FLAT);

  // ALS curve + hysteresis + 0-lux darkness + fault latch
  MuyuAlsFilter af;
  muyu_als_init(&af);
  CHECK(muyu_als_curve_permille(0u) == 80u);
  CHECK(muyu_als_curve_permille(5000u) == 1000u);
  CHECK(muyu_als_curve_permille(99999u) == 1000u);
  CHECK(muyu_als_update(&af, 0u) == 1 && af.last_target == 80 && af.valid == 1u);
  // Small change within hysteresis deadband (30 permille) ignored
  CHECK(muyu_als_update(&af, 2u) == 0 && af.last_target == 80);
  // Larger change moves target
  CHECK(muyu_als_update(&af, 200u) == 1 && af.last_target == 450);
  // Fault latch blocks further updates
  muyu_als_latch_fault(&af);
  CHECK(af.fault_latched == 1u && af.last_target == -1 && muyu_als_update(&af, 1000u) == 0);

  // Fail-closed guard
  MuyuSensorGuard g;
  muyu_guard_init(&g, 3u);
  CHECK(muyu_guard_allow(&g) == 1);
  muyu_guard_result(&g, 0);
  muyu_guard_result(&g, 0);
  muyu_guard_result(&g, 1); // reset strikes
  CHECK(muyu_guard_allow(&g) == 1);
  muyu_guard_result(&g, 0);
  muyu_guard_result(&g, 0);
  muyu_guard_result(&g, 0);
  CHECK(muyu_guard_allow(&g) == 0 && g.tripped == 1u);
}

static void testAlsDiagFormat() {
  MuyuAlsDiagSnapshot snap;
  memset(&snap, 0, sizeof(snap));
  snap.als[0] = 1;
  snap.als[8] = 123456;
  strcpy(snap.qrtr_text, "svc400@2:4097");
  snap.fastrpc[2] = 12;
  snap.fastrpc[15] = 1;

  char buf[1024];
  const size_t n = muyu_als_diag_format(&snap, buf, sizeof(buf));
  CHECK(n > 0 && n < sizeof(buf));
  CHECK(strstr(buf, "als: m=1 ") != nullptr);
  CHECK(strstr(buf, "mlux=123456") != nullptr);
  CHECK(strstr(buf, "qrtr: st=0 ") != nullptr);
  CHECK(strstr(buf, "qrtr-svc: svc400@2:4097\n") != nullptr);
  CHECK(strstr(buf, "tftp: att=0 ") != nullptr);
  CHECK(strstr(buf, "fastrpc: st=0 rv=0 cb=12 ") != nullptr);
  CHECK(strstr(buf, "ro=1\n") != nullptr);

  // Small buffer truncation safety
  char tiny[16];
  const size_t tn = muyu_als_diag_format(&snap, tiny, sizeof(tiny));
  CHECK(tn == sizeof(tiny) - 1 && tiny[sizeof(tiny) - 1] == '\0');
}

int main() {
  testDtbConstants();
  testQrtr();
  testQmiAndProtobuf();
  testOrientAndAlsAndGuard();
  testAlsDiagFormat();
  if (gFailures == 0) {
    printf("PASS: MuyuSensors host tests (all checks passed)\n");
    return 0;
  }
  fprintf(stderr, "FAIL: %d check(s) failed\n", gFailures);
  return 1;
}
