#include "soc_ClieHhe.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>
#include <utility>

#include "CPU.h"
#include "RAM.h"
#include "ROM.h"
#include "audio_queue.h"
#include "device_profile5.h"
#include "h4350_doc.h"
#include "hhe_wifi_cf.h"
#include "mem.h"
#include "mmiodev_DiskOnChip.h"
#include "mmiodev_MemoryStickController.h"
#include "MMU.h"
#include "nand.h"
#include "net/WifiRouter.h"
#include "patch_dispatch.h"
#include "savestate/savestateAll.h"
#include "sync/Sha256.h"
#include "system_state.h"
#include "timeutil.h"
#include "vz90_doc_image.h"

namespace {
constexpr uint32_t sdramBase = 0x40000000;
constexpr uint32_t vz90RomBase = 0x42900000;
constexpr uint32_t hardResetAddress = HheSoc::edramBase + 0x43008;
constexpr uint32_t hardResetFlag = 0x68727374;
constexpr uint32_t sleepSaveKind = HheSoc::sramBase + 0x1e0;
constexpr uint32_t backupSaveKind = 0x5342414b;
constexpr uint64_t ms = 1000000;
constexpr uint64_t second = 1000000000;

std::string deviceSerial(bool repeatable) {
    std::string serial = "H00000000000";
    if (!repeatable) {
        std::random_device random;
        constexpr char hex[] = "0123456789ABCDEF";
        for (size_t i = 1; i < serial.size(); ++i) serial[i] = hex[random() & 15];
    }
    return serial;
}

constexpr uint32_t clockWindows[] = {
    HheSoc::edramBase, HheSoc::edramBase + HheSoc::edramSize,
    HheSoc::sramBase, HheSoc::sramBase + HheSoc::sramSize,
    HheSoc::dspRamBase, HheSoc::dspRamBase + HheSoc::dspRamSize
};

uint16_t read16(const uint8_t* data) { return uint16_t(data[0]) | (uint16_t(data[1]) << 8); }

uint32_t colour(uint16_t pixel, bool rgb555, unsigned light) {
    const unsigned greenMax = rgb555 ? 31 : 63;
    const unsigned r = ((pixel >> (rgb555 ? 10 : 11)) & 31) * light / 31;
    const unsigned g = ((pixel >> 5) & greenMax) * light / greenMax;
    const unsigned b = (pixel & 31) * light / 31;
    return 0xff000000u | (b << 16) | (g << 8) | r;  // SDL ABGR8888.
}
}

SocHhe::SocHhe(DeviceType5 type, std::unique_ptr<HheSoc> initialBoard, bool hasBluetooth)
    : device(type), th55(device == deviceTypeClieTH55), vz90(device == deviceTypeClieVZ90),
      bluetooth(hasBluetooth), width(th55 ? 320 : 480), height(th55 ? 480 : 320),
      board(std::move(initialBoard)), clock{*board, true, true}, pixels(width * height, 0xff000000) {}

size_t SocHhe::NandBytes(DeviceType5 type) {
    if (type == deviceTypeClieTH55) return 0;
    return type == deviceTypeClieVZ90 ? Vz90Doc::imageSize : H4350Doc::clieRawBytes;
}

uint32_t SocHhe::RamBytes(DeviceType5 type) {
    return (type == deviceTypeClieVZ90 ? 64u : 32u) << 20;
}

SocHhe* SocHhe::Create(DeviceType5 device, const uint8_t* archive, size_t size,
                      clieHheFirmware::RomImage&& image, bool existing, bool repeatable,
                      std::string& error) {
    const auto boardModel = device == deviceTypeClieVZ90 ? HheSoc::Model::vz90 :
                            device == deviceTypeClieTH55 ? HheSoc::Model::th55 : HheSoc::Model::ux;
    std::unique_ptr<SocHhe> soc(new SocHhe(device, std::make_unique<HheSoc>(0, nullptr, boardModel),
                                           image.info.bluetooth || boardModel == HheSoc::Model::ux));
    soc->archiveBytes.assign(archive, archive + size);
    soc->archiveHash = frondSync::Sha256Hex(archive, size);
    if (!soc->InitNand(existing, repeatable, error) || !soc->InitMemory(std::move(image), error)) return nullptr;
    if (!repeatable) soc->board->setClock(uint32_t(palmEpochSeconds()));
    return soc.release();
}

