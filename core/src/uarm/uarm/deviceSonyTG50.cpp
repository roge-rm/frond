//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// Board wiring adapted from Dmitry Grinberg's uARM deviceSonyTG50.c.
#include "deviceSonyTG50.h"
#include "CsrBcspRadio.h"
#include <memory>

#include <array>
#include <cstdlib>
#include <cstring>

#include "RAM.h"
#include "clie_nx_camera.h"
#include "cputil.h"
#include "i2cdev_AN32502A.h"
#include "i2sdev_AK4534.h"
#include "memory_buffer.h"
#include "mmiodev_MemoryStickController.h"
#include "mmiodev_TG50uc.h"
#include "savestate/savestateAll.h"
#include "sspdev_AD7873.h"
#include "Tg50Chunks.h"
#include "Tg50Audio.h"
#include "Microwire64x16.h"
#include "audio_queue.h"
#include "audio/SonyMa2Sound.h"
#include "pxa_PWM.h"
#include "pxa_PwrClk.h"

constexpr uint32_t tg50UcBase = 0x08000000;
constexpr uint32_t tg50UcSize = 0x220;
constexpr uint32_t tg50MsBase = 0x14000000;
constexpr uint32_t tg50MsSize = 0x400;
constexpr uint32_t tg50SramBase = 0xac000000;
constexpr uint32_t tg50SramSize = 1024;
constexpr uint32_t nxCfBase = 0x10000000;
constexpr uint32_t nxCfSize = 0x48;

// NX uc port A inputs. Lid closed and screen turned read low, the Hold switch reads high when on. On the
// NX73V and NX80V it reads low when on, as on the TG50 (SonyDAL, straps of 2 and up).
constexpr unsigned nxHoldPin = 4, nxTurnedPin = 10, nxLidPin = 11, nxPanelReversePin = 12;
// GPIO5 is the NX's CF controller interrupt, idle high.
constexpr unsigned nxCfIrqPin = 5;

// The NX's CF slot controller on CS4, byte registers four bytes apart, with no card in the slot.
struct NxCfController {
    enum : uint32_t { status = 0x10, cause = 0x14, clear = 0x38, noCard = 0xc0 };
    std::array<uint8_t, nxCfSize / 4> regs{};

    static bool Access(void *context, uint32_t pa, uint_fast8_t size, bool write, void *buf) {
        auto &cf = *static_cast<NxCfController *>(context);
        const uint32_t offset = pa - nxCfBase;
        if (offset >= nxCfSize || (offset & 3)) return false;
        if (write) {
            if (offset != status && offset != cause && offset != clear)
                cf.regs[offset / 4] = *static_cast<uint8_t *>(buf);
            return true;
        }
        memset(buf, 0, size);
        *static_cast<uint8_t *>(buf) = offset == status ? uint8_t(noCard) : cf.regs[offset / 4];
        return true;
    }
};

// The NZ90's ISP1362 USB host and device chip on CS3, only as far as the DAL's start code needs it:
// its registers keep what is written and nothing raises an interrupt.
constexpr uint32_t isp1362Base = 0x0c000000;
constexpr uint32_t isp1362Size = 0x10;
// Its two interrupt lines, idle high.
constexpr unsigned isp1362IrqPins[] = {6, 8};

struct Isp1362Registers {
    enum : uint32_t { hostData = 0x0, hostCommand = 0x4, deviceData = 0x8, deviceCommand = 0xc };
    static constexpr uint16_t chipId = 0x3630;
    uint16_t command{}, half{}, deviceCode{};
    std::array<uint16_t, 256> host{};    // two halves per register, the low one first
    std::array<uint16_t, 128> device{};  // a device command's write code is even, its read code is one more

    static bool Access(void *context, uint32_t pa, uint_fast8_t size, bool write, void *buf) {
        auto &usb = *static_cast<Isp1362Registers *>(context);
        const uint32_t offset = pa - isp1362Base;
        if (offset >= isp1362Size || (offset & 3) || size == 1) return false;
        uint16_t value = 0;
        if (write) memcpy(&value, buf, 2);
        switch (offset) {
            case hostCommand:
                if (write) { usb.command = value & 0xff; usb.half = 0; }
                break;
            case hostData: {
                const unsigned index = usb.command & 0x7f;
                auto &reg = usb.host[index * 2 + usb.half];
                if (write) { if (usb.command & 0x80) reg = value; }
                else value = index == 0x27 ? chipId : reg;
                usb.half ^= 1;
                break;
            }
            case deviceCommand:
                if (write) usb.deviceCode = value & 0xff;
                break;
            case deviceData:
                if (write) usb.device[usb.deviceCode / 2] = value;
                else value = usb.deviceCode == 0xb5 ? chipId : usb.device[usb.deviceCode / 2];
                break;
        }
        if (!write) { memset(buf, 0, size); memcpy(buf, &value, 2); }
        return true;
    }
    template <typename H> void State(H &h) {
        h.Do16(command).Do16(half).Do16(deviceCode).DoBuffer16(host.data(), host.size())
            .DoBuffer16(device.data(), device.size());
        half &= 1;
        deviceCode &= 0xff;
    }
};

