// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/breezeczz/UniXNU-caihong commit 53670d214535f8a69907c4aef3f140197b7024f6
// (package/PadBluetoothHciShim.inc).
// Copyright (c) 2026 breezeczz and yzddmr6.
//
// Kernel H4 compatibility shim between stock unmodified macOS 27.3 BlueTool / bluetoothd
// (transport-encoding = 3, POSIX UART /dev/cu.BLTH) and the Qualcomm WCN7850 controller:
//   - Complete H4 TX frame reassembly up to 2064 bytes so partial client writes on close
//     never reach WCN7850, full-MTU A2DP L2CAP/ACL frames stay intact, and unknown H4
//     indicators or oversized frames are drained and dropped without losing frame sync.
//   - Local Command Complete replies for Broadcom/Apple/SRS vendor commands (OGF 0x3f:
//     0xfc79/0xfc5a identify BCM4388C2 0xb8, 0xfdd0 sub (0x01, 0x17) returns 0x79b8,
//     0xfc01 acknowledges BD_ADDR, 0xfc1c/0xfc1e/0xfc7e/0xfd02 acknowledge Broadcom
//     SCO/PCM/WBS setup so HFP proceeds to standard HCI SCO, 0xfdd0 sub (0x04, 0x01)/(0x04, 0x39)
//     and 0xfe29 translate to standard BT 5.0 Extended Scan commands (0x2041/0x2042), remaining
//     0xfc00..0xffff return Unknown HCI Command 0x01 echoing the first two parameter bytes so
//     _SRS_SubOpcodeChecker and _BCM_ByteStreamEventParser complete without a 12-15s timeout)
//     and Default Erroneous Data Reporting (0x0c5a -> 0x00 disabled, 0x0c5b -> 0x00 success).
//   - Standard HCI sanitization: strips random Own_Address_Type bit 0 when no random address
//     has been programmed yet (Bluetooth Core Spec Vol 4 Part E 7.8.10/7.8.53/7.8.64; Linux
//     include/net/bluetooth/hci.h), clamps LE_Set_Scan_Enable booleans, and normalizes
//     Enhanced_Setup/Accept_Synchronous_Connection (0x043d/0x043e) Input/Output_Data_Path to
//     0x00 (HCI-over-UART) while preserving CVSD/mSBC coding formats.
//   - Continuous H4 RX stream framer across client sessions: sets Read_Local_Supported_Commands
//     (0x1002) byte 18 bits 2..3 (Linux net/bluetooth/hci_sync.c commands[18] & 0x0c) for
//     0x0c5a/0x0c5b, learns Read_Buffer_Size (0x1005) SCO MTU and LE_Read_Local_Supported_Features
//     (0x2003) capability bits, filters unsupported LE_Set_Event_Mask (0x2001) bits such as BT 5.4
//     PAwR bit 40, tracks active LE handles to normalize LE ACL TX PB=0b10 -> 0b00, and completes
//     passive BLE 5.0 0x3e/0x07 & 0x3e/0x0c link-ready events after 0x3e/0x04.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "BtCoex.h"

namespace sm8750bt {

struct ErhaiBtHciShim {
  static constexpr size_t kTxBufBytes = 2064;
  static constexpr size_t kRxBufBytes = 1024;
  // H4 wire frame bound: 1-byte H4 indicator + 4-byte ACL/ISO header + 2064-byte payload (1 + H4Decoder::kMax).
  static constexpr size_t kMaxRxFrameBytes = 5u + kTxBufBytes;
  static constexpr size_t kMaxLeHandles = 64;
  static constexpr uint16_t kNoHandle = 0xffffu;
  static constexpr uint8_t kBcm4388C2ChipId = 0xb8;
  static constexpr uint16_t kBcmOpCreateMultiAdvInst = 0xfd48u;

  uint8_t txBuf[kTxBufBytes] = {};
  size_t txHave = 0;
  size_t txNeed = 0;
  size_t txDiscard = 0;
  bool txReady = false;

  uint8_t rxBuf[kRxBufBytes] = {};
  size_t rxHead = 0;
  size_t rxLen = 0;

  struct RxFramer {
    uint8_t hdr[7] = {};
    uint8_t leMeta[16] = {};
    uint8_t evBuf[7] = {};
    size_t pos = 0;
    size_t total = 0;
    size_t headerSent = 0;
    size_t discard = 0;
    uint8_t evLen = 0;
    uint8_t evPos = 0;
    bool evHold = false;
    bool evFlush = false;
    bool patchCmdMask = false;
    bool watchBufSize = false;
    bool watchLeFeat = false;
    bool watchLeMeta = false;
    bool stopAfterFrame = false;
    uint8_t mapScoSetupStatus = 0;
    uint8_t mapScoAcceptStatus = 0;
    uint8_t mappedScoStatus = 0;
  } rxFramer;

  BtCoexState coex;
  bool forceLeScanDedup = false;
  bool enableLeReadyEvents = true;
  bool synthesizeLeReadyEvents = true;
  bool hwMsbcOverHci = true;
  bool sawLeMaskThisFrame = false;
  bool hasRandomAddress = false;
  bool hasMultiAdvRandomAddr = false;
  uint8_t multiAdvRandomAddr[6] = {};
  uint64_t multiAdvRandCaptured = 0;
  bool hasLeFeatures = false;
  uint8_t leFeatures[8] = {};
  uint8_t scoMtu = 0;
  uint16_t wbsHandle = kNoHandle;  // ACL handle whose voice link carries WBS/mSBC
  uint64_t advSetRandomMask = 0;
  uint16_t leHandles[kMaxLeHandles] = {};
  uint8_t leHandleReadySeen[kMaxLeHandles] = {};
  uint8_t leHandleCount = 0;
  uint64_t leMaskCount = 0;
  uint64_t leMaskPatched = 0;
  uint64_t lastLeMaskFrom = 0;
  uint64_t lastLeMaskTo = 0;
  uint64_t vscCount = 0;
  uint64_t leAclPbFixed = 0;
  uint64_t scoTxDropped = 0;
  uint64_t scoCreditsReturned = 0;
  uint64_t txOversizedDropped = 0;
  uint64_t rxOversizedResets = 0;
  uint64_t leHandleEvictions = 0;
  uint64_t leScanDedupForced = 0;
  uint64_t coexSwallowed = 0;

  // Sequenced translation for SRS _SRS_LESetScanEnable (0xfdd0 sub 0x04 0x01),
  // _SRS_LESetScanEnableWithParametersMultiCore (0xfdd0 sub 0x04 0x39), and
  // _BCM_OlympicLESetScanEnable (0xfe29) into BT 5.0 Extended Scan commands (0x2041 + 0x2042).
  enum class ScanTrans : uint8_t { Idle = 0, WaitDisable, WaitParams, WaitFinalEnable };
  ScanTrans scanTrans = ScanTrans::Idle;
  bool leScanActive = false;
  uint16_t scanReplyOpcode = 0xfdd0u;
  uint8_t scanReplySub2 = 0x01u;
  uint8_t scanTargetEnable = 0;
  uint8_t scanTargetFilterDup = 0;
  uint8_t scanParamsCmd[12] = {};
  uint8_t synthTxBuf[16] = {};
  size_t synthTxLen = 0;
  uint8_t scanHold[7] = {};
  size_t scanHoldLen = 0;
  uint64_t scanTranslated = 0;

  // Discards client-scoped TX partial state and queued synthetic replies on /dev/cu.BLTH close
  // while keeping rxFramer synchronized with the controller's continuous UART byte stream.
  void resetSession()
  {
    for (size_t i = 0; i < scanHoldLen; ++i) (void)filterRxByte(rxFramer, scanHold[i]);
    txHave = 0;
    txNeed = 0;
    txDiscard = 0;
    txReady = false;
    rxHead = 0;
    rxLen = 0;
    scanTrans = ScanTrans::Idle;
    synthTxLen = 0;
    scanHoldLen = 0;
  }

