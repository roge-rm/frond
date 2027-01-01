// Included after LindaMachine::Hardware so the field list can use the board's private types.
namespace {
constexpr uint32_t lindaVersion = 1;
constexpr uint32_t lindaBoard = stateFourcc("LNDA"), lindaCpu = stateFourcc("CORE");

template <class A>
void optionalByte(A& a, std::optional<uint8_t>& value) {
    bool present = value.has_value();
    uint8_t byte = value.value_or(0);
    a.DoBool(present).Do8(byte);
    if constexpr (A::loading) value = present ? std::optional<uint8_t>(byte) : std::nullopt;
}

template <class A>
void serialFifo(A& a, std::deque<uint8_t>& fifo) {
    std::vector<uint8_t> bytes(fifo.begin(), fifo.end());
    a.DoVector(bytes, 16);
    if constexpr (A::loading) fifo.assign(bytes.begin(), bytes.end());
}
}  // namespace

template <class A>
void LindaMachine::Hardware::archive(A& a, bool cardSwapped) {
    bool upgraded = is9210i, mobile = mobileDoc;
    a.FixedBool(upgraded).FixedBool(mobile);
    a.Do64(clocks).Require(clocks != UINT64_MAX, "clock").Do64(nextTimer).DoBool(halted).DoBool(irq).DoBool(fiq);
    a.DoBuffer(nor.data(), nor.size()).DoBuffer(dram.buffer, dram.size).DoBuffer(sram.buffer, 0x1000);
    for (auto& bank : banks)
        a.DoEnum(bank.mode, 6).Do32(bank.eraseAddress).Do16(bank.readConfiguration).Do8(bank.status);
    a.DoBuffer32(memoryRegisters.data(), memoryRegisters.size()).DoBuffer32(asicRegisters.data(), asicRegisters.size());
    for (auto& timer : timers) {
        a.Do32(timer.mode).Do32(timer.status).Do32(timer.divisor).Do32(timer.initial).Do32(timer.reload)
            .Do64(timer.started).Do64(timer.expires).Require(timer.divisor != 0, "timer divisor");
    }
    for (auto& mask : masks) a.DoBuffer32(mask.data(), mask.size());
    a.DoBuffer32(requests.data(), requests.size());

    a.Do64(nextCapture).Do64(nextPlayback).Do64(nextPcmDma).Do64(nextSpiDma)
        .DoBuffer(pcm.data(), pcm.size() * sizeof(int16_t)).DoBuffer32(pcmCursor.data(), pcmCursor.size());
    auto& d = dspDiagnostic;
    a.DoEnum(d.codecPhase, 5).Do64(d.codecDeadline).Do64(d.loaderStart).Do64(d.mailboxService)
        .Do64(d.ringService).Do16(d.programScratch).Do32(d.sum).Do32(d.remainingWords)
        .Do16(d.wordsPerBlock).DoBool(d.secondBuffer).DoBool(d.running).DoBool(d.ready)
        .DoBool(d.mailboxIrq).DoBool(d.ringFiq).DoBool(d.loaderReady)
        .Require(d.wordsPerBlock <= 512 && d.remainingWords <= 0xfe00 &&
                     (!d.remainingWords || (d.wordsPerBlock && d.remainingWords % d.wordsPerBlock == 0)), "DSP block");
    if constexpr (A::loading) d.ram = sram.buffer;

    bool closed = lid.isClosed();
    a.DoBool(closed).DoBool(lidPressed);
    if constexpr (A::loading) lid.setClosed(closed, [](unsigned, bool) {});
    auto& c = cmt;
    a.DoBuffer32(c.registers.data(), c.registers.size()).DoBuffer(c.ccont.data(), c.ccont.size())
        .DoBuffer(c.displayRam.data(), c.displayRam.size()).Do64(c.lastCompareClocks).Do64(c.serialResetExpires)
        .Do16(c.power.battery).Do16(c.power.batteryType).Do16(c.power.temperature)
        .Do16(c.power.chargerVoltage).Do16(c.power.chargerCurrent).Do8(c.dayOffset).Do16(c.adc)
        .Do8(c.ccontRegister).Do8(c.ccontReply).Do8(c.displayX).Do8(c.displayBank)
        .Do8(c.displayFunction).Do8(c.displayControl).DoBool(c.softwareIrq).DoBool(c.ccontWriting)
        .DoBool(c.ccontReadReady).Require(c.ccontRegister < c.ccont.size() && c.displayX < c.coverWidth &&
                                            c.displayBank < c.coverHeight / 8, "cover controller");
    a.Do64(inner.clocks).Do64(inner.nextFrame).DoBuffer32(inner.lcd.data(), inner.lcd.size())
        .DoBuffer32(inner.keyboard.data(), inner.keyboard.size()).DoBuffer16(inner.heldKeys.data(), inner.heldKeys.size())
        .Do16(inner.pressRows).Do16(inner.releaseRows).DoBool(inner.column9Changed);

    // Only bytes already received belong to the guest. A new peer schedules its own receive clock.
    serialFifo(a, cable->receive);
    a.Do32(cable->divisor).Do32(cable->control).Do32(cable->trigger).Do32(cable->modem)
        .Do8(cable->inputs).Do8(cable->transmit).Do64(cable->clocks).Do64(cable->txAt);
    serialFifo(a, infrared->received);
    a.Do64(infrared->txAt).Do32(infrared->divisor).Do32(infrared->control).Do8(infrared->transmit)
        .DoBool(infrared->powered).DoBool(infrared->listening);

    // On a card change, read the old transfer into a disconnected controller.
    LindaMmc discarded(coreHz, {});
    auto& m = cardSwapped ? discarded : mmc;
    bool inserted = m.card != nullptr;
    if (cardSwapped) a.DoBool(inserted);
    else a.FixedBool(inserted);
    if (inserted) {
        std::string id = sdCardGetId();
        std::vector<uint8_t> controller;
        if constexpr (!A::loading) vsdMachineSave(m.card, controller);
        bool locked = m.writeProtected;
        a.DoString(id, SD_CARD_ID_MAX_LEN).DoBool(locked).DoVector(controller, 4096);
        if (!cardSwapped) {
            a.Require(m.epoch == sdCardEpoch() && id == sdCardGetId() && locked == m.writeProtected, "MMC card");
            if constexpr (A::loading)
                if (a.ok()) a.Require(vsdMachineLoad(m.card, controller.data(), controller.size()), "MMC controller");
        }
    }
    a.Do64(m.clocks).Do64(m.commandAt).Do64(m.wordAt).Do64(m.powerOffAt).Do32(m.control).Do32(m.status)
        .Do32(m.number).Do32(m.argument).Do32(m.sentNumber).Do32(m.sentArgument).DoBool(m.startupOnly)
        .Do32(m.blockLength).Do32(m.readTimeout).Do32(m.writeTimeout).Do32(m.divider).Do32(m.activeLength)
        .Do32(m.cursor).DoBool(m.open).DoBool(m.powered).DoBool(m.writing).DoBool(m.multi)
        .DoBuffer(m.block.data(), m.block.size()).DoBuffer(m.response.data(), m.response.size())
        .Do32(m.responseSize).Do32(m.responseCursor)
        .Require(m.responseSize <= m.response.size() && m.responseCursor <= m.responseSize &&
                     !(m.responseCursor % 4) && !(m.responseSize % 4), "MMC reply")
        .Require(!(m.multi || (m.status & 4)) ||
                     (inserted && m.activeLength && m.activeLength <= m.block.size() && m.cursor < m.activeLength),
                 "MMC transfer");
    if (cardSwapped) {
        mmc.clocks = clocks;
        mmc.powered = m.powered;
        mmc.setDoorOpen(true);
    }

    if (dataFlash) {
        auto& f = *dataFlash;
        uint32_t page = f.pendingPage, column = f.column, count = f.receivedCount;
        a.DoBuffer(f.flash.data(), f.flash.size());
        for (auto& buffer : f.buffers) a.DoBuffer(buffer.data(), buffer.size());
        a.DoEnum(f.pending, 5).Do64(f.completion).Do32(page).Do32(f.pendingBuffer).DoBool(f.mismatch)
            .Do32(f.address).Do32(f.addressBytes).Do32(f.dummyBytes).Do8(f.opcode).Do32(column)
            .Do32(f.buffer).DoBool(f.selected).DoBool(f.hasOpcode).DoBuffer(f.received.data(), f.received.size())
            .Do32(count).Require(page < f.pageCount && column < 1024 && count <= f.received.size() &&
                                     f.buffer < 2 && f.pendingBuffer < 2 && f.addressBytes <= 3, "DataFlash");
        if constexpr (A::loading) {
            f.pendingPage = page;
            f.column = column;
            f.receivedCount = count;
        }
    } else {
        a.DoBuffer(docRegisters.data(), docRegisters.size()).DoBuffer(docIpl.data(), docIpl.size());
        if (docNand) {
            bool failed = nandLastOperationFailed(docNand);
            a.DoBuffer(docRaw.data(), docRaw.size()).DoBuffer(docPage.buffer, millenniumNandSpecs.bytesPerPage)
                .DoBool(failed);
            if constexpr (A::loading) nandSetLastOperationFailed(docNand, failed);
            auto& chip = docMillennium;
            optionalByte(a, chip.pendingByte);
            a.Do8(chip.mode).Do8(chip.control).Do8(chip.floor).Do8(chip.device).Do8(chip.ecc).DoBool(chip.toggle);
        } else {
            optionalByte(a, docBoot.pendingControl);
            a.DoBuffer(docBoot.ipl.data(), docBoot.ipl.size()).Do8(docBoot.mode).Do8(docBoot.outputControl)
                .Do8(docBoot.test).Do32(docBoot.wakeReads);
        }
    }
}