struct Tg50Board {
    DeviceType5 type{};
    bool nx{}, holdHigh{};
    Isp1362Registers usbChip{};
    NxCfController cf{};
    CsrBcspRadio* radio{};
    Tg50Audio audio{};
    // ARM Pa1Lib reads status again inside its FIFO refill loop.
    SonyMa2Sound enhancedAudio{SonyMa2Sound::SequenceStatus::fifoLevel};
    // The 20 us board audio clock pauses while the PXA is in power sleep.
    uint64_t soundTime{1};
    GetEmuTime emulationTime{};
    Microwire64x16 configuration{};
    AudioQueue *queue{};
    PxaPwm *pwm{};
    PxaPwrClk *pwrClk{};
    bool restoringReset{};
    bool jogHeld[2]{};
    ArmMem *mem{};
    PxaGpio *gpio{};
    PxaSsp *ssp{};
    PxaI2c *i2c{};
    Ad7873 *touch{};
    AK4534 *codec{};
    An32502A *pmic{};
    TG50uc *uc{};
    MemoryStickController *ms{};
    std::unique_ptr<ClieNxCamera> camera{};
    MemoryBuffer sramBuffer{};
    ArmRam *sram{};
};

static void tg50ConfigurationOutput(Tg50Board *b) {
    if (b->nx) return;
    const auto output = b->configuration.DataOut();
    // The undriven board input keeps its existing low idle level.
    pxaGpioSetState(b->gpio, 5, output.driven && output.high);
}
static void tg50ConfigurationPins(void *context) {
    auto *b = static_cast<Tg50Board *>(context);
    const auto select = pxaGpioGetState(b->gpio, 4);
    const auto clock = pxaGpioGetState(b->gpio, 12);
    const auto data = pxaGpioGetState(b->gpio, 5);
    b->configuration.Pins(select == PxaGpioStateHigh, clock == PxaGpioStateHigh,
                          data == PxaGpioStateLow || data == PxaGpioStateHigh,
                          data == PxaGpioStateHigh);
    tg50ConfigurationOutput(b);
}
template <typename H> static void tg50ConfigurationFields(H &h, Microwire64x16::State &s) {
    h.DoBuffer16(s.words.data(), s.words.size());
    h.Do32(s.selected).Do32(s.clock).Do32(s.enabled).Do32(s.phase)
        .Do32(s.commandBits).Do32(s.commandValue).Do32(s.address).Do32(s.readBit)
        .Do32(s.dataBits).Do32(s.data).Do32(s.queued).Do32(s.polling)
        .Do32(s.pending).Do32(s.pendingAddress).Do32(s.pendingValue).Do64(s.remainingNs);
}

static constexpr uint64_t soundClockHz = 1000000000;

static void tg50SoundAccess(void* context, uint32_t offset, bool write, uint32_t& value) {
    auto* board = static_cast<Tg50Board*>(context);
    auto& sound = board->enhancedAudio;
    if (offset == 0x200) {
        if (write) sound.SelectRegister(uint8_t(value));
    } else if (write) {
        sound.Write(board->soundTime, soundClockHz, uint8_t(value));
    } else {
        value = sound.Read(board->soundTime, soundClockHz);
    }
}

static void tg50AudioRegisters(void *context) {
    auto *b = static_cast<Tg50Board *>(context);
    const auto pwm = pxaPwmRegisters(b->pwm);
    b->audio.WritePwm({pwm.control, pwm.duty, pwm.period});
    b->audio.Clock(pxaPwrClkClockMask(b->pwrClk) & 1);
}
static void tg50AudioBoundary(void *context) {
    auto *b = static_cast<Tg50Board *>(context);
    b->audio.CodecBoundary();
    // Already committed mixed output remains ordered across codec controls.
}
static void tg50AudioDac(void *context, uint32_t frame) {
    auto *b = static_cast<Tg50Board *>(context);
    if (!b->audio.PushDac(frame)) ERR("TG50 DAC mixer overflow");
}
void tg50BoardAudioAdvance(Tg50Board *b, uint64_t ns) {
    b->configuration.Advance(ns);
    tg50ConfigurationOutput(b);
    b->audio.SetMuxOutput(!pxaGpioIsInput(b->gpio, 16) &&
                          pxaGpioAlternateFunction(b->gpio, 16) == 2);
    b->soundTime += ns;
    b->enhancedAudio.Advance(b->soundTime, soundClockHz);
    b->audio.Advance(ns, [b](uint32_t frame) { if (b->queue) audioQueuePush(b->queue, frame); },
                     b->enhancedAudio.MixedSample());
}

