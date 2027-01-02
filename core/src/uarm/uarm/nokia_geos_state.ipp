namespace {
constexpr uint32_t BoardSection = stateFourcc("N911");
constexpr uint32_t E3gBoardSection = stateFourcc("N900");
constexpr uint32_t BoardStateWithSms = 9;
constexpr uint32_t BoardStateWithBatteryIndicator = 10;
constexpr uint32_t BoardStateWithClockAlert = 11;
constexpr uint32_t BoardStateWithE3g = 12;
constexpr uint32_t BoardStateWithCoverHistory = 13;
constexpr uint32_t BoardStateWithCoverMemory = 14;
constexpr uint32_t BoardStateWithSim = 15;
constexpr uint32_t BoardStateWithRetries = 16;
constexpr uint32_t BoardStateWithRoutedSms = 17;
constexpr uint32_t BoardStateWithData = 8;
constexpr uint32_t BoardStateWithVoice = 7;
constexpr uint32_t BoardStateBeforeVoice = 6;
constexpr uint64_t BoardLayout = stateLayoutMix(14695981039346656037ull, BoardSection);
}

template <class Archive> void Board::stateFields(Archive& a, uint32_t version) {
    std::string identity = firmwareIdentity;
    a.DoString(identity, 64).Require(identity == firmwareIdentity, "9110 firmware identity");
    const auto osSize = osFlash.size();
    const auto userSize = userFlash.size();
    const auto ramSize = ram.size();
    a.DoVector(osFlash, osSize).Require(osFlash.size() == osSize, "9110 OS flash")
        .DoVector(userFlash, userSize).Require(userFlash.size() == userSize, "9110 user flash")
        .DoVector(ram, ramSize).Require(ram.size() == ramSize, "9110 DRAM")
        .DoVector(post, 256);

    auto cpuState = cpu.state();
    const auto segment = [&](x86::Segment& s) {
        a.Do16(s.selector).Do32(s.base).Do32(s.limit).Do16(s.attr);
    };
    for (auto& reg : cpuState.regs) a.Do32(reg);
    for (auto& s : cpuState.segments) segment(s);
    segment(cpuState.ldtr);
    segment(cpuState.tr);
    a.Do32(cpuState.gdtr.base).Do16(cpuState.gdtr.limit)
        .Do32(cpuState.idtr.base).Do16(cpuState.idtr.limit);
    for (auto& reg : cpuState.dr) a.Do32(reg);
    a.Do32(cpuState.eip).Do32(cpuState.eflags)
        .Do32(cpuState.cr0).Do32(cpuState.cr2).Do32(cpuState.cr3)
        .Do64(cpuState.cycles).Do64(cpuState.instructions).Do8(cpuState.interruptShadow)
        .DoBool(cpuState.halted).DoBool(cpuState.nmiBlocked);

    a.Do64(phoneDeadline).DoBool(phonePowered).DoBool(phoneIrq);
    phoneUart.SaveLoad(a, true);
    externalUart.SaveLoad(a, true);
    a.DoBool(externalIrq);
    phone.stateFields(a);
    if (version >= BoardStateWithSim) sim.stateFields(a, version == BoardStateWithSim);
    else if constexpr (Archive::loading) sim = {};
    a.DoBuffer(csc.data(), csc.size());
    a.DoBool(lidOpened).DoBool(lidNmi).Do16(coverKeys).Do8(coverLength)
        .Require(coverKeys < (1u << 13) && coverLength <= coverDigits.size(), "9110 cover keypad");
    for (auto& digit : coverDigits) a.Do8(digit).Require(digit < 12, "9110 cover digit");
    for (auto& column : keys) a.Do16(column).Require(column < 1024, "9110 key matrix");
    for (auto& window : windows) a.DoBuffer(window.data(), window.size());
    a.DoBuffer(cmos.data(), cmos.size()).DoBuffer(crtc.data(), crtc.size());
    for (auto& timer : timers) {
        a.Do16(timer.reload).Do16(timer.countLatch).Do8(timer.mode).Do8(timer.access)
            .Do8(timer.low).Do8(timer.statusLatch).DoBool(timer.readHigh).DoBool(timer.writeHigh)
            .DoBool(timer.statusLatched).DoBool(timer.countLatched).DoBool(timer.loaded)
            .DoBool(timer.bcd).DoBool(timer.gate).Do64(timer.started)
            .Require(timer.mode <= 5 && timer.access <= 3, "9110 PIT mode");
    }
    const auto pic = [&](Pic& p) {
        a.Do8(p.mask).Do8(p.service).Do8(p.pending).Do8(p.base)
            .Do8(p.sequence).Do8(p.icw1).Do8(p.icw3)
            .DoBool(p.automaticEoi).DoBool(p.readService)
            .Require(p.sequence == 0 || (p.sequence >= 2 && p.sequence <= 4), "9110 PIC sequence")
            .Require(!(p.base & 7), "9110 PIC vector");
    };
    pic(master);
    pic(slave);
    a.Do8(cscIndex).Do8(cmosIndex).Do8(crtcIndex).Do8(systemControl)
        .Do8(keyboardOutput).Do8(keyboardCommand).Do8(keyboardData).Do8(keyboardConfig)
        .Do8(ppi).Do8(latch).Do8(displayMode).Do8(colour).Do8(contrast)
        .DoBool(forcedA20).DoBool(keyboardReady).DoBool(resetPending)
        .Require(cmosIndex < cmos.size(), "9110 CMOS index");
    for (auto& chip : flash) {
        a.Do8(chip.status).Do8(chip.command).Do8(chip.pending)
            .Do32(chip.expected).Do32(chip.buffered)
            .Require(chip.expected <= chip.buffer.size() && chip.buffered <= chip.expected, "9110 flash buffer")
            .Require(chip.pending == 0 || chip.pending == 0x40 || chip.pending == 0x20 ||
                     chip.pending == 0xe8 || chip.pending == 0xe9 || chip.pending == 0x60, "9110 flash command");
        for (auto& word : chip.buffer) {
            a.Do32(word.offset).Do32(word.size).Do32(word.data)
                .Require(word.offset < osSize && (word.size == 0 || word.size == 1 ||
                         word.size == 2 || word.size == 4), "9110 flash buffer word");
        }
    }
    a.Do64(timerCycles).Do64(keyboardDeadline).Do64(terminationDeadline)
        .DoBool(keyboardNmi).DoBool(programmedUserFlash).Do64(ioOperations);
    a.Do32(rtcPhase).Require(rtcPhase < cpuClock(), "9110 RTC phase");
    mmc.archive(a);
    if (version >= BoardStateWithVoice) a.Do8(guestVoiceSlot).Require(guestVoiceSlot <= 1, "9110 voice slot");
    else if constexpr (Archive::loading) guestVoiceSlot = 0;
    if (version >= BoardStateWithData) {
        if constexpr (!Archive::loading) {
            auto saved = circuitData ? circuitData->modem.SavedCall() : std::string();
            if (saved.empty()) saved = droppedCircuitCall;
            a.DoString(saved, 544);
        } else {
            a.DoString(droppedCircuitCall, 544);
        }
    } else if constexpr (Archive::loading) droppedCircuitCall.clear();
    if (version >= BoardStateWithSms) {
        a.Require(voiceLine.State(a), "9110 SMS inbox");
        a.Do8(smsSubmitReply).Do8(smsReady).DoBool(smsOffered).Do64(smsRetryAt)
            .Require(smsSubmitReply <= 2 && smsReady <= 2, "9110 SMS state");
    } else if constexpr (Archive::loading) {
        voiceLine.ClearMessages();
        resetSmsTransfer();
    }
    // Remember that the saved guest indicator needs the current host setting.
    if (version >= BoardStateWithBatteryIndicator) a.DoBool(batteryReported);
    else if constexpr (Archive::loading) batteryReported = false;
    if (version >= BoardStateWithClockAlert)
        a.Do64(clockAlertAt).Require(clockAlertAt == UINT64_MAX || clockAlertAt <= timerCycles,
                                    "9110 clock alert start");
    else if constexpr (Archive::loading) clockAlertAt = UINT64_MAX;
    if (isE3g()) a.DoBuffer(e3gPorts.data(), e3gPorts.size());
    if (version >= BoardStateWithCoverHistory) {
        for (auto& entries : coverHistory) {
            uint8_t count = entries.size();
            a.Do8(count).Require(count <= coverHistoryLength, "GEOS cover call history length");
            if (!a.ok()) return;
            entries.resize(count);
            for (auto& number : entries)
                a.DoString(number, coverNumberLength)
                    .Require(!number.empty() && number.find_first_not_of("+0123456789*#") == number.npos,
                             "GEOS cover call number");
        }
    } else if constexpr (Archive::loading) {
        for (auto& entries : coverHistory) entries.clear();
    }
    if (version >= BoardStateWithSim) {
        a.DoString(offeredText, 180).Require(smsOffered || offeredText.empty(), "GEOS cover SMS offer");
    } else if constexpr (Archive::loading) {
        offeredText.clear();
    }
    if (version >= BoardStateWithCoverMemory) {
        a.DoBool(silent);
        for (auto* list : {&coverBook, &coverMessages}) {
            uint8_t count = list->size();
            a.Do8(count).Require(count <= coverHistoryLength, "GEOS cover memory length");
            if (!a.ok()) return;
            list->resize(count);
            for (auto& item : *list) {
                a.DoString(item, list == &coverBook ? coverDigits.size() : 180);
                a.Require(!item.empty() && (list != &coverBook || item.find_first_not_of("0123456789*#") == item.npos),
                          "GEOS cover entry");
            }
        }
    } else if constexpr (Archive::loading) {
        silent = false;
        coverBook.clear();
        coverMessages.clear();
    }
    if (version >= BoardStateWithRoutedSms) {
        a.Require(voiceLine.RoutedState(a, smsOffered), "GEOS routed SMS")
            .Require(!smsOffered || smsRetryAt <= timerCycles + smsReplySeconds * cpuClock(), "GEOS SMS deadline");
    } else if constexpr (Archive::loading) {
        if (smsOffered) smsRetryAt = timerCycles + smsReplySeconds * cpuClock();
    }
    if constexpr (Archive::loading) {
        closeCoverMenu();
        coverButtons = 0;
        if (!a.ok()) return;
        a.Require(cpu.restore(cpuState), "9110 CPU");
        invalidateReadPages();
        lastPitTick = ticks();
        nextPitTickCycle = 0;
        scheduleRtc();
        deliveredVector = 256;
        port = 0;
        portValue = 0;
        portWrite = false;
    }
}

