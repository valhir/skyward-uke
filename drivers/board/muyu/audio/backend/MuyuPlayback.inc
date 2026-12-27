// SPDX-License-Identifier: BSD-3-Clause
// Included in the GLINK worker. No concurrent owners of the packet or the bus.
struct Playback {
  Window pins, reset[4], lpi;
  muyuaudio::PlaybackAmps amps;
  uint32_t saved[4], changed;
  ArSpeakerPlan plan;
  ArStep steps[32];
  ArSeq seq;
  ArPump pcm;
  uint8_t packet[512];
  uint32_t bytes;
  uint64_t due, timeout, health, end;
  bool started, running, streaming, bad, tone;
  int lastSlotTestSlot = -1;
  uint64_t slotTestStartAt = 0;
  static constexpr unsigned period = 480 * 4 * 2;

  // Core Audio live transport state (guarded by gAudioLock across callbacks and worker).
  PianoOutputSink outputSink{};
  uint32_t volume = 100, volumeLeft = 100, volumeRight = 100;
  uint32_t playbackEpoch = 0, openedEpoch = 0, failedEpoch = 0, generation = 0;
  uint32_t starts = 0, stops = 0, midStreamRestarts = 0, coreProbeAttempts = 0;
  int32_t lastLeftGainQ15 = 0, lastRightGainQ15 = 0;
  bool mute = false, requested = false, swapLR = false, attenDirty = false, eqEnabled = false, eqDirty = false;
  bool drcEnabled = true;
  unsigned acfSlot = 0u;
  muyuaudio::SpeakerEq speakerEq{};
  muyuaudio::SpeakerDrc speakerDrc{};
  uint16_t targetAtten = muyuaudio::kDefaultCoreAudioAtten, appliedAtten = 0;
  bool coreReady = false, speakerFailed = false, sleeping = false, unmapUncertain = false;
  uint32_t sleepReqSeq = 0, sleepAckSeq = 0;
  bool priming = false, primeHaveBase = false, readyNotified = false, needUnmute = false, mutedOnStop = false;
  uint64_t periodTicks = 0, primeBaseHost = 0, primeAnchor = 0, lastRxTime = 0, coreProbeNextMs = 0;
  uint64_t periods = 0, zeroPadPeriods = 0, missingFrames = 0, maxReturnUs = 0, lastReturnUs = 0;

  bool acquire(uint16_t atten = 0x100) {
    if (!mapWindow(pins, 0xf12c000, 8192)) return false;
    amps.bus.base = reinterpret_cast<volatile uint32_t *>(pins.va);
    for (unsigned i = 0; i < 4; ++i) {
      if (!mapWindow(reset[i], 0xf100000 + muyuaudio::kAmps[i].resetGpio * 4096u, 4096)) return false;
      amps.bus.reset[i] = reinterpret_cast<volatile uint32_t *>(reset[i].va);
    }
    if (!amps.bus.probe(amps.ids, sleepUs, true, true) || !amps.preset(sleepUs, atten, acfSlot)) return false;
    appliedAtten = atten;
    if (!gCfg.coreAudio) say("play Music muted matched=%#x", unsigned(amps.ids.matched));
    return muyupcm::preparePcmWindow();
  }

  void off() {
    amps.shutdown();
    for (auto &w : reset) unmapWindow(w);
    unmapWindow(pins);
  }

  void report() {
    say("play SYSST=%x/%x/%x/%x TEMP=%x/%x/%x/%x", amps.status[0], amps.status[1], amps.status[2], amps.status[3],
        amps.temp[0], amps.temp[1], amps.temp[2], amps.temp[3]);
  }

  void restoreLpiMux() {
    if (!lpi.va) return;
    while (changed) {
      --changed;
      wr(lpi, changed * 4096u, saved[changed]);
    }
  }

  void finish() {
    off();
    restoreLpiMux();
    unmapWindow(lpi);
    changed = 0;
    bytes = 0;
    streaming = false;
    running = false;
    if (gCfg.coreAudio) {
      if (seq.state == ArSeqDown && !seq.error && !seq.undo_errors) ++stops;
      if (auto *owner = audioOwner()) {
        owner->setProperty("PlaybackGraphStops", stops, 32);
        owner->setProperty("PlaybackLastReturnedPeriods", pcm.returned, 32);
        owner->setProperty("PlaybackLastMaxReturnUs", maxReturnUs, 64);
      }
      say("play CoreAudio end starts=%u stops=%u error=%d step=%d status=%#x undo=%u periods=%llu zero-pad=%llu "
          "missing=%llu max-return-us=%llu sent=%u done=%u",
          starts, stops, seq.error, seq.failed_step, seq.error_status, seq.undo_errors,
          (unsigned long long)periods, (unsigned long long)zeroPadPeriods, (unsigned long long)missingFrames,
          (unsigned long long)maxReturnUs, pcm.sent, pcm.returned);
    } else {
      say("play end error=%d step=%d status=%#x undo=%u sent=%u done=%u errors=%u bad=%u",
          seq.error, seq.failed_step, seq.error_status, seq.undo_errors,
          pcm.sent, pcm.returned, pcm.errors, unsigned(bad));
    }
  }