template <typename H> static void tg50AudioFields(H &h, Tg50Audio::State &s) {
    h.Do32(s.programmed.control).Do32(s.programmed.duty).Do32(s.programmed.period)
        .Do32(s.active.control).Do32(s.active.duty).Do32(s.active.period)
        .Do64(s.pwmPhase).Do64(s.hostPhase)
        .Do32(s.clock).Do32(s.running).Do32(s.stopping).Do32(s.dacCount);
    for (auto &frame : s.dac) h.Do32(frame);
}

static std::array<uint32_t, 64> tg50KeyMap(DeviceType5 type) {
    const bool nx = deviceTypeIsClieNx5(type);
    std::array<uint32_t, 64> keys{};
    const KeyId hard[16] = {
        keyIdPower, keyIdHard1, keyIdHard2, keyInvalid,
        keyIdHard3, keyInvalid, keyIdHard4, keyIdVoice,
        keyIdUp, keyIdDown, keyIdHome, keyIdBack,
        keyInvalid, keyIdJogPress, keyIdGraffiti, keyInvalid,
    };
    for (unsigned i = 0; i < 16; ++i) keys[i] = hard[i];
    if (nx) {
        keys[3] = keyIdVoice;
        keys[7] = keyIdCapture;
        keys[10] = keys[14] = keyInvalid;
        // Half and full press of the NZ90's shutter.
        if (type == deviceTypeClieNZ90) keys[15] = keyIdCapture;
    }
    // The UI's first column contains modifiers, the UC's first sense bit contains letters.
    for (unsigned row = 2; row < 8; ++row)
        for (unsigned sense = 0; sense < 7; ++sense) {
            const int column = sense == 0 ? 1 : sense == 1 ? 0 : sense;
            keys[row * 8 + sense] = nx ? nxMatrixKey(row, column) : tg50Key(row, column);
        }
    return keys;
}

