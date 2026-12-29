#include "tosa_board.h"
#include "tosa_audio.h"

#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "CPU.h"
#include "ac97dev_WM9712L.h"
#include "mem.h"
#include "memory_buffer.h"
#include "nand.h"
#include "pxa_GPIO.h"
#include "pxa_PwrClk.h"
#include "savestate/savestateAll.h"
#include "spitz_nand.h"
#include "tc6393.h"

namespace {
constexpr uint32_t tc6393Base = 0x10000000;
constexpr unsigned tc6393Irq = 15;
}

TosaBoard::TosaBoard() : slots(sdCardStore(1), sdCardStore(2)) {}

TosaBoard::~TosaBoard() {
    if (tc6393) tc6393Destroy(tc6393);
}

bool TosaBoard::Attach(ArmMem* mem, PxaGpio* pins, Reschedule schedule, GetEmuTime now,
                       uint8_t* raw, size_t size, const MemoryBuffer* pageBuffer) {
    gpio = pins;
    clock = now;
    reschedule = schedule;
    pxaGpioSetState(gpio, tc6393Irq, true);
    tc6393 = tc6393Init(mem, {NandReschedule, this}, raw, size, pageBuffer,
                      [](void* context, bool raised) {
                          pxaGpioSetState(static_cast<TosaBoard*>(context)->gpio, tc6393Irq, !raised);
                      }, this);
    if (!tc6393) return false;
    usb = std::make_unique<Tc6393Usb>(
        clock, [this](bool raised) { tc6393SetIrq(tc6393, Tc6393Irq::usb, raised); },
        [this] { reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0); });
    return usb->Attach(mem) &&
           slots.Attach(mem, gpio) &&
           memRegionAdd(mem, tc6393Base + 0x500, 0x300, AccessDisplay, this) &&
           memRegionAdd(mem, tc6393Base + 0x100000, 0x100000, AccessDisplay, this);
}

NAND* TosaBoard::GetNand() const { return tc6393GetNand(tc6393); }

bool TosaBoard::AttachControls(PxaI2c* i2c, WM9712L* audioCodec, const BatteryPower& power) {
    if (!audioCodec || !backlight.Attach(i2c, display)) return false;
    codec = audioCodec;
    wm9712LEnableAdc(codec, clock);
    wm9712LSetTosaOutput(codec, [](void* context) {
        const auto& board = *static_cast<TosaBoard*>(context);
        // EAR_IN is the jack switch. TC6393 GPIO1 enables the headphone output.
        return tosa::SelectAudioOutput(!pxaGpioInputLevel(board.gpio, 20),
                                      tc6393GpioOutput(board.tc6393, 1));
    }, this);
    tc6393SetRegisterObserver(tc6393, CompanionWrite, this);
    SetBattery(power);
    return true;
}

void TosaBoard::SetBattery(const BatteryPower& power) {
    battery = power;
    tosa::BatteryPins(gpio, battery, jacketAttached);
    tosa::BatteryAdc(codec, battery, tc6393, jacketAttached);
}

void TosaBoard::SetJacketAttached(bool attached) {
    if (jacketAttached == attached) return;
    jacketAttached = attached;
    slots.SetJacket(attached);
    SetBattery(battery);
}

void TosaBoard::CompanionWrite(void* context, unsigned offset, unsigned size) {
    auto& board = *static_cast<TosaBoard*>(context);
    if ((offset <= 0x98 && offset + size > 0x98) || (offset <= 0xe0 && offset + size > 0xe0))
        board.RefreshUsbClock();
    if (offset < 0x7f && offset + size > 0x78) {
        board.backlight.Refresh(board.tc6393);
        tosa::BatteryAdc(board.codec, board.battery, board.tc6393, board.jacketAttached);
    }
}

void TosaBoard::SetUsbSuspended(bool suspended) {
    usbSuspended = suspended;
    RefreshUsbClock();
}

void TosaBoard::RefreshUsbClock() {
    usb->SetClock(!usbSuspended && (tc6393Register8(tc6393, 0x98) & 2) &&
                  (tc6393Register8(tc6393, 0xe0) & 1));
}