  uint64_t nextDeadline(uint64_t now) {
    if (!gCfg.coreAudio) {
      if (running) return due ? due : (now ? now : 1u);
      if (gCfg.slotTest && !started && slotTestStartAt) return slotTestStartAt;
      return 0u;
    }
    bool pendingStart = false, isSleeping = false;
    if (gAudioLock) {
      IOLockLock(gAudioLock);
      isSleeping = sleeping;
      const uint32_t curEpoch = playbackEpoch;
      pendingStart = requested && coreReady && !isSleeping && !speakerFailed &&
                     !linkBroken() && !(slaveBits() & MUYU_ADSP_SMP2P_FATAL) &&
                     failedEpoch != curEpoch;
      IOLockUnlock(gAudioLock);
    }
    if (!running && !coreReady && !isSleeping && coreProbeAttempts > 0u &&
        coreProbeAttempts < 30u && coreProbeNextMs) {
      return coreProbeNextMs;
    }
    return muyuaudio::CoreAudioSessionPolicy::nextWorkerDeadline(
        running, due, coreReady && !speakerFailed, pendingStart, now);
  }

  void adjustAfterSleep(uint64_t sleptMs) {
    muyuaudio::CoreAudioSessionPolicy::adjustDeadline(due, sleptMs);
    muyuaudio::CoreAudioSessionPolicy::adjustDeadline(timeout, sleptMs);
    muyuaudio::CoreAudioSessionPolicy::adjustDeadline(health, sleptMs);
    muyuaudio::CoreAudioSessionPolicy::adjustDeadline(end, sleptMs);
    muyuaudio::CoreAudioSessionPolicy::adjustDeadline(coreProbeNextMs, sleptMs);
    muyuaudio::CoreAudioSessionPolicy::adjustDeadline(slotTestStartAt, sleptMs);
    for (unsigned s = 0; s < AR_PUMP_MAX_SLOTS; ++s) {
      if (pcm.busy[s]) pcm.sent_ms[s] += uint32_t(sleptMs);
    }
  }

  int mux() {
    if (!mapWindow(lpi, 0x6e86000, 0x4000)) return -1;
    for (unsigned i = 0; i < 4; ++i) {
      const unsigned v = rd(lpi, i * 4096);
      if (v == ~0u || ((v >> 2) & 15) > 2) return -1;
      saved[i] = v;
      const unsigned cfg = (v & ~0x3ffu) | 0x2c8u | (i == 3 ? 1u : 0u);
      wr(lpi, i * 4096, cfg);
      ++changed;
      if ((rd(lpi, i * 4096) & 0x3ffu) != (cfg & 0x3ffu)) return -1;
    }
    say("play LPI6-9 active");
    return 0;
  }

  bool buildSpeakerPlan(uint32_t bufBytes, uint32_t tokenBase) {
    ar_speaker_defaults(&plan);
    plan.buffer_phys = muyupcm::pcmIova;
    plan.buffer_bytes = bufBytes;
    plan.owner = this;
    plan.amps_on = [](void *p) {
      auto &owner = *static_cast<Playback *>(p);
      const bool ok = owner.amps.powerMuted(sleepUs);
      owner.report();
      return ok ? 0 : -1;
    };
    plan.amps_off = [](void *p) {
      static_cast<Playback *>(p)->off();
      return 0;
    };
    unsigned n = 0, m = 0;
    const auto votes = ar_va_hold_steps(AR_HOLD_VOTES, &n);
    const auto speaker = ar_speaker_steps(&m);
    if (!votes || !n || n + m + 1 > 32) return false;
    for (unsigned i = 0; i < n; ++i) steps[i] = votes[i];
    auto &pin = steps[n++];
    pin.name = "LPI pinmux";
    pin.local = [](const ArSeq *s) {
      return static_cast<Playback *>(static_cast<ArSpeakerPlan *>(s->context)->owner)->mux();
    };
    pin.undo_local = [](const ArSeq *s) {
      static_cast<Playback *>(static_cast<ArSpeakerPlan *>(s->context)->owner)->restoreLpiMux();
      return 0;
    };
    for (unsigned i = 0; i < m; ++i) steps[n++] = speaker[i];
    ar_seq_init(&seq, steps, n, 3, 7, tokenBase, &plan);
    return true;
  }

