struct OmapBluetooth {
    static constexpr auto pollCycles = HelenOmap1510::cpuHz / 1000;

    BluetoothBootstrap bootstrap{false};
    BluetoothUartMessaging uartMessaging;
    std::unique_ptr<BluetoothBackend> backend = std::make_unique<BluetoothBackend>();
    std::array<uint8_t, 6> address{};
    std::string path, error;
    uint64_t nextPoll = UINT64_MAX;
    bool powered = false, blocked = false, powerChangedWhilePaused = false;
    bool hostStarted = false;

    // The two Intel HEX blocks load the mini-driver and the loader at 19,200 and 750,000 baud.
    enum BootStage : uint8_t { mini, loader, startFirmware, firmware, ready, failed };
    static constexpr uint32_t firmwareSize = 2 * 56 * 1024;
    uint8_t bootStage = mini;
    uint16_t hexChars = 0, hexLength = 0, firmwareChecksum = 0;
    uint8_t hexByte = 0, hexSum = 0, hexType = 0;
    uint32_t firmwareBytes = 0;

    bool receiveBootByte(uint8_t byte) {
        if (bootStage == startFirmware) {
            if (byte != '#') return false;
            bootStage = firmware;
            return true;
        }
        if (bootStage == firmware) {
            firmwareChecksum += byte;
            if (++firmwareBytes != firmwareSize) return true;
            // BtTransport reads the checksum, then waits for the startup event.
            const uint8_t reply[]{uint8_t(firmwareChecksum >> 8), uint8_t(firmwareChecksum),
                                  4, 0xff, 1, 0};
            bootStage = ready;
            uartMessaging.EnableWakeMode();
            return bootstrap.Respond(reply, sizeof(reply));
        }
        if (bootStage != mini && bootStage != loader) return false;
        if (!hexChars) {
            hexChars = 1;
            return byte == ':';
        }
        const auto digit = byte >= '0' && byte <= '9' ? byte - '0' :
                           byte >= 'A' && byte <= 'F' ? byte - 'A' + 10 : -1;
        if (digit < 0) return false;
        hexByte = (hexByte << 4) | digit;
        if (++hexChars & 1) {
            hexSum += hexByte;
            if (hexChars == 3) hexLength = 11 + 2 * hexByte;
            if (hexChars == 9) hexType = hexByte;
        }
        if (hexChars != hexLength) return true;
        const uint8_t ack = hexSum ? '?' : '.';
        if (!hexSum && hexType == 1 && hexLength == 11) ++bootStage;
        hexChars = hexLength = hexByte = hexSum = hexType = 0;
        return bootstrap.Respond(&ack, 1);
    }

    bool configure(const std::string& socket, std::string& problem) {
        problem.clear();
        if (socket == path) return true;
        BluetoothBackend candidate;
        if (!socket.empty() && !candidate.Open(socket, problem)) return false;
        const bool mustRestart = powered && (blocked || backend->Connected());
        path = socket;
        disconnect();
        blocked = mustRestart;
        return true;
    }

    void disconnect() {
        backend->Address(address);
        backend->Close();
        blocked = powered;
        nextPoll = UINT64_MAX;
        error.clear();
    }

    void setPower(bool on, bool paused) {
        if (powered == on) return;
        powered = on;
        hostStarted = false;
        if (paused) powerChangedWhilePaused = true;
        else resetLink();
        bootstrap.ResetToHci();
        uartMessaging.Reset();
        bootStage = mini;
        hexChars = hexLength = hexByte = hexSum = hexType = 0;
        firmwareBytes = firmwareChecksum = 0;
        if (on) {
            const uint8_t signature[]{'2', '4'};
            bootstrap.Respond(signature, sizeof(signature));
        }
    }

    void resetLink() {
        disconnect();
        blocked = false;
        powerChangedWhilePaused = false;
    }

    void preserveHost(OmapBluetooth& previous, bool checkpoint) {
        path = std::move(previous.path);
        if (checkpoint) {
            backend = std::move(previous.backend);
            nextPoll = previous.nextPoll;
            blocked = previous.blocked;
            error = std::move(previous.error);
        } else {
            if (address == std::array<uint8_t, 6>{}) {
                address = previous.address;
                previous.backend->Address(address);
            }
            blocked = powered && (hostStarted || bootStage == failed);
        }
    }