Tg50Board *tg50BoardSetup(SocPeriphs *sp, Keypad *kp,Reschedule reschedule,GetEmuTime time,DeviceType5 type) {
    auto *board = new Tg50Board{};
    const bool nx = deviceTypeIsClieNx5(type);
    board->type = type;
    board->nx = nx;
    board->holdHigh = nx && !deviceTypeIsClieNx73Board5(type);
    board->emulationTime = time;
    board->mem = sp->mem;
    board->gpio = sp->gpio;
    board->pwm = sp->pwm0;
    board->pwrClk = sp->pwrClk;
    board->ssp = sp->ssp;
    board->i2c = sp->i2c;
    board->touch = ad7873Init(board->ssp, board->gpio, 9);
    tg50BoardSetConnectorEmpty(board);
    board->codec = ak4534Init(board->i2c, sp->i2s, board->gpio);
    ak4534SetOutput(board->codec, board, tg50AudioDac, tg50AudioBoundary);
    pxaPwmSetObserver(board->pwm, board, tg50AudioRegisters);
    pxaPwrClkSetClockObserver(board->pwrClk, board, tg50AudioRegisters);
    board->pmic = an32502aInit(board->i2c);
    const auto keys = tg50KeyMap(type);
    board->uc = tg50ucInit(board->mem, board->gpio, 14, keys.data(), 13);
    if (nx) {
        tg50ucGpioSetInState(board->uc, 0, nxHoldPin, !board->holdHigh);
        // Low on the NX80V is its camera turned away from the user.
        tg50ucGpioSetInState(board->uc, 0, 1, type != deviceTypeClieNX80V);
        tg50BoardSetLid(board, false, false);
        if (!memRegionAdd(board->mem, nxCfBase, nxCfSize, NxCfController::Access, &board->cf))
            ERR("cannot map the NX CF controller");
        if (!deviceTypeIsClieNx70Rom5(type)) tg50ucEnableTabletKeys(board->uc);
    }
    if (type == deviceTypeClieNZ90) {
        tg50ucEnableChargerRegisters(board->uc, time);
        if (!memRegionAdd(board->mem, isp1362Base, isp1362Size, Isp1362Registers::Access, &board->usbChip))
            ERR("cannot map the NZ90 USB chip");
    }
    tg50ucSetSoundAccess(board->uc, tg50SoundAccess, board);
    board->enhancedAudio.onInterrupt = [board](bool asserted, bool restoring) {
        // The MA-2 drives UC A8 low. The UC forwards port A and B interrupts to GPIO13.
        if (restoring) tg50ucRestoreSoundIrq(board->uc, !asserted);
        else tg50ucGpioSetInState(board->uc, 0, 8, !asserted);
    };
    tg50ucRestoreSoundIrq(board->uc, true);
    board->ms = msCtrlrInit(board->mem, tg50MsBase,board->gpio,sp->dma,reschedule);
    if (deviceTypeIsClieNxCamera5(type)) {
        board->camera = std::make_unique<ClieNxCamera>(board->i2c, sp->dma, board->uc, tg50MsBase, time, reschedule,
                                                         type == deviceTypeClieNX80V);
        msCtrlrSetCamera(board->ms, board->camera.get());
    } else if (nx) {
        msCtrlrSetIdleCamera(board->ms);
    }
    // MemoryBuffer owns whole pages, only the physical 1 KiB is mapped and saved.
    if (!memoryBufferAllocate(&board->sramBuffer, MEMORY_BUFFER_GRANULARITY))
        ERR("cannot allocate TG50 SRAM");
    board->sram = ramInit(board->mem, sp->soc, tg50SramBase, tg50SramSize,
                         &board->sramBuffer, false);
    ramSetNoFramebuffer(board->sram);
    if (!nx) pxaGpioSetPeripheralObserver(board->gpio, tg50ConfigurationPins, board);
    tg50BoardReset(board, true);
    sp->nand = nullptr;
    sp->btUart = sp->uarts[3];
    board->radio = new CsrBcspRadio(time,board->uc,sp->btUart);
    sp->dbgUart = sp->uarts[0];
    return board;
}

void tg50BoardReset(Tg50Board *board, bool clearSram) {
    if(board->radio)board->radio->Reset();
    board->configuration.ResetPins();
    tg50ConfigurationOutput(board);
    ad7873Reset(board->touch);
    ad7873setVbatt(board->touch, 4200);
    ak4534Reset(board->codec);
    board->audio.Reset();
    tg50AudioRegisters(board);
    an32502aReset(board->pmic);
    if (board->camera) board->camera->Reset();
    msCtrlrReset(board->ms);
    tg50ucReset(board->uc);
    board->soundTime = 1;
    board->enhancedAudio.Reset(board->soundTime);
    board->jogHeld[0] = board->jogHeld[1] = false;
    pxaGpioSetState(board->gpio, 21, true);
    pxaGpioSetState(board->gpio, 22, true);
    for (unsigned pin : {0u, 1u, 3u, 7u, 10u, 13u}) pxaGpioSetState(board->gpio, pin, true);
    if (board->nx) {
        board->cf = {};
        pxaGpioSetState(board->gpio, nxCfIrqPin, true);
    }
    if (board->type == deviceTypeClieNZ90) {
        board->usbChip = {};
        for (unsigned pin : isp1362IrqPins) pxaGpioSetState(board->gpio, pin, true);
    }
    msCtrlrRefresh(board->ms);
    if (clearSram) {
        memset(board->sramBuffer.buffer, 0, tg50SramSize);
        memoryBufferMarkRangeDirty(&board->sramBuffer, 0, tg50SramSize);
    }
}