  void begin() {
    seq = {};
    started = true;
    lastSlotTestSlot = -1;
    if (!acquire(gCfg.slotTest ? muyuaudio::kDefaultCoreAudioAtten : 0x100)) {
      bad = true;
      say("play setup failed ids=%x ch=%u reg=%x",
          amps.ids.matched, amps.failedChannel, amps.failedRegister);
      finish();
      return;
    }
    if (!buildSpeakerPlan(muyupcm::pcmBytes, 0x1200)) {
      bad = true;
      finish();
      return;
    }
    running = true;
    end = nowMs() + 8000;
  }

  void receive(const uint8_t *p, unsigned len, uint64_t rxTime = 0) {
    if (!running) return;
    if (seq.state == ArSeqWaiting) {
      const bool wasUnmapUndo = seq.pending_undo && seq.pending_opcode == AR_OP_MEM_UNMAP;
      const int rc = ar_seq_receive(&seq, p, len);
      if (rc == ArSeqError && wasUnmapUndo) unmapUncertain = true;
      if (rc != ArSeqIgnored) {
        if (!gCfg.coreAudio) {
          say("play ack token=%x op=%x status=%x",
              seq.pending_token, seq.last_opcode, seq.last_status);
        }
        due = 0;
      }
      return;
    }
    if (!streaming) return;
    ArAnswer a{};
    if (ar_parse(p, len, &a) == ArWriteDone && a.src_domain == 2 && a.dst_domain == 3 &&
        a.dst_port == AR_PORT_DATA && a.src_port == AR_IID_PLAY_SHMEM &&
        a.token >= pcm.token_base && a.token - pcm.token_base < 8) {
      if (ar_pump_done(&pcm, &a) < 0) {
        bad = true;
        return;
      }
      if (gCfg.coreAudio) {
        const uint64_t rxUs = nowUs(nullptr);
        if (lastReturnUs && rxUs > lastReturnUs) {
          const uint64_t gap = rxUs - lastReturnUs;
          if (gap > maxReturnUs) maxReturnUs = gap;
        }
        lastReturnUs = rxUs;
        lastRxTime = rxTime;
        if (priming) {
          const uint64_t base = rxTime - uint64_t(pcm.returned) * periodTicks;
          if (!primeHaveBase || int64_t(base - primeBaseHost) < 0) {
            primeBaseHost = base;
            primeHaveBase = true;
          }
          if (pcm.returned >= 4) {
            priming = false;
            primeAnchor = primeBaseHost + 4ULL * periodTicks;
            needUnmute = true;
          }
        }
      }
    }
  }

  void fill(unsigned slot) {
    auto *dst = static_cast<int16_t *>(muyupcm::pcmAt(slot * period));
    if (gCfg.slotTest) {
      const int active = muyuaudio::muyu_fill_slot_test_period(dst, pcm.sent, amps.audible);
      if (active >= 0 && active != lastSlotTestSlot) {
        say("play slot-test slot=%d sent=%u", active, pcm.sent);
      }
      lastSlotTestSlot = active;
      muyupcm::dmaClean(dst, period);
      return;
    }
    // 1 kHz triangle, peak 1024/32768. Fade over the first and last 10 ms.
    for (unsigned i = 0; i < 480; ++i) {
      int sample = 0;
      if (amps.audible && pcm.sent >= 16 && pcm.sent < 46) {
        const int x = i % 48;
        const int gain = pcm.sent == 16 ? int(i) : pcm.sent == 45 ? 479 - int(i) : 480;
        sample = (x < 12 ? x : x < 36 ? 24 - x : x - 48) * 1024 * gain / (12 * 480);
      }
      for (unsigned j = 0; j < 4; ++j) dst[4 * i + j] = int16_t(sample);
    }
    muyupcm::dmaClean(dst, period);
  }