bool SocHhe::InitNand(bool existing, bool repeatable, std::string& error) {
    if (th55) return true;
    const size_t size = NandBytes(device);
    if (!existing) {
        try {
            const auto serial = deviceSerial(repeatable);
            flashBytes = vz90 ? Vz90Doc::MakeImage(serial) : H4350Doc::MakeClieImage(serial);
        } catch (const std::exception& ex) {
            error = ex.what();
            return false;
        }
        if (flashBytes.size() != size) {
            error = "could not build Internal Media";
            return false;
        }
    }
    uint8_t* raw = existing ? nullptr : flashBytes.data();
    const MemoryBuffer page{nandPage.size(), sizeof nandPageDirty, nandPage.data(), &nandPageDirty, true};
    const Reschedule reschedule{[](void*, uint32_t) {}, nullptr};
    if (vz90) {
        constexpr NandSpecs specs{DiskOnChip::rowSize,
                                  Vz90Doc::floorCount * DiskOnChip::rowCount / DiskOnChip::rowsPerBlockPair,
                                  7, 0, 0, {}};
        nand = nandInit(raw, &page, reschedule, size, &specs, nullptr, nullptr);
    } else {
        nand = H4350Doc::InitNand(raw, size, &page, reschedule, H4350Doc::Geometry::clie);
    }
    if (!nand) {
        error = "could not open Internal Media";
        return false;
    }
    board->setNand(nand);
    return true;
}

bool SocHhe::InitMemory(clieHheFirmware::RomImage&& image, std::string& error) {
    model = image.info.model;
    const bool ux40 = device == deviceTypeClieUX40;
    const uint32_t romBase = vz90 ? vz90RomBase : th55 ? 0 : sdramBase;
    resetEntry = romBase + (vz90 ? 0x4390c : th55 ? 0x3cd10 : ux40 ? 0x3e968 : 0x3e94c);
    aliasHandoff = vz90 ? 0x3f8345fc : th55 ? 0x3fe00698 : 0x3f834620;
    const uint32_t targetOffset = vz90 ? 0x43f0c : th55 ? 0x3d3ac : ux40 ? 0x3ef8c : 0x3ef70;
    oldTarget = romBase + targetOffset;
    mappedTarget = 0x20000000 + targetOffset;
    ramSize = RamBytes(device);
    ramBase = sdramBase;
    displayConfiguration = deviceConfigurationDisplayConfigForDevice(device, GetDisplayMode());
    if (!memoryBufferAllocate(&bufferMemory, ramSize)) {
        error = "could not allocate SDRAM";
        return false;
    }
    std::memset(bufferMemory.buffer, 0, bufferMemory.size);
    const size_t offset = th55 ? 0 : romBase - ramBase;
    if (image.bytes.size() > bufferMemory.size - offset) {
        error = "the ROM does not fit this board";
        return false;
    }
    if (th55) {
        romBytes = std::move(image.bytes);
        romBytes.resize(ramSize, 0xff);
        rom = romInit(mem, 0, romBytes.data(), uint32_t(romBytes.size()));
    } else {
        std::memcpy(bufferMemory.buffer + offset, image.bytes.data(), image.bytes.size());
    }
    ram = ramInit(mem, nullptr, ramBase, ramSize, &bufferMemory, true);
    if (!ram || (th55 && !rom) || !board->map(mem)) {
        error = "could not map the CLIÉ memory";
        return false;
    }
    ramSetNoFramebuffer(ram);
    board->setBusSync(clieHheWait::BoardClock::beforeBus, &clock);
    cpu = cpuInit(resetEntry, mem, ARM_MEMORY_SYSTEM_MMU, false, false, -1, 0, 0,
                  patchDispatch, pacePatch, systemState, ArmCpuModel::arm926ejs);
    if (!cpu) {
        error = "could not initialise the ARM926";
        return false;
    }
    patchDispatchSetCpu(patchDispatch, cpu);
    cpuArm920EnableWait(cpu);
    cpuArm920SetMemoryCheck(cpu, nullptr, nullptr, false, true);
    cpuArm920SetCheckWindows(cpu, clockWindows);
    cpuSetAbortLogLimit(cpu, true);
    if (HasWifi()) board->attachWifi();
    board->setUsbCable(false);
    stick = msCtrlrInitHhe(*board);
    if (stick) return true;
    error = "could not initialise the Memory Stick slot";
    return false;
}

