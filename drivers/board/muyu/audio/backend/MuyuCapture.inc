// SPDX-License-Identifier: BSD-2-Clause-Patent
// Full-duplex AudioReach capture pipeline and WCD9395 mic self-test on upper PCM half.

static void wakeCaptureJob() { wakeAudio(); }

struct Capture {
  static constexpr unsigned kChannels = 2u;
  static constexpr unsigned kPeriodFrames = 240u;
  static constexpr unsigned kPeriodBytes = kPeriodFrames * kChannels * sizeof(int16_t);
  static constexpr unsigned kSlots = 16u;
  static constexpr unsigned kDepth = 4u;
  static constexpr unsigned kFifoFrames = 16384u;
  static constexpr unsigned kDataPort = AR_PORT_DATA + 1u;
  static_assert(kSlots * kPeriodBytes <= muyupcm::pcmDirectionBytes, "capture slots exceed upper PCM half");

  enum Phase { Idle, ClockUp, HardwareOn, Graph, HardwareOff, ClockDown };

  bool initialized = false, hardwareAvailable = false, readyPublished = false, wasReady = false;
  Phase phase = Idle;
  ArMicPlan plan = {};
  ArSeq clocks = {};
  ArSeq graph = {};
  ArPump pump = {};
  uint8_t packet[512] = {};
  unsigned bytes = 0;
  bool pendingIsData = false;
  uint64_t deadline = 0, due = 0, lastStats = 0;
  uint32_t epoch = 0, openedEpoch = 0, tokenBase = 0;
  bool want = false, clientWant = false, attempted = false, dspLost = false, disabled = false, streaming = false;
  uint32_t tapClients = 0;
  PianoTapHeader *tap = nullptr;
  bool sleeping = false;
  uint32_t sleepReqSeq = 0, sleepAckSeq = 0;
  int16_t fifo[kFifoFrames][kChannels] = {};
  unsigned wr = 0, rd = 0, frames = 0, level = 100u, starts = 0, stops = 0, dropped = 0, prmReleased = 0;
  bool mute = false;
  bool micTestArmed = false, micTestStarted = false, micTestStopping = false, micTestDone = false;
  uint64_t micTestStartAt = 0, micTestStopAt = 0;
  AudioCapturePcm micTestPcm = {};
  uint32_t lastClockUndoErr = 0, lastGraphUndoErr = 0, midStreamRestarts = 0;
  bool wantRecovery = false;

  bool enabled() const { return gCfg.coreAudioMic || gCfg.micTest; }
  bool active() const { return phase != Idle; }
  bool commandPending() const {
    return ((phase == ClockUp || phase == ClockDown) && clocks.state == ArSeqWaiting) ||
           (phase == Graph && graph.state == ArSeqWaiting);
  }
  bool usable() const { return hardwareAvailable && !disabled && !dspLost && gAudio.ready; }
  bool needsStartLocked() const { return want && (!attempted || openedEpoch != epoch); }

  void setPropStr(const char *k, const char *v) {
    if (auto *owner = audioOwner()) owner->setProperty(k, v);
  }
  void setPropU32(const char *k, uint64_t v) {
    if (auto *owner = audioOwner()) owner->setProperty(k, v, 32);
  }
  void setPropU64(const char *k, uint64_t v) {
    if (auto *owner = audioOwner()) owner->setProperty(k, v, 64);
  }

  void setPhase(Phase p, const char *label) {
    phase = p;
    setPropStr("CaptureStartupPhase", label);
  }

  void startJob(bool on) {
    setPhase(on ? HardwareOn : HardwareOff, on ? "enabling capture hardware" : "disabling capture hardware");
  }

  void initIfNeeded() {
    if (initialized || !gAudioLock) return;
    initialized = true;
    hardwareAvailable = muyucapture::initializeHardwareJobs(gAudioLock, wakeCaptureJob);
    if (!hardwareAvailable) {
      disabled = true;
      setPropStr("CaptureStartupPhase", "hardware work allocation failed");
    }
  }