void TosaBoard::NandReschedule(void* context, uint32_t task) {
    auto& board = *static_cast<TosaBoard*>(context);
    if (task == RESCHEDULE_TASK_NAND)
        board.reschedule.rescheduleCb(board.reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
}

bool TosaBoard::AccessDisplay(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& board = *static_cast<TosaBoard*>(context);
    return board.display.Access(address - tc6393Base, size, write, data,
                                board.clock.getTimeF(board.clock.userdata));
}

bool TosaBoard::Boot(ArmCpu* cpu, ArmMem* mem, PxaPwrClk* pwrClk, MemoryBuffer& ram,
                     uint32_t ramBase, bool rtcReset, bool factoryReset) {
    constexpr uint32_t machineId = 0xc5;
    constexpr uint32_t paramsOffset = 0x100, paramsSize = 0x900, commandOffset = 0x500;
    constexpr uint32_t imageOffset = 0x800000, pageSize = 4096;

    const auto image = nandGetData(GetNand());
    const auto* raw = static_cast<const uint8_t*>(image.data);
    SpitzNandInfo info;
    std::vector<uint8_t> kernel;
    if (ram.size < imageOffset || !spitzReadNandInfo(raw, image.size, info) ||
        info.model != SpitzNandModel::sl6000 || !spitzExtractKernel(raw, image.size, kernel) ||
        kernel.size() > ram.size - imageOffset)
        return false;

    slots.Reset();
    usb->Reset();
    usbSuspended = false;
    RefreshUsbClock();

    const std::pair<uint32_t, uint32_t> clockRegisters[] = {
        {0x41300000, 0x241},  // CCCR, 398 MHz turbo.
        {0x41300004, (1u << 7) | (1u << 6)},  // FFUART and BTUART.
    };
    for (auto [address, value] : clockRegisters)
        if (!memAccess(mem, address, sizeof(value), true, &value)) return false;
    pxaPwrClkSetClockConfig(pwrClk, 3);

    // Linux 2.4 reads the Sharp loader's legacy parameter block. Tosa has no RAM fixup.
    const uint32_t params[] = {pageSize, uint32_t(ram.size / pageSize), 0, 13, 255};
    const auto bootKiB = std::to_string(info.bootBytes / 1024);
    const auto rootKiB = std::to_string(info.rootBytes / 1024);
    std::string cmdline = "console=ttyS0 root=/dev/mtdblock2 mtdparts=sharpsl-nand:" +
                          bootKiB + "k@0k(smf)," + rootKiB + "k@" + bootKiB + "k(root),-(home)";
    if (factoryReset) cmdline += " ZAURUS_RESET=HARD";
    cmdline += " jffs2_orphaned_inodes=delete RTC_RESET=";
    cmdline += rtcReset ? '1' : '0';
    cmdline += " EQUIPMENT=2";

    auto* bootParams = ram.buffer + paramsOffset;
    std::memset(bootParams, 0, paramsSize);
    std::memcpy(bootParams, params, sizeof(params));
    std::memcpy(bootParams + commandOffset, cmdline.c_str(), cmdline.size() + 1);
    std::memcpy(ram.buffer + imageOffset, kernel.data(), kernel.size());
    memoryBufferMarkRangeDirty(&ram, paramsOffset, paramsSize);
    memoryBufferMarkRangeDirty(&ram, imageOffset, kernel.size());
    cpuInvalidateCodeCache(cpu);
    cpuSetReg(cpu, 0, 0);
    cpuSetReg(cpu, 1, machineId);
    cpuSetReg(cpu, 2, ramBase + paramsOffset);
    cpuSetReg(cpu, 15, ramBase + imageOffset);
    return true;
}

template <typename T>
void TosaBoard::State(T& helper, bool loading) {
    slots.LegacyScoopState(helper);
    display.State(helper, loading);
}

template <typename T>
void TosaBoard::Save(T& savestate) {
    tc6393Save(tc6393, savestate);
    auto* chunk = savestate.GetChunk(ChunkType::tosaBoard, 1);
    if (!chunk) return;
    SaveChunkHelper helper(*chunk);
    State(helper);
    backlight.State(helper);
    helper.DoBool(jacketAttached);
    slots.Save(savestate);
    auto* usbChunk = savestate.GetChunk(ChunkType::tosaUsb, 0);
    if (usbChunk) {
        SaveChunkHelper usbHelper(*usbChunk);
        usb->State(usbHelper, false);
    }
}

void TosaBoard::Load(SavestateLoader<ChunkType>& loader, bool resetting) {
    tc6393Load(tc6393, loader);
    uint32_t version = 0;
    auto* chunk = loader.GetChunkOrFail(ChunkType::tosaBoard, 1, "Tosa board", version);
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    State(helper, true);
    if (version >= 1) {
        if (!backlight.State(helper)) loader.NotifyError();
        helper.DoBool(jacketAttached);
        backlight.Refresh(tc6393);
    } else {
        jacketAttached = false;
    }
    if (!loader.HasChunk(ChunkType::tosaSlots)) slots.SetJacket(jacketAttached);
    slots.Load(loader, resetting);
    jacketAttached = slots.JacketAttached();
    SetBattery(battery);
    if (loader.HasChunk(ChunkType::tosaUsb)) {
        auto* usbChunk = loader.GetChunk(ChunkType::tosaUsb, 0, "TC6393 USB host");
        if (!usbChunk) return;
        LoadChunkHelper usbHelper(*usbChunk);
        if (!usb->State(usbHelper, true)) loader.NotifyError();
    } else {
        usb->Reset();
    }
}

template void TosaBoard::Save(Savestate<ChunkType>&);
template void TosaBoard::Save(SavestateProbe<ChunkType>&);