  void resetControllerState()
  {
    hasRandomAddress = false;
    hasMultiAdvRandomAddr = false;
    for (size_t i = 0; i < sizeof(multiAdvRandomAddr); ++i) multiAdvRandomAddr[i] = 0;
    hasLeFeatures = false;
    for (size_t i = 0; i < sizeof(leFeatures); ++i) leFeatures[i] = 0;
    scoMtu = 0;
    wbsHandle = kNoHandle;
    advSetRandomMask = 0;
    leHandleCount = 0;
    scanTrans = ScanTrans::Idle;
    leScanActive = false;
    scanReplyOpcode = 0xfdd0u;
    scanReplySub2 = 0x01u;
    scanTargetEnable = 0;
    scanTargetFilterDup = 0;
    synthTxLen = 0;
    scanHoldLen = 0;
    rxFramer.mapScoSetupStatus = 0;
    rxFramer.mapScoAcceptStatus = 0;
    rxFramer.mappedScoStatus = 0;
    const bool keepCoex = coex.wifiCoex;
    coex.reset();
    coex.wifiCoex = keepCoex;
  }

  void resetController()
  {
    resetSession();
    rxFramer = RxFramer{};
    resetControllerState();
  }

  int findLeHandle(uint16_t handle) const
  {
    handle &= 0x0fffu;
    for (uint8_t i = 0; i < leHandleCount; ++i)
      if (leHandles[i] == handle) return int(i);
    return -1;
  }

  void addLeHandle(uint16_t handle)
  {
    handle &= 0x0fffu;
    const int idx = findLeHandle(handle);
    if (idx >= 0) {
      leHandleReadySeen[idx] = 0;
      return;
    }
    if (leHandleCount == kMaxLeHandles) {
      ++leHandleEvictions;
      for (size_t i = 1; i < kMaxLeHandles; ++i) {
        leHandles[i - 1] = leHandles[i];
        leHandleReadySeen[i - 1] = leHandleReadySeen[i];
      }
      --leHandleCount;
    }
    leHandles[leHandleCount] = handle;
    leHandleReadySeen[leHandleCount] = 0;
    ++leHandleCount;
  }

  void markLeReadySeen(uint16_t handle, uint8_t bit)
  {
    const int idx = findLeHandle(handle);
    if (idx >= 0) leHandleReadySeen[idx] |= bit;
  }

  void removeLeHandle(uint16_t handle)
  {
    const int idx = findLeHandle(handle);
    if (idx >= 0) {
      --leHandleCount;
      leHandles[idx] = leHandles[leHandleCount];
      leHandleReadySeen[idx] = leHandleReadySeen[leHandleCount];
    }
  }

  bool isLeHandle(uint16_t handle) const { return findLeHandle(handle) >= 0; }

  bool txPending() const
  {
    return txReady || txHave != 0 || txDiscard != 0 || synthTxLen != 0 || scanTrans != ScanTrans::Idle;
  }
  size_t rxAvailable() const { return rxLen; }

  // Builds a standard HCI_LE_Set_Random_Address (0x2005) H4 frame from the captured
  // BCM_OP_CREATE_MULTI_ADV_INST (0xFD48) random address when available.
  bool buildMultiAdvSetRandomAddrCmd(uint8_t out[10]) const
  {
    if (!hasMultiAdvRandomAddr || !out) return false;
    out[0] = 0x01u;
    out[1] = 0x05u;
    out[2] = 0x20u;
    out[3] = 0x06u;
    for (size_t i = 0; i < 6u; ++i) out[4u + i] = multiAdvRandomAddr[i];
    return true;
  }

  static void stripRandomOwnAddr(uint8_t &oat, bool haveRand)
  {
    if (!haveRand && (oat == 0x01u || oat == 0x03u)) oat = uint8_t(oat & ~0x01u);
  }

  void translateLegacyScoToEnhanced(uint8_t *buf, size_t &len, bool isAccept)
  {
    static_assert(4u + 63u <= kTxBufBytes, "enhanced SCO frame exceeds txBuf");
    const size_t expected = isAccept ? (4u + 21u) : (4u + 17u);
    if (len != expected) return;
    uint8_t orig[21] = {};
    for (size_t i = 0; i < len - 4u; ++i) orig[i] = buf[4u + i];

    const size_t plen = isAccept ? 63u : 59u;
    buf[0] = 0x01u;
    buf[1] = isAccept ? 0x3eu : 0x3du;
    buf[2] = 0x04u;
    buf[3] = uint8_t(plen);
    uint8_t *const e = buf + 4;
    for (size_t i = 0; i < plen; ++i) e[i] = 0x00u;

    const size_t idLen = isAccept ? 6u : 2u;
    for (size_t i = 0; i < idLen; ++i) e[i] = orig[i];
    const uint8_t *const p = orig + idLen;
    uint8_t *const out = e + idLen;

    for (size_t i = 0; i < 8u; ++i) out[i] = p[i];         // txBw, rxBw
    out[52] = p[8]; out[53] = p[9];                        // Max_Latency
    out[54] = p[13]; out[55] = p[14];                      // Packet_Type
    out[56] = p[12];                                       // Retransmission_Effort

    const uint16_t handle = isAccept ? kNoHandle : (uint16_t(orig[0]) | (uint16_t(orig[1] & 0x0fu) << 8));
    const uint16_t voice = uint16_t(p[10]) | (uint16_t(p[11]) << 8);
    const uint8_t airBits = uint8_t(voice & 0x03u);
    const uint8_t airCoding = airBits == 0u ? 0x02u : airBits == 1u ? 0x00u : airBits == 2u ? 0x01u : 0x03u;
    out[8] = airCoding;
    out[13] = airCoding;
    out[18] = airBits == 3u ? 60u : 0u;
    out[20] = airBits == 3u ? 60u : 0u;

    const uint32_t txBw = uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    const uint32_t rxBw = uint32_t(p[4]) | (uint32_t(p[5]) << 8) | (uint32_t(p[6]) << 16) | (uint32_t(p[7]) << 24);
    uint32_t inBw = txBw;
    uint32_t outBw = rxBw;
    const bool wbsEnabledForLink = isAccept ? (wbsHandle != kNoHandle) : (wbsHandle == handle);
    if (airBits == 3u) {
      // Only translate 0x0063 (transparent air + 16-bit Linear PCM host) to mSBC on an explicit
      // setup where WBS was enabled for this handle (0xfdd0 07 04 or 0xfd02); other links and
      // accept commands keep 0x0063 transparent for host codecs (AAC-ELD, LC3).
      // 待对照 muyu 实时 FDT/厂商模块核实 (confirm macOS 27.3 WCN7850 WBS enable opcode on SM8635).
      if (hwMsbcOverHci && (voice & 0x03e0u) == 0x0060u && !isAccept && wbsHandle == handle) {
        // macOS requests WBS/mSBC on air with 16-bit 2's complement Linear PCM on the host (voice=0x0063):
        // configure on-chip hardware mSBC (0x05) <-> 16-bit Linear PCM (0x04) conversion over HCI (0x00).
        out[8] = 0x05u;
        out[13] = 0x05u;
        inBw = 32000u;
        outBw = 32000u;
        out[30] = 0x04u;
        out[35] = 0x04u;
        out[40] = 16u;
        out[42] = 16u;
        const uint8_t inMsbPos = uint8_t((voice >> 2) & 0x07u);
        out[44] = 0x02u;
        out[45] = 0x02u;
        out[46] = inMsbPos;
        out[47] = inMsbPos;
      } else {
        out[30] = 0x03u;
        out[35] = 0x03u;
        out[40] = 8u;
        out[42] = 8u;
      }
    } else if (airBits == 0u && hwMsbcOverHci && (voice & 0x03e0u) == 0x0060u && wbsEnabledForLink) {
      out[8] = 0x05u;
      out[13] = 0x05u;
      out[18] = 60u;
      out[20] = 60u;
      inBw = 32000u;
      outBw = 32000u;
      out[30] = 0x04u;
      out[35] = 0x04u;
      out[40] = 16u;
      out[42] = 16u;
      const uint8_t inMsbPos = uint8_t((voice >> 2) & 0x07u);
      out[44] = 0x02u;
      out[45] = 0x02u;
      out[46] = inMsbPos;
      out[47] = inMsbPos;
    } else {
      const uint8_t inCodeBits = uint8_t((voice >> 8) & 0x03u);
      const uint8_t inCoding = inCodeBits == 1u ? 0x00u : inCodeBits == 2u ? 0x01u : 0x04u;
      const uint8_t inFmtBits = uint8_t((voice >> 6) & 0x03u);
      const uint16_t inSampleBits = (voice & 0x0020u) ? 16u : 8u;
      const uint8_t inMsbPos = uint8_t((voice >> 2) & 0x07u);
      if (inCoding == 0x04u && inSampleBits == 16u) {
        if (txBw <= 0x7fffffffu) inBw = txBw * 2u;
        if (rxBw <= 0x7fffffffu) outBw = rxBw * 2u;
      }
      out[30] = inCoding;
      out[35] = inCoding;
      out[40] = uint8_t(inSampleBits & 0xffu);
      out[41] = uint8_t(inSampleBits >> 8);
      out[42] = uint8_t(inSampleBits & 0xffu);
      out[43] = uint8_t(inSampleBits >> 8);
      if (inCoding == 0x04u) {
        out[44] = uint8_t(inFmtBits + 1u);
        out[45] = uint8_t(inFmtBits + 1u);
        out[46] = inMsbPos;
        out[47] = inMsbPos;
      }
    }
    for (size_t i = 0; i < 4u; ++i) {
      out[22u + i] = uint8_t((inBw >> (8u * i)) & 0xffu);
      out[26u + i] = uint8_t((outBw >> (8u * i)) & 0xffu);
    }

    len = 4u + plen;
    if (isAccept) {
      if (rxFramer.mapScoAcceptStatus < 255u) ++rxFramer.mapScoAcceptStatus;
    } else {
      if (rxFramer.mapScoSetupStatus < 255u) ++rxFramer.mapScoSetupStatus;
    }
  }