  void updateWantLocked() {
    const bool next = clientWant || tapClients > 0u;
    if (want == next) return;
    want = next;
    ++epoch;
    frames = wr = rd = 0;
  }

  void requestLocked(bool input) {
    if (clientWant != input) {
      clientWant = input;
      frames = wr = rd = 0;
    }
    updateWantLocked();
  }

  uint32_t tapGainQ15Locked() const {
    return level == 0u ? 0u : uint32_t(piano_audio_input_q15(int(level)));
  }

  void setTapLocked(PianoTapHeader *header) {
    tap = header;
    if (!tap) return;
    __atomic_store_n(&tap->gain_q15, tapGainQ15Locked(), __ATOMIC_RELAXED);
    __atomic_store_n(&tap->muted, mute ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&tap->clients, tapClients, __ATOMIC_RELAXED);
  }

  int tapClientLocked(int delta) {
    if (delta > 0) {
      ++tapClients;
      if (tap) __atomic_add_fetch(&tap->opens, 1u, __ATOMIC_RELAXED);
    } else if (delta < 0 && tapClients > 0u) {
      --tapClients;
    }
    if (tap) __atomic_store_n(&tap->clients, tapClients, __ATOMIC_RELAXED);
    updateWantLocked();
    return int(tapClients);
  }

  unsigned popLocked(int16_t *dst, unsigned count) {
    if (!want || !dst || !count) return 0;
    const unsigned n = count < frames ? count : frames;
    if (!n) return 0;
    const unsigned first = n < kFifoFrames - rd ? n : kFifoFrames - rd;
    if (first) memcpy(dst, fifo[rd], first * sizeof(fifo[0]));
    if (n > first) memcpy(dst + first * kChannels, fifo, (n - first) * sizeof(fifo[0]));
    rd = (rd + n) % kFifoFrames;
    frames -= n;
    if (mute || level == 0u) {
      bzero(dst, n * sizeof(fifo[0]));
    } else if (level != 100u) {
      const int32_t gainQ15 = piano_audio_input_q15(int(level));
      for (unsigned i = 0; i < n * kChannels; ++i) dst[i] = int16_t((int32_t(dst[i]) * gainQ15) >> 15);
    }
    return n;
  }

  void controlLocked(int gain, int muted) {
    if (gain >= 0) level = gain > 100 ? 100u : uint32_t(gain);
    if (muted >= 0) mute = muted != 0;
    if (tap) {
      __atomic_store_n(&tap->gain_q15, tapGainQ15Locked(), __ATOMIC_RELAXED);
      __atomic_store_n(&tap->muted, mute ? 1u : 0u, __ATOMIC_RELAXED);
    }
  }

  void adjustAfterSleep(uint64_t sleptMs) {
    if (deadline) deadline += sleptMs;
    if (due) due += sleptMs;
    if (lastStats) lastStats += sleptMs;
    if (micTestStartAt) micTestStartAt += sleptMs;
    if (micTestStopAt) micTestStopAt += sleptMs;
    for (unsigned s = 0; s < AR_PUMP_MAX_SLOTS; ++s) {
      if (pump.busy[s]) pump.sent_ms[s] += uint32_t(sleptMs);
    }
  }

