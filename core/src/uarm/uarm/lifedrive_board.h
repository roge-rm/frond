#pragma once

#include <cstdint>
#include <cstring>

#include "CPU.h"
#include "ROM.h"
#include "cf_ata.h"
#include "cputil.h"
#include "cypress_sx2.h"
#include "device_emulator_nor.h"
#include "mem.h"
#include "microdrive_disk.h"
#include "pxa_GPIO.h"
#include "rom_read_hook.h"
#include "../../common/UsbDevicePort.h"

#include "savestate/savestateAll.h"

// The LifeDrive's boot flash on chip select 0 and its Microdrive on PC Card socket 0. The drive is wired as plain
// ATA registers in I/O space, polled, with no interrupt line. The USB controller is on chip select 2. The Wi-Fi card
// in socket 1 is LibertasCF.
class LifeDriveBoard {
public:
    static constexpr unsigned drivePowerPin = 115, driveResetPin = 98;
    // The USB controller: interrupt and reset are active low. It is ready again as soon as a command is taken.
    static constexpr unsigned usbInterruptPin = 90, usbReadyPin = 86, usbResetPin = 118;
    // Its flag pins, low while endpoint 2 or 4 has nothing to read or endpoint 6 has no room.
    static constexpr unsigned usbFlagPins[] = {106, 20, 53};

    LifeDriveBoard(const void* romData, uint32_t romSize) : nor(romSize) {
        if (!nor.load(0, static_cast<const uint8_t*>(romData), romSize)) ERR("cannot load the LifeDrive NOR");
    }

    uint8_t* NorData() { return nor.arrayData(); }
    MicrodriveDisk& Drive() { return drive; }

    // rom maps NorData(). The flash takes the AMD commands, and the guest keeps its token store in it. Reads and
    // instruction fetches both come from the flash itself.
    bool Attach(ArmMem* mem, PxaGpio* pins, ArmRom* flash, ArmCpu* core) {
        gpio = pins;
        rom = flash;
        cpu = core;
        romSetReadHook(rom, 0, nor.size(), [](void* context, uint32_t pa, uint_fast8_t size, uint8_t* data) {
            static_cast<LifeDriveBoard*>(context)->nor.read(pa, size, data);
        }, this);
        romSetWriteHook(rom, [](void* context, uint32_t pa, uint_fast8_t size, const void* data) {
            return static_cast<LifeDriveBoard*>(context)->WriteNor(pa, size, data);
        }, this);
        for (unsigned pin : {drivePowerPin, driveResetPin})
            pxaGpioSetNotif(gpio, pin, [](void* context, uint32_t, bool, bool high) {
                // Dropping the power or holding the reset clears the task file.
                if (!high) static_cast<LifeDriveBoard*>(context)->ata = {};
            }, this);
        pxaGpioSetNotif(gpio, usbResetPin, [](void* context, uint32_t, bool, bool high) {
            if (high) return;
            static_cast<LifeDriveBoard*>(context)->ResetUsb();
        }, this);
        ResetUsb();
        return memRegionAdd(mem, usbBase, usbSize, UsbAccess, this) &&
               memRegionAdd(mem, socketBase, socketSize, DriveAccess, this);
    }

    bool MountDrive(const char* path, bool writable, const char* mediaId) {
        if (!drive.Mount(path, writable, mediaId)) return false;
        ata = {};
        return true;
    }

    void Reset() {
        nor.reset();
        ata = {};
        ResetUsb();
        failedAddress = 0;
    }

    template <typename T>
    void Save(T& state) {
        auto chunk = state.GetChunk(ChunkType::lifeDriveBoard, 0);
        if (!chunk) ERR("cannot allocate LifeDrive state");
        SaveChunkHelper helper(*chunk);
        const bool portable = drive.mediaId[0] != 0;
        helper.Do32(drive.sectors).DoBool(drive.writable)
            .Do64(portable ? 0 : drive.diskDevice).Do64(portable ? 0 : drive.diskInode)
            .DoBuffer(drive.mediaId.data(), drive.mediaId.size());
        ata.SaveLoad(helper);
        nor.commandState(helper);
        usb.SaveLoad(helper);
        usb.SaveLoadLink(helper);
    }