  // Linux include/net/bluetooth/hci.h struct hci_cp_enhanced_setup_sync_conn (0x043d, 59 B, base=0)
  // and hci_cp_enhanced_accept_sync_conn (0x043e, 63 B, base=4): force non-HCI/non-test data paths
  // to 0x00 (HCI Transport) and clear PCM/transport-unit fields per BT Core Spec Vol 4 Part E 7.1.45-7.1.46
  // (keeping PCM_Data_Format and MSB position when Input/Output_Coding_Format is Linear PCM, 0x04).
  static void forceHciScoPath(uint8_t *p, size_t base)
  {
    const size_t inCoding = base + 32u, outCoding = base + 37u;
    const size_t inPath = base + 50u, outPath = base + 51u;
    const size_t inUnit = base + 52u, outUnit = base + 53u;
    const size_t inFmt = base + 46u, outFmt = base + 47u;
    const size_t inMsb = base + 48u, outMsb = base + 49u;
    if (p[inPath] != 0x00u && p[inPath] != 0xffu) {
      p[inPath] = 0x00u;
      p[inUnit] = 0x00u;
      if (p[inCoding] != 0x04u) {
        p[inFmt] = 0x00u;
        p[inMsb] = 0x00u;
      }
    } else if (p[inPath] == 0x00u && p[inUnit] != 0x00u) {
      p[inUnit] = 0x00u;
    }
    if (p[outPath] != 0x00u && p[outPath] != 0xffu) {
      p[outPath] = 0x00u;
      p[outUnit] = 0x00u;
      if (p[outCoding] != 0x04u) {
        p[outFmt] = 0x00u;
        p[outMsb] = 0x00u;
      }
    } else if (p[outPath] == 0x00u && p[outUnit] != 0x00u) {
      p[outUnit] = 0x00u;
    }
  }

  // Offsets from Linux erhai-v0.12.2 include/net/bluetooth/hci.h:
  //   0x2006 hci_cp_le_set_adv_param.own_address_type (5, len 15)
  //   0x200b hci_cp_le_set_scan_param.own_address_type (5, len 7)
  //   0x200c hci_cp_le_set_scan_enable.{enable,filter_dup} (0..1, len 2)
  //   0x200d hci_cp_le_create_conn.own_address_type (12, len 25)
  //   0x2035 hci_cp_le_set_adv_set_rand_addr.handle (0, len 7)
  //   0x2036 hci_cp_le_set_ext_adv_params.own_addr_type (10, len 25)
  //   0x203c hci_cp_le_remove_adv_set.handle (0, len 1)
  //   0x2041 hci_cp_le_set_ext_scan_params.own_addr_type (0, len >= 3)
  //   0x2042 hci_cp_le_set_ext_scan_enable.{enable,filter_dup,duration,period} (0..5, len 6)
  //   0x2043 hci_cp_le_ext_create_conn.own_addr_type (1, len >= 10)
  void sanitizeStandardCmd(uint16_t opcode, uint8_t *params, uint8_t plen)
  {
    if (opcode == 0x0c03u) {
      resetControllerState();
    } else if (opcode == 0x043du && plen == 59u) {
      forceHciScoPath(params, 0u);
    } else if (opcode == 0x043eu && plen == 63u) {
      forceHciScoPath(params, 4u);
    } else if (opcode == 0x2005u && plen == 6u) {
      hasRandomAddress = true;
    } else if (opcode == 0x2035u && plen == 7u) {
      if (params[0] < 64u) advSetRandomMask |= (uint64_t(1) << params[0]);
    } else if (opcode == 0x203cu && plen == 1u) {
      if (params[0] < 64u) advSetRandomMask &= ~(uint64_t(1) << params[0]);
    } else if (opcode == 0x203du && plen == 0u) {
      advSetRandomMask = 0;
    } else if (opcode == 0x2001u && plen == 8u) {
      uint64_t from = 0;
      for (size_t i = 0; i < 8u; ++i) from |= uint64_t(params[i]) << (8u * i);
      // Clear bit 40 (LE Enhanced Connection Complete [v2], BT 5.4 PAwR) unless 0x2003
      // reported PAwR advertiser/scanner support (leFeatures[5] bits 3..4 = 0x18).
      // On WCN7850/Hamilton BTFW.GANGES.2.0.0-00343 (leFeatures[5] = 0x65), setting bit 40 makes the
      // controller silently emit zero Controller->Host LE ACL RX frames over UART.
      if (!hasLeFeatures || (leFeatures[5] & 0x18u) == 0u) {
        params[5] = uint8_t(params[5] & ~0x01u);
      }
      if (enableLeReadyEvents && (params[0] & 0x01u)) {
        if (!hasLeFeatures || (leFeatures[0] & 0x20u) != 0u) params[0] = uint8_t(params[0] | 0x40u);
        if (!hasLeFeatures || (leFeatures[1] & 0x09u) != 0u) params[1] = uint8_t(params[1] | 0x08u);
      }
      uint64_t to = 0;
      for (size_t i = 0; i < 8u; ++i) to |= uint64_t(params[i]) << (8u * i);
      ++leMaskCount;
      if (to != from) ++leMaskPatched;
      lastLeMaskFrom = from;
      lastLeMaskTo = to;
      sawLeMaskThisFrame = true;
    } else if (opcode == 0x2006u && plen == 15u) {
      stripRandomOwnAddr(params[5], hasRandomAddress);
    } else if (opcode == 0x200bu && plen == 7u) {
      stripRandomOwnAddr(params[5], hasRandomAddress);
    } else if (opcode == 0x200cu && plen == 2u) {
      if (params[0] > 1u) params[0] = 1u;
      if (params[1] > 1u) params[1] = 1u;
      if (forceLeScanDedup && params[0] == 1u && params[1] != 1u) {
        params[1] = 1u;
        ++leScanDedupForced;
      }
    } else if (opcode == 0x200du && plen == 25u) {
      stripRandomOwnAddr(params[12], hasRandomAddress);
    } else if (opcode == 0x2036u && plen == 25u) {
      const bool setHasRand = params[0] < 64u && ((advSetRandomMask & (uint64_t(1) << params[0])) != 0);
      stripRandomOwnAddr(params[10], hasRandomAddress || setHasRand);
    } else if (opcode == 0x2041u && plen >= 3u) {
      stripRandomOwnAddr(params[0], hasRandomAddress);
    } else if (opcode == 0x2042u && plen == 6u) {
      if (forceLeScanDedup && params[0] == 1u && params[1] != 1u) {
        params[1] = 1u;
        ++leScanDedupForced;
      }
    } else if (opcode == 0x2043u && plen >= 10u) {
      stripRandomOwnAddr(params[1], hasRandomAddress);
    }
  }