std::vector<uint8_t> Board::saveState() {
    std::vector<uint8_t> bytes;
    const auto section = isE3g() ? E3gBoardSection : BoardSection;
    // Saves without call history still open in earlier 9110 builds.
    const bool history = std::any_of(coverHistory.begin(), coverHistory.end(),
                                     [](const auto& entries) { return !entries.empty(); });
    const auto version = smsOffered || voiceLine.ReceiptPending() ? BoardStateWithRoutedSms :
                         sim.changed() || !offeredText.empty() ? BoardStateWithRetries :
                         silent || !coverBook.empty() || !coverMessages.empty() ? BoardStateWithCoverMemory :
                         isE3g() || history ? BoardStateWithCoverHistory : BoardStateWithClockAlert;
    StateContainerWriter archive(bytes, version, stateLayoutMix(14695981039346656037ull, section), 0);
    auto payload = archive.begin(section, version);
    stateFields(payload, version);
    archive.end();
    archive.finish();
    return bytes;
}

bool Board::loadState(const std::vector<uint8_t>& bytes) {
    StateContainerReader archive;
    const auto sectionId = isE3g() ? E3gBoardSection : BoardSection;
    const auto version = BoardStateWithRoutedSms;
    const auto layout = isE3g() ? stateLayoutMix(14695981039346656037ull, sectionId) : BoardLayout;
    const size_t coverHistoryBytes = coverHistory.size() * (1 + coverHistoryLength * (4 + coverNumberLength));
    const size_t otherStateLimit = 16384 + coverHistoryBytes + coverHistoryLength * (180 + 12 + 8);
    if (bytes.size() > osFlash.size() + userFlash.size() + ram.size() + RbusPeer::vserCapacity + otherStateLimit ||
        archive.open(bytes.data(), bytes.size()) != StateContainerError::ok ||
        (archive.coreRevision < (isE3g() ? BoardStateWithE3g : BoardStateBeforeVoice) || archive.coreRevision > version) ||
        (!isE3g() && archive.coreRevision == BoardStateWithE3g) ||
        archive.layoutFingerprint != layout || archive.flags != 0) return false;
    const auto* section = archive.find(sectionId);
    if (!section || section->version != archive.coreRevision) return false;

    // Check the complete payload before applying it to the board with the live callbacks.
    Board staged(osFlash, userFlash, x86::Engine::exact, model);
    staged.firmwareIdentity = firmwareIdentity;
    if (!staged.mountMmc(mmc.media(), mmc.identity())) return false;
    auto test = archive.reader(*section);
    staged.stateFields(test, archive.coreRevision);
    if (!test.complete()) return false;
    replaceExternalPeers();
    auto apply = archive.reader(*section);
    stateFields(apply, archive.coreRevision);
    clearVoiceConnection();
    if (circuitData || !droppedCircuitCall.empty()) phone.takeVserInput();
    resetCircuitData();
    if (!circuitData) circuitDeadline = droppedCircuitCall.empty() ? UINT64_MAX : timerCycles;
    updateCableInputs();
    // The restored guest may already have asked for the battery level.
    batteryReady = phonePowered;
    batteryPending = batteryEnabled || batteryReported;
    resetSpeakerOutput();
    return apply.complete();
}