SocHhe::~SocHhe() {
    if (stick) msCtrlrDestroy(stick);
    board.reset();
    if (nand) nandDestroy(nand);
    if (cpu) cpuArm920Destroy(cpu);
    destroyPatchDispatch(patchDispatch);
    std::free(pacePatch);
    std::free(systemState);
    std::free(ram);
    std::free(mem);
}

bool SocHhe::UpgradeNand() {
    return !nand || vz90 || H4350Doc::UpgradeClieImage(nand);
}

DisplayMode SocHhe::GetDisplayMode() { return deviceConfigurationDefaultDisplayMode(device); }

Buffer SocHhe::GetRomData() { return {archiveBytes.size(), archiveBytes.data()}; }

bool SocHhe::SetFastEngine(bool enabled) {
    const bool supported = cpuArm926SetJit(cpu, enabled);
    fast = enabled && supported;
    return supported;
}

bool SocHhe::CheckExactWord(void*, uint32_t word, uint8_t* note, uint8_t bit) {
    // Instructions that can change CPU or interrupt state end the slice.
    if ((word & 0x0c000000) == 0x0c000000 || word >> 28 == 15 ||
        (word & 0x0fb000f0) == 0x01200000 || (word & 0x0fb00000) == 0x03200000 ||
        (word & 0x0e400000) == 0x08400000 ||
        ((word & 0x0c000000) == 0 && ((word >> 12) & 15) == 15 && (word & 0x00100000))) return false;
    note[2] |= bit;
    return true;
}