  void onLeRemoteFeatures(const uint8_t *m)
  {
    if (!enableLeReadyEvents || !synthesizeLeReadyEvents || m[1] != 0x00u) return;
    const uint16_t handle = uint16_t(m[2]) | (uint16_t(m[3] & 0x0fu) << 8);
    const int idx = findLeHandle(handle);
    if (idx < 0) return;
    const uint8_t lo = uint8_t(handle & 0xffu);
    const uint8_t hi = uint8_t((handle >> 8) & 0x0fu);
    // bluetoothd ReadRemoteUsedFeaturesCB parks LE links indefinitely in
    // LE_READY_WAIT_FOR_LENGTH / LE_READY_WAIT_FOR_PHY when remote features set DLE (feat0 & 0x20)
    // or 2M PHY (feat1 & 0x01) without 0x3e/0x07 or 0x3e/0x0c (#123 passive peers).
    if ((m[4] & 0x20u) != 0u && (!hasLeFeatures || (leFeatures[0] & 0x20u) != 0u) &&
        (leHandleReadySeen[idx] & 0x01u) == 0u) {
      const uint8_t lenEv[14] = {
          0x04u, 0x3eu, 0x0bu, 0x07u, lo, hi,
          0x1bu, 0x00u, 0x48u, 0x01u,  // MaxTxOctets = 27, MaxTxTime = 0x0148 (328 us)
          0x1bu, 0x00u, 0x48u, 0x01u,  // MaxRxOctets = 27, MaxRxTime = 0x0148 (328 us)
      };
      if (enqueueRx(lenEv, sizeof(lenEv))) leHandleReadySeen[idx] |= 0x01u;
    }
    if ((m[5] & 0x01u) != 0u && (!hasLeFeatures || (leFeatures[1] & 0x09u) != 0u) &&
        (leHandleReadySeen[idx] & 0x02u) == 0u) {
      const uint8_t phyEv[9] = {
          0x04u, 0x3eu, 0x06u, 0x0cu, 0x00u, lo, hi,
          0x01u, 0x01u,  // TX_PHY = 1M, RX_PHY = 1M
      };
      if (enqueueRx(phyEv, sizeof(phyEv))) leHandleReadySeen[idx] |= 0x02u;
    }
  }

  // Tracks active LE handles, local LE features (0x2003), SCO MTU (0x1005), and LE link-ready events
  // across trial/commit passes (state mutates only when self != nullptr; trial sets stopAfterFrame at 0x3e/0x04).
  // forwardRealRx validates ACL/ISO lengths before publishing any part of the header.
  static uint8_t filterRxByte(RxFramer &f, uint8_t b, ErhaiBtHciShim *self = nullptr, int nextByte = -1)
  {
    if (f.pos == 0) {
      f.hdr[0] = b;
      f.patchCmdMask = false;
      f.watchBufSize = false;
      f.watchLeFeat = false;
      f.watchLeMeta = false;
      f.stopAfterFrame = false;
      f.mappedScoStatus = 0;
      switch (b) {
      case 0x04u: f.pos = 1; f.total = 3; break;
      case 0x03u: f.pos = 1; f.total = 4; break;
      case 0x02u:
      case 0x05u: f.pos = 1; f.total = 5; break;
      default:    f.pos = 0; f.total = 0; break;
      }
      return b;
    }
    if (f.pos < sizeof(f.hdr)) f.hdr[f.pos] = b;
    if (f.hdr[0] == 0x04u && f.pos == 2) {
      f.total = 3u + size_t(b);
    } else if (f.hdr[0] == 0x03u && f.pos == 3) {
      f.total = 4u + size_t(b);
    } else if (f.hdr[0] == 0x02u && f.pos == 4) {
      f.total = 5u + (size_t(f.hdr[3]) | (size_t(b) << 8));
    } else if (f.hdr[0] == 0x05u && f.pos == 4) {
      f.total = 5u + ((size_t(f.hdr[3]) | (size_t(b) << 8)) & 0x3fffu);
    } else if (f.hdr[0] == 0x04u && f.pos == 5 && self && f.total >= 6u && f.hdr[3] == 0x00u) {
      if (f.hdr[1] == 0x05u || f.hdr[1] == 0x03u || f.hdr[1] == 0x2cu) {
        const uint16_t handle = uint16_t(f.hdr[4]) | (uint16_t(b & 0x0fu) << 8);
        self->removeLeHandle(handle);
        if (f.hdr[1] == 0x05u && handle == self->wbsHandle) self->wbsHandle = kNoHandle;
      }
    } else if (f.hdr[0] == 0x04u && f.pos == 6) {
      if (f.hdr[1] == 0x0eu && f.hdr[2] == 0x44u && f.hdr[4] == 0x02u && f.hdr[5] == 0x10u && b == 0x00u)
        f.patchCmdMask = true;
      else if (f.hdr[1] == 0x0eu && f.hdr[2] == 0x0bu && f.hdr[4] == 0x05u && f.hdr[5] == 0x10u && b == 0x00u)
        f.watchBufSize = true;
      else if (f.hdr[1] == 0x0eu && f.hdr[2] == 0x0cu && f.hdr[4] == 0x03u && f.hdr[5] == 0x20u && b == 0x00u)
        f.watchLeFeat = true;
      else if (self && f.hdr[1] == 0x3eu && f.total >= 7u && f.hdr[4] == 0x00u &&
               (f.hdr[3] == 0x01u || f.hdr[3] == 0x0au || f.hdr[3] == 0x29u)) {
        const uint16_t handle = uint16_t(f.hdr[5]) | (uint16_t(b & 0x0fu) << 8);
        self->addLeHandle(handle);
      }
    } else if (f.patchCmdMask && f.pos == 25) {
      b = uint8_t(b | 0x0cu);
    } else if (f.watchBufSize && f.pos == 9 && self) {
      self->scoMtu = b;
    }

    if (f.hdr[0] == 0x04u && f.hdr[1] == 0x3eu && f.pos >= 3u) {
      if (f.pos == 3u && (b == 0x04u || b == 0x07u || b == 0x0cu)) {
        f.watchLeMeta = true;
        f.leMeta[0] = b;
      } else if (f.watchLeMeta && (f.pos - 3u) < sizeof(f.leMeta)) {
        f.leMeta[f.pos - 3u] = b;
      }
    } else if (f.watchLeFeat && f.pos >= 7u && f.pos < 15u) {
      if (f.pos == 11u) b = uint8_t(b & ~0x20u);  // clear LE Connection Subrating (bit 37)
      f.leMeta[f.pos - 7u] = b;
    }

    if (f.hdr[0] == 0x04u && f.hdr[1] == 0x0fu && f.hdr[2] == 0x04u) {
      if (f.pos == 5u && nextByte == 0x04) {
        if (b == 0x3du && f.mapScoSetupStatus > 0u) {
          b = 0x28u;
          f.mappedScoStatus = 1u;
        } else if (b == 0x3eu && f.mapScoAcceptStatus > 0u) {
          b = 0x29u;
          f.mappedScoStatus = 2u;
        }
      } else if (f.pos == 6u) {
        if (b == 0x04u && f.mappedScoStatus == 1u && f.mapScoSetupStatus > 0u) {
          --f.mapScoSetupStatus;
        } else if (b == 0x04u && f.mappedScoStatus == 2u && f.mapScoAcceptStatus > 0u) {
          --f.mapScoAcceptStatus;
        }
      }
    }

    ++f.pos;
    if (f.pos >= f.total) {
      if (f.watchLeFeat && self && f.total == 15u) {
        for (size_t i = 0; i < 8u; ++i) self->leFeatures[i] = f.leMeta[i];
        self->hasLeFeatures = true;
      } else if (f.watchLeMeta) {
        if (f.leMeta[0] == 0x04u && f.total == 15u) {
          f.stopAfterFrame = true;
          if (self) self->onLeRemoteFeatures(f.leMeta);
        } else if (f.leMeta[0] == 0x07u && f.total == 14u) {
          if (self) {
            const uint16_t handle = uint16_t(f.leMeta[1]) | (uint16_t(f.leMeta[2] & 0x0fu) << 8);
            self->markLeReadySeen(handle, 0x01u);
          }
        } else if (f.leMeta[0] == 0x0cu && f.total == 9u && f.leMeta[1] == 0x00u) {
          if (self) {
            const uint16_t handle = uint16_t(f.leMeta[2]) | (uint16_t(f.leMeta[3] & 0x0fu) << 8);
            self->markLeReadySeen(handle, 0x02u);
          }
        }
      }
      f.pos = 0;
      f.total = 0;
      f.patchCmdMask = false;
      f.watchBufSize = false;
      f.watchLeFeat = false;
      f.watchLeMeta = false;
      f.mappedScoStatus = 0;
    }
    return b;
  }