  void fillCore(unsigned slot, bool pullNow, const PianoOutputSink &sink) {
    auto *dst = static_cast<int16_t *>(muyupcm::pcmAt(slot * period));
    if (!pullNow || !sink.pull) {
      bzero(dst, period);
      muyupcm::dmaClean(dst, period);
      return;
    }
    int16_t stereo[480 * 2];
    unsigned n = sink.pull(sink.context, stereo, 480, lastRxTime);
    if (n > 480) n = 480;
    uint32_t vol = 100, volL = 100, volR = 100;
    bool muted = false, swap = false, eqOn = false, resetEq = false, drcOn = true;
    if (gAudioLock) {
      IOLockLock(gAudioLock);
      vol = volume;
      volL = volumeLeft;
      volR = volumeRight;
      muted = mute;
      swap = swapLR;
      eqOn = eqEnabled;
      drcOn = drcEnabled;
      resetEq = eqDirty;
      eqDirty = false;
      IOLockUnlock(gAudioLock);
    }
    ++periods;
    if (n < 480) {
      ++zeroPadPeriods;
      missingFrames += 480u - n;
    }
    if (resetEq) {
      speakerEq.reset();
    }
    if (eqOn && n > 0u) {
      speakerEq.processStereoInPlace(stereo, n, true);
    }
    if (drcOn && n > 0u) {
      speakerDrc.processStereoInPlace(stereo, n, true);
    }
    const int32_t targetL = muyuaudio::muyu_channel_gain_q15(int(vol), int(volL), muted);
    const int32_t targetR = muyuaudio::muyu_channel_gain_q15(int(vol), int(volR), muted);
    muyuaudio::muyu_mix_stereo_to_tdm4_smooth(dst, stereo, n, lastLeftGainQ15, targetL,
                                             lastRightGainQ15, targetR, swap, muyuaudio::kSoftRampFrames);
    lastLeftGainQ15 = muyuaudio::muyu_ramp_end_gain_q15(lastLeftGainQ15, targetL, n, muyuaudio::kSoftRampFrames);
    lastRightGainQ15 = muyuaudio::muyu_ramp_end_gain_q15(lastRightGainQ15, targetR, n, muyuaudio::kSoftRampFrames);
    if (n < 480) bzero(dst + n * 4, (480 - n) * 8);
    muyupcm::dmaClean(dst, period);
  }

  void probeCoreReady() {
    ++coreProbeAttempts;
    Window p{}, r[4]{};
    if (!mapWindow(p, 0xf12c000, 8192)) {
      say("audio CoreAudio GPIO map failed attempt=%u", coreProbeAttempts);
      coreProbeNextMs = nowMs() + (coreProbeAttempts < 5u ? 2000u : 10000u);
      return;
    }
    muyuaudio::AmpBus bus{};
    bus.base = reinterpret_cast<volatile uint32_t *>(p.va);
    bool mapped = true;
    for (unsigned i = 0; i < 4; ++i) {
      if (!mapWindow(r[i], 0xf100000 + muyuaudio::kAmps[i].resetGpio * 4096u, 4096)) {
        mapped = false;
        break;
      }
      bus.reset[i] = reinterpret_cast<volatile uint32_t *>(r[i].va);
    }
    muyuaudio::Survey probed{};
    const bool idle = mapped && bus.probe(probed, sleepUs, true, false);
    for (auto &w : r) unmapWindow(w);
    unmapWindow(p);
#if __has_include(<MuyuAudioBank.h>)
    const bool hasBank = true;
#else
    const bool hasBank = false;
#endif
    if (!idle || probed.matched != 0xf || !hasBank || !muyupcm::preparePcmWindow()) {
      say("audio CoreAudio transport unavailable attempt=%u idle=%u matched=%#x bank=%u",
          coreProbeAttempts, unsigned(idle), unsigned(probed.matched), unsigned(hasBank));
      coreProbeNextMs = nowMs() + (coreProbeAttempts < 5u ? 2000u : 10000u);
      return;
    }
    nanoseconds_to_absolutetime(480ULL * 1000000000ULL / 48000ULL, &periodTicks);
    coreReady = true;
    coreProbeNextMs = 0;
    uint32_t gainQ15 = 0, gainLeftQ15 = 0, gainRightQ15 = 0;
    uint32_t attenProp = muyuaudio::kDefaultCoreAudioAtten;
    bool swapProp = false, eqProp = false, drcProp = true;
    unsigned acfProp = 0u;
    if (gAudioLock) {
      IOLockLock(gAudioLock);
      gainQ15 = mute ? 0u : uint32_t(erhai_output_volume_q15(int(volume)));
      gainLeftQ15 = uint32_t(muyuaudio::muyu_channel_gain_q15(int(volume), int(volumeLeft), mute));
      gainRightQ15 = uint32_t(muyuaudio::muyu_channel_gain_q15(int(volume), int(volumeRight), mute));
      attenProp = targetAtten;
      swapProp = swapLR;
      eqProp = eqEnabled;
      drcProp = drcEnabled;
      acfProp = acfSlot;
      IOLockUnlock(gAudioLock);
    }
    say("audio CoreAudio transport ready matched=%#x atten=%#x swap=%u eq=%u drc=%u acf=%u",
        unsigned(probed.matched), unsigned(attenProp), unsigned(swapProp), unsigned(eqProp), unsigned(drcProp), acfProp);
    if (auto *owner = audioOwner()) {
      owner->setProperty("PlaybackGainQ15", gainQ15, 32);
      owner->setProperty("PlaybackGainLeftQ15", gainLeftQ15, 32);
      owner->setProperty("PlaybackGainRightQ15", gainRightQ15, 32);
      owner->setProperty("PlaybackAudioAtten", attenProp, 32);
      owner->setProperty("PlaybackSwapLR", swapProp ? kOSBooleanTrue : kOSBooleanFalse);
      owner->setProperty("PlaybackEqEnabled", eqProp ? kOSBooleanTrue : kOSBooleanFalse);
      owner->setProperty("PlaybackDrcEnabled", drcProp ? kOSBooleanTrue : kOSBooleanFalse);
      owner->setProperty("PlaybackAcfSlot", uint64_t(acfProp), 32);
    }
    audioReady(1u);
  }