uint64_t SocHhe::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!maxCycles || !cyclesPerSecond) return 0;
    // Original keeps the guest's programmed clock, even if the host falls behind.
    const uint32_t limitHz = FollowsCoreClock() ? UINT32_MAX
                                             : uint32_t(std::min<uint64_t>(cyclesPerSecond, UINT32_MAX));
    clock.setRate(limitHz, FollowsCoreClock(), ClockMultiplierNum(), ClockMultiplierDen());
    const uint64_t start = clock.elapsed;
    const uint64_t wallNs = std::max<uint64_t>(1, __uint128_t(maxCycles) * second / cyclesPerSecond);
    const uint64_t end = start + wallNs;
    const auto view = cpuStepView(cpu);
    const uint32_t stops[] = {HheSoc::docResetEntry, aliasHandoff, clieHheWait::timerDrainFor(model),
                              clieHheWait::timerDelayFor(model), clieHheWait::uartDrainFor(model)};
    while (clock.elapsed < end) {
        // Bound slices so input and host peripherals get a turn even without a board event.
        const auto now = clock.elapsed + clock.nsAfter(clock.pending);
        if (now >= end) break;
        if (now >= nextInput) {
            clock.sync();
            PumpInput();
            nextInput = clock.elapsed + ms;
            clock.irqDirty = true;
        }
        if (now >= nextWifi) {
            clock.sync();
            ServiceWifi();
            nextWifi = clock.elapsed + ms;
            clock.irqDirty = true;
        }
        uint64_t serviceAt = std::min(nextInput, nextWifi);
        if (usb.tick && usb.wake && !PowerSleeping()) {
            auto usbAt = usb.wake(usb.context);
            if (usbAt <= now) {
                clock.sync();
                usb.tick(usb.context, clock.elapsed);
                clock.deadline = 0;
                clock.irqDirty = true;
                usbAt = usb.wake(usb.context);
            }
            if (usbAt > now) serviceAt = std::min(serviceAt, usbAt);
        }
        const auto pc = view.regs[15];
        const bool reset = board->takeReset();
        if (reset || (pc == HheSoc::docResetEntry && !*view.t)) {
            clock.sync();
            const bool waking = reset && board->resetReason() == 8;
            ResetBoard(waking, false);
            continue;
        }
        const bool asleep = board->sleeping();
        if (asleep != wasAsleep) {
            clock.sync();
            wasAsleep = asleep;
            RefreshAudio();
        }
        const auto left = std::min(end, serviceAt) - now;
        const auto limit = std::max<uint32_t>(1, uint32_t(left * clock.hz / second));
        const uint32_t budget = uint32_t(std::min<uint64_t>(limit, clock.eventCycles()));
        if (asleep) {
            clock.advance(budget);
        } else {
            if (!*view.t && pc == aliasHandoff) {
                const auto target = cpuGetRegExternal(cpu, 2);
                if (target == oldTarget) cpuSetReg(cpu, 2, mappedTarget);
            }
            if (clock.irqDirty) {
                const bool pending = board->irq();
                if (pending != irq) {
                    irq = pending;
                    cpuIrq(cpu, false, irq);
                }
                clock.irqDirty = false;
            }
            if (irq && *view.waiting) cpuArm920EndWait(cpu);
            if (*view.waiting) {
                clock.advance(irq ? 1 : clieHheWait::idleCycles(model, cpu, mem, view, clock, budget));
            } else {
                clock.synced = 0;
                if (!cpuStepInterruptDue(view)) {
                    const auto skipped = clieHheWait::pollCycles(model, cpu, mem, view, clock, budget);
                    if (skipped) {
                        runInstructions += skipped;
                        continue;
                    }
                }
                ArmExactRun state{};
                uint32_t cycles = 0;
                if (budget > 1 && !cpuStepInterruptDue(view)) {
                    clock.run = &state;
                    const auto run = fast ? cpuArm926RunFast : cpuArm926RunExact;
                    cycles = run(cpu, budget, budget, stops, std::size(stops), 0, 0, CheckExactWord, nullptr, &state);
                    clock.run = nullptr;
                }
                if (!cycles) {
                    cycles = cpuCycle<ARM_MEMORY_SYSTEM_ARM926EJS, false>(cpu, 1);
                    state.count = 1;
                }
                runInstructions += state.count;
                clock.advance(cycles - clock.synced);
                if (const auto access = board->takeUnknownAccess(); access && busErrors++ < 16)
                    std::fprintf(stderr, "CLIÉ: unsupported %s at %08x, size %u\n",
                                 access->write ? "write" : "read", access->address, access->size);
            }
        }
        if (HostInputPending()) break;
    }
    clock.sync();
    const __uint128_t consumed = __uint128_t(clock.elapsed - start) * cyclesPerSecond;
    return std::min<uint64_t>(maxCycles, uint64_t((consumed + second - 1) / second));
}

void SocHhe::DumpMMU() { mmuDump(cpuGetMMU(cpu)); }

void SocHhe::PumpInput() {
    const auto now = clock.elapsed;
    if (jammedKey != keyInvalid && now >= jamUntil) {
        board->setKey(jammedKey, false);
        jammedKey = keyInvalid;
    }
    while (keyEventQueue->GetSize()) {
        const auto event = keyEventQueue->Peek();
        const auto k = unsigned(event.key);
        if (k < keyReleaseAt.size() && !event.keyDown && keyReleaseAt[k] > now) break;
        keyEventQueue->Pop();
        board->setKey(event.key, event.keyDown);
        if (k >= keyIdGeofoxKeyboard && k < keyReleaseAt.size()) {
            const auto bit = uint64_t(1) << (k - keyIdGeofoxKeyboard);
            if (event.keyDown && !hold) uxKeysDown |= bit;
            if (!event.keyDown) uxKeysDown &= ~bit;
        }
        if (k < keyReleaseAt.size())
            keyReleaseAt[k] = event.keyDown ? now + (event.key == keyIdPower ? 80 : 25) * ms : 0;
        if (event.key == keyIdPower && event.keyDown) {
            powerPopped = true;
            powerPoppedAt = now;
        }
    }
    if (!penEventQueue->GetSize() || (!penEventQueue->Peek().penDown && now < penReleaseAt)) return;
    const auto event = penEventQueue->Pop();
    if (event.penDown && !penDown) penReleaseAt = now + 20 * ms;
    penDown = event.penDown;
    board->setPen(event.penDown ? std::min<unsigned>(event.x, width - 1) : 0,
                  event.penDown ? std::min<unsigned>(event.y, height - 1) : 0, event.penDown);
}