void tg50BoardTouch(Tg50Board *board, int x, int y) {
    const bool down = x >= 0 && y >= 0;
    // The digitiser turns round with the NX's screen.
    if (down && tg50BoardScreenTurned(board)) { x = 319 - x; y = 479 - y; }
    // Keeps all 480 lines of the NX's taller digitiser in the converter's range.
    const int rawY = board->nx ? 3800 - 7 * y : 3200 - 10 * y;
    ad7873PenInput(board->touch, down ? 3200 - 10 * x : -1, down ? rawY : -1);
    ad7873Periodic(board->touch);
}
void tg50BoardKey(Tg50Board *board, uint32_t key, bool down) {
    if (key == keyIdHold) {
        tg50ucGpioSetInState(board->uc, 0, nxHoldPin, down == board->holdHigh);
        return;
    }
    if (board->nx && (key == keyIdRedwoodSwivel || key == keyIdLid)) {
        const bool closed = tg50BoardLidClosed(board), turned = tg50BoardScreenTurned(board);
        if (down) tg50BoardSetLid(board, closed != (key == keyIdLid), turned != (key == keyIdRedwoodSwivel));
        return;
    }
    if (key == keyIdJogUp || key == keyIdJogDown) {
        const unsigned direction = key == keyIdJogDown;
        const bool wasHeld = board->jogHeld[direction];
        board->jogHeld[direction] = down;
        if (down && !wasHeld) {
            pxaGpioSetState(board->gpio, 22, !direction);
            pxaGpioSetState(board->gpio, 21, true);
            pxaGpioSetState(board->gpio, 21, false);
        } else if (!down && !board->jogHeld[!direction]) {
            pxaGpioSetState(board->gpio, 21, true);
        }
        return;
    }
    tg50ucSetKeyPressed(board->uc, key, down);
}
bool tg50BoardHoldSwitchOn(const Tg50Board *board) {
    return tg50ucGpioInState(board->uc, 0, nxHoldPin) == board->holdHigh;
}
void tg50BoardSetLid(Tg50Board *board, bool closed, bool turned) {
    if (!board->nx) return;
    tg50ucGpioSetInState(board->uc, 0, nxLidPin, !closed);
    tg50ucGpioSetInState(board->uc, 0, nxTurnedPin, !turned);
}
bool tg50BoardLidClosed(const Tg50Board *board) {
    return board->nx && !tg50ucGpioInState(board->uc, 0, nxLidPin);
}
bool tg50BoardScreenTurned(const Tg50Board *board) {
    return board->nx && !tg50ucGpioInState(board->uc, 0, nxTurnedPin);
}
bool tg50BoardPanelReversed(const Tg50Board *board) {
    return board->nx && tg50ucGpioIsOutput(board->uc, 0, nxPanelReversePin) &&
           tg50ucGpioState(board->uc, 0, nxPanelReversePin);
}
bool tg50BoardPanelEnabled(const Tg50Board *board) {
    return tg50ucGpioState(board->uc, 1, 9);
}
void tg50BoardPeriodic(Tg50Board *board) { ad7873Periodic(board->touch);if(board->camera)board->camera->Periodic();msCtrlrPeriodic(board->ms); }
bool tg50BoardTaskRequired(Tg50Board* b){return msCtrlrTaskRequired(b->ms) || (b->camera && b->camera->TaskRequired()) || b->configuration.Save().remainingNs;}
std::function<void()> tg50BoardCaptureInput(Tg50Board *board) {
    auto touch = ad7873CaptureInput(board->touch);
    auto keys = tg50ucCaptureInput(board->uc);
    auto radio = board->radio->CaptureInput();
    const bool up = board->jogHeld[0], down = board->jogHeld[1];
    return [board, touch, keys, radio, up, down] {
        touch(); keys();radio();
        board->jogHeld[0] = up;
        board->jogHeld[1] = down;
    };
}

template <typename T> void tg50BoardSave(Tg50Board *board, T &savestate) {
    auto *chunk = savestate.GetChunk(tg50BoardChunk, 0);
    if (!chunk) ERR("cannot allocate TG50 board state");
    SaveChunkHelper h(*chunk);
    h.Do32(tg50PhysicalRamSize(board->type)).Do32(tg50RamBackingSize(board->type)).Do32(tg50SramSize)
        .DoBuffer(board->sramBuffer.buffer, tg50SramSize);
    if (board->nx) h.DoBuffer(board->cf.regs.data(), board->cf.regs.size());
    if (board->type == deviceTypeClieNZ90) board->usbChip.State(h);
    if (board->camera) board->camera->State(h);
    tg50ucSave(board->uc, savestate);
    ad7873Save(board->touch, savestate);
    ak4534Save(board->codec, savestate);
    an32502aSave(board->pmic, savestate);
    msCtrlrSave(board->ms, savestate);
    auto *audioChunk = savestate.GetChunk(ChunkType::sonyTg50Audio, 0);
    if (!audioChunk) ERR("cannot allocate TG50 mixer state");
    SaveChunkHelper audioHelper(*audioChunk);
    auto audioState = board->audio.GetState();
    tg50AudioFields(audioHelper, audioState);
    auto* soundChunk = savestate.GetChunk(ChunkType::sonyTg50Ma2, 0);
    if (!soundChunk) ERR("cannot allocate TG50 enhanced sound state");
    soundChunk->Put64(board->soundTime);
    board->enhancedAudio.Save(*soundChunk);
    auto *configurationChunk = savestate.GetChunk(ChunkType::sonyTg50Configuration, 0);
    if (!configurationChunk) ERR("cannot allocate TG50 serial configuration state");
    SaveChunkHelper configurationHelper(*configurationChunk);
    auto configurationState = board->configuration.Save();
    tg50ConfigurationFields(configurationHelper, configurationState);
    auto* radioChunk=savestate.GetChunk(ChunkType::sonyTg50Bluetooth,0);
    if(!radioChunk)ERR("cannot allocate TG50 Bluetooth state");
    SaveChunkHelper radioHelper(*radioChunk);auto radioState=board->radio->Save();
    radioHelper.Do32(radioState.size()).DoBuffer(radioState.data(),radioState.size());
}

