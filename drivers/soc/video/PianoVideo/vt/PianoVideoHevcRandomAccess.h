// SPDX-License-Identifier: BSD-2-Clause-Patent
// HEVC random access (IRAP / IDR / CRA / BLA / RASL / RADL) state machine for seek & DropNoOutput handling.
#pragma once
#include <stdint.h>
#include "PianoVideoHEVC.h"

namespace pianovideo {
namespace hevc {

enum class RaAction : uint8_t {
  Decode = 0,
  PrependParamsAndDecode = 1,
  DropNoOutput = 2,
  RejectWaitIrap = 3,
};

struct RandomAccessState {
  bool awaitingIrap = true;
  bool skipRasl = false;
  bool hadReference = false;
  uint32_t iraps = 0;
  uint32_t idrs = 0;
  uint32_t cras = 0;
  uint32_t droppedRasl = 0;
  uint32_t decodedRadl = 0;
  uint32_t prependedParams = 0;
  uint32_t resets = 0;

  void reset(bool isSeek = false)
  {
    awaitingIrap = true;
    skipRasl = false;
    hadReference = false;
    if (isSeek) ++resets;
  }

  RaAction classify(const Picture &pic, bool firstFrameInSession, bool restart = false)
  {
    if (pic.idr) {
      awaitingIrap = false;
      skipRasl = false;
      hadReference = true;
      ++iraps;
      ++idrs;
      const bool needParams = !pic.hasAllParams() || firstFrameInSession;
      if (needParams) ++prependedParams;
      return needParams ? RaAction::PrependParamsAndDecode : RaAction::Decode;
    }

    if (pic.cra || pic.bla) {
      // H.265 8.1.3 (HandleCraAsBlaFlag): a seek/jump marked ResetDecoderBeforeDecoding starts a new
      // sequence at CRA as BLA_W_LP, so its following RASL pictures have no references and must be skipped.
      const bool craAsBla = restart && pic.cra;
      const bool needSkip = awaitingIrap || !hadReference || pic.bla || craAsBla;
      awaitingIrap = false;
      skipRasl = needSkip;
      hadReference = true;
      ++iraps;
      if (pic.cra) ++cras;
      if (craAsBla) ++resets;
      const bool needParams = !pic.hasAllParams() || needSkip || firstFrameInSession;
      if (needParams) ++prependedParams;
      return needParams ? RaAction::PrependParamsAndDecode : RaAction::Decode;
    }

    if (awaitingIrap) {
      if (firstFrameInSession) return RaAction::RejectWaitIrap;
      ++droppedRasl;
      return RaAction::DropNoOutput;
    }

    if (pic.rasl) {
      if (skipRasl) {
        ++droppedRasl;
        return RaAction::DropNoOutput;
      }
      return RaAction::Decode;
    }

    if (pic.radl) {
      ++decodedRadl;
      return RaAction::Decode;
    }

    // Trailing / TSA / STSA picture closes the open-GOP RADL/RASL window once decoded.
    skipRasl = false;
    hadReference = true;
    return RaAction::Decode;
  }
};

}  // namespace hevc
}  // namespace pianovideo