void SocHhe::JamKey(KeyId key, uint32_t durationMsec) {
    if (jammedKey != keyInvalid) board->setKey(jammedKey, false);
    jammedKey = key;
    jamUntil = clock.elapsed + uint64_t(durationMsec) * ms;
    board->setKey(key, true);
    clock.irqDirty = true;
}

void SocHhe::ReleaseInput() {
    board->setKey(keyIdHold, hold);
    for (unsigned i = 0; i < keyIdGeofoxKeyboard; ++i) {
        if (i != keyIdHold) board->setKey(i, false);
    }
    for (unsigned i = 0; i < 50; ++i) {
        if ((uxKeysDown >> i) & 1) board->setKey(keyIdGeofoxKeyboard + i, false);
    }
    uxKeysDown = 0;
    board->setPen(0, 0, false);
    keyReleaseAt.fill(0);
    jammedKey = keyInvalid;
    nextInput = penReleaseAt = jamUntil = 0;
}

void SocHhe::ResetBoard(bool waking, bool hard) {
    uint32_t flag = 0, kind = 0;
    memAccess<4, false>(mem, hardResetAddress, &flag);
    memAccess<4, false>(mem, sleepSaveKind, &kind);
    if (hard || (!(waking && kind != backupSaveKind) && flag == hardResetFlag)) {
        // Preserve the DAL and Palm OS image in SDRAM on the UX and VZ90.
        const size_t begin = (th55 || vz90) ? 0 : 16u << 20;
        const size_t end = vz90 ? vz90RomBase - ramBase : bufferMemory.size;
        std::memset(bufferMemory.buffer + begin, 0, end - begin);
        memoryBufferMarkRangeDirty(&bufferMemory, begin, end - begin);
        board->clearRam();
        flag = hardResetFlag;
        memAccess<4, true>(mem, hardResetAddress, &flag);
    }
    board->resetFromIpl(waking);
    if (!waking && usb.replaced) usb.replaced(usb.context);
    if (waking) ++powerWakes;
    cpuReset(cpu, resetEntry);
    cpuSetReg(cpu, 0, 0);
    irq = false;
    clock.irqDirty = true;
    wasAsleep = false;
    redraw = true;
    RefreshAudio();
}

void SocHhe::Reset() {
    SoC::Reset();
    ReleaseInput();
    ResetBoard(false, std::exchange(powerOnReset, false));
}

void SocHhe::HardReset() {
    RequestPowerOnReset();
    Reset();
}

bool SocHhe::LcdEnabled() { return board->backlightLevel() && board->lcdScanout().has_value(); }

uint32_t* SocHhe::GetPendingFrame(uint32_t& first, uint32_t& last) {
    if (!framePending) {
        const auto scanout = board->lcdScanout();
        const auto light = board->backlightLevel();
        const auto& edram = board->edram();
        if (!scanout || !light || scanout->width != width || scanout->height != height) return nullptr;
        const bool indexed = scanout->depth == 8;
        const size_t span = pixels.size() * (indexed ? 1 : 2);
        if (scanout->frame > edram.size() - span || (indexed && scanout->palette > edram.size() - 512))
            return nullptr;
        const auto* source = edram.data() + scanout->frame;
        const auto* palette = edram.data() + scanout->palette;
        frameFirst = height;
        frameLast = 0;
        for (unsigned y = 0; y < height; ++y) {
            bool changed = redraw;
            for (unsigned x = 0; x < width; ++x) {
                const size_t index = size_t(y) * width + x;
                const auto raw = indexed ? read16(palette + 2 * source[index]) : read16(source + 2 * index);
                const auto pixel = colour(raw, scanout->depth == 15, light);
                changed |= pixels[index] != pixel;
                pixels[index] = pixel;
            }
            if (changed) {
                frameFirst = std::min(frameFirst, y);
                frameLast = y;
            }
        }
        framePending = frameFirst < height;
        redraw = false;
    }
    if (!framePending) return nullptr;
    first = frameFirst;
    last = frameLast;
    return pixels.data();
}