  uint64_t nextDeadline(uint64_t now) {
    if (!enabled()) return 0;
    uint64_t dl = due;
    if (phase == ClockUp || phase == ClockDown) {
      if (clocks.state == ArSeqWaiting && deadline && (!dl || deadline < dl)) dl = deadline;
    } else if (phase == Graph) {
      if (graph.state == ArSeqWaiting && deadline && (!dl || deadline < dl)) dl = deadline;
      if (streaming) {
        const uint64_t nextPoll = lastStats ? lastStats + 1000ULL : now + 20ULL;
        if (!dl || nextPoll < dl) dl = nextPoll;
      }
    } else if (phase == HardwareOn || phase == HardwareOff) {
      const uint64_t poll = now + 20ULL;
      if (!dl || poll < dl) dl = poll;
    } else if (phase == Idle && !audioStopping() && usable()) {
      bool wantStart = false;
      if (gAudioLock) {
        IOLockLock(gAudioLock);
        wantStart = needsStartLocked() && !sleeping;
        IOLockUnlock(gAudioLock);
      }
      if (wantStart) {
        const uint64_t poll = now + 5ULL;
        if (!dl || poll < dl) dl = poll;
      }
    }
    if (gCfg.micTest && micTestArmed && !micTestStarted && micTestStartAt && (!dl || micTestStartAt < dl)) {
      dl = micTestStartAt;
    }
    if (gCfg.micTest && micTestStarted && !micTestStopping && micTestStopAt && (!dl || micTestStopAt < dl)) {
      dl = micTestStopAt;
    }
    return dl;
  }

  void publishFailure(const ArSeq &s) {
    setPropStr("CaptureLastFailedStep", ar_seq_step_name(&s, s.failed_step));
    setPropU32("CaptureLastGraphError", uint64_t(s.error));
    setPropU32("CaptureLastDSPStatus", s.error_status);
    say("capture failed step=%s error=%d dspStatus=%#x undoErr=%u",
        ar_seq_step_name(&s, s.failed_step), s.error, s.error_status, s.undo_errors);
  }

  static bool mapUncertain(const ArSeq &s) {
    return s.dsp_down || s.undo_errors ||
           (s.timed_out_step >= 0 &&
            (s.handle != 0 || !strcmp(ar_seq_step_name(&s, s.timed_out_step), "map the capture buffer")));
  }
  static bool clockUncertain(const ArSeq &s) { return s.dsp_down || s.undo_errors; }

  void enterIdle() {
    if (gAudioLock) {
      IOLockLock(gAudioLock);
      frames = rd = wr = 0;
      if (wantRecovery && !disabled && !dspLost && want && epoch == openedEpoch && !sleeping && !audioStopping()) {
        wantRecovery = false;
        ++midStreamRestarts;
        attempted = false;
        say("capture CoreAudio mid-stream recovery attempt=%u", midStreamRestarts);
      } else {
        wantRecovery = false;
      }
      IOLockUnlock(gAudioLock);
    } else {
      wantRecovery = false;
    }
    setPhase(Idle, disabled ? "capture unavailable" : "idle");
  }

  bool stillWanted() {
    if (!gAudioLock) return false;
    IOLockLock(gAudioLock);
    const bool keep = want && epoch == openedEpoch && !sleeping && !audioStopping();
    IOLockUnlock(gAudioLock);
    return keep && !disabled;
  }

  bool sendPending(uint64_t now) {
    if (!bytes) return true;
    const int rc = sendAudio(packet, bytes);
    if (rc == QcomGlinkOk) {
      const bool wasData = pendingIsData;
      bytes = 0;
      due = 0;
      if (!wasData) deadline = now + 1000ULL;
      return true;
    }
    if (rc == QcomGlinkAgain) {
      due = now + 1ULL;
      return false;
    }
    bytes = 0;
    due = 0;
    if (phase == Graph) {
      streaming = false;
      ar_seq_abort(&graph, ArSeqErrAnswer, 0);
    } else if (phase == ClockUp || phase == ClockDown) {
      ar_seq_abort(&clocks, ArSeqErrAnswer, 0);
    }
    return false;
  }

  void sendStep(ArSeq &s, uint64_t now, bool allow) {
    if (s.state == ArSeqWaiting && now >= deadline) ar_seq_timeout(&s);
    if (!allow || bytes || !audioUp()) return;
    const unsigned sz = ar_seq_next(&s, packet, sizeof(packet));
    if (sz) {
      pendingIsData = false;
      bytes = sz;
      (void)sendPending(now);
    }
  }

  void closeClocks() {
    if (dspLost) ar_seq_abort(&clocks, ArSeqErrDspDown, 1);
    else ar_seq_stop(&clocks);
    setPhase(ClockDown, "releasing capture PRM votes");
  }