  static void buildExtScanEnable(uint8_t out[10], uint8_t enable, uint8_t filterDup)
  {
    out[0] = 0x01u;
    out[1] = 0x42u;
    out[2] = 0x20u;
    out[3] = 0x06u;
    out[4] = enable ? 0x01u : 0x00u;
    out[5] = enable ? (filterDup > 2u ? 1u : filterDup) : 0x00u;
    out[6] = 0x00u;
    out[7] = 0x00u;
    out[8] = 0x00u;
    out[9] = 0x00u;
  }

  uint16_t expectedScanOpcode() const
  {
    return scanTrans == ScanTrans::WaitParams ? 0x2041u : 0x2042u;
  }

  void stageSynthTx(const uint8_t *cmd, size_t len)
  {
    for (size_t i = 0; i < len; ++i) synthTxBuf[i] = cmd[i];
    synthTxLen = len;
  }

  void completeScanReply(uint8_t ncmd, uint8_t status)
  {
    const bool srs = scanReplyOpcode == 0xfdd0u;
    const uint8_t ev[9] = {0x04u, 0x0eu, uint8_t(srs ? 0x06u : 0x04u), ncmd, uint8_t(scanReplyOpcode & 0xffu),
                           uint8_t(scanReplyOpcode >> 8), status, 0x04u, scanReplySub2};
    (void)enqueueRx(ev, srs ? 9u : 7u);
    scanTrans = ScanTrans::Idle;
  }

  void onScanTransComplete(uint8_t ncmd, uint8_t status)
  {
    if (scanTrans == ScanTrans::WaitDisable) {
      if (status != 0x00u) {
        completeScanReply(ncmd, status);
        return;
      }
      leScanActive = false;
      scanTrans = ScanTrans::WaitParams;
      stageSynthTx(scanParamsCmd, sizeof(scanParamsCmd));
    } else if (scanTrans == ScanTrans::WaitParams) {
      if (status != 0x00u) {
        leScanActive = false;
        completeScanReply(ncmd, status);
      } else {
        uint8_t enCmd[10];
        buildExtScanEnable(enCmd, 1u, scanTargetFilterDup);
        scanTrans = ScanTrans::WaitFinalEnable;
        stageSynthTx(enCmd, sizeof(enCmd));
      }
    } else if (scanTrans == ScanTrans::WaitFinalEnable) {
      if (status == 0x00u) leScanActive = (scanTargetEnable != 0u);
      completeScanReply(ncmd, status);
    }
  }

  void sendFinalScanEnable(uint8_t enable, uint8_t filterDup)
  {
    buildExtScanEnable(txBuf, enable, filterDup);
    txHave = 10u;
    txNeed = 10u;
    txReady = true;
    scanTrans = ScanTrans::WaitFinalEnable;
  }

  // _BCM_OlympicLESetScanEnable (0xfe29), which bluetoothd uses from the second power-on of one
  // process on after reading the chip: enable and cores, 1 legacy or 2 extended, filter duplicates.
  // Parameters were set with 0x2041 before it, so emit one 0x2042 and return its status.
  void startBcmScanTranslation(const uint8_t *params)
  {
    scanReplyOpcode = 0xfe29u;
    scanTargetEnable = params[0] ? 1u : 0u;
    ++scanTranslated;
    ++vscCount;
    sendFinalScanEnable(scanTargetEnable, params[2]);
  }

  // Translates SRS _SRS_LESetScanEnable (0xfdd0 sub 0x04 0x01, plen=11) and
  // _SRS_LESetScanEnableWithParametersMultiCore (0xfdd0 sub 0x04 0x39, plen>=20)
  // into standard BT 5.0 Extended Scan commands (0x2041 + 0x2042).
  void startSrsScanTranslation(uint8_t sub2, uint8_t enable, uint8_t filterDup, uint8_t scanType,
                               uint8_t oat, uint8_t filterPolicy, uint16_t interval, uint16_t window)
  {
    enable = enable ? 1u : 0u;
    filterDup = filterDup > 2u ? 1u : filterDup;
    scanType = scanType ? 1u : 0u;
    stripRandomOwnAddr(oat, hasRandomAddress);
    filterPolicy = uint8_t(filterPolicy & 0x03u);
    // BT Core Spec Vol 4 Part E 7.8.64: minimum LE Extended Scan interval/window is 0x0004 (2.5 ms);
    // fall back to 0x0010 (10 ms) when the SRS VSC leaves either field below spec minimum.
    if (interval < 0x0004u) interval = 0x0010u;
    if (window < 0x0004u) window = 0x0010u;
    if (window > interval) window = interval;

    scanReplyOpcode = 0xfdd0u;
    scanReplySub2 = sub2;
    scanTargetEnable = enable;
    scanTargetFilterDup = filterDup;
    ++scanTranslated;
    ++vscCount;

    if (!enable) {
      sendFinalScanEnable(0u, 0u);
      return;
    }

    scanParamsCmd[0] = 0x01u;
    scanParamsCmd[1] = 0x41u;
    scanParamsCmd[2] = 0x20u;
    scanParamsCmd[3] = 0x08u;
    scanParamsCmd[4] = oat;
    scanParamsCmd[5] = filterPolicy;
    scanParamsCmd[6] = 0x01u;  // LE 1M PHY
    scanParamsCmd[7] = scanType;
    scanParamsCmd[8] = uint8_t(interval & 0xffu);
    scanParamsCmd[9] = uint8_t((interval >> 8) & 0xffu);
    scanParamsCmd[10] = uint8_t(window & 0xffu);
    scanParamsCmd[11] = uint8_t((window >> 8) & 0xffu);

    if (leScanActive) {
      buildExtScanEnable(txBuf, 0u, 0u);
      txHave = 10u;
      txNeed = 10u;
      txReady = true;
      scanTrans = ScanTrans::WaitDisable;
    } else {
      for (size_t i = 0; i < sizeof(scanParamsCmd); ++i) txBuf[i] = scanParamsCmd[i];
      txHave = sizeof(scanParamsCmd);
      txNeed = sizeof(scanParamsCmd);
      txReady = true;
      scanTrans = ScanTrans::WaitParams;
    }
  }