void SocHhe::ResetPendingFrame() {
    framePending = false;
    ClearFramebufferDirty();
}

bool SocHhe::SetBattery(const BatteryPower& value) {
    battery = value;
    board->setBattery(value);
    clock.irqDirty = true;
    return true;
}

bool SocHhe::SetHoldSwitch(bool on) {
    hold = on;
    board->setKey(keyIdHold, on);
    clock.irqDirty = true;
    redraw = true;
    return true;
}

bool SocHhe::SetHeadphones(bool in) {
    headphones = in;
    board->setHeadphones(in);
    clock.irqDirty = true;
    return true;
}

void SocHhe::ForwardClock(uint64_t seconds) {
    board->forwardClock(seconds);
    clock.irqDirty = true;
}

void SocHhe::RefreshAudio() {
    const bool audible = pcmEnabled && !pcmSuspended && !audioFence && !PowerSleeping();
    board->setAudioQueue(audible ? audioQueue : nullptr);
    if (!audible && audioQueue) audioQueueClear(audioQueue);
    board->fenceAudioInput(audioFence || PowerSleeping());
}

void SocHhe::OnSetAudioQueue(AudioQueue*) { RefreshAudio(); }
void SocHhe::OnSetPcmOutputEnabled() { RefreshAudio(); }
void SocHhe::OnSetPcmSuspended() { RefreshAudio(); }

void SocHhe::SetAudioOutputFenced(bool fence) {
    audioFence = fence;
    RefreshAudio();
}

AudioInputDemand SocHhe::MicrophoneDemand() { return board->audioInputDemand(); }
void SocHhe::SetMicrophoneSource(const AudioInputSource* source) { board->setAudioInput(source); }
void SocHhe::SetCameraSource(const CameraSource* source) { board->setCameraSource(source); }
HostUartPort* SocHhe::SerialHostPort() { return board->serialPort(); }
HostInfraredPort* SocHhe::InfraredHostPort() { return board->infraredPort(); }

bool SocHhe::SetBluetooth(const std::string& path, std::string& error) {
    if (!bluetooth && !path.empty() && path != "off") {
        error = "This CLIÉ firmware has no Bluetooth controller.";
        return false;
    }
    return !bluetooth || board->setBluetooth(path, error);
}

std::string SocHhe::BluetoothState() { return bluetooth ? board->bluetoothState() : "unavailable"; }

bool SocHhe::CompactFlashInserted() const {
    return board->compactFlashInserted() && cfEpoch == sdCardStore(1).epoch();
}

bool SocHhe::InsertCompactFlash(bool writeProtected) {
    auto& store = sdCardStore(1);
    const auto sectors = store.sectorCount();
    if (!HasCompactFlashSlot() || !sectors || sectors > CfAta::maxSectors) return false;
    if (board->compactFlashInserted() && !CompactFlashInserted()) board->ejectCompactFlash();
    if (CompactFlashInserted()) return cfProtected == writeProtected;
    const CfAta::Bus bus{uint32_t(sectors), !writeProtected, true, this,
        [](void* context, uint32_t sector, uint8_t* data) {
            return static_cast<SocHhe*>(context)->CompactFlashInserted() && sdCardStore1Read(sector, data);
        },
        [](void* context, uint32_t sector, const uint8_t* data) {
            const auto& machine = *static_cast<SocHhe*>(context);
            return machine.CompactFlashInserted() && !machine.cfProtected && sdCardStore1Write(sector, data);
        },
        [](void* context) {
            return static_cast<SocHhe*>(context)->CompactFlashInserted() && sdCardStore(1).commit();
        },
        nullptr};
    if (!board->attachCompactFlash(bus)) return false;
    cfEpoch = store.epoch();
    cfProtected = writeProtected;
    clock.irqDirty = true;
    return true;
}

void SocHhe::EjectCompactFlash() {
    board->ejectCompactFlash();
    clock.irqDirty = true;
}