  bool beginCore(uint32_t epoch, const PianoOutputSink &sink, uint16_t atten) {
    pcm = {};
    seq = {};
    bytes = 0;
    bad = false;
    unmapUncertain = false;
    priming = true;
    primeHaveBase = false;
    readyNotified = false;
    needUnmute = false;
    mutedOnStop = false;
    lastLeftGainQ15 = 0;
    lastRightGainQ15 = 0;
    speakerEq.reset();
    if (gAudioLock) {
      IOLockLock(gAudioLock);
      eqDirty = false;
      IOLockUnlock(gAudioLock);
    } else {
      eqDirty = false;
    }
    periods = 0;
    zeroPadPeriods = 0;
    missingFrames = 0;
    maxReturnUs = 0;
    lastReturnUs = 0;
    if (epoch != openedEpoch) midStreamRestarts = 0;
    openedEpoch = epoch;
    if (!acquire(atten)) {
      failedEpoch = epoch;
      say("play CoreAudio setup failed ids=%x ch=%u reg=%x",
          amps.ids.matched, amps.failedChannel, amps.failedRegister);
      finish();
      if (sink.stopped) sink.stopped(sink.context, 1);
      return false;
    }
    const uint32_t tokenBase = 0x1200u + (generation++ % 16u) * 0x200u;
    if (!buildSpeakerPlan(muyupcm::pcmDirectionBytes, tokenBase)) {
      failedEpoch = epoch;
      finish();
      if (sink.stopped) sink.stopped(sink.context, 1);
      return false;
    }
    running = true;
    streaming = false;
    due = 0;
    return true;
  }

  void abortGraph(int err, int dspDown) {
    amps.muteOnly();
    streaming = false;
    bytes = 0;
    ar_seq_abort(&seq, err, dspDown);
  }

  bool sendPending(uint64_t now) {
    if (!bytes) return true;
    const int rc = sendAudio(packet, bytes);
    if (rc == QcomGlinkOk) {
      bytes = 0;
      return true;
    }
    if (rc == QcomGlinkAgain) {
      due = now + 1;
      return false;
    }
    abortGraph(ArSeqErrAnswer, 0);
    return true;
  }

