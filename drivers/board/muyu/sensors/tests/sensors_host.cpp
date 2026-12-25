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

#include "MuyuAlsHidCore.h"
#include "QcomQshAls.h"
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

static void testQshAlsAndAccelAndHidAndS2idle() {
  // 1. QSH Protobuf wire bounds & round-trip.
  uint8_t pb[256] = {};
  QshSuid alsSuid = {0x1122334455667788ULL, 0x99aabbccddeeff00ULL};
  QshSuid accSuid = {0x0102030405060708ULL, 0x1112131415161718ULL};

  size_t n = qsh_pb_encode_suid_lookup(pb, sizeof(pb), "ambient_light");
  CHECK(n > 0u);
  uint8_t qmi[384] = {};
  size_t qlen = qsh_qmi_encode_sns_req(qmi, sizeof(qmi), 1u, pb, static_cast<uint16_t>(n));
  CHECK(qlen > 7u && qmi[0] == QSH_QMI_TYPE_REQ);

  // Verify on_change_enable & client_disable (s2idle) & accel 5Hz cfg encode cleanly.
  CHECK(qsh_pb_encode_on_change_enable(pb, sizeof(pb), alsSuid) > 0u);
  CHECK(qsh_pb_encode_client_disable(pb, sizeof(pb), alsSuid) > 0u);
  CHECK(qsh_pb_encode_sensor_cfg(pb, sizeof(pb), accSuid, QSH_ACCEL_5HZ_F32_BITS) > 0u);

  // Tiny buffer rejected cleanly (no overflow).
  CHECK(qsh_pb_encode_suid_lookup(pb, 4u, "ambient_light") == 0u);

  // Truncated/bad-wire protobuf rejected.
  qshpb_reader badr;
  uint8_t badBytes[2] = {0x0b, 0x00}; // field 1, SGROUP (disallowed)
  qshpb_reader_init(&badr, badBytes, sizeof(badBytes));
  uint32_t bf = 0, bw = 0;
  CHECK(qshpb_next_field(&badr, &bf, &bw) == QSHPB_E_GROUP);

  // 2. IEEE-754 binary32 -> 32-bit HBM u32 + millilux (integer-only, zero FP).
  uint32_t uval = 999u;
  CHECK(qsh_f32_bits_to_u32(0x00000000u, &uval) == 1 && uval == 0u);               // +0.0
  CHECK(qsh_f32_bits_to_u32(0x3f000000u, &uval) == 1 && uval == 1u);               // 0.5 -> 1
  CHECK(qsh_f32_bits_to_u32(0x41480000u, &uval) == 1 && uval == 13u);              // 12.5 -> 13
  CHECK(qsh_f32_bits_to_u32(0x48435000u, &uval) == 1 && uval == 200000u);          // 200k HBM lux preserved!
  CHECK(qsh_f32_bits_to_u32(0x49b71b00u, &uval) == 1 && uval == 1500000u);         // 1.5M raw ADC / HBM preserved!
  CHECK(qsh_f32_bits_to_u32(0x4f000000u, &uval) == 1 && uval == QSH_ALS_MAX_VALUE);// 2^31 -> 0x7fffffff
  CHECK(qsh_f32_bits_to_u32(0xbf800000u, &uval) == 0);                             // -1.0 rejected
  CHECK(qsh_f32_bits_to_u32(0x7fc00000u, &uval) == 0);                             // NaN rejected
  CHECK(qsh_f32_bits_to_u32(0x7f800000u, &uval) == 0);                             // +Inf rejected

  uint32_t mlux = 999u;
  CHECK(qsh_f32_bits_to_millilux(0x00000000u, &mlux) == 1 && mlux == 0u);          // +0.0
  CHECK(qsh_f32_bits_to_millilux(0x41480000u, &mlux) == 1 && mlux == 12500u);      // 12.5 lux
  CHECK(qsh_f32_bits_to_millilux(0x48435000u, &mlux) == 1 && mlux == 200000000u);  // 200k lux preserved (no 100k cap)
  CHECK(qsh_f32_bits_to_millilux(0x4b000000u, &mlux) == 1 && mlux == QSH_ALS_MAX_MILLILUX); // 8.38M lux clamps to u32 ceiling
  CHECK(qsh_f32_bits_to_millilux(0xbf800000u, &mlux) == 0);                        // -1.0 rejected
  CHECK(qsh_f32_bits_to_millilux(0x7fc00000u, &mlux) == 0);                        // NaN rejected
  CHECK(qsh_f32_bits_to_millilux(0x7f800000u, &mlux) == 0);                        // +Inf rejected

  // 3. IEEE-754 binary32 -> signed mg (accel) feeding SensorsCore orientation filter.
  int32_t mg = 0;
  CHECK(qsh_f32_bits_to_mg(0x00000000u, &mg) == 1 && mg == 0);
  CHECK(qsh_f32_bits_to_mg(0x411ce80au, &mg) == 1 && mg >= 995 && mg <= 1005);     // +9.80665 m/s^2 ~= +1000 mg
  CHECK(qsh_f32_bits_to_mg(0xc11ce80au, &mg) == 1 && mg <= -995 && mg >= -1005);   // -9.80665 m/s^2 ~= -1000 mg
  CHECK(qsh_f32_bits_to_mg(0x7fc00000u, &mg) == 0);                                // NaN rejected
  CHECK(qsh_f32_bits_to_mg(0xff800000u, &mg) == 0);                                // -Inf rejected
  CHECK(qsh_f32_bits_to_mg(0x461c4000u, &mg) == 1 && mg == QSH_ACCEL_MAX_ABS_MG);  // 10000 m/s^2 clamps to +16g

  // Build synthetic QSH accel indication (3 floats: 0, +9.81, 0) wrapped in QMI IND 0x0021.
  uint8_t dataPay[32] = {};
  qshpb_writer dw;
  qshpb_writer_init(&dw, dataPay, sizeof(dataPay));
  uint8_t floats[12] = {};
  wrLe32(floats + 0, 0x00000000u);
  wrLe32(floats + 4, 0x411ce80au);
  wrLe32(floats + 8, 0x00000000u);
  qshpb_put_bytes(&dw, 1u, floats, sizeof(floats));
  qshpb_put_uint64(&dw, 2u, 3u);
  CHECK(dw.err == QSHPB_OK);

  uint8_t indPb[128] = {};
  qshpb_writer iw;
  qshpb_writer_init(&iw, indPb, sizeof(indPb));
  size_t m1 = 0, m2 = 0;
  qshpb_submsg_begin(&iw, 1u, &m1);
  qshpb_put_fixed64(&iw, 1u, accSuid.low);
  qshpb_put_fixed64(&iw, 2u, accSuid.high);
  qshpb_submsg_end(&iw, m1);
  qshpb_submsg_begin(&iw, 2u, &m2);
  qshpb_put_fixed32(&iw, 1u, QSH_MSGID_STD_SENSOR_EVENT);
  qshpb_put_bytes(&iw, 3u, dataPay, dw.pos);
  qshpb_submsg_end(&iw, m2);
  CHECK(iw.err == QSHPB_OK);

  uint8_t indQmi[160] = {};
  uint16_t tlvValLen = static_cast<uint16_t>(2u + iw.pos);
  uint16_t msgLen = static_cast<uint16_t>(3u + tlvValLen);
  indQmi[0] = QSH_QMI_TYPE_IND;
  indQmi[1] = 1u; indQmi[2] = 0u;
  indQmi[3] = static_cast<uint8_t>(QSH_SNS_CLIENT_REPORT_IND);
  indQmi[4] = static_cast<uint8_t>(QSH_SNS_CLIENT_REPORT_IND >> 8);
  indQmi[5] = static_cast<uint8_t>(msgLen);
  indQmi[6] = static_cast<uint8_t>(msgLen >> 8);
  indQmi[7] = 0x02u;
  indQmi[8] = static_cast<uint8_t>(tlvValLen);
  indQmi[9] = static_cast<uint8_t>(tlvValLen >> 8);
  indQmi[10] = static_cast<uint8_t>(iw.pos);
  indQmi[11] = static_cast<uint8_t>(iw.pos >> 8);
  memcpy(indQmi + 12, indPb, iw.pos);

  const uint8_t *extracted = nullptr;
  size_t extractedLen = 0u;
  CHECK(qsh_qmi_extract_ind_pb(indQmi, 7u + msgLen, nullptr, &extracted, &extractedLen) == 0);
  QshEventParsed ev;
  CHECK(qsh_pb_parse_client_event(extracted, extractedLen, &ev) == 0);
  CHECK(ev.has_sensor_data && ev.data_count == 3u && qsh_suid_eq(ev.src_suid, accSuid));
  int32_t ax = 0, ay = 0, az = 0;
  CHECK(qsh_f32_bits_to_mg(ev.data_bits[0], &ax) &&
        qsh_f32_bits_to_mg(ev.data_bits[1], &ay) &&
        qsh_f32_bits_to_mg(ev.data_bits[2], &az));
  MuyuOrientFilter of;
  muyu_orient_init(&of, 300u);
  CHECK(!muyu_orient_update(&of, ax, ay, az, 1000u, 0));
  CHECK(muyu_orient_update(&of, ax, ay, az, 1300u, 0));
  CHECK(of.current == MUYU_ORIENT_TOP);

  // 4. AppleVendor 0xFF00 / 0x04 CoreBrightness ALS properties, channels, 32-bit HBM lux, wake replay & UUID.
  CHECK(MUYU_ALS_HID_USAGE_PAGE_APPLE_VENDOR == 0xff00u);
  CHECK(MUYU_ALS_HID_USAGE_ALS == 0x0004u);
  CHECK(MUYU_ALS_HID_EVENT_TYPE_ALS == 12u);
  CHECK(MUYU_ALS_HID_SENSOR_TYPE == 8u);
  CHECK(MUYU_ALS_HID_LOCATION_FRONT == 0x0101u);
  CHECK(MUYU_ALS_HID_PLACEMENT_FRONT == 1u);
  CHECK(MUYU_ALS_HID_ORIENTATION_NORTH == 1u);
  CHECK(MUYU_ALS_HID_FAST_INTEGRATION_US == 100000u);
  CHECK(MUYU_ALS_HID_SUPER_FAST_INTEGRATION_US == 99000u);
  CHECK(MUYU_ALS_HID_SLOW_INTEGRATION_US == 250000u);
  CHECK(MUYU_ALS_HID_SENSOR_PROP_REPORT_INT == 1u);
  CHECK(MUYU_ALS_HID_MAX_VALUE == 0x7fffffffu);
  CHECK(MUYU_ALS_HID_MAX_LUX == 0x7fffffffu);

  CHECK(muyu_als_clamp_value(250000u) == 250000u);
  CHECK(muyu_als_clamp_value(0xffffffffu) == 0x7fffffffu);
  CHECK(muyu_als_mlux_to_lux(12499u) == 12u);
  CHECK(muyu_als_mlux_to_lux(12500u) == 13u);
  CHECK(muyu_als_mlux_to_lux(200000000u) == 200000u); // full HBM lux preserved
  CHECK(muyu_als_lux_to_mlux(200000u) == 200000000u);
  CHECK(muyu_als_lux_to_mlux(0x7fffffffu) == 4294967000u);
  CHECK(muyu_als_clamp_report_interval_us(0u) == MUYU_ALS_HID_DEFAULT_INTERVAL_US);
  CHECK(muyu_als_clamp_report_interval_us(1000u) == MUYU_ALS_HID_MIN_INTERVAL_US);
  CHECK(muyu_als_clamp_report_interval_us(99999999u) == MUYU_ALS_HID_MAX_INTERVAL_US);

  // ch0 = raw_adc when present, else calibrated lux; ch1..ch3 = 0; 32-bit clamp enforced.
  MuyuAlsChannels ch{};
  muyu_als_derive_channels(500u, 81920u, &ch);
  CHECK(ch.ch0 == 81920u && ch.ch1 == 0u && ch.ch2 == 0u && ch.ch3 == 0u);
  muyu_als_derive_channels(250000u, 0u, &ch);
  CHECK(ch.ch0 == 250000u && ch.ch1 == 0u && ch.ch2 == 0u && ch.ch3 == 0u);
  muyu_als_derive_channels(0u, 0u, &ch);
  CHECK(ch.ch0 == 0u && ch.ch1 == 0u && ch.ch2 == 0u && ch.ch3 == 0u);
  muyu_als_derive_channels(100u, 0x90000000u, &ch);
  CHECK(ch.ch0 == 0x7fffffffu && ch.ch1 == 0u && ch.ch2 == 0u && ch.ch3 == 0u);

  // copyMatchingEvent predicate.
  CHECK(muyu_als_matching_accepts(0, 0u) == 1);
  CHECK(muyu_als_matching_accepts(1, 12u) == 1);
  CHECK(muyu_als_matching_accepts(1, 11u) == 0);

  MuyuAlsHidFilter hf;
  muyu_als_hid_filter_init(&hf, 250000u);
  CHECK(muyu_als_hid_filter_accept(&hf, 100u, 1000u) == 1); // first sample
  CHECK(muyu_als_hid_filter_accept(&hf, 100u, 1100u) == 0); // throttled
  CHECK(muyu_als_hid_filter_accept_ex(&hf, 100u, 1100u, 1) == 1); // wake replay forces dispatch
  CHECK(muyu_als_hid_filter_accept(&hf, 105u, 1100u) == 1); // lux changed
  CHECK(muyu_als_hid_filter_accept(&hf, 250000u, 1105u) == 1 && hf.last_lux == 250000u); // 32-bit HBM lux
  CHECK(muyu_als_hid_filter_accept(&hf, 250000u, 1400u) == 1); // interval elapsed
  // s2idle suspend suppresses dispatch (including force_replay); resume forces next sample through.
  muyu_als_hid_filter_set_suspended(&hf, 1);
  CHECK(muyu_als_hid_filter_accept_ex(&hf, 200u, 2000u, 1) == 0);
  muyu_als_hid_filter_set_suspended(&hf, 0);
  CHECK(muyu_als_hid_filter_accept(&hf, 250000u, 2001u) == 1);

  char uuid[37] = {};
  muyu_als_format_container_uuid(0x0123456789abcdefULL, uuid);
  CHECK(strlen(uuid) == 36u && uuid[8] == '-' && uuid[13] == '-' && uuid[14] == '5' && uuid[18] == '-' && uuid[23] == '-');
  char uuid2[37] = {};
  muyu_als_format_container_uuid(0x0123456789abcdefULL, uuid2);
  CHECK(strcmp(uuid, uuid2) == 0);
}

int main() {
  testDtbConstants();
  testQrtr();
  testQmiAndProtobuf();
  testOrientAndAlsAndGuard();
  testAlsDiagFormat();
  testQshAlsAndAccelAndHidAndS2idle();
  if (gFailures == 0) {
    printf("PASS: MuyuSensors host tests (all checks passed)\n");
    return 0;
  }
  fprintf(stderr, "FAIL: %d check(s) failed\n", gFailures);
  return 1;
}