  bool tryStartSrsScanTranslation(const uint8_t *params, uint8_t plen)
  {
    if (plen == 11u && params[0] == 0x04u && params[1] == 0x01u) {
      const uint16_t interval = uint16_t(params[7]) | (uint16_t(params[8]) << 8);
      const uint16_t window = uint16_t(params[9]) | (uint16_t(params[10]) << 8);
      startSrsScanTranslation(0x01u, params[2], params[3], params[4], params[5], params[6], interval, window);
      return true;
    }
    if (plen >= 20u && params[0] == 0x04u && params[1] == 0x39u) {
      // MultiCore wire layout: [0..1]=04 39, [3]=dup_filter, [9]=core0_en, [13]=priority,
      // [16]=own_addr_type, [17]=filter_policy, [18]=scanning_phys, [19]=0,
      // [20]=scan_type, [21..22]=interval, [23..24]=window, [25]=flags (when scanning_phys != 0).
      const bool core0On = (params[9] != 0u) && (params[18] != 0u) && (plen >= 26u);
      if (!core0On) {
        startSrsScanTranslation(0x39u, 0u, 0u, 0u, 0u, 0u, 0u, 0u);
      } else {
        const uint16_t interval = uint16_t(params[21]) | (uint16_t(params[22]) << 8);
        const uint16_t window = uint16_t(params[23]) | (uint16_t(params[24]) << 8);
        startSrsScanTranslation(0x39u, 1u, params[3], params[20], params[16], params[17], interval, window);
      }
      return true;
    }
    return false;
  }

  template <class Deliver>
  size_t forwardRealRx(const uint8_t *p, size_t n, Deliver &&deliver)
  {
    size_t totalAccepted = 0;
    while (totalAccepted < n || rxFramer.evFlush) {
      if (rxLen != 0 && rxFramer.pos == 0 && !rxFramer.evFlush) break;
      if (rxFramer.discard) {
        const size_t left = n - totalAccepted;
        const size_t drop = left < rxFramer.discard ? left : rxFramer.discard;
        rxFramer.discard -= drop;
        totalAccepted += drop;
        continue;
      }
      if (rxFramer.evFlush) {
        uint8_t tmp[7];
        const size_t remEv = size_t(rxFramer.evLen - rxFramer.evPos);
        RxFramer trial = rxFramer;
        trial.evFlush = false;
        trial.stopAfterFrame = false;
        for (size_t i = 0; i < remEv; ++i) {
          const int nextB = (rxFramer.evPos + i + 1u < rxFramer.evLen)
                                ? int(rxFramer.evBuf[rxFramer.evPos + i + 1u])
                                : (totalAccepted < n ? int(p[totalAccepted]) : -1);
          tmp[i] = filterRxByte(trial, rxFramer.evBuf[rxFramer.evPos + i], nullptr, nextB);
        }
        const size_t took = deliver(tmp, remEv);
        for (size_t i = 0; i < took; ++i) {
          const int nextB = (rxFramer.evPos + i + 1u < rxFramer.evLen)
                                ? int(rxFramer.evBuf[rxFramer.evPos + i + 1u])
                                : (totalAccepted < n ? int(p[totalAccepted]) : -1);
          (void)filterRxByte(rxFramer, rxFramer.evBuf[rxFramer.evPos + i], this, nextB);
        }
        rxFramer.evPos = uint8_t(rxFramer.evPos + took);
        if (rxFramer.evPos >= rxFramer.evLen) {
          rxFramer.evFlush = false;
          rxFramer.evLen = 0;
          rxFramer.evPos = 0;
        }
        if (took < remEv) break;
        continue;
      }
      if (scanTrans != ScanTrans::Idle && !rxFramer.pos && !rxFramer.evHold &&
          (scanHoldLen > 0 || p[totalAccepted] == 0x04u)) {
        const uint8_t b = p[totalAccepted++];
        scanHold[scanHoldLen++] = b;
        const bool isCmdStatus = (scanHoldLen >= 2u && scanHold[1] == 0x0fu);
        bool mismatch = false;
        if (scanHoldLen == 2u && scanHold[1] != 0x0eu && scanHold[1] != 0x0fu) {
          mismatch = true;
        } else if (scanHoldLen == 3u && scanHold[2] != 0x04u) {
          mismatch = true;
        } else if (!isCmdStatus && scanHoldLen == 6u) {
          const uint16_t ccOp = uint16_t(scanHold[4]) | (uint16_t(scanHold[5]) << 8);
          if (ccOp != expectedScanOpcode()) mismatch = true;
        } else if (isCmdStatus && scanHoldLen == 7u) {
          const uint16_t csOp = uint16_t(scanHold[5]) | (uint16_t(scanHold[6]) << 8);
          if (csOp != expectedScanOpcode()) mismatch = true;
        }
        if (mismatch) {
          if (coex.swallowOpcode != 0u &&
              ((scanHold[1] == 0x0eu && scanHoldLen == 6u) || (scanHold[1] == 0x0fu && scanHoldLen == 7u)) &&
              coex.shouldSwallowEvent(scanHold + 1, scanHoldLen - 1u)) {
            const size_t evTotal = 3u + size_t(scanHold[2]);
            rxFramer.discard = evTotal - scanHoldLen;
            scanHoldLen = 0;
            ++coexSwallowed;
            continue;
          }
          for (size_t i = 0; i < scanHoldLen; ++i) rxFramer.evBuf[i] = scanHold[i];
          rxFramer.evLen = uint8_t(scanHoldLen);
          rxFramer.evPos = 0;
          scanHoldLen = 0;
          if (coex.swallowOpcode != 0u && rxFramer.evLen == 3u && rxFramer.evBuf[1] == 0x0eu &&
              rxFramer.evBuf[2] >= 3u) {
            rxFramer.evHold = true;
          } else {
            rxFramer.evFlush = true;
          }
          continue;
        }
        if (scanHoldLen == 7u) {
          const uint8_t ncmd = isCmdStatus ? scanHold[4] : scanHold[3];
          const uint8_t status = isCmdStatus ? (scanHold[3] ? scanHold[3] : 0x01u) : scanHold[6];
          scanHoldLen = 0;
          onScanTransComplete(ncmd, status);
        }
        continue;
      }
      if (rxFramer.evHold || (!rxFramer.pos && coex.swallowOpcode != 0u && p[totalAccepted] == 0x04u)) {
        rxFramer.evHold = true;
        while (totalAccepted < n) {
          rxFramer.evBuf[rxFramer.evLen++] = p[totalAccepted++];
          if (rxFramer.evLen == 2u) {
            if (rxFramer.evBuf[1] != 0x0eu && rxFramer.evBuf[1] != 0x0fu) {
              rxFramer.evHold = false;
              rxFramer.evFlush = true;
              rxFramer.evPos = 0;
              break;
            }
          } else if (rxFramer.evLen == 3u) {
            const size_t evTotal = 3u + size_t(rxFramer.evBuf[2]);
            const size_t minNeed = (rxFramer.evBuf[1] == 0x0eu) ? 6u : 7u;
            if (evTotal < minNeed) {
              rxFramer.evHold = false;
              rxFramer.evFlush = true;
              rxFramer.evPos = 0;
              break;
            }
          } else if ((rxFramer.evBuf[1] == 0x0eu && rxFramer.evLen == 6u) ||
                     (rxFramer.evBuf[1] == 0x0fu && rxFramer.evLen == 7u)) {
            if (coex.shouldSwallowEvent(rxFramer.evBuf + 1, size_t(rxFramer.evLen - 1u))) {
              const size_t evTotal = 3u + size_t(rxFramer.evBuf[2]);
              rxFramer.discard = evTotal - size_t(rxFramer.evLen);
              rxFramer.evHold = false;
              rxFramer.evFlush = false;
              rxFramer.evLen = 0;
              rxFramer.evPos = 0;
              ++coexSwallowed;
              break;
            }
            rxFramer.evHold = false;
            rxFramer.evFlush = true;
            rxFramer.evPos = 0;
            break;
          }
        }
        if (rxFramer.evHold) break;
        continue;
      }
      const uint8_t type = rxFramer.pos ? rxFramer.hdr[0] : p[totalAccepted];
      if ((type == 2 || type == 5) && rxFramer.pos < 5) {
        // Hold the first four bytes across fragmented reads. Leave the fifth
        // in the input until the tty accepts the prefix, including short writes.
        if (!rxFramer.pos) rxFramer.headerSent = 0;
        while (rxFramer.pos < 4 && totalAccepted < n)
          (void)filterRxByte(rxFramer, p[totalAccepted++], this);
        if (totalAccepted == n) break;
        const size_t payload = (rxFramer.hdr[3] | size_t(p[totalAccepted]) << 8) & (type == 5 ? 0x3fffu : 0xffffu);
        if (payload + 5 > kMaxRxFrameBytes) {
          ++rxOversizedResets;
          rxFramer.discard = payload + 1;
          rxFramer.pos = rxFramer.total = 0;
          continue;
        }
        if (rxFramer.headerSent < 4)
          rxFramer.headerSent += deliver(rxFramer.hdr + rxFramer.headerSent, 4 - rxFramer.headerSent);
        if (rxFramer.headerSent < 4) break;
      }
      uint8_t tmp[256];
      const size_t rem = n - totalAccepted;
      const size_t limit = rem < sizeof(tmp) ? rem : sizeof(tmp);
      size_t chunk = limit;
      RxFramer trial = rxFramer;
      trial.stopAfterFrame = false;
      for (size_t i = 0; i < limit; ++i) {
        const uint8_t cur = p[totalAccepted + i];
        if (!trial.pos && (cur == 2 || cur == 5 ||
                           ((coex.swallowOpcode != 0u || scanTrans != ScanTrans::Idle) && cur == 0x04u))) {
          chunk = i;
          break;
        }
        if (trial.hdr[0] == 0x04u && trial.hdr[1] == 0x0fu && trial.hdr[2] == 0x04u && trial.pos == 5u &&
            (trial.mapScoSetupStatus > 0u || trial.mapScoAcceptStatus > 0u) && (cur == 0x3du || cur == 0x3eu) &&
            i + 1u >= limit) {
          chunk = i;
          break;
        }
        const int nextB = (i + 1u < limit) ? int(p[totalAccepted + i + 1u]) : -1;
        tmp[i] = filterRxByte(trial, cur, nullptr, nextB);
        if (trial.stopAfterFrame || (rxLen != 0 && trial.pos == 0) ||
            (scanTrans != ScanTrans::Idle && trial.pos == 0)) {
          chunk = i + 1u;
          break;
        }
      }
      if (!chunk) break;
      const size_t took = deliver(tmp, chunk);
      for (size_t i = 0; i < took; ++i) {
        const int nextB = (totalAccepted + i + 1u < n) ? int(p[totalAccepted + i + 1u]) : -1;
        (void)filterRxByte(rxFramer, p[totalAccepted + i], this, nextB);
      }
      totalAccepted += took;
      if (took < chunk) break;
    }
    return totalAccepted;
  }