  void tickCore() {
    bool req = false, reqAttenDirty = false, isSleeping = false;
    uint32_t curEpoch = 0, reqSleepSeq = 0;
    uint16_t reqAtten = muyuaudio::kDefaultCoreAudioAtten;
    PianoOutputSink sink{};
    if (gAudioLock) {
      IOLockLock(gAudioLock);
      req = requested;
      curEpoch = playbackEpoch;
      sink = outputSink;
      reqAtten = targetAtten;
      reqAttenDirty = attenDirty;
      isSleeping = sleeping;
      reqSleepSeq = sleepReqSeq;
      IOLockUnlock(gAudioLock);
    }
    const uint64_t nowCheck = nowMs();
    if (!coreReady && coreProbeAttempts < 30u && nowCheck >= coreProbeNextMs && !isSleeping && !audioStopping() &&
        gAudio.ready && !linkBroken() && !(slaveBits() & MUYU_ADSP_SMP2P_FATAL)) {
      probeCoreReady();
    }
    if (!coreReady || audioStopping()) {
      if (running) {
        if (streaming ||
            (seq.state != ArSeqUnwinding && !(seq.state == ArSeqWaiting && seq.pending_undo) &&
             seq.state != ArSeqDown && seq.state != ArSeqFailed)) {
          abortGraph(ArSeqErrAbort, 0);
        }
      } else {
        if (req && !audioStopping() && coreProbeAttempts >= 5u && failedEpoch != curEpoch) {
          failedEpoch = curEpoch;
          if (sink.stopped) sink.stopped(sink.context, 1);
        }
        if (gAudioLock && sleepAckSeq != reqSleepSeq) {
          IOLockLock(gAudioLock);
          sleepAckSeq = reqSleepSeq;
          IOLockUnlock(gAudioLock);
        }
        return;
      }
    }
    if (!running) {
      if (isSleeping) {
        if (gAudioLock) {
          IOLockLock(gAudioLock);
          sleepAckSeq = reqSleepSeq;
          IOLockUnlock(gAudioLock);
        }
        return;
      }
      if (gAudioLock && sleepAckSeq != reqSleepSeq) {
        IOLockLock(gAudioLock);
        sleepAckSeq = reqSleepSeq;
        IOLockUnlock(gAudioLock);
      }
      if (!req || failedEpoch == curEpoch) return;
      if (speakerFailed || linkBroken() || (slaveBits() & MUYU_ADSP_SMP2P_FATAL)) {
        failedEpoch = curEpoch;
        if (sink.stopped) sink.stopped(sink.context, 1);
        return;
      }
      if (!beginCore(curEpoch, sink, reqAtten)) return;
    }

    const uint64_t now = nowMs();
    const bool activeReq = req && openedEpoch == curEpoch && !isSleeping && !audioStopping();
    due = bytes ? now + 1 : now + 20;
    if (reqAttenDirty && amps.configured) {
      const bool attenApplied = (reqAtten == appliedAtten) || amps.setAtten(reqAtten);
      if (attenApplied) {
        const bool wroteHw = (reqAtten != appliedAtten);
        appliedAtten = reqAtten;
        if (gAudioLock) {
          IOLockLock(gAudioLock);
          if (targetAtten == reqAtten) attenDirty = false;
          IOLockUnlock(gAudioLock);
        } else {
          attenDirty = false;
        }
        if (wroteHw) {
          if (auto *owner = audioOwner()) {
            owner->setProperty("PlaybackAudioAtten", uint64_t(appliedAtten), 32);
          }
          say("play CoreAudio atten updated %#x", unsigned(appliedAtten));
        }
      }
    }
    if (!gAudio.ready || linkBroken() || (slaveBits() & MUYU_ADSP_SMP2P_FATAL)) {
      abortGraph(ArSeqErrDspDown, 1);
    } else if (bad) {
      bad = false;
    unmapUncertain = false;
      abortGraph(ArSeqErrLocal, 0);
    }
    if (!sendPending(now)) return;
    if (seq.state == ArSeqWaiting && now >= timeout) {
      say("play timeout token=%x", seq.pending_token);
      if (seq.pending_undo && seq.pending_opcode == AR_OP_MEM_UNMAP) unmapUncertain = true;
      bytes = 0;
      ar_seq_timeout(&seq);
    }
    if (!streaming && !activeReq && seq.state != ArSeqUp && seq.state != ArSeqUnwinding &&
        !(seq.state == ArSeqWaiting && seq.pending_undo) &&
        seq.state != ArSeqDown && seq.state != ArSeqFailed) {
      ar_seq_abort(&seq, ArSeqErrAbort, 0);
    }
    if (seq.state == ArSeqUp && !streaming) {
      if (!activeReq) {
        ar_seq_stop(&seq);
      } else {
        uint64_t addr = 0;
        if (ar_dsp_address(plan.buffer_phys, plan.stream_id, &addr) ||
            ar_pump_init(&pcm, addr, seq.handle, AR_PORT_DATA, 8, period, 4, 500)) {
          amps.muteOnly();
          ar_seq_abort(&seq, ArSeqErrBuild, 0);
        } else {
          pcm.token_base = 0x4000u + ((generation - 1u) & 0x3fu) * 8u;
          streaming = true;
          health = now + 1000;
          ++starts;
          if (auto *owner = audioOwner()) {
            owner->setProperty("PlaybackGraphStarts", starts, 32);
          }
          say("play CoreAudio graph running handle=%#x starts=%u", seq.handle, starts);
        }
      }
    }
    if (streaming) {
      if (needUnmute) {
        needUnmute = false;
        if (activeReq) {
          if (!amps.unmute()) {
            report();
            abortGraph(ArSeqErrLocal, 0);
          } else {
            bool active = true;
            PianoOutputSink curSink = sink;
            if (gAudioLock) {
              IOLockLock(gAudioLock);
              active = requested && !sleeping && !audioStopping() && openedEpoch == playbackEpoch;
              curSink = outputSink;
              IOLockUnlock(gAudioLock);
            }
            if (!active) {
              amps.muteOnly();
              mutedOnStop = true;
            } else if (curSink.ready) {
              readyNotified = true;
              curSink.ready(curSink.context, primeAnchor);
            }
          }
        }
      }
      if (streaming && !activeReq) {
        if (!mutedOnStop) {
          amps.muteOnly();
          mutedOnStop = true;
        }
        if (!pcm.in_flight) {
          streaming = false;
          ar_seq_stop(&seq);
        }
      }
      while (streaming && activeReq && !bytes) {
        const int slot = ar_pump_free_slot(&pcm);
        if (slot < 0) break;
        const bool pullNow = !priming && readyNotified && pcm.returned > 4;
        fillCore(unsigned(slot), pullNow, sink);
        bytes = ar_pump_write(&pcm, packet, sizeof packet, uint32_t(now));
        if (!bytes) {
          amps.muteOnly();
          streaming = false;
          ar_seq_abort(&seq, ArSeqErrBuild, 0);
          break;
        }
        const int rc = sendAudio(packet, bytes);
        if (rc == QcomGlinkOk) bytes = 0;
        else if (rc == QcomGlinkAgain) {
          due = now + 1;
          break;
        } else {
          abortGraph(ArSeqErrAnswer, 0);
          break;
        }
      }
      if (streaming && ar_pump_check(&pcm, uint32_t(now))) abortGraph(ArSeqErrTimeout, 0);
      if (streaming && now >= health) {
        if (!amps.healthy()) {
          report();
          abortGraph(ArSeqErrLocal, 0);
        } else {
          health = now + 1000;
        }
      }
    }
    if (!bytes && seq.state != ArSeqWaiting && seq.state != ArSeqUp &&
        seq.state != ArSeqDown && seq.state != ArSeqFailed) {
      bytes = ar_seq_next(&seq, packet, sizeof packet);
      timeout = now + 1000;
      if (!sendPending(now)) return;
    }
    if (seq.state == ArSeqFailed || seq.state == ArSeqDown) {
      const bool mapUncertain =
          (seq.dsp_down && seq.handle != 0) || unmapUncertain ||
          (seq.timed_out_step >= 0 &&
           !strcmp(ar_seq_step_name(&seq, seq.timed_out_step), "map the period buffer"));
      if (mapUncertain) speakerFailed = true;
      finish();
      if (isSleeping && gAudioLock) {
        IOLockLock(gAudioLock);
        sleepAckSeq = reqSleepSeq;
        IOLockUnlock(gAudioLock);
      }
      if (!readyNotified) {
        if (openedEpoch == curEpoch || speakerFailed) {
          failedEpoch = openedEpoch;
          if (sink.stopped) sink.stopped(sink.context, 1);
        }
      } else if (req && openedEpoch == curEpoch && !isSleeping && !audioStopping()) {
        if (!speakerFailed && midStreamRestarts < 3u) {
          ++midStreamRestarts;
          say("play CoreAudio mid-stream recovery attempt=%u", midStreamRestarts);
        } else {
          failedEpoch = openedEpoch;
          say("play CoreAudio mid-stream recovery exhausted restarts=%u failed=%u",
              midStreamRestarts, unsigned(speakerFailed));
          if (sink.stopped) sink.stopped(sink.context, 1);
        }
      }
      return;
    }
  }

