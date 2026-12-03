#include "CPU.h"
#include "audio_input.h"
#include "audio_queue.h"
#include "camera_input.h"
#include "nand.h"
#include "pxa_UART.h"
#include "sdcard.h"
#include "soc_PXA.h"
#include "timeutil.h"
#include "treo650_board.h"

#include <array>
#include <cassert>

namespace {
constexpr uint32_t keypad = 0x41500000;
constexpr uint32_t gplr0 = 0x40e00000;
constexpr uint32_t gplr1 = 0x40e00004;
constexpr uint32_t gplr3 = 0x40e00100;
constexpr uint32_t sdDetect = 1u << 17;
constexpr uint32_t sdProtect = 1u << 22;
constexpr uint32_t matrixConfig = (7u << 26) | (6u << 23) | (1u << 12);

uint32_t Read(ArmMem* mem, uint32_t address) {
    uint32_t value{};
    assert(memAccess(mem, address, sizeof(value), false, &value));
    return value;
}

void Write(ArmMem* mem, uint32_t address, uint32_t value) {
    assert(memAccess(mem, address, sizeof(value), true, &value));
}

void Write8(ArmMem* mem, uint32_t address, uint8_t value) {
    assert(memAccess(mem, address, sizeof(value), true, &value));
}

uint8_t Read8(ArmMem* mem, uint32_t address) {
    uint8_t value{};
    assert(memAccess(mem, address, sizeof(value), false, &value));
    return value;
}

uint16_t BatteryWord(ArmMem* mem, unsigned address) {
    constexpr uint32_t wire = 0x080000b2;
    Write8(mem, wire - 2, 1);
    for (auto byte : {0xcc, 0x69, int(address)}) Write8(mem, wire, byte);
    Write8(mem, wire, 0xff);
    const auto high = Read8(mem, wire);
    Write8(mem, wire, 0xff);
    return uint16_t(high) << 8 | Read8(mem, wire);
}

void TestCamera(SocPXA& soc, ArmMem* mem, uint64_t hz) {
    constexpr uint32_t gpio = 0x40e00000, cameraPins = 3u << 18;
    constexpr uint32_t data = 0x40301688, control = 0x40301690, status = 0x40301698;
    constexpr uint32_t qci = 0x50000000;

    const auto tx = [&](uint8_t byte, uint32_t flags) {
        Write(mem, data, byte);
        Write(mem, control, 0x48 | flags);
        const auto ready = Read(mem, status);
        Write(mem, status, 0x40);
        return !(ready & 2);
    };
    const auto select = [&](uint16_t bank) {
        assert(tx(0x90, 1) && tx(1, 0) && tx(bank >> 8, 0) && tx(bank, 2));
    };
    const auto read = [&](uint8_t reg) {
        assert(tx(0x90, 1) && tx(reg, 2));
        assert(tx(0x91, 1));
        Write(mem, control, 0x48);
        const auto high = Read(mem, data);
        Write(mem, status, 0x80);
        Write(mem, control, 0x4e);
        const auto low = Read(mem, data);
        Write(mem, status, 0x80);
        return high << 8 | low;
    };

    Write(mem, gpio + 0x14, Read(mem, gpio + 0x14) | cameraPins);
    Write(mem, gpio + 0x2c, cameraPins);
    assert(!tx(0x90, 1));
    Write(mem, control, 0x50);
    Write(mem, gpio + 0x20, 1u << 18);
    select(4);
    assert(read(0x36) == 0x823a);
    assert(read(0x04) == 0x0287);
    select(1);
    assert(read(0x08) == 0xc800);

    unsigned frames = 0;
    const CameraSource source{&frames,
        [](void* ctx, uint32_t width, uint32_t height, uint64_t, uint8_t* rgb) {
            assert(width == 2 && height == 2);
            ++*static_cast<unsigned*>(ctx);
            for (unsigned i = 0; i < width * height; ++i) {
                rgb[i * 3] = 255;
                rgb[i * 3 + 1] = rgb[i * 3 + 2] = 0;
            }
            return true;
        }};
    soc.SetCameraSource(&source);
    Write(mem, qci + 0x18, 0x9);
    Write(mem, qci + 0x10, 0x880001);
    Write(mem, qci + 4, (1u << 15) | 0x12);
    Write(mem, qci + 0xc, 1);
    Write(mem, qci, 0x100003ff);
    soc.Run(hz / 20, hz);
    assert(frames > 0 && (Read(mem, qci + 0x14) & 0x18) == 0x18);
    assert(Read(mem, qci + 0x28) == 0x4cff4c55);  // UYVY red.
    Write(mem, qci, 0x3ff);
    soc.SetCameraSource(nullptr);
    Write(mem, gpio + 0x20, 1u << 19);
    assert(!tx(0x90, 1));
    Write(mem, control, 0x50);
}

void TestConnections(SocPXA& soc, ArmMem* mem) {
    constexpr uint32_t uart = 0x08000000;
    constexpr uint32_t bluetoothIrq = 1u << 21;
    assert(soc.GetSerialUart() && soc.GetSerialUart() == soc.GetIrUart());
    assert(soc.GetSerialRoute().context);
    Write(mem, PXA_STUART_BASE + 0x0c, 0x80);
    Write(mem, PXA_STUART_BASE, 0x60);
    Write(mem, PXA_STUART_BASE + 0x0c, 3);
    Write(mem, PXA_STUART_BASE + 0x04, 0x40);
    assert(soc.SerialEnabled() && pxaUartHostReceiveReady(soc.GetSerialUart()));
    constexpr unsigned payloadSize = 66;
    unsigned nextByte = 0;
    const SerialHostHooks serial{&nextByte,
        [](void* context) -> uint_fast16_t {
            auto& next = *static_cast<unsigned*>(context);
            return next < payloadSize ? next++ : UART_CHAR_NONE;
        },
        [](uint_fast16_t, void*) {},
        [](void* context) { return *static_cast<unsigned*>(context) < payloadSize; },
        [](void*) {}, [](void*) {}};
    assert(soc.SetSerialHostHooks(&serial));
    Write(mem, PXA_STUART_BASE + 0x08, 1);
    for (unsigned i = 0; i < payloadSize; ++i) pxaUartProcess(soc.GetSerialUart());
    assert(nextByte == 64);
    for (unsigned i = 0; i < payloadSize; ++i) {
        assert(Read(mem, PXA_STUART_BASE) == i);
        pxaUartProcess(soc.GetSerialUart());
    }
    assert(nextByte == payloadSize);
    assert(soc.SetSerialHostHooks(nullptr));
    Write(mem, PXA_STUART_BASE + 0x08, 0);
    Write(mem, PXA_STUART_BASE + 0x20, 3);
    assert(!soc.SerialEnabled());
    Write(mem, PXA_STUART_BASE + 0x20, 0);
    Write(mem, PXA_STUART_BASE + 0x04, 0);
    assert(soc.GetUsbController() && !soc.UsbTestCableAttached());
    assert(soc.SetUsbTestCable(true) && soc.UsbTestCableAttached());
    assert((Read8(mem, uart + 0x36) & 4) && (Read8(mem, uart + 0x30) & 4));
    assert(Read8(mem, uart + 0xd2) == 1 && (Read(mem, gplr0) & (1u << 15)));
    Write8(mem, uart + 0x30, 0);
    assert(!Read8(mem, uart + 0xd2) && !(Read(mem, gplr0) & (1u << 15)));
    assert(soc.SetUsbTestCable(false) && !soc.UsbTestCableAttached());
    assert(!(Read8(mem, uart + 0x36) & 4) && (Read8(mem, uart + 0x30) & 4));
    Write8(mem, uart + 0x30, 0);
    assert(soc.PressHotSync());

    Write8(mem, uart + 0x12, 0x20);
    Write8(mem, uart + 6, 0xbf);
    Write8(mem, uart + 4, 0x10);
    assert(Read8(mem, uart + 4) == 0x10);
    Write8(mem, uart + 6, 0x80);
    Write8(mem, uart, 8);
    Write8(mem, uart + 6, 3);
    Write8(mem, uart + 4, 0x43);
    assert(Read8(mem, uart + 12) & 0x10);
    assert(Read8(mem, uart + 4) == 0xc1);
    Write8(mem, uart + 2, 2);
    assert(!(Read(mem, gplr0) & bluetoothIrq));
    soc.TreoBoard()->TickBluetooth();
    soc.TreoBoard()->TickBluetooth();
    assert(Read(mem, gplr0) & bluetoothIrq);
    assert(Read8(mem, uart + 4) == 0xc2);
    assert(!(Read(mem, gplr0) & bluetoothIrq));
    Write8(mem, uart, 0x01);
    assert(Read8(mem, uart + 4) == 0xc1);
    soc.TreoBoard()->TickBluetooth();
    soc.TreoBoard()->TickBluetooth();
    assert(Read8(mem, uart + 4) == 0xc2);
    Write8(mem, uart + 2, 0);
    Write8(mem, uart + 0x12, 0);
}

void TestBattery(SocPXA& soc, ArmMem* mem) {
    constexpr uint32_t chargerEnable = 1u << 27, wireControl = 0x080000b0;
    Write8(mem, wireControl, 1);
    assert(Read8(mem, wireControl + 4) == 0x1d);
    Write8(mem, wireControl, 0);
    assert(Read8(mem, wireControl + 4) == 0x1c);
    assert(!(Read(mem, gplr0) & 1));
    assert(BatteryWord(mem, 0x10) == 7000 && BatteryWord(mem, 0x0e) == 0);
    assert(soc.SetBattery({BatteryPower::Mode::level, 20, false}));
    assert(Read(mem, gplr0) & 1);
    assert(BatteryWord(mem, 0x10) == 1400 && int16_t(BatteryWord(mem, 0x0e)) == -1280);
    const auto lowVoltage = BatteryWord(mem, 0x0c);

    assert(soc.SetBattery({BatteryPower::Mode::host, 57, true}));
    assert(!(Read(mem, gplr0) & 1));
    assert(BatteryWord(mem, 0x10) == 3990 && BatteryWord(mem, 0x0c) > lowVoltage);
    assert(BatteryWord(mem, 0x0e) == 0);
    Write(mem, gplr0 + 0xc, chargerEnable);
    assert(BatteryWord(mem, 0x0e) == 3840);
    Write(mem, gplr0 + 0x18, chargerEnable);
    assert(BatteryWord(mem, 0x0e) == 0);
    assert(BatteryWord(mem, 0x18) == 0x1900);
    Write(mem, gplr0 + 0xc, 0);
    soc.SetBattery({});
}

void TestAttention(SocPXA& soc, ArmMem* mem, uint64_t hz) {
    constexpr uint32_t motor = 1u << 26, asic = 0x08000000;
    constexpr uint32_t green = asic + 0x90;
    assert(!soc.GuestAttention().vibrate);
    Write(mem, gplr0 + 0xc, motor);
    Write(mem, gplr0 + 0x18, motor);
    assert(soc.GuestAttention().vibrate);
    Write(mem, gplr0 + 0x24, motor);
    assert(!soc.GuestAttention().vibrate);
    Write(mem, gplr0 + 0xc, 0);

    Write8(mem, green + 2, 8);
    Write8(mem, green + 6, 8);
    Write8(mem, green + 10, 2);
    Write8(mem, green, 0x30);
    assert(soc.GuestAttention().ledColour == SoC::ledGreen);
    soc.Run(hz / 200, hz);
    assert(soc.GuestAttention().ledColour == 0);
    soc.Run(hz / 200, hz);
    assert(soc.GuestAttention().ledColour == SoC::ledGreen);
    soc.Run(hz / 125, hz);
    assert(soc.GuestAttention().ledColour == 0);
    Write8(mem, green, 0x10);
    assert(soc.GuestAttention().ledColour == SoC::ledGreen);
    Write8(mem, asic + 0x70, 8);
    assert(soc.GuestAttention().ledColour == 0);
}

void TestAudio(SocPXA& soc, ArmMem* mem, uint64_t hz) {
    constexpr uint32_t codec = 0x40500200, pcmData = 0x40500040;
    constexpr unsigned jackPin = 38 - 32;
    assert(soc.HeadphonesSupported());
    auto* queue = audioQueueCreate(128);
    soc.SetAudioQueue(queue);
    soc.SetPcmOutputEnabled(true);
    const auto set = [&](unsigned reg, unsigned value) { Write(mem, codec + 2 * reg, value); };
    const auto play = [&](uint32_t output) {
        audioQueueClear(queue);
        Write(mem, pcmData, 0x30001000);
        soc.Run(hz / 1000, hz);
        uint32_t sample{};
        assert(audioQueuePopChunk(queue, &sample, 1) == 1 && sample == output);
    };

    set(0x26, 0);
    set(0x18, 0x0808);
    assert(Read(mem, gplr1) & (1u << jackPin));
    play(0);
    set(0x02, 0);
    play(0x20002000);
    set(0x02, 0x8000);
    set(0x16, 0x0400);
    play(0);
    constexpr uint32_t amplifier = 1u << (116 - 96);
    Write(mem, gplr3 + 0x0c, amplifier);
    Write(mem, gplr3 + 0x18, amplifier);
    play(0x20002000);
    Write(mem, gplr3 + 0x0c, 0);

    assert(soc.SetHeadphones(true) && soc.HeadphonesIn());
    assert(!(Read(mem, gplr1) & (1u << jackPin)));
    set(0x04, 0);
    play(0x30001000);
    set(0x24, 0x10);
    play(0);
    // The rear speaker is independently enabled for guest alerts, even with a plug in the jack.
    Write(mem, gplr3 + 0x0c, amplifier);
    play(0x20002000);
    Write(mem, gplr3 + 0x0c, 0);
    set(0x24, 0);
    set(0x1a, 0);
    set(0x2a, 1);
    set(0x32, 8000);
    assert(soc.MicrophoneDemand().active && soc.MicrophoneDemand().route == AudioInputRoute::externalMic);
    struct Capture {
        AudioInputRoute route = AudioInputRoute::analogIn;
        unsigned frames = 0;
    } capture;
    AudioInputSource input{&capture, [](void* context, AudioInputRoute route, uint32_t rate, uint32_t divisor) -> int16_t {
        auto& capture = *static_cast<Capture*>(context);
        assert(rate == 8000 && divisor == 1);
        capture.route = route;
        ++capture.frames;
        return 1000;
    }};
    soc.SetMicrophoneSource(&input);
    soc.Run(hz / 100, hz);
    assert(capture.frames && capture.route == AudioInputRoute::externalMic);
    soc.SetHeadphones(false);
    assert(soc.MicrophoneDemand().active && soc.MicrophoneDemand().route == AudioInputRoute::internalMic);
    soc.Run(hz / 100, hz);
    assert(capture.route == AudioInputRoute::internalMic);
    soc.SetMicrophoneSource(nullptr);
    set(0x2a, 0);
    soc.SetAudioQueue(nullptr);
    soc.SetPcmOutputEnabled(false);
}
}