  bool enqueueRx(const uint8_t *data, size_t len)
  {
    if (len > kRxBufBytes - rxLen) return false;
    for (size_t i = 0; i < len; ++i)
      rxBuf[(rxHead + rxLen + i) % kRxBufBytes] = data[i];
    rxLen += len;
    return true;
  }

  template <class Deliver>
  size_t drainRx(Deliver &&deliver)
  {
    size_t drained = 0;
    while (rxLen) {
      const size_t contig = kRxBufBytes - rxHead;
      const size_t chunk = rxLen < contig ? rxLen : contig;
      const size_t took = deliver(rxBuf + rxHead, chunk);
      if (!took) break;
      rxHead = (rxHead + took) % kRxBufBytes;
      rxLen -= took;
      drained += took;
    }
    return drained;
  }

  // Enable or disable mSBC wide-band speech for the specified ACL handle.
  void setWideBand(bool on, const uint8_t *le16Bytes)
  {
    if (!le16Bytes) return;
    const uint16_t handle = uint16_t(le16Bytes[0]) | (uint16_t(le16Bytes[1] & 0x0fu) << 8);
    if (on) wbsHandle = handle;
    else if (wbsHandle == handle) wbsHandle = kNoHandle;
  }

  // Unknown HCI Command (0x01) followed by the command's first two parameters:
  // _SRS_SubOpcodeChecker and _BCM_ByteStreamEventParser drop a reply without them,
  // causing the command to hit its 15 s timeout and restart bluetoothd on BT toggle.
  static void unknownVsc(const uint8_t *params, uint8_t plen, uint8_t *ev, size_t &evLen)
  {
    ev[2] = 6u;
    ev[6] = 0x01u;
    ev[7] = (params && plen > 0u) ? params[0] : 0u;
    ev[8] = (params && plen > 1u) ? params[1] : 0u;
    evLen = 9u;
  }

  bool handleVsc(uint16_t opcode, uint8_t plen, const uint8_t *params = nullptr)
  {
    uint8_t ev[16] = {};
    size_t evLen = 0;
    ev[0] = 0x04u;
    ev[1] = 0x0eu;
    ev[3] = 0x01u;
    ev[4] = uint8_t(opcode & 0xffu);
    ev[5] = uint8_t((opcode >> 8) & 0xffu);
    ev[6] = 0x00u;

    switch (opcode) {
    case 0x0c5au:
      ev[2] = 5u;
      ev[7] = 0x00u;  // Erroneous Data Reporting disabled on WCN7850
      evLen = 8u;
      break;
    case 0x0c5bu:
    case 0xfc01u:
      ev[2] = 4u;
      evLen = 7u;
      break;
    case 0xfc1cu:  // Broadcom Write_SCO_PCM_INT_Param (Linux drivers/bluetooth/btbcm.c, 5 B)
    case 0xfc1eu:  // Broadcom Write_PCM_Data_Format_Param (CYW43xx / Android libbt-vendor, 5 B)
      ev[2] = 4u;
      if (plen != 5u) ev[6] = 0x12u;  // Invalid HCI Command Parameters
      evLen = 7u;
      break;
    case 0xfc7eu:  // Broadcom Enable_WBS (CYW43xx / Android libbt-vendor, 1..3 B)
      ev[2] = 4u;
      if (plen < 1u || plen > 3u) ev[6] = 0x12u;
      evLen = 7u;
      break;
    case 0xfc79u:
      ev[2] = 10u;
      ev[7] = kBcm4388C2ChipId;
      ev[8] = 0x01u;
      ev[9] = 0x00u;
      ev[10] = 0x01u;
      ev[11] = 0x01u;
      ev[12] = 0x00u;
      evLen = 13u;
      break;
    case 0xfc5au:
      ev[2] = 12u;
      ev[7] = kBcm4388C2ChipId;
      ev[8] = 0x01u;
      evLen = 15u;
      break;
    case 0xfd02u:  // _BCM_WriteWBSEnable: enable (1 B), codec (2 B), connection handle (2 B)
      if (plen == 5u && params) {
        setWideBand(params[0] != 0u, params + 3);
        ev[2] = 4u;
        evLen = 7u;
      } else {
        unknownVsc(params, plen, ev, evLen);
      }
      break;
    case 0xfdd0u:  // SRS multiplexed VSC: _SRS_SubOpcodeChecker requires echoing [sub1, sub2] after status.
      if (plen >= 2u && params && params[0] == 0x01u && params[1] == 0x17u) {
        // _SRS_ReadVerboseConfigVersionInfo: ev[9] = kBcm4388C2ChipId (0xb8) satisfies the
        // Broadcom callback while w3 = 0x79b8 satisfies the SRS callback.
        ev[2] = 9u;
        ev[7] = 0x01u;
        ev[8] = 0x17u;
        ev[9] = kBcm4388C2ChipId;
        ev[10] = 0x79u;
        ev[11] = 0x01u;
        evLen = 12u;
      } else if (plen == 5u && params && params[0] == 0x07u && params[1] == 0x04u) {
        setWideBand(params[2] != 0u, params + 3);
        ev[2] = 6u;
        ev[7] = 0x07u;
        ev[8] = 0x04u;
        evLen = 9u;
      } else {
        unknownVsc(params, plen, ev, evLen);
      }
      break;
    default:
      unknownVsc(params, plen, ev, evLen);
      break;
    }
    if (!enqueueRx(ev, evLen)) return false;
    ++vscCount;
    return true;
  }