template <typename T> bool tg50BoardLoad(Tg50Board *board, T &loader, bool preserveInput) {
    auto *chunk = loader.GetChunkOrFail(tg50BoardChunk, 0, "TG50 board");
    if (!chunk) return false;
    uint32_t physical{}, backing{}, sramSize{};
    std::array<uint8_t, tg50SramSize> sram{};
    NxCfController cf;
    LoadChunkHelper h(*chunk);
    h.Do32(physical).Do32(backing).Do32(sramSize).DoBuffer(sram.data(), sram.size());
    if (board->nx) h.DoBuffer(cf.regs.data(), cf.regs.size());
    Isp1362Registers usbChip;
    if (board->type == deviceTypeClieNZ90) usbChip.State(h);
    if (board->camera) {
        board->camera->State(h);
        if (board->restoringReset) {
            board->camera->Reset();
        } else if (!board->camera->Valid()) {
            loader.NotifyError();
            return false;
        }
    }
    if (chunk->HasError() || physical != tg50PhysicalRamSize(board->type) ||
        backing != tg50RamBackingSize(board->type) || sramSize != tg50SramSize) {
        loader.NotifyError();
        return false;
    }
    Microwire64x16 configuration;
    const bool hasConfiguration = loader.GetChunk(ChunkType::sonyTg50Configuration) != nullptr;
    if (!board->restoringReset && hasConfiguration) {
        auto *configurationChunk = loader.GetChunkOrFail(ChunkType::sonyTg50Configuration, 0,
                                                       "TG50 serial configuration");
        if (!configurationChunk) return false;
        auto candidate = configuration.Save();
        LoadChunkHelper configurationHelper(*configurationChunk);
        tg50ConfigurationFields(configurationHelper, candidate);
        if (!configurationChunk->IsAtEnd() || !configuration.Load(candidate) || (!board->nx && (
            bool(candidate.selected) != (pxaGpioGetState(board->gpio, 4) == PxaGpioStateHigh) ||
            bool(candidate.clock) != (pxaGpioGetState(board->gpio, 12) == PxaGpioStateHigh)))) {
            loader.NotifyError(); return false;
        }
    }
    if (!tg50ucLoad(board->uc, loader, preserveInput) ||
        !ad7873Load(board->touch, loader, preserveInput ? Ad7873LoadInput::keepCurrent : Ad7873LoadInput::release) ||
        !ak4534Load(board->codec, loader, preserveInput) ||
        !an32502aLoad(board->pmic, loader, preserveInput) ||
        !(board->restoringReset ? (msCtrlrReset(board->ms),true) : msCtrlrLoad(board->ms, loader, preserveInput))) return false;
    // Older sessions saved 0 V for the empty connector; 0 V is no accessory Frond plugs in.
    if (tg50BoardAccessoryAuxCode(board) == 0) tg50BoardSetConnectorEmpty(board);
    csr::BcspTransport::Bytes radioState;
    if(loader.GetChunk(ChunkType::sonyTg50Bluetooth)){
        auto* radioChunk=loader.GetChunkOrFail(ChunkType::sonyTg50Bluetooth,0,"TG50 Bluetooth");
        if(!radioChunk)return false;
        uint32_t size=0;LoadChunkHelper radioHelper(*radioChunk);radioHelper.Do32(size);
        if(size>8196){loader.NotifyError();return false;}
        radioState.resize(size);radioHelper.DoBuffer(radioState.data(),size);
        if(radioChunk->HasError() || !radioChunk->IsAtEnd()){loader.NotifyError();return false;}
    }
    if(!board->radio->Load(radioState)){loader.NotifyError();return false;}
    if (!board->restoringReset) {
        memcpy(board->sramBuffer.buffer, sram.data(), sram.size());
        memoryBufferMarkRangeDirty(&board->sramBuffer, 0, tg50SramSize);
    }
    Tg50Audio::State audioState{};
    if (loader.GetChunk(ChunkType::sonyTg50Audio)) {
        auto *audioChunk = loader.GetChunkOrFail(ChunkType::sonyTg50Audio, 0, "TG50 mixer");
        if (!audioChunk) return false;
        LoadChunkHelper audioHelper(*audioChunk);
        tg50AudioFields(audioHelper, audioState);
        const auto pwm = pxaPwmRegisters(board->pwm);
        if (audioChunk->HasError() || !Tg50Audio::Valid(audioState) ||
            bool(audioState.clock) != bool(pxaPwrClkClockMask(board->pwrClk) & 1) ||
            audioState.programmed.control != (pwm.control & 0x7f) ||
            audioState.programmed.duty != (pwm.duty & 0x7ff) ||
            audioState.programmed.period != (pwm.period & 0x3ff)) {
            loader.NotifyError(); return false;
        }
        board->audio.Load(audioState);
    } else {
        // Older TG50 sessions start an empty host timeline from the saved PWM registers.
        board->audio.Reset();
        tg50AudioRegisters(board);
    }
    if (!board->restoringReset && loader.HasChunk(ChunkType::sonyTg50Ma2)) {
        auto* soundChunk = loader.GetChunkOrFail(ChunkType::sonyTg50Ma2, 0, "TG50 enhanced sound");
        if (!soundChunk) return false;
        const auto time = soundChunk->Get64();
        const auto now = board->emulationTime.getTimeF(board->emulationTime.userdata);
        if (!time || time - 1 > now || time > UINT64_MAX - soundClockHz ||
            !board->enhancedAudio.Load(*soundChunk, time)) {
            loader.NotifyError();
            return false;
        }
        board->soundTime = time;
    } else {
        board->soundTime = 1;
        board->enhancedAudio.Reset(board->soundTime, true);
    }
    if (board->queue) audioQueueClear(board->queue);
    if (!preserveInput) board->jogHeld[0] = board->jogHeld[1] = false;
    if (board->restoringReset) board->configuration.ResetPins();
    else board->configuration = configuration;
    if (!board->restoringReset) { board->cf = cf; board->usbChip = usbChip; }
    if (!board->nx && !board->restoringReset && !hasConfiguration) tg50ConfigurationPins(board);
    else tg50ConfigurationOutput(board);
    // GPIO and interrupt-controller state must be loaded before these outputs.
    tg50ucRefreshIrq(board->uc);
    if (board->camera) board->camera->Resume();
    msCtrlrRefresh(board->ms);
    ad7873Periodic(board->touch);
    return true;
}