void SocHhe::SetCompactFlashWriteProtect(bool locked) {
    cfProtected = locked;
    board->setCompactFlashWritable(!locked);
    clock.irqDirty = true;
}

void SocHhe::SetCompactFlashSwapOnLoad(bool allow) {
    cfSwapOnLoad = allow;
    board->swapCompactFlashOnLoad(allow);
}

bool SocHhe::HasWifi() const { return device != deviceTypeClieUX40; }

void SocHhe::ServiceWifi() {
    auto* card = board->wifiCard();
    if (!card) return;
    if (networkSimulation.GetMode() != NetworkSimulation::wireless) {
        if (router) {
            card->setTxSink({});
            router.reset();
        }
        board->setWifiNetwork(false);
        wifiLinked = false;
        return;
    }
    if (!router || (wifiLinked && !card->linkUp())) {
        router = std::make_unique<frondNet::WifiRouter>();
        if (!router->Valid()) {
            router.reset();
            card->setTxSink({});
            board->setWifiNetwork(false);
            return;
        }
        board->setWifiNetwork(true);
        card->setTxSink([this](const std::vector<uint8_t>& frame) {
            router->Input(frame.data(), frame.size(), clock.elapsed);
        });
    }
    wifiLinked = card->linkUp();
    router->Poll(clock.elapsed);
    std::vector<uint8_t> frame;
    while (router->Receive(frame)) board->receiveWifi(frame);
}

template <typename T>
void SocHhe::Save(T& state) {
    auto* chunk = state.GetChunk(ChunkType::hheMachine, 1);
    if (!chunk) return;
    SaveChunkHelper helper(*chunk);
    std::string cfId = CompactFlashInserted() ? sdCardStore(1).getId() : "";
    helper.DoString(archiveHash, 64).DoString(cfId, SD_CARD_ID_MAX_LEN)
        .Do64(clock.elapsed).Do64(clock.fraction).Do32(clock.hz).Do64(uxKeysDown);
    cpuSave(cpu, state);
    systemStateSave(systemState, state);
    if (nand) nandSave(nand, state);
    board->Save(state);
    networkSimulation.Save(state);
}

void SocHhe::Load(SavestateLoader<ChunkType>& loader) {
    auto* chunk = loader.GetChunkOrFail(ChunkType::hheMachine, 1, "CLIÉ machine");
    if (!chunk) return;
    std::string hash, cfId;
    LoadChunkHelper helper(*chunk);
    uint32_t savedHz = 0;
    uint64_t elapsed = 0, fraction = 0, keysDown = 0;
    helper.DoString(hash, 64).DoString(cfId, SD_CARD_ID_MAX_LEN)
        .Do64(elapsed).Do64(fraction).Do32(savedHz).Do64(keysDown);
    const auto currentCfId = CompactFlashInserted() ? sdCardStore(1).getId() : "";
    if (hash != archiveHash || (!cfSwapOnLoad && cfId != currentCfId) ||
        !savedHz || fraction >= savedHz || keysDown >> 50) {
        loader.NotifyError();
        return;
    }
    clock.elapsed = elapsed;
    clock.fraction = fraction;
    uxKeysDown = keysDown;
    board->Load(loader);
    systemStateLoad(systemState, loader);
    if (nand) nandLoad(nand, loader);
    cpuLoad(cpu, loader);
    networkSimulation.Load(loader);
    clock.hz = savedHz;
    clock.pending = clock.deadline = 0;
    clock.updateRate();
    irq = *cpuStepView(cpu).waitingIrqs;
    clock.irqDirty = true;
    nextWifi = 0;
}

bool SocHhe::Save() {
    clock.sync();
    return savestate->Save(*this);
}

bool SocHhe::Load(size_t size, void* data) {
    if (!size || !data) return !size && !data;
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(data, size, *this)) return false;
    SetCompactFlashSwapOnLoad(false);
    if (usb.replaced) usb.replaced(usb.context);
    ReleaseInput();
    SetBattery(battery);
    SetHeadphones(headphones);
    wasAsleep = PowerSleeping();
    RefreshAudio();
    redraw = true;
    framePending = false;
    return true;
}