  static size_t headerSize(uint8_t type)
  {
    switch (type) {
    case 0x01u:
    case 0x03u: return 4u;
    case 0x02u:
    case 0x05u: return 5u;
    default:    return 0u;
    }
  }

  static size_t frameTotal(const uint8_t *hdr)
  {
    switch (hdr[0]) {
    case 0x01u:
    case 0x03u: return 4u + size_t(hdr[3]);
    case 0x02u: return 5u + (size_t(hdr[3]) | (size_t(hdr[4]) << 8));
    case 0x05u: return 5u + ((size_t(hdr[3]) | (size_t(hdr[4]) << 8)) & 0x3fffu);
    default:    return 0u;
    }
  }

  // Pulls bytes from the host TX FIFO into one complete H4 frame:
  //   0 = FIFO empty or incomplete frame (or oversized payload still draining),
  //   1 = forward txBuf[0..txHave) to WCN7850,
  //   2 = intercepted VSC / Erroneous Data Reporting command (reply queued in rxBuf).
  template <class Take>
  int pullFrame(Take &&take)
  {
    if (txReady) return 1;
    if (synthTxLen > 0) {
      for (size_t i = 0; i < synthTxLen; ++i) txBuf[i] = synthTxBuf[i];
      txHave = synthTxLen;
      txNeed = synthTxLen;
      synthTxLen = 0;
      txReady = true;
      return 1;
    }
    if (scanTrans != ScanTrans::Idle) return 0;
    for (;;) {
      while (txDiscard > 0) {
        const uint32_t want = txDiscard < kTxBufBytes ? uint32_t(txDiscard) : uint32_t(kTxBufBytes);
        const size_t got = take(txBuf, want);
        txDiscard -= got;
        if (got < want) return 0;
      }
      if (txHave == 0) {
        uint8_t type = 0;
        if (!take(&type, 1u)) return 0;
        const size_t hdr = headerSize(type);
        if (!hdr) continue;  // Drop unknown H4 indicator instead of forwarding to WCN7850.
        txBuf[0] = type;
        txHave = 1;
        txNeed = hdr;
      }
      const size_t hdr = headerSize(txBuf[0]);
      if (txHave < hdr) {
        const size_t got = take(txBuf + txHave, uint32_t(hdr - txHave));
        txHave += got;
        if (txHave < hdr) return 0;
        txNeed = frameTotal(txBuf);
        if (!txNeed || txNeed > kTxBufBytes) {
          ++txOversizedDropped;
          txDiscard = txNeed > txHave ? (txNeed - txHave) : 0;
          txHave = 0;
          txNeed = 0;
          continue;  // Drain and drop oversized frame completely so payload never desyncs framing.
        }
      }
      if (txHave < txNeed) {
        const size_t got = take(txBuf + txHave, uint32_t(txNeed - txHave));
        txHave += got;
        if (txHave < txNeed) return 0;
      }
      sawLeMaskThisFrame = false;
      if (txBuf[0] == 0x01u && txNeed >= 4u) {
        const uint16_t opcode = uint16_t(txBuf[1]) | (uint16_t(txBuf[2]) << 8);
        // Capture Broadcom Multi-Adv instance random BD_ADDR (0xFD48, plen >= 7: params[1..6])
        // before OGF 0x3f VSC interception (ref: sqlsec/Snapdragon-Hackintosh X1EBtH4.c:430-432,
        // eaa3489, BSD-2-Clause-Patent), clamping MSB[7:6]=0b11 for a valid static random address.
        if (opcode == kBcmOpCreateMultiAdvInst && txBuf[3] >= 7u) {
          for (size_t i = 0; i < 6u; ++i) multiAdvRandomAddr[i] = txBuf[5u + i];
          multiAdvRandomAddr[5] = uint8_t((multiAdvRandomAddr[5] & 0x3fu) | 0xc0u);
          hasMultiAdvRandomAddr = true;
          ++multiAdvRandCaptured;
        }
        if (opcode == 0xfdd0u && tryStartSrsScanTranslation(txBuf + 4, txBuf[3])) {
          return 1;
        }
        if (opcode == 0xfe29u && txBuf[3] == 9u) {
          startBcmScanTranslation(txBuf + 4);
          return 1;
        }
        if ((opcode >> 10) == 0x3fu || opcode == 0x0c5au || opcode == 0x0c5bu) {
          if (handleVsc(opcode, txBuf[3], txBuf + 4)) {
            txHave = 0;
            txNeed = 0;
            return 2;
          }
          return 0;
        }
        if (opcode == 0x0428u && txBuf[3] == 17u) {
          translateLegacyScoToEnhanced(txBuf, txHave, false);
          txNeed = txHave;
        } else if (opcode == 0x0429u && txBuf[3] == 21u) {
          translateLegacyScoToEnhanced(txBuf, txHave, true);
          txNeed = txHave;
        } else {
          sanitizeStandardCmd(opcode, txBuf + 4, txBuf[3]);
          (void)coex.filterHostTx(txBuf, txHave);
        }
      } else if (txBuf[0] == 0x02u && txNeed >= 5u) {
        // Bluetooth Core Spec Vol 4 Part E 5.4.2: Host-to-Controller ACL on an LE-U logical link
        // allows only PB = 0b00 (start non-auto-flushable) and 0b01 (continuation), never PB = 0b10.
        const uint16_t handle = uint16_t(txBuf[1]) | (uint16_t(txBuf[2] & 0x0fu) << 8);
        if (isLeHandle(handle) && (txBuf[2] & 0x30u) == 0x20u) {
          txBuf[2] = uint8_t(txBuf[2] & ~0x30u);
          ++leAclPbFixed;
        }
      } else if (txBuf[0] == 0x03u && (txBuf[3] == 0u || (scoMtu != 0u && txBuf[3] > scoMtu))) {
        // Bluetooth Core Spec Vol 4 Part E 4.5 / 7.7.19: dropping an H4 SCO TX packet locally
        // without forwarding it to WCN7850 would permanently leak 1 host SCO TX credit unless
        // we return a synthetic Number_Of_Completed_Packets (0x13) event for its handle.
        const uint16_t scoHandle = uint16_t(txBuf[1]) | (uint16_t(txBuf[2] & 0x0fu) << 8);
        const uint8_t nocp[8] = {
            0x04u, 0x13u, 0x05u, 0x01u,
            uint8_t(scoHandle & 0xffu), uint8_t((scoHandle >> 8) & 0x0fu),
            0x01u, 0x00u,
        };
        if (!enqueueRx(nocp, sizeof(nocp))) return 0;
        ++scoTxDropped;
        ++scoCreditsReturned;
        txHave = 0;
        txNeed = 0;
        return 2;
      }
      txReady = true;
      return 1;
    }
  }

  void consumeForwarded()
  {
    txHave = 0;
    txNeed = 0;
    txReady = false;
  }
};

}  // namespace sm8750bt