void tg50BoardDestroy(Tg50Board *board) {
    if (!board) return;
    delete board->radio;board->radio=nullptr;
    // The SoC is stopped; removing each callback prevents a stale context in the retained buses.
    if (!pxaSspRemoveClient(board->ssp, board->touch) ||
        !pxaI2cDeviceRemove(board->i2c, board->codec) ||
        !pxaI2cDeviceRemove(board->i2c, board->pmic) ||
        !memRegionRemove(board->mem, tg50UcBase, tg50UcSize, board->uc) ||
        !memRegionRemove(board->mem, tg50MsBase, tg50MsSize, board->ms) ||
        !memRegionRemove(board->mem, tg50SramBase, tg50SramSize, board->sram) ||
        (board->nx && !memRegionRemove(board->mem, nxCfBase, nxCfSize, &board->cf)) ||
        (board->type == deviceTypeClieNZ90 && !memRegionRemove(board->mem, isp1362Base, isp1362Size, &board->usbChip)))
        ERR("cannot detach TG50 bus callbacks");
    pxaGpioSetPeripheralObserver(board->gpio, nullptr, nullptr);
    pxaPwmSetObserver(board->pwm, nullptr, nullptr);
    pxaPwrClkSetClockObserver(board->pwrClk, nullptr, nullptr);
    board->camera.reset();
    ad7873Destroy(board->touch);
    ak4534Destroy(board->codec);
    an32502aDestroy(board->pmic);
    tg50ucDestroy(board->uc);
    msCtrlrDestroy(board->ms);
    free(board->sram);
    memoryBufferRelease(&board->sramBuffer);
    delete board;
}

template void tg50BoardSave<Savestate<ChunkType>>(Tg50Board *, Savestate<ChunkType> &);
template void tg50BoardSave<SavestateProbe<ChunkType>>(Tg50Board *, SavestateProbe<ChunkType> &);
template bool tg50BoardLoad<SavestateLoader<ChunkType>>(Tg50Board *, SavestateLoader<ChunkType> &, bool);

