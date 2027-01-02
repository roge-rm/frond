#pragma once

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "NokiaGeosBackup.h"
#include "NokiaGeosControls.h"
#include "NokiaGeosConnections.h"
#include "NokiaTerminalLine.h"
#include "SoC.h"
#include "communicator_image.h"
#include "nokia_geos_board.h"
#include "nokia_geos_contacts.h"
#include "net/SlirpIp.h"
#include "nokia_geos_pccom.h"
#include "nokia_geos_pccom_ir.h"
#include "nokia_geos_pccom_query.h"
#include "sdcard.h"
#include "sibo_fax_image.h"
#include "storage/WriteNew.h"
#include "zip/zip.h"
#ifndef MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#endif
#include "zip/miniz.h"

inline constexpr bool isNokiaE3g(DeviceType5 type) {
    return type == deviceTypeNokia9000 || type == deviceTypeNokia9000i;
}

inline constexpr bool isNokiaGeosRunner(DeviceType5 type) {
    return isNokiaE3g(type) || type == deviceTypeNokia9110 || type == deviceTypeNokia9110i;
}

class NokiaGeosSoc final : public SoC {
public:
    NokiaGeosSoc(DeviceType5 type, std::vector<uint8_t> rom, bool fast)
        : image(std::move(rom)), board(image, std::vector<uint8_t>(communicatorImage::userFlashBytes, 0xff),
          fast ? frond::x86::Engine::fast : frond::x86::Engine::exact,
          isNokiaE3g(type) ? frond::nokiaGeos::BoardModel::e3g : frond::nokiaGeos::BoardModel::sc450), type(type) {
        ramSize = 2u << 20;
        displayConfiguration = deviceConfigurationDisplayConfigForDevice(type, GetDisplayMode());
    }

