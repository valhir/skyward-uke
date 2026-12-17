// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include "PmicGlinkUcsi.h"
#include "../../../power/MuyuBattmgrClient.h"

namespace muyuadsp {

enum MuyuAdspStage : int32_t {
  MuyuAdspIdle = 0,
  MuyuAdspMapped = 1,
  MuyuAdspSurveyed = 2,
  MuyuAdspFirmware = 3,
  MuyuAdspSmp2p = 4,
  MuyuAdspDoorbells = 5,
  MuyuAdspLoadState = 6,
  MuyuAdspRails = 7,
  MuyuAdspDtbMeta = 8,
  MuyuAdspDtbInit = 9,
  MuyuAdspDtbSetup = 10,
  MuyuAdspDtbLoad = 11,
  MuyuAdspDtbAuth = 12,
  MuyuAdspMeta = 13,
  MuyuAdspInit = 14,
  MuyuAdspSetup = 15,
  MuyuAdspLoad = 16,
  MuyuAdspAuth = 17,
  MuyuAdspReady = 18,
  MuyuAdspGlink = 19,
  MuyuAdspChannelUp = 20,
};

struct MuyuAdspConfig {
  bool audio = false, play = false, tone = false, slotTest = false, coreAudio = false, audioSwapLR = false;
  bool coreAudioMic = false, micTest = false;
  uint16_t audioAtten = 0x60;
  int32_t micAdcGain = -1, micDecGain = -1;
  uint32_t stopStep = 0;
  uint32_t qmp = 1;
  uint32_t rpmh = 1;
  uint32_t mapMode = 0;   // 0 write-combined, 1 Device-nGnRE, 2 Device-nGnRnE
  uint32_t trace = 0;
  char fwDir[80] = {};
  uint32_t power = 0;     // 0=off, 1=read-only telemetry, 2=active charging management
  uint32_t chargeLimit = 0;
  uint32_t chargeCapMa = 0;
  uint32_t currentSignMode = 0;
  bool emergencySleep = false;
  void *powerOwner = nullptr;
};

struct MuyuAdspSurvey {
  int32_t mapped = 0;      // 0 ok, else 1..5 (SMEM, Mutex, IPCC, AOSS, RSC)
  int32_t partition = 0;
  int32_t slave = -1;
  uint32_t items = 0;
  uint32_t aoss = 0;
  uint32_t rscId = 0;
  char crash[80] = {};
};

struct MuyuAdspStatus {
  int32_t stage = MuyuAdspIdle;   // negative = failed step
  int32_t error = 0;
  int32_t slave = -1;
  uint32_t doorbells = 0;
  uint32_t readyMs = 0;
  uint32_t adspKib = 0;
  uint32_t fatalReports = 0;
  uint32_t glinkIn = 0;
  uint32_t glinkOut = 0;
  uint32_t versionAgreed = 0;
  uint32_t broken = 0;
  uint32_t unknownOpens = 0;
  uint32_t irqAttached = 0;
  int64_t scmX0 = 0;
  uint64_t scmX1 = 0;
  char text[96] = {};
  char crash[80] = {};
};

const char *muyu_adsp_stage_name(int stage);
int muyu_adsp_survey(MuyuAdspSurvey *out);
void muyu_audio_probe_amps(bool pulse);
void muyu_adsp_start(const MuyuAdspConfig *cfg);
void muyu_adsp_request_stop(void);
void muyu_adsp_snapshot(MuyuAdspStatus *st, PmicGlinkSnapshot *glink);
void muyu_adsp_battery_snapshot(muyupower::MuyuBatterySnapshot *out);
void muyu_adsp_set_charge_limit(uint32_t pct);
void muyu_adsp_set_charge_cap_ma(uint32_t ma);
void muyu_adsp_set_input_suspend(bool suspend);
void muyu_adsp_force_battery_refresh(void);
void muyu_adsp_set_audio_atten(uint16_t atten);
void muyu_adsp_set_audio_swap_lr(bool swapLR);
void muyu_adsp_set_mic_gain(int adcGain, int decGain);

}  // namespace muyuadsp