void tg50BoardBeginReset(Tg50Board *board) { board->restoringReset = true; }
void tg50BoardEndReset(Tg50Board *board) { board->restoringReset = false; }

void tg50BoardSetAudioQueue(Tg50Board *board, AudioQueue *queue) {
    if (board->queue == queue) return;
    if (board->queue) audioQueueClear(board->queue);
    board->queue = queue;
    if (queue) audioQueueClear(queue);
}

void tg50BoardAudioSleepReset(Tg50Board *board) {
    // The external codec keeps its registers; the reset PXA domains discard the old stream.
    ak4534ResetOutput(board->codec);
    board->audio.Reset();
    tg50AudioRegisters(board);
}

bool tg50BoardIrPowerEnabled(Tg50Board *board) {
    return !board->nx && tg50ucGpioIsOutput(board->uc, 0, 10) && tg50ucGpioState(board->uc, 0, 10) &&
           pxaGpioGetState(board->gpio, 27) == PxaGpioStateLow;
}
void tg50BoardSetTransportObserver(Tg50Board *board, void (*observer)(void *), void *context) {
    const uint16_t masks[4] = {0x0441, 0x0018, 0, 0};
    tg50ucSetOutputObserver(board->uc, masks, observer, context);
}

void tg50BoardSetUsbCable(Tg50Board *board, bool connected) {
    // AD7873 AUX, 2.5 V reference: 2000 mV gives code3276 in the USB accessory band.
    if (connected) ad7873setVaux(board->touch, 2000);
    else tg50BoardSetConnectorEmpty(board);
}
void tg50BoardSetAccessoryAux(Tg50Board *board, uint16_t mV) { ad7873setVaux(board->touch, mV); }
// Nothing plugged in: AUX reads full scale, which SonySys takes as no accessory (code >> 4 at
// 0xF3 or more). 0 V would be its serial-ID accessory class 0x200.
void tg50BoardSetConnectorEmpty(Tg50Board *board) { ad7873setVaux(board->touch, 2500); }
void tg50BoardSetBattery(Tg50Board *board, uint16_t count, unsigned percent) {
    ad7873setVbattCount(board->touch, count);
    tg50ucSetGaugeBattery(board->uc, percent, count * 4200u / 1720u);
}
void tg50BoardSetCharging(Tg50Board *board, bool externalPower, bool charging) {
    tg50ucGpioSetInState(board->uc, 0, 13, !charging);
    tg50ucGpioSetInState(board->uc, 0, 14, !externalPower);
    tg50ucSetGaugeCharging(board->uc, externalPower, charging);
}
uint16_t tg50BoardAccessoryAuxCode(Tg50Board *board) { return ad7873getVaux(board->touch); }
bool tg50BoardUsbCableAttached(Tg50Board *board) {
    const auto code = ad7873getVaux(board->touch);
    return code >= 3152 && code <= 3535;
}
bool tg50BoardUsbListening(Tg50Board *board) {
    return tg50ucGpioIsOutput(board->uc, 1, 3) && !tg50ucGpioState(board->uc, 1, 3) &&
           tg50ucGpioIsOutput(board->uc, 1, 4) && tg50ucGpioState(board->uc, 1, 4);
}

MemoryStickController* tg50BoardMemoryStick(Tg50Board* b){return b->ms;}

void tg50BoardSetInputSource(Tg50Board *b, const AudioInputSource *s) { ak4534SetInputSource(b->codec, s); }
void tg50BoardFenceInput(Tg50Board *b, bool fence) {
    ak4534FenceInput(b->codec, fence);
    if (b->camera) b->camera->FenceSource(fence);
}
void tg50BoardDisarmInput(Tg50Board *b) {
    ak4534DisarmInput(b->codec);
    if (b->camera) b->camera->DisarmSource();
}

bool tg50BoardHasCamera(const Tg50Board *b) { return b->camera != nullptr; }
void tg50BoardSetCameraSource(Tg50Board *b, const CameraSource *s) { if (b->camera) b->camera->SetSource(s); }
void tg50BoardCameraSleepReset(Tg50Board *b) { if (b->camera) b->camera->SleepReset(); }

AudioInputDemand tg50BoardInputDemand(Tg50Board *b) { return ak4534InputDemand(b->codec); }

CsrBcspRadio* tg50BoardBluetooth(Tg50Board* board){return board?board->radio:nullptr;}