    // The power-on state predates the drive's mount, so a reset doesn't compare the image.
    void Load(SavestateLoader<ChunkType>& loader, bool resetting) {
        auto chunk = loader.GetChunkOrFail(ChunkType::lifeDriveBoard, 0, "LifeDrive board");
        if (!chunk) return;
        LoadChunkHelper helper(*chunk);
        MicrodriveDisk saved;
        helper.Do32(saved.sectors).DoBool(saved.writable).Do64(saved.diskDevice).Do64(saved.diskInode)
            .DoBuffer(saved.mediaId.data(), saved.mediaId.size());
        ata.SaveLoad(helper);
        nor.commandState(helper);
        usb.SaveLoad(helper);
        if (chunk->IsAtEnd()) usb.ClearLink();
        else usb.SaveLoadLink(helper);
        usb.Loaded();
        const bool named = saved.mediaId != MicrodriveDisk::MediaId{};
        const bool same = saved.sectors == drive.sectors && saved.writable == drive.writable &&
            (named ? saved.mediaId == drive.mediaId
                   : saved.diskDevice == drive.diskDevice && saved.diskInode == drive.diskInode);
        if (!same && !resetting) {
            logPrintf("LifeDrive state requires the same drive image and access mode");
            loader.NotifyError();
        }
        if (chunk->HasError() || !nor.commandStateValid() || !usb.StateValid() || !ata.ValidTransfer(resetting ? CfAta::maxSectors : drive.sectors))
            loader.NotifyError();
        failedAddress = 0;
    }

    // Uses the USB controller for the host, then brings the board's pins up to date.
    template <typename F>
    static auto Usb(void* context, F access) {
        auto& board = *static_cast<LifeDriveBoard*>(context);
        const auto result = access(board.usb);
        board.UpdateUsbPins();
        return result;
    }

    // The USB controller as a host sees it.
    UsbDevicePort UsbPort() {
        using Board = LifeDriveBoard;
        static const UsbDevicePort::Operations operations{
            [](void* p) { return Usb(p, [](CypressSx2& usb) { return usb.HostReset(); }); },
            [](void*) { return true; },
            [](void* p) { return static_cast<Board*>(p)->usb.Listening(); },
            [](void* p) { return static_cast<Board*>(p)->usb.Listening(); },
            [](void*) { return false; },
            [](void* p) { return static_cast<Board*>(p)->usb.Connections(); },
            [](void* p) { return static_cast<Board*>(p)->usb.Address(); },
            [](void* p, void (*notify)(void*), void* context) { static_cast<Board*>(p)->usb.SetNotify(notify, context); },
            [](void* p, const uint8_t* data) { return Usb(p, [&](CypressSx2& usb) { return usb.HostSetup(data); }); },
            [](void* p, const uint8_t* data, unsigned size) {
                return Usb(p, [&](CypressSx2& usb) { return usb.HostOut(data, size); });
            },
            [](void* p, uint8_t* data, unsigned* size) {
                return Usb(p, [&](CypressSx2& usb) { return usb.HostIn(data, size); });
            },
            [](void* p, uint8_t ep, const uint8_t* data, unsigned size) {
                return Usb(p, [&](CypressSx2& usb) { return usb.HostEpOut(ep, data, size); });
            },
            [](void* p, uint8_t ep, uint8_t* data, unsigned* size) {
                return Usb(p, [&](CypressSx2& usb) { return usb.HostEpIn(ep, data, size); });
            },
            [](void* p, uint8_t ep, unsigned* size) { return static_cast<Board*>(p)->usb.PeekIn(ep, size); },
        };
        return {this, operations};
    }
    void UsbUnplugged() { Usb(this, [](CypressSx2& usb) { return usb.Disconnected(), true; }); }

    // The first drive address the board refused since the reset.
    uint32_t FailedAddress() const { return failedAddress; }

private:
    static constexpr uint32_t socketBase = 0x20000000, socketSize = 0x10000000, ioSize = 0x04000000;
    static constexpr uint32_t usbBase = 0x08000000, usbSize = 0x1000, usbCommand = 8;
    static constexpr uint32_t taskFile = 0x10, deviceControl = 0x0e;