void Board::powerCycle() {
    replaceExternalPeers();
    Board reset(osFlash, userFlash, x86::Engine::exact, model);
    reset.voiceLine.KeepMessages(voiceLine);
    reset.voiceLine.KeepReceipt(voiceLine);
    reset.firmwareIdentity = firmwareIdentity;
    if (!reset.mountMmc(mmc.media(), mmc.identity())) return;
    reset.cmos = cmos;
    reset.cmos[0x0c] = 0;
    reset.rtcPhase = (timerCycles % cpuClock() + rtcPhase) % cpuClock();
    reset.keys = keys;
    reset.lidOpened = lidOpened;
    reset.coverKeys = coverKeys;
    reset.coverDigits = coverDigits;
    reset.coverLength = coverLength;
    reset.coverHistory = coverHistory;
    reset.coverBook = coverBook;
    reset.coverMessages = coverMessages;
    reset.silent = silent;
    reset.sim = sim;
    reset.sim.powerCycle();
    std::vector<uint8_t> bytes;
    StateWriter writer(bytes);
    const auto version = BoardStateWithRoutedSms;
    reset.stateFields(writer, version);
    StateReader reader(bytes.data(), bytes.size());
    stateFields(reader, version);
    clearVoiceConnection();
    resetCircuitData();
    if (!circuitData) circuitDeadline = UINT64_MAX;
    batteryReady = false;
    batteryPending = batteryEnabled;
    resetSpeakerOutput();
}