bool LindaMachine::saveState(std::vector<uint8_t>& out, std::string& error) {
    auto& board = *hardware;
    error = "Couldn't save the Nokia 9210 hardware.";
    if (!board.processor || (board.docNand && !nandControllerCanRestore(board.docNand))) return false;
    StateCheck check;
    board.archive(check);
    Savestate<ChunkType> core;
    if (!check.ok() || !core.Save(board)) return false;
    StateContainerWriter file(out, lindaVersion, lindaBoard, 0);
    auto machine = file.begin(lindaBoard, lindaVersion);
    board.archive(machine);
    file.end();
    file.begin(lindaCpu, lindaVersion).DoBuffer(core.GetBuffer(), core.GetSize());
    file.end();
    file.finish();
    error.clear();
    return true;
}

bool LindaMachine::loadState(const std::vector<uint8_t>& in, std::string& error, bool cardSwapped) {
    auto& old = *hardware;
    error = "Start the Nokia and disconnect serial and infrared clients before loading.";
    if (!old.processor || old.cable->readPeer || old.infrared->peer.read) return false;
    error = "The Nokia 9210 session is damaged or from another version.";
    StateContainerReader file;
    if (file.open(in.data(), in.size()) != StateContainerError::ok ||
        file.coreRevision != lindaVersion || file.layoutFingerprint != lindaBoard) return false;
    const auto* board = file.find(lindaBoard);
    const auto* cpu = file.find(lindaCpu);
    if (!board || !cpu || board->version != lindaVersion || cpu->version != lindaVersion ||
        !cpu->size || cpu->size > (4u << 20) || cpu->size % 4) return false;

    // Keep the running machine intact until all sections have passed their checks.
    auto next = std::make_unique<Hardware>(std::vector<uint8_t>(old.nor.size()),
        old.is9210i ? Model::nokia9210i : Model::nokia9210, old.engine,
        old.mobileDoc ? DocBoot::mobile : DocBoot::millennium);
    if (!next->init()) return false;
    if (!cardSwapped && old.mmc.card && (old.mmc.epoch != sdCardEpoch() || !next->mmc.mount(old.mmc.writeProtected))) {
        error = "Couldn't reopen the Nokia's MMC.";
        return false;
    }
    auto reader = file.reader(*board);
    next->archive(reader, cardSwapped);
    if (!reader.complete()) {
        error = "Check the Nokia model, saved session and mounted MMC.";
        return false;
    }
    std::vector<uint8_t> bytes(in.data() + cpu->offset, in.data() + cpu->offset + cpu->size);
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(bytes.data(), bytes.size(), *next) ||
        (next->docNand && !nandControllerCanRestore(next->docNand))) return false;
    replaceHardware(std::move(next));
    error.clear();
    return true;
}