    // Fast drops its translated code when flash the guest ran code from changes. The token store holds none, so
    // writes there cost a page lookup. Exact keeps its cached lines until the guest invalidates them, as the chip does.
    bool WriteNor(uint32_t pa, unsigned size, const void* data) {
        if (!nor.write(pa, size, data)) return false;
        if (nor.changedStart() != nor.changedEnd() && cpuHasJit(cpu) &&
            romTakeHookedCode(rom, nor.changedStart(), nor.changedEnd()))
            cpuInvalidateCodeCache(cpu);
        return true;
    }

    void ResetUsb() {
        usb.Reset();
        pxaGpioSetState(gpio, usbReadyPin, true);
        UpdateUsbPins();
    }

    void UpdateUsbPins() {
        SetPin(usbFlagPins[0], !usb.OutEmpty(0));
        SetPin(usbFlagPins[1], !usb.OutEmpty(1));
        SetPin(usbFlagPins[2], !usb.InFull(2));
        SetPin(usbInterruptPin, !usb.InterruptPending());
    }
    void SetPin(unsigned pin, bool high) {
        if (pxaGpioInputLevel(gpio, pin) != high) pxaGpioSetState(gpio, pin, high);
    }

    // The four FIFOs come first, then the command port. Only the low byte of the command port is used.
    static bool UsbAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
        auto& board = *static_cast<LifeDriveBoard*>(context);
        const uint32_t offset = pa - usbBase;
        if (offset > usbCommand || size > 4) {
            if (!board.failedAddress) board.failedAddress = pa;
            return false;
        }
        auto* bytes = static_cast<uint8_t*>(data);
        if (!write) std::memset(bytes, 0, size);
        if (offset == usbCommand) {
            if (write) board.usb.WriteCommand(*bytes);
            else *bytes = board.usb.ReadCommand();
        } else if (write) {
            uint16_t value = 0;
            std::memcpy(&value, bytes, size < 2 ? size : 2);
            board.usb.WriteFifo(offset / 2, value);
        } else {
            const uint16_t value = board.usb.ReadFifo(offset / 2);
            std::memcpy(bytes, &value, size < 2 ? size : 2);
        }
        board.UpdateUsbPins();
        return true;
    }

    bool DriveOn() const {
        return drive.Mounted() && pxaGpioGetState(gpio, drivePowerPin) == PxaGpioStateHigh &&
               pxaGpioGetState(gpio, driveResetPin) != PxaGpioStateLow;
    }

    CfAta::Bus Bus() {
        CfAta::Bus bus{drive.sectors, drive.writable, false, this,
                       [](void* context, uint32_t lba, uint8_t* data) {
                           return static_cast<LifeDriveBoard*>(context)->drive.ReadDisk(lba, data);
                       },
                       [](void* context, uint32_t lba, const uint8_t* data) {
                           return static_cast<LifeDriveBoard*>(context)->drive.WriteDisk(lba, data);
                       },
                       [](void* context) {
                           const auto& disk = static_cast<LifeDriveBoard*>(context)->drive;
                           return !disk.writable || disk.FlushDisk();
                       },
                       nullptr};
        // The boot loader and HDDriver look for a Hitachi or Seagate drive by name.
        bus.model = "HMS360404D5CF00";
        bus.diskCommands = true;
        return bus;
    }

    static bool DriveAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* data) {
        auto& board = *static_cast<LifeDriveBoard*>(context);
        const uint32_t offset = pa - socketBase;
        const uint32_t reg = offset - taskFile < 8 ? offset - taskFile : offset;
        const bool known = offset < ioSize && (offset - taskFile < 8 || offset == deviceControl) && size <= 2;
        if (!known) {
            if (!board.failedAddress) board.failedAddress = pa;
            return false;
        }
        if (!board.DriveOn()) {
            if (!write) std::memset(data, 0xff, size);
            return true;
        }
        board.ata.Access(board.Bus(), reg, size, write, static_cast<uint8_t*>(data));
        return true;
    }

    PxaGpio* gpio = nullptr;
    ArmRom* rom = nullptr;
    ArmCpu* cpu = nullptr;
    DeviceEmulatorNor nor;
    MicrodriveDisk drive;
    CfAta ata;
    CypressSx2 usb;
    uint32_t failedAddress = 0;
};