// The RTC counts the host's clock when host-timed and keeps a set time through a save, in either mode.
void TestHostClock(SocPXA& soc, ArmMem* mem) {
    constexpr uint32_t rtc = 0x40900000;
    const auto near = [](uint32_t value, uint32_t expected) { return value - expected <= 2; };
    const auto guest = Read(mem, rtc);
    soc.SetRtcHostTimed(true);
    assert(near(Read(mem, rtc), guest));
    const uint32_t set = uint32_t(palmEpochSeconds()) - 86400;
    Write(mem, rtc, set);
    assert(near(Read(mem, rtc), set));
    assert(soc.Save());
    const auto saved = soc.GetSavestate();
    std::vector<uint8_t> state(static_cast<uint8_t*>(saved.data), static_cast<uint8_t*>(saved.data) + saved.size);
    soc.ForwardClock(3 * 86400);
    assert(near(Read(mem, rtc), set + 3 * 86400));
    assert(soc.Load(state.size(), state.data()));
    assert(near(Read(mem, rtc), set));
    // The same state on guest time reads the same, and guest time moves it.
    soc.SetRtcHostTimed(false);
    assert(soc.Load(state.size(), state.data()));
    const auto restored = Read(mem, rtc);
    assert(near(restored, set));
    soc.Run(312'000'000 * 2, 312'000'000);
    assert(Read(mem, rtc) == restored + 2);
}