  void begin() {
    if (!gAudioLock) return;
    IOLockLock(gAudioLock);
    const bool beginNow = needsStartLocked();
    if (beginNow) {
      if (openedEpoch != epoch) midStreamRestarts = 0;
      openedEpoch = epoch;
      attempted = true;
      wantRecovery = false;
      frames = wr = rd = 0;
    }
    IOLockUnlock(gAudioLock);
    if (!beginNow) return;
    if (!muyupcm::preparePcmWindow()) {
      setPropStr("CaptureStartupPhase", "PCM mapping unavailable");
      return;
    }
    ar_mic_defaults(&plan);
    plan.buffer_phys = muyupcm::pcmIova + muyupcm::pcmDirectionBytes;
    plan.buffer_bytes = muyupcm::pcmDirectionBytes;
    tokenBase = 0x20000000u | ((openedEpoch & 0x1ffffu) << 10);
    unsigned count = 0;
    const ArStep *steps = ar_capture_clock_steps(&count);
    ar_seq_init(&clocks, steps, count, AR_PORT_APM, AR_PORT_PRM, tokenBase, &plan);
    prmReleased = 0;
    setPropU32("CapturePRMAccepted", 0u);
    setPropU32("CapturePRMReleased", 0u);
    setPhase(ClockUp, "requesting capture PRM votes");
  }

  void startGraph() {
    unsigned count = 0;
    const ArStep *steps = ar_capture_graph_steps(&count);
    ar_seq_init(&graph, steps, count, AR_PORT_APM, AR_PORT_PRM, tokenBase + 0x200u, &plan);
    streaming = false;
    pump = {};
    setPhase(Graph, "opening microphone and capture graphs");
  }

  void copyPeriod(const ArAnswer &answer) {
    const unsigned bytesCount = answer.data_bytes;
    const unsigned n = bytesCount / (kChannels * sizeof(int16_t));
    if (!n || answer.offset > kPeriodBytes || bytesCount > kPeriodBytes - answer.offset) return;
    const unsigned offset = muyupcm::pcmDirectionBytes + pump.last_slot * kPeriodBytes + answer.offset;
    void *src = muyupcm::pcmAt(offset);
    muyupcm::dmaInvalidate(src, bytesCount);
    const auto *samples = static_cast<const int16_t *>(src);
    if (gCfg.micTest) {
      for (unsigned i = 0; i < n * kChannels; ++i) audio_capture_sample(&micTestPcm, samples[i]);
      return;
    }
    if (!gAudioLock) return;
    const uint32_t stampMs = uint32_t(nowMs());
    IOLockLock(gAudioLock);
    if (want && epoch == openedEpoch) {
      if (tap) {
        audio_tap_write2(tap, samples, n, tapGainQ15Locked(), mute ? 1 : 0, stampMs);
      }
      if (clientWant) {
        const unsigned discard = n > (kFifoFrames - frames) ? n - (kFifoFrames - frames) : 0u;
        if (discard) {
          rd = (rd + discard) % kFifoFrames;
          frames -= discard;
          dropped += discard;
        }
        const unsigned first = n < kFifoFrames - wr ? n : kFifoFrames - wr;
        memcpy(fifo[wr], samples, first * sizeof(fifo[0]));
        if (n > first) memcpy(fifo, samples + first * kChannels, (n - first) * sizeof(fifo[0]));
        wr = (wr + n) % kFifoFrames;
        frames += n;
      }
    }
    IOLockUnlock(gAudioLock);
  }

  void publishStats() {
    setPropU32("CaptureReturnedPeriods", pump.returned);
    setPropU64("CaptureReturnedBytes", pump.returned_bytes);
    setPropU32("CaptureDroppedFIFOFrames", dropped);
  }

  void disconnect(bool down) {
    disabled = true;
    wantRecovery = false;
    dspLost = down;
    bytes = 0;
    due = 0;
    if (phase == Graph) {
      ar_seq_abort(&graph, ArSeqErrDspDown, down);
      streaming = false;
    }
    if (phase == ClockUp || phase == ClockDown) ar_seq_abort(&clocks, ArSeqErrDspDown, down);
  }