    std::string state() const {
        if (path.empty()) return "off";
        if (!error.empty()) return error;
        if (backend->Connected()) return "connected";
        if (blocked) return "configured; turn Bluetooth off and on in Palm OS";
        return powered ? "configured" : "configured; radio off";
    }

    void schedule(uint64_t cycle) {
        nextPoll = backend->Connected() ? cycle + pollCycles : UINT64_MAX;
    }

    void poll(uint64_t cycle) {
        if (backend->Connected()) {
            backend->Poll();
            if (!backend->Connected()) {
                disconnect();
                error = "Bluetooth controller disconnected; turn Bluetooth off and on in Palm OS.";
                return;
            }
        }
        if (!uartMessaging.PendingControllerInput(backend->Pending() != 0,
                [this](const uint8_t* bytes, size_t size) { return bootstrap.Respond(bytes, size); })) {
            disconnect();
            error = "Bluetooth UART wake queue overflow; turn Bluetooth off and on in Palm OS.";
        }
        schedule(cycle);
    }

    bool send(const uint8_t* data, size_t size) {
        if (data[0] == 1) {
            if (data[2] == 0xfc && data[1] == 0x29)
                return uartMessaging.Command(data, size,
                    [this](const uint8_t* bytes, size_t count) { return bootstrap.Respond(bytes, count); }, false) ==
                    BluetoothUartMessaging::Result::handled;
            if (data[2] == 0xfc && data[1] == 0x1c) {
                const uint8_t reply[]{4, 14, 4, 1, 0x1c, 0xfc, uint8_t(size == 8 ? 0 : 0x12)};
                return bootstrap.Respond(reply, sizeof(reply));
            }
            if ((data[2] & 0xfc) == 0xfc && !(data[2] == 0xfc && data[1] == 1)) {
                const uint8_t response[]{4, 14, 4, 1, data[1], data[2], 1};
                return bootstrap.Respond(response, sizeof(response));
            }
        }
        if (!backend->Connected()) {
            if (path.empty()) return false;
            if (address == std::array<uint8_t, 6>{}) {
                std::random_device random;
                for (unsigned i = 0; i < 5; ++i) address[i] = uint8_t(random());
                address[5] = 2;
            }
            backend->SetAddress(address);
            if (!backend->Open(path, error)) return false;
            hostStarted = true;
        }
        return backend->Write(data, size);
    }

    bool pending() const {
        return powered && !blocked && (bootstrap.QueuedBytes() ||
            (uartMessaging.CanReadController() && backend->Pending()));
    }

    uint_fast16_t read() {
        if (!pending()) return hostUartNone;
        if (backend->FrameInProgress()) return backend->Read();
        if (bootstrap.QueuedBytes()) return bootstrap.Read(0);
        return uartMessaging.CanReadController() ? backend->Read() : hostUartNone;
    }

    void write(uint8_t byte, uint64_t cycle) {
        if (!powered || blocked) return;
        const bool valid = bootStage == ready ?
            bootstrap.Write(byte, 0, [this](const uint8_t* data, size_t size) { return send(data, size); }, false) :
            receiveBootByte(byte);
        if (!valid) {
            const auto failure = error;
            disconnect();
            bootStage = failed;
            error = failure.empty() ? "Bluetooth UART stream failed; turn Bluetooth off and on in Palm OS." : failure;
        }
        if (nextPoll == UINT64_MAX && !blocked) schedule(cycle);
    }

    template <class Helper>
    void state(Helper& h) {
        bootstrap.Transfer(h);
        uartMessaging.Transfer(h);
        h.DoBuffer(address.data(), address.size()).DoBool(hostStarted).Do8(bootStage)
            .Do16(hexChars).Do16(hexLength).Do16(firmwareChecksum)
            .Do8(hexByte).Do8(hexSum).Do8(hexType).Do32(firmwareBytes);
    }

    bool valid() const {
        return bootstrap.Valid() && uartMessaging.Valid() && bootStage <= failed && hexChars <= 520 &&
               hexLength <= 521 && (!hexLength || hexChars < hexLength) &&
               firmwareBytes <= firmwareSize;
    }
};