int main() {
    std::array<uint32_t, 512> ipl{};
    ipl[0] = 0xeafffffe;  // Branch to itself while the host advances the board.
    ipl[1] = 0xe3a00003;  // PXA mode 3.
    ipl[2] = 0xee070e10;  // mcr p14, 0, r0, c7, c0, 0.
    std::vector<uint8_t> flash(DiskOnChip::imageSize, 0xff);
    SocPXA soc(deviceTypeTreo650, 32u << 20, ipl.data(), sizeof(ipl), flash.data(), flash.size(), -1, 2);
    assert(soc.GetDeviceType() == deviceTypeTreo650);
    assert(soc.GetNand());
    auto* mem = cpuGetMem(soc.GetCpu());

    constexpr uint32_t gafr3u = 0x40e00070;
    Write(mem, gafr3u, 0x0015aa55);
    Write(mem, gafr3u + 4, 0xffffffff);
    assert(Read(mem, gafr3u) == 0x0015aa55);
    assert(Read(mem, gafr3u + 4) == 0);
    Write(mem, gafr3u, 0);

    assert(Read(mem, gplr3) & sdDetect);
    assert(!(Read(mem, gplr0) & sdProtect));
    assert(Read(mem, gplr1) & (1u << 1));
    assert(!soc.HoldSwitchOn());
    assert(soc.SetHoldSwitch(true) && soc.HoldSwitchOn());
    assert(!(Read(mem, gplr1) & (1u << 1)));
    assert(soc.SetHoldSwitch(false) && !soc.HoldSwitchOn());
    assert(Read(mem, gplr1) & (1u << 1));

    sdCardInitialize(4096, "treo-test-card");
    soc.SetSdWriteProtect(true);
    soc.SdInsert();
    assert(soc.SdInserted());
    assert(!(Read(mem, gplr3) & sdDetect));
    assert(Read(mem, gplr0) & sdProtect);
    soc.SdEject();
    assert(Read(mem, gplr3) & sdDetect);
    assert(!(Read(mem, gplr0) & sdProtect));
    sdCardReset();

    constexpr uint64_t hz = 312'000'000;
    TestCamera(soc, mem, hz);
    TestBattery(soc, mem);
    TestAttention(soc, mem, hz);
    TestAudio(soc, mem, hz);
    constexpr uint32_t scan = 1u << 30;
    Write(mem, keypad, matrixConfig | scan);
    assert(Read(mem, keypad) == matrixConfig);
    assert((Read(mem, keypad + 0x20) >> 26) == 0);

    soc.KeyDown(keyIdHome);
    soc.Run(hz / 20, hz);
    Write(mem, keypad, matrixConfig | scan);
    assert(Read(mem, keypad + 0x20) == ((1u << 26) | (4u << 4) | 2u));
    assert(Read(mem, keypad + 0x30) == (1u << 4));
    soc.KeyUp(keyIdHome);
    soc.Run(hz / 20, hz);
    Write(mem, keypad, matrixConfig | scan);
    assert((Read(mem, keypad + 0x20) >> 26) == 0);
    assert(Read(mem, keypad + 0x30) == 0);
    constexpr uint32_t penData = 0x40500200 + 2 * 0x7a;
    Read(mem, penData);
    assert(!(Read(mem, penData) & 0x8000));
    soc.PenDown(160, 160);
    soc.Run(hz / 20, hz);
    Read(mem, penData);
    assert(Read(mem, penData) & 0x8000);
    constexpr uint32_t codec = 0x40500200;
    constexpr uint32_t micData = 0x40500060;
    for (unsigned i = 0; i < 16; ++i) Read(mem, micData);
    Write(mem, codec + 2 * 0x78, 0xc000);
    Write(mem, codec + 2 * 0x76, 0x9009);
    soc.Run(hz / 1000, hz);
    assert((Read(mem, micData) & 0xf000) == 0x9000);
    soc.PenUp();
    soc.Run(hz / 5, hz);
    Read(mem, penData);
    assert(!(Read(mem, penData) & 0x8000));
    assert(!soc.TreoBoard()->FailedAddress());

    constexpr uint32_t rtc = 0x40900000;
    constexpr uint32_t wakeEnable = 0x40f0000c;
    const auto clock = Read(mem, rtc);
    constexpr uint32_t sdram = 0xa0000000, mdcnfg = 0x48000000, resume = 0xea01b1f6;
    Write(mem, sdram, resume);
    Write(mem, wakeEnable, 1u << 31);
    Write(mem, rtc + 4, clock + 2);
    cpuSetReg(soc.GetCpu(), 15, 4);
    soc.Run(hz / 5, hz);
    assert(soc.PowerSleeping());
    soc.Run(3 * hz, hz);
    assert(!soc.PowerSleeping() && soc.PowerWakes() == 1);
    assert(Read(mem, rtc) >= clock + 2);
    // The IPL's dummy bus writes must leave the retained resume instruction intact.
    Write(mem, sdram, 7);
    assert(Read(mem, sdram) == 0);
    Write(mem, mdcnfg, 1);
    assert(Read(mem, sdram) == resume);

    // The stock radio IRQ descriptor drives PXA GPIO11. Wake through PWER/PRER.
    Write(mem, wakeEnable, 1u << 11);
    Write(mem, wakeEnable + 4, 1u << 11);
    cpuSetReg(soc.GetCpu(), 15, 4);
    soc.Run(hz / 5, hz);
    assert(soc.PowerSleeping());
    soc.TreoBoard()->SetRadioIrq(true);
    soc.Run(hz / 5, hz);
    assert(!soc.PowerSleeping() && soc.PowerWakes() == 2);
    soc.TreoBoard()->SetRadioIrq(false);

    // The DAL uses GPIO99 AF3 for MKIN5 (End), and GPIO93 AF1 for HotSync.
    Write(mem, wakeEnable, 0);
    constexpr uint32_t gafr2u = 0x40e00068, gafr3l = 0x40e0006c, pkwr = 0x40f00050;
    assert(Read(mem, 0x40e00008) & (1u << (93 - 64)));
    Write(mem, gafr2u, 1u << (2 * (93 % 16)));
    Write(mem, gafr3l, 3u << (2 * (99 % 16)));
    assert(!(Read(mem, 0x40e00008) & (1u << (93 - 64))));
    Write(mem, pkwr, (1u << 10) | (1u << 16));
    Write(mem, keypad, matrixConfig | (1u << 13));
    cpuSetReg(soc.GetCpu(), 15, 4);
    soc.Run(hz / 5, hz);
    assert(soc.PowerSleeping());
    soc.KeyDown(keyIdPower);
    soc.Run(hz / 5, hz);
    assert(!soc.PowerSleeping() && soc.PowerWakes() == 3);
    soc.KeyUp(keyIdPower);

    std::array<uint8_t, DiskOnChip::rowSize> marker{}, continued{};
    marker.fill(0x6b);
    assert(nandWriteRawPage(soc.GetNand(), DiskOnChip::rowCount - 1, marker.data()));
    const auto clockBeforeReset = Read(mem, rtc);
    soc.Reset();
    assert(Read(mem, rtc) == clockBeforeReset);
    assert(nandReadRawPage(soc.GetNand(), DiskOnChip::rowCount - 1, continued.data()));
    assert(continued == marker);
    TestConnections(soc, mem);
    TestHostClock(soc, mem);
}