    uint64_t Run(uint64_t budget, uint64_t) override {
        if (pccomInfrared) pccomInfrared->Service();
        const auto start = board.cycles();
        while (board.cycles() - start < budget) {
            while (keyEventQueue->GetSize()) {
                const auto event = keyEventQueue->Pop();
                SetKey(event.key, event.keyDown);
            }
            if (jam != keyInvalid && GetTime() >= jamUntil) {
                SetKey(jam, false);
                jam = keyInvalid;
            }
            frond::x86::StepResult result;
            bool shutdownReset;
            try {
                result = board.step(&shutdownReset);
            } catch (...) {
                RollBackManagedRestore(RestoreState::failed);
                throw;
            }
            if (result == frond::x86::StepResult::unsupported || result == frond::x86::StepResult::fault) {
                const auto instruction = board.processor().disassembleLast();
                RollBackManagedRestore(RestoreState::failed);
                throw std::runtime_error(std::string(deviceName5(type)) + " stopped at " + instruction);
            }
            if (restoreState == RestoreState::pending) {
                if (shutdownReset || pccom->restoreTransferFailed()) {
                    RollBackManagedRestore(RestoreState::failed);
                    return budget;
                }
                if (pccom->restoreReplyDrained() && board.cableReceiveEmpty()) {
                    DetachManagedRestore();
                    restoreCheckpoint.clear();
                    restoreState = RestoreState::complete;
                }
            }
            if (pccomQuery) PollPcComQuery();
            if (!pccomBackup.empty()) {
                // Keep the cable attached until the guest has read the final backup reply.
                const bool complete = backupState == BackupState::pending
                    ? pccom->backupReplyDrained() && board.cableReceiveEmpty()
                    : pccom->backupComplete();
                if (complete) PublishPcComBackup();
            }
            if (!pccomContacts.empty() && !pccom->exportedContactsPath().empty()) PublishPcComContacts();
            if (board.cycles() < start) return budget;
            if (HostInputPending() && board.cycles() - start >= CoreHz() / 1000) break;
        }
        return std::min(budget, board.cycles() - start);
    }
    uint64_t CoreHz() const override { return deviceProfileOriginalHz5(type); }
    uint64_t GetTime() override { return board.Time(); }
    DeviceType5 GetDeviceType() override { return type; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_640x200; }
    bool LcdEnabled() override { return true; }
    uint32_t Pc() const { return board.processor().linearIp(); }
    bool LidOpen() const { return board.lidOpen(); }
    unsigned CoverWidth() const { return board.coverScreenWidth(); }
    unsigned CoverHeight() const { return board.coverScreenHeight(); }
    void SetLidOpen(bool open) {
        if (open == board.lidOpen()) return;
        hostShiftKeys = 0;
        board.setLidOpen(open);
        dirty = true;
    }
    HostUartPort* SerialHostPort() override { return board.serialPort(); }
    HostInfraredPort* InfraredHostPort() override { return &board; }
    AudioInputDemand MicrophoneDemand() override { return board.microphoneDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override { board.setMicrophoneSource(source); }
    bool SetMessaging(std::shared_ptr<frondRadio::MessagingRouter> router, std::string_view number) {
        return board.setMessaging(std::move(router), number);
    }
    void SetPhonePeer(std::unique_ptr<frondRadio::CellularLink> peer) {
        board.setPhonePeer(std::move(peer));
    }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override {
        battery = value;
        board.setBattery(value);
        return true;
    }
    bool CircuitDataEnabled() const { return circuitNetwork; }
    void DisableCircuitData() {
        if (!circuitNetwork) return;
        board.disableCircuitData();
        circuitNetwork = false;
        EnableLocalFax();
    }
    bool EnableCircuitData() {
        if (circuitNetwork) return true;
        auto network = std::make_unique<frondNet::SlirpIp>();
        if (!network->Valid()) return false;
        if (board.circuitDataEnabled()) board.disableCircuitData();
        circuitNetwork = ConfigureModem(std::move(network));
        return circuitNetwork;
    }
    bool EnableLocalFax() {
        return faxFolder.empty() || board.circuitDataEnabled() || ConfigureModem(nullptr);
    }
    bool ConfigureModem(std::unique_ptr<frondNet::IpNetwork> network) {
        frondModem::FaxModem::SavePage saveFax;
        if (!faxFolder.empty()) saveFax = [folder = faxFolder](const std::vector<uint8_t>& page) {
            std::filesystem::path saved;
            if (!sibo::saveFaxPage(folder, page, false, saved)) return false;
            std::clog << "Saved Nokia fax page " << saved.filename() << '\n' << std::flush;
            return true;
        };
        const bool dataCalls = bool(network);
        return board.enableCircuitData(std::move(network), dataCalls ? terminal : nullptr,
                                       dataCalls ? terminalNumber : std::string(),
                                       std::move(saveFax), type == deviceTypeNokia9000);
    }
    bool QueueFaxPage(std::vector<uint8_t> page) {
        if (!sibo::faxImage::scanPage(page, true).rows) {
            if (!sibo::faxImage::scanPage(page, false).rows) return false;
            for (auto& byte : page) byte = sibo::faxImage::reverseBits(byte);
        }
        return board.queueIncomingFax(std::move(page));
    }
    void SetFaxFolder(std::filesystem::path folder) { faxFolder = std::move(folder); }
    bool SetTerminalLine(const std::string& number, const std::string& endpoint, std::string& error) {
        if (number.empty() || number.size() > 32 || number.find_first_not_of("0123456789") != number.npos) {
            error = "Use a terminal phone number of 1 to 32 digits.";
            return false;
        }
        if (CircuitDataEnabled() || terminal) {
            error = "The Nokia circuit data line is already configured.";
            return false;
        }
        auto line = std::make_shared<NokiaTerminalLine>();
        if (!line->Open(endpoint, error)) return false;
        std::clog << "Nokia Terminal listener for " << number << " at " << line->Endpoint() << '\n';
        terminalNumber = number;
        terminal = std::move(line);
        return true;
    }
    bool GuestServicesSupported() const override { return false; }
    bool KeyboardAttached() const override { return true; }
    bool KeyboardKey(uint8_t usage, bool down) override {
        // The runner sends the Palm keyboard's physical scan codes.
        constexpr std::array<std::array<uint8_t, 2>, 54> codes{{
            {0x0e, 0x29}, {0x16, 0x02}, {0x1e, 0x03}, {0x26, 0x04}, {0x25, 0x05},
            {0x2e, 0x06}, {0x36, 0x07}, {0x3d, 0x08}, {0x3e, 0x09}, {0x46, 0x0a},
            {0x45, 0x0b}, {0x55, 0x0d}, {0x66, 0x0e}, {0x0d, 0x0f}, {0x15, 0x10},
            {0x1d, 0x11}, {0x24, 0x12}, {0x2d, 0x13}, {0x2c, 0x14}, {0x35, 0x15},
            {0x3c, 0x16}, {0x43, 0x17}, {0x44, 0x18}, {0x4d, 0x19}, {0x58, 0x3a},
            {0x1c, 0x1e}, {0x1b, 0x1f}, {0x23, 0x20}, {0x2b, 0x21}, {0x34, 0x22},
            {0x33, 0x23}, {0x3b, 0x24}, {0x42, 0x25}, {0x4b, 0x26}, {0x4c, 0x27},
            {0x5a, 0x1c}, {0x12, 0x2a}, {0x1a, 0x2c}, {0x22, 0x2d}, {0x21, 0x2e},
            {0x2a, 0x2f}, {0x32, 0x30}, {0x31, 0x31}, {0x3a, 0x32}, {0x48, 0x33},
            {0x49, 0x34}, {0x28, 0xc8}, {0x4a, 0x35}, {0x14, 0x1d}, {0x02, 0x38},
            {0x29, 0x39}, {0x5e, 0xcb}, {0x60, 0xd0}, {0x2f, 0xcd}
        }};
        const auto mapping = std::find_if(codes.begin(), codes.end(), [usage](auto entry) {
            return entry[0] == usage;
        });
        auto code = mapping == codes.end() ? uint8_t(0) : (*mapping)[1];
        if (isNokiaE3g(type)) {
            if (usage == 0x4e) code = 0x0c;
            if (usage == 0x52) code = 0x27;
            if (usage == 0x12 || usage == 0x59) {
                if (!LidOpen()) return false;
                const uint8_t bit = usage == 0x12 ? 1 : 2;
                if (down) hostShiftKeys |= bit;
                else hostShiftKeys &= ~bit;
                code = 0x2a;
                down = hostShiftKeys != 0;
            }
        }
        if (!code) return false;
        if (!LidOpen()) {
            const char key = code >= 0x02 && code <= 0x0a ? char('1' + code - 0x02)
                : code == 0x0b ? '0' : code == 0x0e ? '\b' : 0;
            if (key) board.setCoverKey(key, down);
            else {
                using Button = frond::nokiaGeos::Board::CoverButton;
                switch (code) {
                    case 0xc8: board.setCoverButton(Button::up, down); return true;
                    case 0xd0: board.setCoverButton(Button::down, down); return true;
                    case 0xcb: board.setCoverButton(Button::left, down); return true;
                    case 0xcd: board.setCoverButton(Button::right, down); return true;
                }
            }
            return key != 0;
        }
        const auto matrix = isNokiaE3g(type)
            ? nokiaE3gMatrixScanCode(code & 0x7f)
            : nokiaGeosMatrixScanCode(code);
        if (!matrix) return false;
        board.setKey(matrix->column, matrix->row, down);
        return true;
    }
    void ReleaseKeyboard() override {
        hostShiftKeys = 0;
        for (char key : std::string_view("0123456789*#\b")) board.setCoverKey(key, false);
        using Button = frond::nokiaGeos::Board::CoverButton;
        for (const auto button : {Button::left, Button::right, Button::up, Button::down, Button::help})
            board.setCoverButton(button, false);
        for (unsigned row = 0; row < 10; ++row)
            for (unsigned column = 0; column < 8; ++column) board.setKey(column, row, false);
    }

    void Reset() override {
        CancelManagedRestore();
        if (restoreState == RestoreState::rollbackFailed) return;
        SoC::Reset();
        if (jam != keyInvalid) SetKey(jam, false);
        jam = keyInvalid;
        hostShiftKeys = 0;
        CancelManagedBackup();
        CancelContactExport();
        DetachPcComShare();
        board.powerCycle();
        ReattachPcCom();
        dirty = true;
    }
    bool HardResetSupported() const override { return false; }
    bool PcComUses(DeviceHardware5 port) const {
        if (port == DeviceHardware5::infrared) return bool(pccomInfrared);
        return port == DeviceHardware5::serial && (pccomQuery || (pccom && !pccomInfrared));
    }
    const char* PcComState() const {
        if (!pccom && !pccomQuery) return "detached";
        const bool open = pccom ? pccom->pcSuiteOpen() : pccomQuery->pcSuiteOpen();
        return open ? "suite-open" : "attached";
    }
    enum class ContactResult { complete, busy, cancelled, failed };

    ContactResult ReceiveContacts(std::string& data, const std::function<bool()>& stop) {
        using Query = frond::nokiaGeos::PcComQuery;
        if (isNokiaE3g(type)) return ContactResult::failed;
        Query query({}, true, Query::Session::contacts);
        if (pccom || pccomQuery || !query.attach(board)) return ContactResult::busy;
        struct Cable {
            frond::nokiaGeos::Board& board;
            ~Cable() { board.setCableHooks(nullptr); }
        } cable{board};
        // Service the UART after each instruction, checking the desktop every 5 ms of guest time.
        const auto limit = GetTime() + 120000000000ull;
        while (GetTime() < limit) {
            if (stop()) return ContactResult::cancelled;
            const auto until = GetTime() + 5000000;
            while (GetTime() < until) {
                const auto step = board.step();
                if (step == frond::x86::StepResult::unsupported || step == frond::x86::StepResult::fault)
                    return ContactResult::failed;
                const auto result = query.poll(board);
                if (result == Query::Result::failed) return ContactResult::failed;
                if (result == Query::Result::complete) {
                    if (stop()) return ContactResult::cancelled;
                    const auto& bytes = query.contents();
                    data.assign(bytes.begin(), bytes.end());
                    return ContactResult::complete;
                }
            }
        }
        return ContactResult::failed;
    }

    bool OpenPcComQuery(std::string pattern, std::filesystem::path destination, bool contacts = false) {
        if (pccom || pccomQuery) return false;
        using Query = frond::nokiaGeos::PcComQuery;
        const auto session = contacts ? Query::Session::contacts :
                             isNokiaE3g(type) ? Query::Session::monitor : Query::Session::suite;
        auto query = std::make_unique<Query>(std::move(pattern), !destination.empty(), session);
        if (!query->attach(board)) return false;
        pccomQuery = std::move(query);
        pccomDownload = std::move(destination);
        return true;
    }
    bool AttachPcCom(std::unique_ptr<frond::nokiaGeos::PcComHost> peer,
                     std::filesystem::path backup = {}, bool infrared = false) {
        if (!peer || pccom || pccomQuery) return false;
        if (infrared) {
            auto transport = std::make_unique<frond::nokiaGeos::PcComInfrared>(board, *peer);
            if (!transport->Attach()) return false;
            pccomInfrared = std::move(transport);
        } else {
            const auto hooks = peer->hooks();
            if (!board.setCableHooks(&hooks)) return false;
        }
        pccom = std::move(peer);
        pccomBackup = std::move(backup);
        return true;
    }
    std::string StagePcComFiles(const std::vector<std::string>& files, bool infrared = false,
                               bool managed = false) {
        using PcComHost = frond::nokiaGeos::PcComHost;
        if (infrared && managed) return "Managed PC Link file sharing requires the cable.";
        if (files.empty() || files.size() > PcComHost::maxFiles)
            return "Choose one to " + std::to_string(PcComHost::maxFiles) + " files.";
        if (pccom || pccomQuery) return "The Nokia PC Link is already in use.";

        auto peer = std::make_unique<PcComHost>();
        for (const auto& file : files) {
            const std::filesystem::path path(file);
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec)) return "Could not read " + path.string();
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            const auto size = input.tellg();
            if (size < 0) return "Could not read " + path.string();
            if (uintmax_t(size) > peer->remainingBytes()) return "The PC Link share holds up to 16 MiB.";
            std::vector<uint8_t> data(static_cast<size_t>(size));
            input.seekg(0);
            if (!input.read(reinterpret_cast<char*>(data.data()), data.size()))
                return "Could not read " + path.string();
            if (!peer->stage(path.filename().string(), std::move(data)))
                return "Use a unique DOS 8.3 filename: " + path.filename().string();
        }
        if (!AttachPcCom(std::move(peer), {}, infrared)) return "The Nokia cable is already in use.";
        pccomManagedShare = managed;
        return {};
    }
    bool DetachPcComShare() {
        if (!pccomManagedShare) return false;
        board.setCableHooks(nullptr);
        pccom.reset();
        pccomManagedShare = false;
        return true;
    }
    enum class BackupState { none, pending, complete, failed, cancelled };

    std::string StartManagedBackup(const std::filesystem::path& destination) {
        const auto target = frond::nokiaGeos::backupTarget(destination);
        if (target == frond::nokiaGeos::BackupTarget::invalid)
            return "Choose a backup file in an existing folder.";
        if (!AttachPcCom(std::make_unique<frond::nokiaGeos::PcComHost>(true), destination))
            return "The Nokia cable is already in use.";
        backupTarget = target;
        backupState = BackupState::pending;
        return {};
    }
    BackupState ManagedBackupState() const { return backupState; }
    bool CancelManagedBackup() {
        if (backupState != BackupState::pending) return false;
        FinishManagedBackup(BackupState::cancelled);
        return true;
    }
    bool AttachPcComContacts(std::filesystem::path destination) {
        using PcComHost = frond::nokiaGeos::PcComHost;
        if (!AttachPcCom(std::make_unique<PcComHost>(PcComHost::Mode::contacts))) return false;
        pccomContacts = std::move(destination);
        return true;
    }
    bool BeginContactExport(std::string generation) {
        if (!isNokiaE3g(type) || generation.empty() || !AttachPcComContacts({})) return false;
        exportGeneration = std::move(generation);
        return true;
    }
    void CancelContactExport() {
        if (exportGeneration.empty()) return;
        board.setCableHooks(nullptr);
        pccom.reset();
        exportGeneration.clear();
    }
    enum class ExportState { pending, complete, failed };
    ExportState TakeContactExport(std::string& data, std::string& generation) {
        if (exportGeneration.empty()) return ExportState::failed;
        if (pccom->contactsFailed()) {
            CancelContactExport();
            return ExportState::failed;
        }
        if (!pccom->contactsDrained() || !board.cableReceiveEmpty()) return ExportState::pending;
        const auto& bytes = pccom->sharedFiles().at(pccom->exportedContactsPath());
        data.assign(bytes.begin(), bytes.end());
        generation = exportGeneration;
        CancelContactExport();
        return ExportState::complete;
    }
    enum class RestoreState { none, pending, complete, failed, cancelled, rollbackFailed };

    std::string StartManagedRestore(const std::filesystem::path& source) {
        // The board checkpoint does not include writes to an external MMC.
        if (cardInserted || sdCardInitialized())
            return "Remove the memory card before starting a Nokia restore.";
        if (restoreState == RestoreState::rollbackFailed)
            return "The earlier state could not be restored. Reopen the last save.";
        if (pccom || pccomQuery || !board.cableAvailable()) return "The Nokia cable is already in use.";
        if (board.phoneBusy()) return "Wait for the call or text message to finish before restoring.";
        auto peer = ReadPcComRestore(source);
        if (!peer) return "Choose a valid Nokia backup ZIP.";
        auto snapshot = board.saveState();
        if (snapshot.empty()) return "Could not make a checkpoint before restore.";
        if (!AttachPcCom(std::move(peer))) return "The Nokia cable is already in use.";
        // A rollback cannot put a delivered SMS back in the external mailbox.
        board.pausePhoneLink(true);
        restoreCheckpoint = std::move(snapshot);
        restoreState = RestoreState::pending;
        return {};
    }
    RestoreState ManagedRestoreState() const { return restoreState; }
    void CancelManagedRestore() { RollBackManagedRestore(RestoreState::cancelled); }

    bool AttachPcComRestore(const std::filesystem::path& source) {
        return AttachPcCom(ReadPcComRestore(source));
    }