  void receive(const uint8_t *data, unsigned length) {
    if (!enabled()) return;
    ArAnswer a{};
    const int kind = ar_parse(data, length, &a);
    if (phase == Graph && streaming && a.opcode == AR_OP_READ_DONE && a.src_domain == 2u && a.dst_domain == 3u &&
        a.dst_port == kDataPort && a.src_port == AR_IID_CAP_SHMEM && a.token >= pump.token_base &&
        a.token - pump.token_base < kSlots) {
      if (kind != ArReadDone || ar_pump_done(&pump, &a) < 0) {
        streaming = false;
        ar_seq_abort(&graph, ArSeqErrAnswer, 0);
        return;
      }
      if (pump.returned == 1u) {
        setPropU32("CaptureFirstReadBytes", a.data_bytes);
        setPropU32("CaptureFirstReadOffset", a.offset);
        setPropU32("CaptureReadDonePayloadBytes", a.payload_bytes);
      }
      copyPeriod(a);
      return;
    }
    ArSeq *s = phase == Graph ? &graph : (phase == ClockUp || phase == ClockDown ? &clocks : nullptr);
    if (s && s->state == ArSeqWaiting && a.dst_domain == 3u && a.dst_port == s->pending_port && a.token == s->pending_token) {
      const bool undo = s->pending_undo != 0;
      const unsigned step = undo ? s->undo_next : s->done;
      const int res = ar_seq_receive(s, data, length);
      if (s == &clocks && res != ArSeqIgnored) {
        setPropStr("CaptureLastPRMStep", ar_seq_step_name(s, int(step)));
        setPropU32("CaptureLastPRMStatus", s->last_status);
        if (res == ArSeqAdvanced) {
          if (undo) setPropU32("CapturePRMReleased", ++prmReleased);
          else setPropU32("CapturePRMAccepted", s->done);
        }
      }
    }
  }

  void runGraph(uint64_t now, bool allowCommand) {
    const bool wanted = stillWanted();
    if (!wanted && graph.state == ArSeqIdle) ar_seq_abort(&graph, ArSeqErrAbort, 0);
    if (graph.state == ArSeqUp && !wanted && (!streaming || !pump.in_flight)) {
      ar_seq_stop(&graph);
      streaming = false;
    }
    sendStep(graph, now, allowCommand);
    if (graph.state == ArSeqUp && !streaming && wanted) {
      uint64_t addr = 0;
      if (ar_dsp_address(plan.buffer_phys, plan.stream_id, &addr) ||
          ar_pump_init_capture(&pump, addr, graph.handle, kDataPort, kSlots, kPeriodBytes, kDepth, 1500u)) {
        ar_seq_abort(&graph, ArSeqErrBuild, 0);
        return;
      }
      pump.token_base = 0x60000000u | ((openedEpoch & 0xfffffu) << 4);
      streaming = true;
      lastStats = 0;
      ++starts;
      if (gAudioLock) {
        IOLockLock(gAudioLock);
        if (tap) __atomic_add_fetch(&tap->run, 1u, __ATOMIC_RELEASE);
        IOLockUnlock(gAudioLock);
      }
      if (gCfg.micTest && !micTestStopAt) micTestStopAt = now + 2000ULL;
      setPropU32("CaptureGraphStarts", starts);
      setPropU32("CaptureDSPHandle", graph.handle);
      setPropStr("CaptureStartupPhase", "streaming");
      say("capture stream running handle=%#x starts=%u", graph.handle, starts);
    }
    if (streaming && graph.state == ArSeqUp) {
      while (wanted && !bytes) {
        const int slot = ar_pump_free_slot(&pump);
        if (slot < 0) break;
        muyupcm::dmaInvalidate(muyupcm::pcmAt(muyupcm::pcmDirectionBytes + unsigned(slot) * kPeriodBytes), kPeriodBytes);
        const unsigned n = ar_pump_write(&pump, packet, sizeof(packet), uint32_t(now));
        if (!n) {
          streaming = false;
          ar_seq_abort(&graph, ArSeqErrBuild, 0);
          break;
        }
        pendingIsData = true;
        bytes = n;
        if (!sendPending(now)) break;
      }
      if (streaming && ar_pump_check(&pump, uint32_t(now))) {
        streaming = false;
        ar_seq_abort(&graph, ArSeqErrTimeout, 0);
      }
      if (!lastStats || now - lastStats >= 1000ULL) {
        publishStats();
        lastStats = now;
      }
    }
    if (graph.state == ArSeqDown || graph.state == ArSeqFailed) {
      lastGraphUndoErr = graph.undo_errors;
      if (graph.error && graph.error != ArSeqErrAbort) publishFailure(graph);
      if (mapUncertain(graph)) disabled = true;
      if (graph.state == ArSeqFailed && !disabled && !dspLost && stillWanted() && midStreamRestarts < 3u) {
        wantRecovery = true;
      }
      if (graph.state == ArSeqDown) setPropU32("CaptureGraphStops", ++stops);
      publishStats();
      streaming = false;
      startJob(false);
    }
  }

