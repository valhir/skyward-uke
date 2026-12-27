// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <Sm8750AdspContract.h>

class IOService;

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
  uint32_t stopStep = 0;
  uint32_t qmp = 1;
  uint32_t rpmh = 1;
  uint32_t mapMode = 0;   // 0 write-combined, 1 Device-nGnRE, 2 Device-nGnRnE
  uint32_t trace = 0;
  char fwDir[80] = {};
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

struct MuyuAdspSensorsStatus {
  int32_t enabled = 0;            // 1 iff muyu-sensors=1
  int32_t paused = 0;             // 1 while s2idle power-paused
  int32_t qrtrStage = 0;          // 0 off, 1 registered, 2 link up, 3 hello rx, <0 err
  int32_t qrtrStats[16] = {};     // mirrors UniXNU-sheng native_qrtr_stats layout
  char qrtrText[96] = {};         // announced remote services ("svc:inst ...")
  uint32_t servlocAnswered = 0;
  int32_t fastrpcStats[16] = {};  // [0]=st [1]=err [2]=bank [3]=att [4]=calls [5]=opens [6]=miss [7]=reads [8]=KiB [9]=heap [10]=ch_up [11]=frame [12]=inits [13]=rel [14]=pack [15]=on
  uint16_t fastrpcSidA = 0x1005u;
  uint16_t fastrpcSidB = 0x1045u;
  uint32_t fastrpcPdType = 2u;
  char fastrpcNote[80] = {};
  char fastrpcPack[128] = {};
  char fastrpcLastLine[160] = {};
  char fastrpcLog[1024] = {};
};

struct VrmBatch {
  uint32_t addrs[3] = {};
  uint32_t vals[3] = {};
  unsigned count = 0;
};

// Symmetric RPMh VRM batch encoders (offsets: +0 voltage mV, +4 enable, +8 mode).
inline bool vrmEncodeEnable(uint32_t baseAddr, uint32_t millivolts, VrmBatch *out)
{
  if (!baseAddr || !out) return false;
  *out = VrmBatch{};
  if (millivolts > 0) {
    out->addrs[0] = baseAddr;
    out->vals[0] = millivolts;
    out->addrs[1] = baseAddr + 8u;
    out->vals[1] = 7u;
    out->addrs[2] = baseAddr + 4u;
    out->vals[2] = 1u;
    out->count = 3u;
  } else {
    out->addrs[0] = baseAddr + 8u;
    out->vals[0] = 7u;
    out->addrs[1] = baseAddr + 4u;
    out->vals[1] = 1u;
    out->count = 2u;
  }
  return true;
}

inline bool vrmEncodeDisable(uint32_t baseAddr, VrmBatch *out)
{
  if (!baseAddr || !out) return false;
  *out = VrmBatch{};
  // Disable before clearing mode so the regulator never switches mode while enabled.
  out->addrs[0] = baseAddr + 4u;
  out->vals[0] = 0u;
  out->addrs[1] = baseAddr + 8u;
  out->vals[1] = 0u;
  out->count = 2u;
  return true;
}

const char *muyu_adsp_stage_name(int stage);
int muyu_adsp_survey(MuyuAdspSurvey *out);
// Source compatibility for the Stage 2 power client. USB no longer owns audio.
inline void muyu_adsp_bind_audio_owner(IOService *) {}
bool adspClientRequested();
void muyu_adsp_start();
void muyu_adsp_request_stop(void);
void muyu_adsp_snapshot(MuyuAdspStatus *st);

}  // namespace muyuadsp

extern "C" int muyu_adsp_vrm_enable(const char *resource, uint32_t millivolts);
extern "C" int muyu_adsp_vrm_disable(const char *resource);

// Opt-in sensors transport ABI (muyu-sensors=1, default 0). Zero side effects when disabled.
typedef void (*MuyuAdspQrtrRxFn)(void *context, uint32_t port, uint32_t node, uint32_t from_port,
                                 const uint8_t *data, uint32_t length);
typedef void (*MuyuAdspQrtrSvcFn)(void *context, uint32_t service, uint32_t instance,
                                  uint32_t node, uint32_t port, int added);

extern "C" int muyu_adsp_sensors_enabled(void);
extern "C" int muyu_adsp_qrtr_register_port(uint32_t service, uint32_t instance, uint32_t port,
                                            MuyuAdspQrtrRxFn receive, void *context);
extern "C" int muyu_adsp_qrtr_unregister_port(uint32_t port);
extern "C" int muyu_adsp_qrtr_send_data(uint32_t from_port, uint32_t node, uint32_t port,
                                        const uint8_t *data, uint32_t length);
extern "C" int muyu_adsp_qrtr_find_remote(uint32_t service, uint32_t *node_out, uint32_t *port_out);
extern "C" void muyu_adsp_qrtr_set_service_hook(MuyuAdspQrtrSvcFn hook, void *context);
extern "C" void muyu_adsp_qrtr_set_data_hook(MuyuAdspQrtrRxFn hook, void *context);
extern "C" uint32_t muyu_adsp_qrtr_servloc_answered(void);
extern "C" void muyu_adsp_sensors_set_power_paused(int paused);
extern "C" void muyu_adsp_sensors_get_status(muyuadsp::MuyuAdspSensorsStatus *out);