private:
    static std::unique_ptr<frond::nokiaGeos::PcComHost> ReadPcComRestore(const std::filesystem::path& source) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(source, error)) return {};
        std::ifstream input(source, std::ios::binary | std::ios::ate);
        const auto size = input.tellg();
        if (size <= 0 || size > (17u << 20)) return {};
        std::vector<char> bytes(static_cast<size_t>(size));
        input.seekg(0);
        if (!input.read(bytes.data(), bytes.size())) return {};

        mz_zip_archive zip{};
        if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY))
            return {};
        const std::unique_ptr<mz_zip_archive, decltype(&mz_zip_reader_end)> reader(&zip, &mz_zip_reader_end);
        using PcComHost = frond::nokiaGeos::PcComHost;
        const auto entries = mz_zip_reader_get_num_files(reader.get());
        if (!entries || entries > 2 * PcComHost::maxFiles) return {};
        auto peer = std::make_unique<PcComHost>();
        for (mz_uint i = 0; i < entries; ++i) {
            char name[118];
            const auto n = mz_zip_reader_get_filename(reader.get(), i, nullptr, 0);
            mz_zip_archive_file_stat info{};
            if (n <= 1 || n > sizeof name ||
                mz_zip_reader_get_filename(reader.get(), i, name, sizeof name) != n ||
                !mz_zip_reader_file_stat(reader.get(), i, &info) ||
                (info.m_external_attr >> 16 & 0170000) == 0120000 ||
                (info.m_method != 0 && info.m_method != 8) || (info.m_bit_flag & ~0x080eu))
                return {};
            const bool directory = mz_zip_reader_is_file_a_directory(reader.get(), i);
            const auto length = info.m_uncomp_size;
            if (length > peer->remainingBytes() || (directory && (length || info.m_comp_size || info.m_crc32)) ||
                (!info.m_comp_size && (length || info.m_crc32)) ||
                (info.m_method == 0 && info.m_comp_size != length))
                return {};
            std::vector<uint8_t> content(static_cast<size_t>(length));
            uint8_t empty = 0;
            if (!directory && !mz_zip_reader_extract_to_mem(reader.get(), i,
                    length ? content.data() : &empty, content.size(), 0))
                return {};
            if (!peer->stageRestoreEntry(std::string_view(name, n - 1), directory, std::move(content)))
                return {};
        }
        if (peer->sharedFiles().empty()) return {};
        return peer;
    }