  void runMicTest(uint64_t now) {
    if (!gCfg.micTest || micTestDone) return;
    if (!micTestArmed && gAudio.ready && !linkBroken() && !(slaveBits() & MUYU_ADSP_SMP2P_FATAL)) {
      micTestArmed = true;
      micTestStartAt = now + 5000ULL;
      say("muyu mic-test: SPF ready, starting capture in 5s");
    }
    if (micTestArmed && !micTestStarted && now >= micTestStartAt) {
      micTestStarted = true;
      micTestPcm = {};
      if (gAudioLock) {
        IOLockLock(gAudioLock);
        requestLocked(true);
        IOLockUnlock(gAudioLock);
      }
      say("muyu mic-test: requesting capture");
    }
    if (micTestStarted && !micTestStopping && micTestStopAt && now >= micTestStopAt) {
      micTestStopping = true;
      if (gAudioLock) {
        IOLockLock(gAudioLock);
        requestLocked(false);
        IOLockUnlock(gAudioLock);
      }
      say("muyu mic-test: stopping capture after 2s window returned=%u errors=%u frames=%llu nonzero=%llu",
          pump.returned, pump.errors, static_cast<unsigned long long>(micTestPcm.frames),
          static_cast<unsigned long long>(micTestPcm.nonzero));
    }
    if (micTestStopping && phase == Idle) {
      micTestDone = true;
      const uint64_t meanSq = micTestPcm.frames ? micTestPcm.squares / micTestPcm.frames : 0ULL;
      say("muyu mic-test: DONE returned=%u errors=%u dropped=%u frames=%llu nonzero=%llu peak=%u clipped=%llu "
          "meanSq=%llu clkUndo=%u graphUndo=%u",
          pump.returned, pump.errors, dropped, static_cast<unsigned long long>(micTestPcm.frames),
          static_cast<unsigned long long>(micTestPcm.nonzero), micTestPcm.peak,
          static_cast<unsigned long long>(micTestPcm.clipped), static_cast<unsigned long long>(meanSq),
          lastClockUndoErr, lastGraphUndoErr);
    }
  }