  void tick() {
    if (gCfg.coreAudio) {
      tickCore();
      return;
    }
    if (!gCfg.play || audioStopping()) return;
    if (!started && gAudio.ready && pmicUp() &&
        !linkBroken() && !(slaveBits() & MUYU_ADSP_SMP2P_FATAL)) {
      if (gCfg.slotTest) {
        const uint64_t now = nowMs();
        if (!slotTestStartAt) {
          slotTestStartAt = now + 5000u;
          say("play slot-test scheduled in 5000 ms");
        }
        if (now < slotTestStartAt) return;
      }
      begin();
    }
    if (!running) return;
    const uint64_t now = nowMs();
    due = now + 3;
    if (!gAudio.ready || linkBroken() || (slaveBits() & MUYU_ADSP_SMP2P_FATAL)) {
      bad = true;
      finish();
      return;
    }
    if (streaming && (now >= end || ar_pump_check(&pcm, uint32_t(now)))) bad = true;
    if (streaming && !bad && now >= health) {
      if (!amps.healthy()) {
        report();
        bad = true;
      }
      health = now + (gCfg.slotTest ? 250u : 40u);
    }
    if (bad || now >= end) {
      say("play abort now=%llu end=%llu late=%u errs=%u bad=%u sent=%u done=%u",
          (unsigned long long)now, (unsigned long long)end,
          pcm.late, pcm.errors, unsigned(bad), pcm.sent, pcm.returned);
      off();
      streaming = false;
      bytes = 0;
      ar_seq_abort(&seq, ArSeqErrAbort, 0);
      bad = false;
    unmapUncertain = false;
      end = now + 5000;
    }
    if (seq.state == ArSeqWaiting && now >= timeout) {
      say("play timeout token=%x", seq.pending_token);
      if (seq.pending_undo && seq.pending_opcode == AR_OP_MEM_UNMAP) unmapUncertain = true;
      bytes = 0;
      ar_seq_timeout(&seq);
    }
    if (!bytes && seq.state != ArSeqWaiting && seq.state != ArSeqUp) {
      bytes = ar_seq_next(&seq, packet, sizeof packet);
      timeout = nowMs() + (gCfg.slotTest ? 1500u : 700u);
      if (bytes) {
        say("play command token=%x op=%x bytes=%u",
            seq.pending_token, seq.pending_opcode, bytes);
      }
    }
    if (seq.state == ArSeqFailed || seq.state == ArSeqDown) {
      finish();
      return;
    }
    if (seq.state == ArSeqUp && !streaming) {
      uint64_t addr = 0;
      if (ar_dsp_address(plan.buffer_phys, plan.stream_id, &addr) ||
          ar_pump_init(&pcm, addr, seq.handle, AR_PORT_DATA, 8, period, 4, gCfg.slotTest ? 1500u : 200u)) {
        bad = true;
        return;
      }
      streaming = true;
      end = nowMs() + (gCfg.slotTest ? 20000u : 1500u);
      say("play PCM up handle=%x", seq.handle);
    }
    if (streaming) {
      const unsigned targetPeriods = gCfg.slotTest ? muyuaudio::kSlotTestTotalPeriods : 54u;
      if (gCfg.tone && !tone && pcm.returned >= 10) {
        tone = true;
        if (!amps.unmute()) {
          bad = true;
          off();
          return;
        }
        say("play tone enabled after %u silent completions", pcm.returned);
        end = nowMs() + (gCfg.slotTest ? 18000u : 750u);
      }
      if (pcm.returned >= targetPeriods) {
        report();
        off();
        streaming = false;
        bytes = 0;
        ar_seq_stop(&seq);
        end = now + 5000;
        return;
      }
      if (gCfg.slotTest) {
        bool sendAgain = false;
        if (bytes) {
          const int rc = sendAudio(packet, bytes);
          if (rc == QcomGlinkOk) {
            bytes = 0;
            due = now + 1;
          } else if (rc == QcomGlinkAgain) {
            due = now + 1;
            sendAgain = true;
          } else {
            bad = true;
            off();
          }
        }
        while (streaming && !bad && !bytes && !sendAgain && pcm.sent < targetPeriods) {
          const int slot = ar_pump_free_slot(&pcm);
          if (slot < 0) break;
          fill(unsigned(slot));
          bytes = ar_pump_write(&pcm, packet, sizeof packet, uint32_t(now));
          if (!bytes) {
            bad = true;
            off();
            break;
          }
          const int rc = sendAudio(packet, bytes);
          if (rc == QcomGlinkOk) {
            bytes = 0;
            due = now + 1;
          } else if (rc == QcomGlinkAgain) {
            due = now + 1;
            sendAgain = true;
            break;
          } else {
            bad = true;
            off();
            break;
          }
        }
        if (sendAgain) return;
      } else if (!bytes) {
        const int slot = ar_pump_free_slot(&pcm);
        if (slot >= 0 && pcm.sent < targetPeriods) {
          fill(unsigned(slot));
          bytes = ar_pump_write(&pcm, packet, sizeof packet, uint32_t(now));
        }
      }
    }
    if (bytes) {
      const int rc = sendAudio(packet, bytes);
      if (rc == QcomGlinkOk) {
        bytes = 0;
        due = now + 1;
      } else if (rc != QcomGlinkAgain) {
        bad = true;
        off();
      }
    }
  }
};
Playback playback{};