public:
    bool MountColdMmc() {
        const auto& store = sdCardStore(0);
        if (!store.initialized() || cardInserted) return false;
        auto media = std::make_shared<MmcBacking>();
        const std::string id = store.getId();
        if (!board.mountMmc(std::move(media), id)) return false;
        std::copy_n(id.c_str(), id.size() + 1, cardId);
        cardInserted = true;
        return true;
    }
    bool ReplaceColdMmc() {
        if (!board.mountMmc(nullptr)) return false;
        cardInserted = false;
        cardId[0] = 0;
        if (sdCardInitialized() && !MountColdMmc()) return false;
        Reset();
        return true;
    }
    bool Save() override {
        if (restoreState == RestoreState::rollbackFailed) {
            std::cerr << "The earlier Nokia state could not be restored. Reopen the last save.\n";
            return false;
        }
        if (restoreState == RestoreState::pending || (pccom && !pccom->restoreCanSave())) {
            std::cerr << "Wait for Nokia cable restore to finish before saving, or reopen the earlier session.\n";
            return false;
        }
        saved = board.saveState();
        return !saved.empty();
    }
    bool Load(size_t size, void* data) override {
        if (!size && !data) return true;
        if (!size || !data) return false;
        const auto* bytes = static_cast<const uint8_t*>(data);
        if (restoreState == RestoreState::pending || restoreState == RestoreState::rollbackFailed) return false;
        return ReloadBoardState(std::vector<uint8_t>(bytes, bytes + size));
    }
    Buffer GetRomData() override { return {image.size(), image.data()}; }
    Buffer GetMemoryData() override { return {}; }
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}
    void JamKey(KeyId key, uint32_t durationMsec) override {
        if (jam != keyInvalid) SetKey(jam, false);
        jam = key;
        jamUntil = GetTime() + uint64_t(std::max(durationMsec, 16u)) * 1000000;
        SetKey(key, true);
    }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        const bool open = LidOpen();
        const auto cover = open ? decltype(board.coverFrame()){} : board.coverFrame();
        const auto inner = open ? board.innerFrame() : std::vector<uint8_t>{};
        const uint8_t* frame = open ? inner.data() : cover.data();
        const unsigned width = open ? 640 : CoverWidth();
        const unsigned height = open ? 200 : CoverHeight();
        first = height;
        last = 0;
        for (unsigned y = 0; y < height; ++y) {
            bool changed = dirty;
            for (unsigned x = 0; x < width; ++x) {
                const auto i = y * width + x;
                const auto pixel = 0xff000000u | uint32_t(frame[i]) * 0x010101u;
                changed |= pixels[i] != pixel;
                pixels[i] = pixel;
            }
            if (changed) {
                first = std::min(first, y);
                last = y;
            }
        }
        ClearFramebufferDirty();
        return first < height ? pixels.data() : nullptr;
    }
    void ResetPendingFrame() override { dirty = false; }