  void tick(bool allowCommand) {
    if (!enabled()) return;
    initIfNeeded();
    if (gAudio.ready) wasReady = true;
    const uint64_t now = nowMs();

    if (gCfg.coreAudioMic && !readyPublished && gAudio.ready && !linkBroken() && !(slaveBits() & MUYU_ADSP_SMP2P_FATAL)) {
      readyPublished = true;
      if (hardwareAvailable) {
        audioReady(2u);
        say("audio CoreAudio capture transport ready");
      }
    }

    runMicTest(now);

    bool isSleeping = false;
    uint32_t reqSleepSeq = 0;
    if (gAudioLock) {
      IOLockLock(gAudioLock);
      isSleeping = sleeping;
      reqSleepSeq = sleepReqSeq;
      IOLockUnlock(gAudioLock);
    }

    if ((wasReady && !gAudio.ready) || linkBroken() || (slaveBits() & MUYU_ADSP_SMP2P_FATAL)) {
      if (phase != Idle && !dspLost) disconnect(true);
    }

    if (phase == Idle) {
      if (gAudioLock && sleepAckSeq != reqSleepSeq) {
        IOLockLock(gAudioLock);
        sleepAckSeq = reqSleepSeq;
        IOLockUnlock(gAudioLock);
      }
      if (!isSleeping && !audioStopping() && usable()) begin();
      return;
    }

    if (!sendPending(now) && bytes) return;

    switch (phase) {
      case Idle:
        return;
      case ClockUp:
        if (!stillWanted() && clocks.state == ArSeqIdle) ar_seq_abort(&clocks, ArSeqErrAbort, 0);
        sendStep(clocks, now, allowCommand);
        if (clocks.state == ArSeqUp) {
          if (stillWanted()) startJob(true);
          else closeClocks();
        } else if (clocks.state == ArSeqFailed) {
          lastClockUndoErr = clocks.undo_errors;
          if (clocks.error != ArSeqErrAbort) publishFailure(clocks);
          if (clockUncertain(clocks)) disabled = true;
          if (!disabled && !dspLost && stillWanted() && midStreamRestarts < 3u) wantRecovery = true;
          enterIdle();
        }
        return;
      case HardwareOn: {
        void *const owner = audioOwner();
        if (!stillWanted() && !muyucapture::hasHardwareAction(muyucapture::captureHardwareOn)) {
          closeClocks();
          return;
        }
        const int rc = muyucapture::runHardwareAction(muyucapture::captureHardwareOn, owner);
        if (rc != ArLocalPending) {
          setPropU32("CaptureHardwareOnResult", uint32_t(rc));
          if (!rc && stillWanted()) {
            startGraph();
          } else {
            if (rc && !disabled && !dspLost && stillWanted() && midStreamRestarts < 3u) wantRecovery = true;
            startJob(false);
          }
        }
        return;
      }
      case Graph:
        runGraph(now, allowCommand);
        return;
      case HardwareOff: {
        void *const owner = audioOwner();
        const int rc = muyucapture::runHardwareAction(muyucapture::captureHardwareOff, owner);
        if (rc != ArLocalPending) {
          setPropU32("CaptureHardwareOffResult", uint32_t(rc));
          if (rc) {
            disabled = true;
            enterIdle();
            setPropStr("CaptureStartupPhase", "hardware stop unconfirmed; capture votes retained");
          } else {
            closeClocks();
          }
        }
        return;
      }
      case ClockDown:
        sendStep(clocks, now, allowCommand);
        if (clocks.state == ArSeqDown || clocks.state == ArSeqFailed) {
          lastClockUndoErr = clocks.undo_errors;
          if (clockUncertain(clocks)) {
            disabled = true;
            publishFailure(clocks);
          }
          enterIdle();
        }
        return;
    }
  }

  void requestStopFromThread() {
    if (gAudioLock) {
      IOLockLock(gAudioLock);
      requestLocked(false);
      sleeping = true;
      IOLockUnlock(gAudioLock);
    }
    tick(true);
  }

  void abortOnShutdown() {
    if (phase == Idle) return;
    wantRecovery = false;
    streaming = false;
    bytes = 0;
    due = 0;
    if (phase == Graph) ar_seq_abort(&graph, ArSeqErrDspDown, 1);
    muyucapture::cancelHardwareJobs();
    (void)muyucapture::captureHardwareOff(audioOwner());
    if (phase == ClockUp || phase == ClockDown || phase == HardwareOn || phase == HardwareOff) {
      ar_seq_abort(&clocks, ArSeqErrDspDown, 1);
    }
    enterIdle();
  }
} capture;