protected:
    void OnSetFramebufferDirty() override { dirty = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override { UpdateAudio(); }
    void OnSetPcmOutputEnabled() override { UpdateAudio(); }
    void OnSetPcmSuspended() override { UpdateAudio(); }
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}

private:
    // The store adopts the sidecar after save. Access it through the store instead of pinning a backend.
    class MmcBacking final : public CardBacking {
    public:
        uint64_t Size() const override {
            return sameCard() ? uint64_t(store.sectorCount()) * SD_SECTOR_SIZE : 0;
        }
        std::shared_ptr<const CardSnapshot> Snapshot() override {
            return sameCard() ? store.snapshot() : nullptr;
        }
        bool Commit() override { return false; }
        bool Rollback() override { return false; }
        bool Restore(const CardSnapshot&) override { return false; }
        bool Compact() override { return false; }
        bool ForEachOverlay(const OverlayFn&) const override { return false; }
        uint32_t LiveGenerations() const override { return 0; }
    protected:
        bool ReadBytes(size_t offset, size_t length, void* dest) const override {
            return sameCard() && store.readBytes(offset, length, dest);
        }
        bool WriteBytes(size_t offset, size_t length, const void* data) override {
            return sameCard() && store.writeBytes(offset, length, data);
        }
    private:
        bool sameCard() const { return identity == store.getId(); }
        SdCardStore& store{sdCardStore(0)};
        const std::string identity{store.getId()};
    };

    void DetachManagedRestore() {
        board.pausePhoneLink(false);
        board.setCableHooks(nullptr);
        pccom.reset();
    }

    void RollBackManagedRestore(RestoreState state) noexcept {
        if (restoreState != RestoreState::pending) return;
        restoreState = RestoreState::rollbackFailed;
        try {
            DetachManagedRestore();
            if (!ReloadBoardState(restoreCheckpoint)) return;
            restoreCheckpoint.clear();
            restoreState = state;
        } catch (const std::exception& error) {
            std::cerr << "Could not roll back Nokia restore: " << error.what() << '\n';
        }
    }

    bool ReloadBoardState(const std::vector<uint8_t>& bytes) {
        if (!board.loadState(bytes)) return false;
        CancelManagedBackup();
        CancelContactExport();
        DetachPcComShare();
        ReattachPcCom();
        SoC::Reset();
        ReleaseKeyboard();
        jam = keyInvalid;
        dirty = true;
        return true;
    }

    void PublishPcComBackup() {
        const auto destination = std::exchange(pccomBackup, {});
        const auto zip = std::unique_ptr<zip_t, decltype(&zip_stream_close)>(
            zip_stream_open(nullptr, 0, 0, 'w'), &zip_stream_close);
        auto entryName = [](std::string name) {
            name.erase(0, sizeof("C:\\NSERVER\\") - 1);
            std::replace(name.begin(), name.end(), '\\', '/');
            return name;
        };
        const auto publish = [&] {
            if (!zip) return false;
            for (const auto& name : pccom->sharedDirectories()) {
                if (name.size() <= sizeof("C:\\NSERVER") - 1) continue;
                if (zip_entry_open(zip.get(), (entryName(name) + '/').c_str()) ||
                    zip_entry_close(zip.get())) return false;
            }
            for (const auto& [name, data] : pccom->sharedFiles()) {
                if (zip_entry_open(zip.get(), entryName(name).c_str()) ||
                    zip_entry_write(zip.get(), data.data(), data.size()) || zip_entry_close(zip.get())) return false;
            }
            void* bytes = nullptr;
            const auto amount = zip_stream_copy(zip.get(), &bytes, nullptr);
            std::unique_ptr<void, decltype(&std::free)> owned(bytes, &std::free);
            const auto target = backupState == BackupState::pending
                ? backupTarget : frond::nokiaGeos::BackupTarget::create;
            return amount > 0 && frond::nokiaGeos::publishBackup(destination, target, owned.get(), size_t(amount));
        };
        const bool saved = publish();
        if (backupState == BackupState::pending) {
            FinishManagedBackup(saved ? BackupState::complete : BackupState::failed);
        } else if (saved) {
            std::clog << "Saved Nokia PCCom backup to " << destination << '\n';
        } else {
            std::cerr << "Could not publish Nokia PCCom backup as a new file: " << destination << '\n';
        }
    }

    void FinishManagedBackup(BackupState state) {
        board.setCableHooks(nullptr);
        pccom.reset();
        pccomBackup.clear();
        backupState = state;
    }

    void PublishPcComContacts() {
        const auto destination = std::exchange(pccomContacts, {});
        const auto& bytes = pccom->sharedFiles().at(pccom->exportedContactsPath());
        const auto records = frond::nokiaGeos::parseContactExport(
            std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        if (!records) {
            std::cerr << "Nokia Contacts exported an invalid record file\n";
            return;
        }
        if (frondStorage::writeNewFile(destination, "pccom-contacts", bytes.data(), bytes.size(), false))
            std::clog << "Saved " << records->size() << " Nokia Contacts records to " << destination << '\n';
        else std::cerr << "Could not publish Nokia Contacts as a new file: " << destination << '\n';
    }

    void PollPcComQuery() {
        using Result = frond::nokiaGeos::PcComQuery::Result;
        const auto result = pccomQuery->poll(board);
        if (result == Result::pending) return;
        if (result != Result::complete) {
            std::cerr << "Nokia PCCom operation failed\n";
        } else if (!pccomDownload.empty()) {
            const auto& bytes = pccomQuery->contents();
            if (frondStorage::writeNewFile(pccomDownload, "pccom-download", bytes.data(), bytes.size(), false))
                std::cout << "Saved Nokia PCCom file to " << pccomDownload << '\n' << std::flush;
            else std::cerr << "Could not publish Nokia PCCom file as a new file: " << pccomDownload << '\n';
        } else {
            std::cout << (pccomQuery->isDriveQuery() ? "Nokia PCCom drives:" : "Nokia PCCom directory:");
            for (unsigned char ch : pccomQuery->resultText())
                if (ch == '\n' || (ch >= 0x20 && ch <= 0x7e)) std::cout.put(char(ch));
            std::cout << '\n' << std::flush;
        }
        pccomDownload.clear();
        board.setCableHooks(nullptr);
        pccomQuery.reset();
    }

    void ReattachPcCom() {
        if (pccom && !pccomInfrared) {
            const auto hooks = pccom->hooks();
            board.setCableHooks(&hooks);
        }
    }
    void UpdateAudio() { board.setSpeakerQueue(pcmEnabled && !pcmSuspended ? audioQueue : nullptr); }
    void SetKey(KeyId key, bool down) {
        if (key == keyIdLid) {
            if (down) SetLidOpen(!LidOpen());
        } else if (!LidOpen()) {
            const bool e3g = isNokiaE3g(type);
            const auto call = communicatorPhoneKey(e3g ? 6 : 3);
            const auto end = communicatorPhoneKey(e3g ? 7 : 5);
            if (auto cover = nokiaGeosCoverKey(key, e3g)) board.setCoverKey(*cover, down);
            else if (key == call || key == end) {
                if (down) board.coverCall(key == end);
            } else {
                using Button = frond::nokiaGeos::Board::CoverButton;
                switch (int(key) - int(communicatorPhoneKey(0))) {
                    case 0: board.setCoverButton(Button::left, down); break;
                    case 1: board.setCoverButton(Button::up, down); break;
                    case 2: board.setCoverButton(Button::right, down); break;
                    case 4: board.setCoverButton(Button::down, down); break;
                    case 5: board.setCoverButton(Button::help, down); break;
                    case 6: board.setCoverButton(Button::left, down); break;
                }
            }
        } else if (auto matrix = isNokiaE3g(type) ? nokiaE3gMatrixKey(key) : nokiaGeosMatrixKey(key)) {
            board.setKey(matrix->column, matrix->row, down);
        }
    }

    std::vector<uint8_t> image;
    std::shared_ptr<NokiaTerminalLine> terminal;
    std::string terminalNumber;
    std::filesystem::path faxFolder;
    bool circuitNetwork = false;
    frond::nokiaGeos::Board board;
    std::string exportGeneration;
    bool pccomManagedShare = false;
    BackupState backupState = BackupState::none;
    frond::nokiaGeos::BackupTarget backupTarget = frond::nokiaGeos::BackupTarget::invalid;
    RestoreState restoreState = RestoreState::none;
    std::vector<uint8_t> restoreCheckpoint;
    std::unique_ptr<frond::nokiaGeos::PcComHost> pccom;
    std::unique_ptr<frond::nokiaGeos::PcComInfrared> pccomInfrared;
    std::filesystem::path pccomBackup, pccomContacts;
    std::unique_ptr<frond::nokiaGeos::PcComQuery> pccomQuery;
    std::filesystem::path pccomDownload;
    DeviceType5 type;
    std::vector<uint8_t> saved;
    std::array<uint32_t, 640 * 200> pixels{};
    bool dirty = true;
    uint8_t hostShiftKeys = 0;
    KeyId jam = keyInvalid;
    uint64_t jamUntil = 0;
};
