//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <array>
#include <random>
#include <utility>

#include "ac97dev_UCB1400.h"
#include "ac97dev_WM9712L.h"
#include "cputil.h"
#include "device.h"
#include "deviceSonyTG50.h"
#include "clie_nx_cf.h"
#include "CsrBcspRadio.h"
#include "h4350_bluetooth.h"
#include "x51v_board.h"
#include "h4350_board.h"
#include "device_type5.h"
#include "device_profile5.h"
#include "poodle_peripherals.h"
#include "pxa_battery.h"
#include "pxa_UART.h"
#include "mmiodev_DirectNAND.h"
#include "savestate/savestateAll.h"
#include "uartdev_bcm2035.h"
#include "pxa270_KPC.h"
#include "LibertasCF.h"
#include "pxa_prism_socket.h"
#include "i2cdev_MAX7310.h"
#include "i2cdev_OV9640.h"
#include "i2cdev_MT9V111.h"
#include "i2cdev_WM8731.h"
#include "i2cdev_WM8750.h"
#include "pxa27x_QCI.h"
#include "soc_PXA.h"
#include "spitz_nand.h"
#include "zaurus_locomo.h"
#include "zaurus_collie_keys.h"
#include "zaurus_collie_power.h"
#include "pxa_MemCtrl.h"
#include "spitz_pcmcia.h"
#include "treo650_board.h"
#include "tosa_controls.h"
#include "tungsten_t3_board.h"

// clang-format off
/*
		GPIO	DIR	VAL	AFR	EDGE	NOTES
		0		IN		0
		1		IN		1			gpio reset
		2		IN		0
		3		IN		0
		4		IN		0	FE 		checked in FIQ handler of all places.... if high, ignored. probbly cradle detect (low if cradled)
		5		IN		0
		6		OUT	LO	1			MMC clock
		7		IN		0
		8		OUT	LO	1			MMC CS0
		9		IN		0
		10		IN		0			sd card detect (Active low)
		11		IN		0
		12		IN		0	RE FE 	headphone detect (active high)
		13		IN		0
		14		IN		0
		15		OUT	LO	2			nCS1
		16		OUT	LO	2			PWM0
		17		OUT	HI	0
		18		OUT	LO	0
		19		IN		0
		20		IN		0
		21		IN		0
		22		IN		0
		23		OUT	LO	0
		24		OUT	LO	0
		25		IN		0
		26		OUT	HI	0			WM9712L power? enabled when enabling pen. hi for power
		27		OUT	LO	0
		28		IN		1			AC97 bit_clk
		29		IN		1			AC97 Sdata_in0
		30		OUT	LO	2			AC97 Sdata_out
		31		OUT	LO	2			AC97 sync
		32		OUT	HI	0
		33		OUT	LO	0
		34		IN		1			FFUART RX
		35		IN		0
		36		OUT	LO	0
		37		OUT	HI	0
		38		OUT	LO	0
		39		OUT	LO	2			FFUART TX
		40		IN		0	FE 		hotsync button?		[GUESS]
		41		OUT	LO	0
		42		IN		3			HWUART RX
		43		OUT	LO	3			HWUART TX
		44		IN		3			HWUART CTS
		45		OUT	LO	3			HWUART RTS
		46		IN		2			STUART RX
		47		OUT	LO	1			STUART TX
		48		OUT	LO	0
		49		IN		0
		50		IN		0	RE 		probably pen detect
		51		IN		0			card write protect switch (active high)
		52		IN		0			low on boot causes manufacturing test to be entered
		53		IN		0
		54		OUT	LO	0
		55		OUT	LO	0			SD power (active high)
		56		OUT	HI	0
		57		OUT	HI	0
		58		OUT	LO	2			LDD[0]
		59		OUT	LO	2			LDD[1]
		60		OUT	LO	2			LDD[2]
		61		OUT	LO	2			LDD[3]
		62		OUT	LO	2			LDD[4]
		63		OUT	LO	2			LDD[5]
		64		OUT	LO	2			LDD[6]
		65		OUT	LO	2			LDD[7]
		66		OUT	LO	2			LDD[8]
		67		OUT	LO	2			LDD[9]
		68		OUT	LO	2			LDD[10]
		69		OUT	LO	2			LDD[11]
		70		OUT	LO	2			LDD[12]
		71		OUT	LO	2			LDD[13]
		72		OUT	LO	2			LDD[14]
		73		OUT	LO	2			LDD[15]
		74		OUT	LO	2			LCD FCLK
		75		OUT	LO	2			LCD LCLK
		76		OUT	LO	2			LCD PCLK
		77		OUT	LO	2			LCD AC BIAS
		78		OUT	LO	0
		79		IN		0			NAND nRDY
		80		OUT	LO	0
		81		OUT	LO	0
		82		OUT	LO	0
		83		OUT	LO	0
		84		OUT	LO	0
		85		IN		0
*/
// clang-format on

struct Device {
    zaurus::LoCoMo* poodleLocomo{};
    ArmMem* poodleMem{};
    bool treoBoot{};
    Tg50Board *tg50;
    SpitzNand* spitzNand;
    SpitzPcmcia* spitzPcmcia;
    PxaSsp* spitzSsp;
    PxaI2c* spitzI2c;
    PxaI2s* spitzI2s;
    Wm8750* spitzCodec;
    Wm8731* corgiCodec;
    Max7310* akitaExpander;
    uint8_t spitzAdcPhase, spitzAdcSample;
    bool spitzRemoteInserted, corgiHeadphones;
    SpitzRemoteKey spitzRemoteKey;
    bool spitzBatteryDoorLocked;
    void (*spitzTransportObserver)(void*);
    void* spitzTransportContext;
    uint16_t spitzTouchX, spitzTouchY, spitzTouchSample;
    bool spitzPenDown;
    uint8_t spitzPanelRegisters[8];
    uint8_t spitzPanelWritten;
    struct WM9712L *wm9712L;
    Ucb1400 *ucb1400;
    TungstenT3Board* tungstenT3;
    struct DirectNAND *nand;
    struct Bcm2035 *bcm2035;
    PxaUart* treoBluetoothUart;
    TiH4Bluetooth* tiBluetooth;
    struct PxaGpio *gpio;
    struct Ov9640 *ov9640;
    struct Mt9v111 *mt9v111;
    struct PxaQci *qci;

    struct Reschedule reschedule;

    enum DeviceType5 type;
    struct PxaKpc *kpc;
    struct VSD *vsd;
    LibertasCF *wifi;
    PxaPrismSocket* prismSocket;
    uint32_t noRamMarker;
    // The Bluetooth controller's address, least significant byte first, all zero until
    // Bluetooth is first used. It's kept with the session so peers keep trusting this machine
    // across reconnects and restarts. A reset reloads the power-on state, which mustn't
    // replace it.
    std::array<uint8_t, 6> bluetoothAddress;
    bool resetting;
    // Not saved: the USB host bridge replugs the cable after a session load, so both frontends get it back.
    bool zire31UsbAttached;
    BatteryPower battery;
};

// The battery input on each board: the TG50's AD7873 VBAT, the WM9712L BMON input on the E2, TX and Zire 72, at
// the count each DAL reads as the set percent (pxa_battery.h). The charger: the TG50's uc A13 and A14 (tg50BoardSetCharging), the Zire 72's
// GPIO99 low (DAL dock status 0x2009c344), the TX's GPIO90 high (DAL dock status 0x2009b7d0) and
// the E2's GPIO9 high (DAL dock status 0x2009c66c).
namespace {
// UCB1400 IO pins on the Tungsten C.
constexpr unsigned tungstenCExternalPowerIo = 0, tungstenCHeadsetIo = 1, tungstenCReferenceIo = 2,
                   tungstenCVibratorIo = 5, tungstenCLedIo = 7;

constexpr unsigned cradlePin = 4;
// An ID the DAL takes for the USB cradle.
constexpr uint16_t tungstenCUsbCradleId = 0x19;

constexpr unsigned spitzFatalBattery = 21, spitzBatteryDoor = 90, spitzChargeFull = 101, spitzAcIn = 115;
constexpr uint16_t spitzDiskLed = 1u << 1, spitzChargeOn = 1u << 3, spitzChargeLed = 1u << 7,
                   spitzTemperatureOn = 1u << 9;

constexpr uint8_t akitaMicBias = 1u << 2, akitaBacklightOn = 1u << 3, akitaBacklightCont = 1u << 4,
                  akitaRemotePullup = 1u << 5, akitaIrShutdown = 1u << 6;

AudioInputDemand spitzMicDemand(const Device& dev, uint32_t numerator, uint32_t denominator) {
    constexpr uint16_t micBias = 0x200;
    const bool bias = dev.akitaExpander ? dev.akitaExpander->DrivenHigh() & akitaMicBias
                                        : spitzPcmciaGpioOutputs(dev.spitzPcmcia, 1) & micBias;
    return dev.spitzCodec->InputDemand(pxaI2sReceiveEnabled(dev.spitzI2s), bias, numerator, denominator);
}

constexpr unsigned corgiAcIn = 1, corgiBatteryDoor = 11, corgiChargeLed = 13,
                   corgiChargeFull = 16, corgiTemperatureOn = 21, corgiChargeOn = 38, corgiChargeSleep = 43;
constexpr uint16_t corgiMailLed = 1u << 1, corgiHingeA = 1u << 2, corgiHingeB = 1u << 3,
                   corgiRemotePullup = 1u << 6, corgiSpeakerAmp = 1u << 7,
                   corgiMicBias = 1u << 9;
constexpr unsigned corgiHeadphoneShift = 4;

AudioInputDemand zaurusWm8731MicDemand(const Device& dev, bool msb, uint32_t numerator, uint32_t denominator) {
    const bool bias = dev.poodleLocomo || (spitzPcmciaGpioOutputs(dev.spitzPcmcia, 0) & corgiMicBias);
    return dev.corgiCodec->InputDemand(pxaI2sReceiveEnabled(dev.spitzI2s), msb, bias, numerator, denominator);
}

void attachZaurusWm8731(Device& dev, PxaI2c* bus, PxaI2s* i2s) {
    dev.spitzI2c = bus;
    dev.spitzI2s = i2s;
    dev.corgiCodec = new Wm8731;
    if (!dev.corgiCodec->Attach(bus)) ERR("cannot attach the Zaurus WM8731 audio codec");
    pxaI2sAttach(i2s, &dev, [](void* context, uint32_t frame, bool playing, bool msb,
                              uint32_t numerator, uint32_t denominator) -> uint32_t {
        const auto& board = *static_cast<Device*>(context);
        bool speaker;
        unsigned headphones;
        if (const auto* locomo = board.poodleLocomo) {
            speaker = zaurus::poodle::speakerEnabled(*locomo);
            headphones = zaurus::poodle::headphoneChannels(*locomo);
        } else {
            const uint16_t pins = spitzPcmciaGpioOutputs(board.spitzPcmcia, 0);
            speaker = pins & corgiSpeakerAmp;
            headphones = (pins >> corgiHeadphoneShift) & 3;
        }
        board.corgiCodec->Output(frame, playing, msb, numerator, denominator, speaker, headphones);
        return board.corgiCodec->InputFrame(zaurusWm8731MicDemand(board, msb, numerator, denominator));
    }, [](void* context) { static_cast<Device*>(context)->corgiCodec->Boundary(); });
}

bool corgiCharging(const Device& dev) {
    return pxaGpioGetState(dev.gpio, corgiChargeOn) == PxaGpioStateHigh ||
           pxaGpioGetState(dev.gpio, corgiChargeSleep) == PxaGpioStateHigh;
}

uint8_t spitzBatteryCount(const Device& dev) {
    // MAX1111 counts for 0%, 10%, ... 100%, from the SharpSL battery thresholds.
    constexpr uint16_t battery[] = {169, 178, 182, 186, 189, 191, 195, 199, 203, 207, 214};
    constexpr uint16_t charger[] = {181, 181, 185, 189, 192, 194, 198, 202, 206, 210, 214};
    const auto outputs = spitzPcmciaGpioOutputs(dev.spitzPcmcia, 0);
    const bool charging = deviceTypeIsCorgi5(dev.type) ? corgiCharging(dev) : bool(outputs & spitzChargeOn);
    const auto& curve = dev.battery.ExternalPower() && charging ? charger : battery;
    return BatteryPower::CurveCentivolts(curve, dev.battery.Percent());
}

void spitzApplyBattery(Device& dev) {
    const bool ac = dev.battery.ExternalPower();
    if (deviceTypeIsPoodle5(dev.type)) {
        pxaGpioSetState(dev.gpio, 1, !ac);
        pxaGpioSetState(dev.gpio, 13, dev.spitzBatteryDoorLocked && (ac || dev.battery.Percent() != 0));
        return;
    }
    if (deviceTypeIsCorgi5(dev.type)) {
        pxaGpioSetState(dev.gpio, corgiAcIn, !ac);
        pxaGpioSetState(dev.gpio, corgiBatteryDoor, dev.spitzBatteryDoorLocked && (ac || dev.battery.Percent() != 0));
        pxaGpioSetState(dev.gpio, corgiChargeFull,
                        ac && dev.spitzBatteryDoorLocked && corgiCharging(dev) && dev.battery.Percent() == 100);
        return;
    }
    const auto outputs = spitzPcmciaGpioOutputs(dev.spitzPcmcia, 0);
    pxaGpioSetState(dev.gpio, spitzAcIn, !ac);
    pxaGpioSetState(dev.gpio, spitzBatteryDoor, dev.spitzBatteryDoorLocked);
    pxaGpioSetState(dev.gpio, spitzFatalBattery, ac || dev.battery.Percent() != 0);
    pxaGpioSetState(dev.gpio, spitzChargeFull,
                   ac && dev.spitzBatteryDoorLocked && (outputs & spitzChargeOn) && dev.battery.Percent() == 100);
}
}

static void deviceApplyBattery(Device *dev) {
    const bool charging = dev->battery.ExternalPower();
    const unsigned percent = dev->battery.Percent();
    if (dev->spitzPcmcia) {
        spitzApplyBattery(*dev);
        return;
    }
    if (dev->tg50) {
        const auto board = deviceTypeIsClieNx70Rom5(dev->type)     ? PxaBatteryBoard::clieNx70
                           : deviceTypeIsClieNx73Board5(dev->type) ? PxaBatteryBoard::clieNx73
                           : dev->type == DeviceType5::deviceTypeClieNZ90 ? PxaBatteryBoard::clieNz90
                                                                   : PxaBatteryBoard::tg50;
        tg50BoardSetBattery(dev->tg50, pxaBatteryCount(board, percent, charging), percent);
        tg50BoardSetCharging(dev->tg50, charging, dev->battery.ChargeInProgress());
        return;
    }
    if (dev->tungstenT3) {
        dev->tungstenT3->SetBattery(dev->battery);
        return;
    }
    if (dev->ucb1400) {
        ucb1400SetAux(dev->ucb1400, Ucb1400Aux::ad0, pxaBatteryCount(PxaBatteryBoard::tungstenC, percent, charging));
        ucb1400SetIo(dev->ucb1400, tungstenCExternalPowerIo, charging);
        return;
    }
    if (!dev->wm9712L || dev->treoBoot) return;
    const PxaBatteryBoard board = dev->type == deviceTypeZire31 ? PxaBatteryBoard::zire31
                                  : dev->type == DeviceType5::deviceTypeZire72 ? PxaBatteryBoard::zire72
                                  : deviceTypeIsPalmTxBoard5(dev->type)      ? PxaBatteryBoard::tx
                                                                              : PxaBatteryBoard::e2;
    wm9712LsetAuxCount(dev->wm9712L, WM9712LauxPinBmon, pxaBatteryCount(board, percent, charging));
    if (dev->type == DeviceType5::deviceTypeZire72) pxaGpioSetState(dev->gpio, 99, !charging);
    else if (dev->type == deviceTypePalmLifeDrive) pxaGpioSetState(dev->gpio, 4, charging);
    else if (deviceTypeIsPalmTxBoard5(dev->type)) pxaGpioSetState(dev->gpio, 90, charging);
    else if (dev->type == deviceTypeZire31) pxaGpioSetState(dev->gpio, 7, charging || dev->zire31UsbAttached);
    else if (deviceProfileIsE2Board5(dev->type)) pxaGpioSetState(dev->gpio, 9, charging);
}

void deviceSetZire31UsbCable(Device* dev, bool attached) {
    dev->zire31UsbAttached = attached;
    deviceApplyBattery(dev);
}

bool deviceZire31UsbCableAttached(const Device* dev) { return dev->zire31UsbAttached; }

bool deviceBatterySupported(Device *dev) { return dev->spitzPcmcia || dev->tg50 || dev->wm9712L || dev->ucb1400 || dev->tungstenT3; }

bool deviceSetBattery(Device *dev, const BatteryPower &battery) {
    if (!deviceBatterySupported(dev)) return false;
    dev->battery = battery;
    deviceApplyBattery(dev);
    return true;
}

bool deviceSetSpitzPower(Device* dev, const BatteryPower& battery, bool locked) {
    if (!dev->spitzPcmcia) return false;
    dev->spitzBatteryDoorLocked = locked;
    return deviceSetBattery(dev, battery);
}

bool deviceSetSpitzBatteryDoorLocked(Device* dev, bool locked) {
    if (!dev->spitzPcmcia) return false;
    dev->spitzBatteryDoorLocked = locked;
    spitzApplyBattery(*dev);
    return true;
}

bool deviceGetSpitzPower(const Device* dev, SpitzPowerState& state) {
    if (!dev->spitzPcmcia) return false;
    const auto outputs = spitzPcmciaGpioOutputs(dev->spitzPcmcia, 0);
    const bool corgi = deviceTypeIsCorgi5(dev->type);
    state = {dev->battery.Percent(), dev->battery.ExternalPower(), dev->spitzBatteryDoorLocked,
             corgi ? corgiCharging(*dev) : bool(outputs & spitzChargeOn),
             corgi ? pxaGpioGetState(dev->gpio, corgiChargeLed) == PxaGpioStateHigh : bool(outputs & spitzChargeLed),
             bool(outputs & (corgi ? corgiMailLed : spitzDiskLed))};
    return true;
}

void deviceSetNxHeadphones(Device* dev, bool in) { tg50BoardSetHeadphones(dev->tg50, in); }
void deviceSetCodecHeadphones(Device* dev, bool in) {
    if (dev->treoBoot) {
        wm9712LSetTreoHeadset(dev->wm9712L, in);
        return;
    }
    if (dev->tungstenT3) {
        dev->tungstenT3->SetHeadphones(in);
        return;
    }
    if (dev->ucb1400) {
        ucb1400SetIo(dev->ucb1400, tungstenCHeadsetIo, !in);
        ucb1400SetInputRoute(dev->ucb1400, in ? AudioInputRoute::externalMic : AudioInputRoute::internalMic);
        return;
    }
    // The Zire 72 DAL configures WM9712 GPIO1 at 0x2009865c and reads its state at 0x20098e3c.
    wm9712LsetHeadphones(dev->wm9712L, in);
}

void deviceSetCradle(Device* dev, bool attached) {
    if (dev->tungstenT3) dev->tungstenT3->SetCradle(attached);
    else ucb1400SetAux(dev->ucb1400, Ucb1400Aux::ad1, attached ? tungstenCUsbCradleId : 0);
    pxaGpioSetState(dev->gpio, cradlePin, !attached);
}

bool deviceCradleAttached(const Device* dev) { return !pxaGpioInputLevel(dev->gpio, cradlePin); }

AttentionState deviceAttention(const Device* dev) {
    if (dev->tungstenT3) return dev->tungstenT3->Attention();
    const unsigned outputs = ucb1400IoOutputs(dev->ucb1400);
    return {outputs & (1u << tungstenCLedIo) ? AttentionState::green : uint8_t{0},
            (outputs & (1u << tungstenCVibratorIo)) != 0};
}

// A random locally administered address, as btvirt gives a controller.
static std::array<uint8_t, 6> deviceNewBluetoothAddress() {
    std::random_device random;
    std::array<uint8_t, 6> address{};
    for (unsigned i = 0; i < 5; ++i) address[i] = uint8_t(random());
    address[5] = 0x02;
    return address;
}

static void deviceApplyBluetoothAddress(Device *dev) {
    if (dev->bluetoothAddress == std::array<uint8_t, 6>{}) return;
    if (dev->tg50) tg50BoardBluetooth(dev->tg50)->SetAddress(dev->bluetoothAddress);
    else if (dev->tiBluetooth) dev->tiBluetooth->SetAddress(dev->bluetoothAddress);
    else bcm2035SetAddress(dev->bcm2035, dev->bluetoothAddress);
}

static bool deviceHasBluetooth(Device *dev) { return dev->tg50 || dev->bcm2035 || dev->tiBluetooth; }

// The guest may have programmed its own address since it was last read.
static void deviceSyncBluetoothAddress(Device *dev) {
    std::array<uint8_t, 6> current{};
    const bool known = dev->tiBluetooth ? dev->tiBluetooth->Address(current)
        : dev->tg50 ? tg50BoardBluetooth(dev->tg50)->Address(current) : bcm2035Address(dev->bcm2035, current);
    if (known)
        dev->bluetoothAddress = current;
}

// TX RAM probing expects writes at this address not to read back unchanged.
static bool txNoRamAccess(void *ctx, uint32_t pa, uint_fast8_t size, bool write, void *buf) {
    if (pa != 0xa5fffffc || size != 4) return false;
    auto *dev = static_cast<Device *>(ctx);
    if (write) dev->noRamMarker = *static_cast<uint32_t *>(buf);
    else *static_cast<uint32_t *>(buf) = ~dev->noRamMarker;
    return true;
}

// Nothing answers on chip select 1 of the Zire 72 and Tungsten T5. Their small ROMs clear the RTC registers
// at 0x04090000 there (a mistyped 0x40900000), so the bus takes writes and reads zero.
static bool emptyBusAccess(void *, uint32_t, uint_fast8_t size, bool write, void *buf) {
    if (!write) memset(buf, 0, size);
    return true;
}

static void tungstenCSetup(Device *dev, SocPeriphs *sp, Keypad *kp) {
    // The UCB1400 interrupts on GPIO3.
    dev->ucb1400 = ucb1400Init(sp->ac97, sp->gpio, 3);
    // The DAL checks the battery ADC against a reference that IO2 switches on.
    ucb1400SetGatedAux(dev->ucb1400, Ucb1400Aux::ad2, tungstenCReferenceIo, 0, 343);
    ucb1400SetGatedAux(dev->ucb1400, Ucb1400Aux::ad3, tungstenCReferenceIo, 0, 343);

    // 12 strobes, active low, read on four sense lines (DAL scan at 0x200e3fa6).
    constexpr int8_t strobes[] = {18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 79, 80};
    constexpr int8_t senses[] = {0, 9, 10, 11};
    constexpr KeyId keys[std::size(strobes)][std::size(senses)] = {
        {keyIdHard1, keyIdHard2, keyIdHard3, keyIdHard4},
        {tungstenCKey(22), keyIdDown, tungstenCKey(33), keyIdSelect},                // X, Menu
        {keyIdPower, keyInvalid, keyInvalid, keyInvalid},
        {tungstenCKey(20), tungstenCKey(12), tungstenCKey(15), tungstenCKey(28)},    // Tab, D, H, full stop
        {tungstenCKey(10), tungstenCKey(23), tungstenCKey(5), tungstenCKey(18)},     // A, C, Y, L
        {tungstenCKey(0), tungstenCKey(13), tungstenCKey(26), tungstenCKey(8)},      // Q, F, N, O
        {tungstenCKey(31), tungstenCKey(3), tungstenCKey(16), keyIdHome},            // Caps, R, J
        {tungstenCKey(21), tungstenCKey(32), tungstenCKey(6), tungstenCKey(29)},     // Z, Space, U, Enter
        {tungstenCKey(11), tungstenCKey(24), tungstenCKey(27), tungstenCKey(19)},    // S, V, M, Backspace
        {tungstenCKey(1), tungstenCKey(14), tungstenCKey(17), tungstenCKey(9)},      // W, G, K, P
        {tungstenCKey(2), tungstenCKey(4), tungstenCKey(7), tungstenCKey(25)},       // E, T, I, B
        {keyIdUp, keyIdLeft, keyIdRight, tungstenCKey(30)},                          // Function
    };
    for (unsigned i = 0; i < std::size(strobes); ++i) keypadDefineRow(kp, i, strobes[i]);
    for (unsigned i = 0; i < std::size(senses); ++i) keypadDefineCol(kp, i, senses[i]);
    for (unsigned strobe = 0; strobe < std::size(strobes); ++strobe)
        for (unsigned sense = 0; sense < std::size(senses); ++sense)
            if (keys[strobe][sense] != keyInvalid && !keypadAddMatrixKey(kp, keys[strobe][sense], strobe, sense))
                ERR("cannot wire a Tungsten C matrix key");
    if (!keypadAddGpioKey(kp, keyIdHotSync, 7, false)) ERR("cannot initialise the Tungsten C HotSync line");

    // The RAM probe looks for a second 64 MiB bank, which isn't fitted.
    if (!memRegionAdd(sp->mem, 0xa4000000, 0x04000000, emptyBusAccess, dev))
        ERR("cannot map the empty Tungsten C RAM bank");
    // CardIntf's pins for the built-in Wi-Fi card.
    dev->prismSocket = new PxaPrismSocket({{15, 33}, 55, 78, 13}, HhePrismCf::Board::palm);
    if (!dev->prismSocket->Attach(sp->mem, sp->gpio, *sp->soc, dev->reschedule))
        ERR("cannot map the Tungsten C Wi-Fi socket");

    // Reset and headset buttons up, nothing on the connector, no card, and idle Wi-Fi and SDIO interrupts.
    for (unsigned pin : {1u, 2u, 4u, 12u, 13u, 14u, 40u}) pxaGpioSetState(sp->gpio, pin, true);
    // GPIO32 switches the card's supply.
    pxaGpioSetNotif(sp->gpio, 32, [](void *context, uint32_t, bool oldState, bool newState) {
        if (oldState && !newState) vsdPowerOff(static_cast<VSD *>(context));
    }, dev->vsd);
    sp->nand = nullptr;
}

enum RamTermination deviceGetRamTerminationStyle(void) { return RamTerminationMirror; }

uint_fast8_t deviceGetSocRev(void) {
    return 0;  // PXA25x
}

static void devicePrvReschedule(void *ctx, uint32_t task) {
    struct Device *dev = (struct Device *)ctx;

    if (task == RESCHEDULE_TASK_NAND)
        dev->reschedule.rescheduleCb(dev->reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
}

constexpr unsigned spitzAdcSelect = 20;
constexpr unsigned spitzPenIrq = 11, corgiPenIrq = 5;
constexpr uint32_t poodleLocomoBase = 0x10000000;
constexpr unsigned poodleIrq = 10;

constexpr unsigned corgiTouchSelect = 24, corgiPanelSelect = 19;
constexpr unsigned spitzRemoteIrq = 13;
constexpr uint16_t spitzRemotePullup = 1u << 2;
constexpr unsigned spitzTouchSelect = 14;
constexpr unsigned spitzPowerKey = 95;
constexpr unsigned spitzHingeA = 97;
constexpr unsigned spitzHingeB = 96;
constexpr unsigned spitzPanelSelect = 53;

enum SpitzPanelRegister { panelResolution = 0, panelDuty = 2, panelPower = 4, panelPicture = 6 };
const auto spitzAdcChunk = ChunkType::spitzRegulator + 1;

static void spitzUpdateRemoteIrq(Device& board) {
    if (board.poodleLocomo) return;
    if (deviceTypeIsCorgi5(board.type)) {
        const bool pullup = spitzPcmciaGpioOutputs(board.spitzPcmcia, 0) & corgiRemotePullup;
        const bool remoteKey = board.spitzRemoteInserted && board.spitzRemoteKey != SpitzRemoteKey::none;
        pxaGpioSetState(board.gpio, 4, pullup && (board.corgiHeadphones || remoteKey));
        return;
    }
    const bool pullup = board.akitaExpander ? board.akitaExpander->DrivenHigh() & akitaRemotePullup
                                            : spitzPcmciaGpioOutputs(board.spitzPcmcia, 1) & spitzRemotePullup;
    // An idle CE-RH2 holds the interrupt line low with the pull-up on.
    const bool idleRemote = board.spitzRemoteInserted && board.spitzRemoteKey == SpitzRemoteKey::none;
    pxaGpioSetState(board.gpio, spitzRemoteIrq, pullup && !idleRemote);
}

static void spitzUpdateAuxPins(Device& board) {
    spitzUpdateRemoteIrq(board);
    if (board.spitzTransportObserver) board.spitzTransportObserver(board.spitzTransportContext);
}

void deviceSetCorgiHeadphones(Device* dev, bool inserted) {
    dev->corgiHeadphones = inserted;
    spitzUpdateRemoteIrq(*dev);
}

bool deviceSpitzRemoteInserted(const Device* dev) { return dev->spitzRemoteInserted; }

void deviceSetSpitzRemote(Device* dev, bool inserted) {
    if (dev->spitzRemoteInserted == inserted) return;
    dev->spitzRemoteInserted = inserted;
    dev->spitzRemoteKey = SpitzRemoteKey::none;
    spitzUpdateRemoteIrq(*dev);
}

bool deviceSetSpitzRemoteKey(Device* dev, SpitzRemoteKey key, bool down) {
    if (!dev->spitzRemoteInserted) return false;
    if (down) dev->spitzRemoteKey = key;
    else if (dev->spitzRemoteKey == key) dev->spitzRemoteKey = SpitzRemoteKey::none;
    spitzUpdateRemoteIrq(*dev);
    return true;
}

static uint8_t spitzRemoteSample(const Device& board) {
    // Each value sits inside the corresponding band in the Sharp driver.
    constexpr uint8_t ladder[] = {255, 220, 185, 151, 119, 89, 59, 27};
    return board.spitzRemoteInserted ? ladder[unsigned(board.spitzRemoteKey)] : 0;
}

static uint_fast16_t spitzSspTransfer(void* context, uint_fast8_t bits, uint_fast16_t value) {
    auto& board = *static_cast<Device*>(context);
    const bool corgi = deviceTypeIsCorgi5(board.type);
    if (board.poodleLocomo) {
        if (bits != 12) return 0;
        const uint16_t previous = board.spitzTouchSample;
        switch (value >> 4 & 0xf) {
            case 0x9: board.spitzTouchSample = board.spitzTouchY; break;
            case 0xa: {
                // Endpoints of the stock 12-bit main battery table.
                const unsigned percent = board.battery.Percent();
                board.spitzTouchSample = 0x570 + (0x62e - 0x570) * percent / 100;
                break;
            }
            case 0xb: board.spitzTouchSample = board.spitzPenDown ? 1000 : 0; break;
            case 0xc: board.spitzTouchSample = board.spitzPenDown ? 1300 : 0; break;
            case 0xd: board.spitzTouchSample = board.spitzTouchX; break;
            case 0xe: board.spitzTouchSample = 1024; break;
            default: board.spitzTouchSample = 0; break;
        }
        return previous;
    }
    if (bits == 12 && pxaGpioGetState(board.gpio, corgi ? corgiTouchSelect : spitzTouchSelect) == PxaGpioStateLow) {
        // Sharp clocks a command and reads the preceding ADS7846 conversion in each SSP word.
        const auto previous = board.spitzTouchSample;
        if (!board.spitzPenDown || !(value & 0x80)) {
            board.spitzTouchSample = 0;
        } else {
            switch ((value >> 4) & 7) {
                case 1: board.spitzTouchSample = board.spitzTouchY; break;
                case 3: board.spitzTouchSample = 1000; break;  // Z1
                case 4: board.spitzTouchSample = 1300; break;  // Z2
                case 5: board.spitzTouchSample = board.spitzTouchX; break;
                default: board.spitzTouchSample = 0; break;
            }
        }
        return previous;
    }

    if (bits == 8 && pxaGpioGetState(board.gpio, corgi ? corgiPanelSelect : spitzPanelSelect) == PxaGpioStateLow) {
        const unsigned address = (value >> 5) & 7;
        board.spitzPanelRegisters[address] = value & 31;
        board.spitzPanelWritten |= 1u << address;
    }

    if (bits != 8 || pxaGpioGetState(board.gpio, spitzAdcSelect) != PxaGpioStateLow) return 0;

    switch (board.spitzAdcPhase) {
        case 1:
            board.spitzAdcPhase = 2;
            return board.spitzAdcSample >> 2;
        case 2:
            board.spitzAdcPhase = 0;
            return (board.spitzAdcSample & 3) << 6;
        default:
            if (value & 0x80) {
                const auto outputs = spitzPcmciaGpioOutputs(board.spitzPcmcia, 0);
                const bool temperature = corgi
                    ? pxaGpioGetState(board.gpio, corgiTemperatureOn) == PxaGpioStateHigh
                    : bool(outputs & spitzTemperatureOn);
                const uint8_t samples[] = {spitzRemoteSample(board), spitzBatteryCount(board),
                    uint8_t(temperature ? 210 : 0),
                    uint8_t(board.battery.ExternalPower() ? 128 : 0)};
                const unsigned channel = ((value >> 6) & 1) | ((value >> 4) & 2);
                board.spitzAdcSample = samples[channel];
                board.spitzAdcPhase = 1;
            }
            return 0;
    }
}

struct Device *deviceSetup(enum DeviceType5 type, struct SocPeriphs *sp,
                           struct Reschedule reschedule, struct GetEmuTime getTime,
                           struct Keypad *kp, struct VSD *vsd, uint8_t *nandContent,
                           size_t nandSize, const struct MemoryBuffer *pageBuffer, bool treoBoot) {
    static const struct NandSpecs nandSpecs = {
        .bytesPerPage = 528,
        .blocksPerDevice = 2048,
        .pagesPerBlockLg2 = 5,
        .flags = NAND_FLAG_SAMSUNG_ADDRESSED_VIA_AREAS,
        .devIdLen = 2,
        .devId = {0xec, 0x75},
    };

    struct Device *dev;

    dev = (struct Device *)calloc(1, sizeof(*dev));
    if (!dev) ERR("cannot alloc device");

    dev->type = type;
    dev->battery = BatteryPower{};
    dev->wifi = nullptr;

    dev->gpio = sp->gpio;
    dev->vsd = vsd;

    struct Reschedule deviceReschedule = {.rescheduleCb = devicePrvReschedule, .ctx = dev};

    dev->reschedule = reschedule;

    if (type == deviceTypeH4350 || type == deviceTypeAximX51v || type == deviceTypeA300) return dev;

    if (type == deviceTypeTosa) {
        dev->wm9712L = wm9712LInit(sp->ac97, sp->gpio, -1, -1);
        if (!dev->wm9712L || !tosa::SetupKeypad(kp)) ERR("cannot initialize Tosa controls");
        tosa::Touch(dev->gpio, dev->wm9712L, -1, -1);
        return dev;
    }

    if (treoBoot) {
        dev->treoBoot = true;
        if (deviceTypeIsTreo700p5(type) || type == deviceTypePalmCentro) {
            // Use the BTUART enable as the power signal until the controller's supply pin is known.
            sp->btUart = dev->treoBluetoothUart = sp->uarts[3];
            dev->bcm2035 = bcm2035Init(getTime, nullptr, true);
            bcm2035SetPowerCheck(dev->bcm2035, [](const void* context) {
                return pxaUartRunning(static_cast<const PxaUart*>(context));
            }, sp->btUart, type == deviceTypePalmCentro ? BcmDownload::binary : BcmDownload::shortCommand);
            bcm2035RegisterWithUart(dev->bcm2035, sp->btUart);
            pxaUartSetModeObserver(sp->btUart, [](void* context) {
                bcm2035PowerChanged(static_cast<Bcm2035*>(context));
            }, dev->bcm2035);
        }
        dev->kpc = static_cast<PxaKpc*>(sp->kpc);
        dev->wm9712L = wm9712LInit(sp->ac97, sp->gpio, -1, -1);
        if (!dev->wm9712L || !dev->kpc) ERR("cannot initialise Treo boot peripherals");
        pxaKpcSetDirectKeysActiveHigh(dev->kpc, true);
        wm9712LEnableTreoAudio(dev->wm9712L, getTime);
        const auto sensor = type == deviceTypePalmCentro ? MicronSensor::mt9m112
                            : deviceTypeIsTreo700p5(type) ? MicronSensor::mt9m111
                                                         : MicronSensor::mt9v111;
        dev->mt9v111 = mt9v111Init(sp->i2c, sp->gpio, 82, 83, sensor);
        dev->qci = pxaQciInit(sp->mem, sp->ic, sp->dma, dev->mt9v111, getTime, reschedule);
        pxaGpioSetState(dev->gpio, treoPins(type).ringerSwitch, true);
        if (deviceTypeIsTreo700p5(type)) {
            // Low keeps the SPL in its boot loader.
            pxaGpioSetState(dev->gpio, 3, true);
            // A 1.8 V Samsung K9F1208. The SPL reads all four ID bytes and checks the first two.
            static constexpr NandSpecs specs{528, 4096, 5, NAND_FLAG_SAMSUNG_ADDRESSED_VIA_AREAS, 4,
                                             {0xec, 0x36, 0xa5, 0xc0}};
            dev->nand = directNandInit(sp->mem, deviceReschedule, 0x15000000, 0x14800000, 0x14600000, 0,
                                       sp->gpio, 36, &specs, nandContent, nandSize, pageBuffer);
            if (!directNandMapBurstWindow(dev->nand, sp->mem, 0x14000000, 0x600000)) ERR("cannot map the Treo NAND");
            sp->nand = directNandGetNand(dev->nand);
        }
        return dev;
    }

    if (deviceTypeIsZaurus5(type)) {
        const bool corgi = deviceTypeIsCorgi5(type);
        const bool poodle = deviceTypeIsPoodle5(type);
        dev->spitzNand = spitzNandInit(sp->mem, deviceReschedule, nandContent, nandSize, pageBuffer,
                                      poodle ? SpitzNandModel::slB500 : corgiNandModel(type));
        if (!dev->spitzNand) ERR("cannot initialise Sharp NAND");
        // NAND is on CS3, the upper half of MSC1.
        spitzNandSetBusWidth(dev->spitzNand, [](void* context) {
            return bool(pxaMemCtrlrMsc(static_cast<PxaMemCtrlr*>(context), 1) & (1u << 19));
        }, sp->memCtrl);
        dev->spitzPcmcia = spitzPcmciaInit(sp->mem, sp->gpio, deviceTypeHasZaurusMicrodrive5(type), corgi || poodle);
        if (poodle) {
            dev->poodleMem = sp->mem;
            dev->poodleLocomo = new zaurus::LoCoMo(poodleLocomoBase);
            if (!memRegionAdd(sp->mem, poodleLocomoBase, zaurus::LoCoMo::windowSize,
                [](void* context, uint32_t pa, uint_fast8_t size, bool write, void* value) {
                    auto& board = *static_cast<Device*>(context);
                    const bool handled = board.poodleLocomo->access(pa, size, write, value);
                    pxaGpioSetState(board.gpio, poodleIrq, !board.poodleLocomo->irq());
                    return handled;
                }, dev)) ERR("cannot map Poodle LoCoMo");
            pxaGpioSetState(sp->gpio, poodleIrq, true);
            zaurus::poodle::setHeadphones(sp->gpio, false);
            pxaGpioSetState(sp->gpio, corgiPenIrq, true);
            if (!keypadAddGpioKey(kp, keyIdPower, 0, false))
                ERR("cannot wire Poodle power");
            dev->spitzBatteryDoorLocked = true;
            dev->spitzSsp = sp->ssp;
            if (!pxaSspAddClient(dev->spitzSsp, spitzSspTransfer, dev))
                ERR("cannot attach the Poodle touchscreen");
            attachZaurusWm8731(*dev, sp->i2c, sp->i2s);
            spitzApplyBattery(*dev);
            sp->nand = spitzNandGetNand(dev->spitzNand);
            return dev;
        }
        dev->spitzSsp = corgi ? sp->ssp : sp->ssp2;
        if (!pxaSspAddClient(dev->spitzSsp, spitzSspTransfer, dev))
            ERR("cannot attach the Zaurus SSP devices");
        pxaGpioSetNotif(sp->gpio, spitzAdcSelect, [](void* context, uint32_t, bool, bool high) {
            if (high) static_cast<Device*>(context)->spitzAdcPhase = 0;
        }, dev);
        if (corgi) {
            if (!dev->spitzPcmcia || !keypadAddGpioKey(kp, keyIdPower, 0, false))
                ERR("cannot initialise Corgi board");
            for (unsigned strobe = 0; strobe < 12; ++strobe) keypadDefineRow(kp, strobe, 66 + strobe);
            for (unsigned sense = 0; sense < 8; ++sense) {
                keypadDefineCol(kp, sense, 58 + sense);
                for (unsigned strobe = 0; strobe < 12; ++strobe) {
                    const KeyId key = corgiKey(sense, strobe);
                    if (key != keyInvalid && !keypadAddMatrixKey(kp, key, strobe, sense))
                        ERR("cannot wire a Corgi matrix key");
                }
            }
            dev->spitzBatteryDoorLocked = true;
            for (unsigned pin : {corgiChargeOn, corgiChargeSleep}) {
                pxaGpioSetNotif(sp->gpio, pin, [](void* context, uint32_t, bool, bool) {
                    spitzApplyBattery(*static_cast<Device*>(context));
                }, dev);
            }
            spitzPcmciaObserveGpioOutputs(dev->spitzPcmcia, [](void* context, unsigned) {
                spitzUpdateRemoteIrq(*static_cast<Device*>(context));
            }, dev);
            pxaGpioSetState(sp->gpio, corgiPenIrq, true);
            spitzApplyBattery(*dev);
            attachZaurusWm8731(*dev, sp->i2c, sp->i2s);
            sp->nand = spitzNandGetNand(dev->spitzNand);
            return dev;
        }
        dev->spitzI2c = sp->i2c;
        dev->spitzI2s = sp->i2s;
        dev->spitzCodec = new Wm8750;
        if (!dev->spitzCodec->Attach(dev->spitzI2c)) ERR("cannot attach the Spitz audio codec");
        if (type == deviceTypeAkita) {
            dev->akitaExpander = new Max7310;
            if (!dev->akitaExpander->Attach(dev->spitzI2c, [](void* context) {
                    spitzUpdateAuxPins(*static_cast<Device*>(context));
                }, dev))
                ERR("cannot attach the Akita GPIO expander");
        }
        dev->spitzBatteryDoorLocked = true;
        if (!dev->spitzNand || !dev->spitzPcmcia || !keypadAddGpioKey(kp, keyIdPower, spitzPowerKey, true) ||
            !keypadAddGpioKey(kp, keyIdHotSync, 16, true))
            ERR("cannot initialise Spitz board");
        spitzPcmciaObserveGpioOutputs(dev->spitzPcmcia, [](void* context, unsigned slot) {
            auto& board = *static_cast<Device*>(context);
            if (slot == 0) spitzApplyBattery(board);
            else spitzUpdateAuxPins(board);
        }, dev);
        // Spitz drives 11 strobes high and reads seven sense lines with pull-downs.
        constexpr int8_t strobes[] = {88, 23, 24, 25, 26, 27, 52, 103, 107, 108, 114};
        constexpr int8_t senses[] = {12, 17, 91, 34, 36, 38, 39};
        for (unsigned i = 0; i < std::size(strobes); ++i) keypadDefineRow(kp, i, strobes[i]);
        for (unsigned i = 0; i < std::size(senses); ++i) keypadDefineCol(kp, i, senses[i]);
        for (unsigned sense = 0; sense < std::size(senses); ++sense) {
            for (unsigned strobe = 0; strobe < std::size(strobes); ++strobe) {
                const KeyId key = spitzKey(sense, strobe);
                if (key != keyInvalid && !keypadAddMatrixKey(kp, key, strobe, sense))
                    ERR("cannot wire a Spitz matrix key");
            }
        }
        keypadSetWakeGpio(kp, 0, spitzPowerKey);
        deviceSetSpitzLid(dev, false, false);
        pxaI2sAttach(sp->i2s, dev, [](void* context, uint32_t frame, bool playing, bool msb,
                                      uint32_t numerator, uint32_t denominator) -> uint32_t {
            const auto* board = static_cast<Device*>(context);
            board->spitzCodec->Output(frame, playing, msb, numerator, denominator,
                                       pxaGpioInputLevel(board->gpio, 116),
                                       spitzPcmciaGpioOutputs(board->spitzPcmcia, 0));
            return board->spitzCodec->InputFrame(spitzMicDemand(*board, numerator, denominator));
        }, [](void* context) { static_cast<Device*>(context)->spitzCodec->Boundary(); });
        sp->nand = spitzNandGetNand(dev->spitzNand);
        for (unsigned pin : {1u, 9u, spitzPenIrq, spitzUsbDeviceRole, 83u, 84u, 94u})
            pxaGpioSetState(sp->gpio, pin, true);
        return dev;
    }

    if (deviceTypeIsClieTg5(type)) {
        dev->tg50 = tg50BoardSetup(sp, kp,reschedule,getTime,type);
        return dev;
    }

    if (deviceTypeIsPalmTxBoard5(type)) {
        const bool t5 = type == deviceTypePalmTungstenT5, lifeDrive = type == deviceTypePalmLifeDrive;
        dev->bcm2035 = bcm2035Init(getTime,sp->gpio,true);
        sp->btUart=sp->uarts[3];
        bcm2035RegisterWithUart(dev->bcm2035,sp->btUart);
        for(unsigned pin:{17u,83u})pxaGpioSetNotif(sp->gpio,pin,
            [](void* context,uint32_t,bool,bool){bcm2035PowerChanged(static_cast<Bcm2035*>(context));},dev->bcm2035);
        dev->kpc = static_cast<PxaKpc *>(sp->kpc);
        dev->noRamMarker = 0;
        // TX connects codec GPIO2/IRQ to PXA GPIO27; E2 uses GPIO3/PENDOWN directly.
        dev->wm9712L = wm9712LInit(sp->ac97, sp->gpio, -1, 27);
        if (!dev->wm9712L || !dev->kpc) ERR("cannot initialize TX board");
        if (!keypadAddGpioKey(kp, keyIdPower, lifeDrive ? 12 : 0, lifeDrive)) ERR("cannot initialize TX power key");
        wm9712LsetAuxVoltage(dev->wm9712L, WM9712LauxPinBmon, 4200 / 3);
        if (!lifeDrive) pxaGpioSetState(sp->gpio, 0, true);
        pxaGpioSetState(sp->gpio, 1, true);
        if (!keypadAddGpioKey(kp, keyIdHotSync, 10, false)) ERR("cannot initialize TX HotSync line");  // palmtx.h HOTSYNC_BUTTON_N
        pxaGpioSetState(sp->gpio, 14, true);  // SD absent
        pxaGpioSetState(sp->gpio, 37, true);  // low at boot starts the factory test (MfgTestExt)
        // GPIO90, external power, follows the battery setting (deviceApplyBattery).
        if (t5) {
            // The small ROM writes to the empty chip select 1, as on the Zire 72.
            if (!memRegionAdd(sp->mem, 0x04000000, 0x04000000, emptyBusAccess, dev))
                ERR("cannot map Tungsten T5 chip select 1");
            // SocPXA attaches the DiskOnChip on chip select 0 (palm_doc_board.h).
            // Direct key 7 on GPIO13 reads 1 when pressed. Pressed at reset with two more keys, it makes the
            // boot loader erase the user's volumes.
            pxaKpcSetDirectKeysActiveHigh(dev->kpc, true);
            pxaGpioSetState(sp->gpio, 13, false);
            for (unsigned pin : {80u, 86u}) pxaGpioSetState(sp->gpio, pin, true);  // board ID 3
            pxaGpioSetState(sp->gpio, 15, true);   // no USB cable
            pxaGpioSetState(sp->gpio, 34, false);  // no sound accessory
            pxaGpioSetState(sp->gpio, 39, true);
            return dev;
        }
        if (lifeDrive) {
            wm9712LEnableAdc(dev->wm9712L, getTime);  // built-in microphone, recorded by Voice Memo
            // SocPXA attaches the flash and the Microdrive (lifedrive_board.h).
            // The board ID is 0. The updater's DVT2 boot code and USB driver take 0 or 1.
            for (unsigned pin : {82u, 107u}) pxaGpioSetState(sp->gpio, pin, false);
            pxaGpioSetState(sp->gpio, 3, true);    // no USB cable
            pxaGpioSetState(sp->gpio, 34, false);  // no sound accessory
            pxaGpioSetState(sp->gpio, 39, true);
            sp->soc->wirelessDevice = std::make_unique<LibertasCF>(
                sp->mem, sp->gpio, reschedule, getTime, &sp->soc->networkSimulation, libertasCFLifeDrive);
            dev->wifi = sp->soc->wirelessDevice.get();
            return dev;
        }
        // Board wiring and flash geometry from upstream uARM's devicePalmTX.c.
        static const struct NandSpecs txNandSpecs = {
            .bytesPerPage = 2112, .blocksPerDevice = 1024, .pagesPerBlockLg2 = 6,
            .flags = NAND_HAS_SECOND_READ_CMD, .devIdLen = 5,
            .devId = {0xec, 0xf1, 0x00, 0x95, 0x40},
        };
        dev->nand = directNandInit(sp->mem, deviceReschedule, 0x06000000, 0x05000000,
                                  0x04000000, 0x00ffffff, sp->gpio, 18, &txNandSpecs,
                                  nandContent, nandSize, pageBuffer);
        if (!dev->nand) ERR("cannot initialize TX NAND");
        if (!memRegionAdd(sp->mem, 0xa5fffffc, 4, txNoRamAccess, dev))
            ERR("cannot map TX RAM probe marker");
        pxaGpioSetState(sp->gpio, 13, true);  // no USB cable (palmtx.h USB_DETECT_N)
        sp->soc->wirelessDevice = std::make_unique<LibertasCF>(
            sp->mem, sp->gpio, reschedule, getTime, &sp->soc->networkSimulation);
        dev->wifi = sp->soc->wirelessDevice.get();
        sp->nand = directNandGetNand(dev->nand);
        return dev;
    }

    if (type == DeviceType5::deviceTypeZire72) {
        // XIP NOR, no NAND, Wi-Fi or serial. Pins from the small ROM's GPIO table and Linux palmz72.
        // BCM2035 on the BTUART with power and reset on GPIO17 and 83, as on the TX.
        dev->bcm2035 = bcm2035Init(getTime, sp->gpio, true);
        sp->btUart = sp->uarts[3];
        bcm2035RegisterWithUart(dev->bcm2035, sp->btUart);
        for (unsigned pin : {17u, 83u})
            pxaGpioSetNotif(sp->gpio, pin, [](void* context, uint32_t, bool, bool) {
                bcm2035PowerChanged(static_cast<Bcm2035*>(context));
            }, dev->bcm2035);
        dev->kpc = static_cast<PxaKpc *>(sp->kpc);
        // Direct key 7 (GPIO13, the ROM's key bit 0x2000) reads 1 when pressed; a stuck 1
        // makes a soft reset wait forever for the keys to come up.
        pxaKpcSetDirectKeysActiveHigh(dev->kpc, true);
        dev->noRamMarker = 0;
        dev->nand = nullptr;
        if (!memRegionAdd(sp->mem, 0x04000000, 0x04000000, emptyBusAccess, dev))
            ERR("cannot map Zire 72 chip select 1");
        // OV9640 camera on the standard I2C behind the quick capture interface. The CameraDriver
        // drives PWDN on GPIO56 and pulses RESET on GPIO57 (both active high, 0x20106774 and
        // 0x201067b8). Linux palmz72 names GPIO91 the camera supply; the ROM holds it low as an
        // output whenever the camera runs, so low is taken as on.
        dev->ov9640 = ov9640Init(sp->i2c, sp->gpio, Ov9640Pins{91, false, 57, 56});
        dev->qci = pxaQciInit(sp->mem, sp->ic, sp->dma, dev->ov9640, getTime, reschedule);
        dev->wm9712L = wm9712LInit(sp->ac97, sp->gpio, -1, 27);
        if (!dev->wm9712L || !dev->kpc) ERR("cannot initialize Zire 72 board");
        // Built-in microphone on the codec's MIC1 input, recorded through the PCM-in slots
        // (DRCMR11) by Voice Memo.
        wm9712LEnableAdc(dev->wm9712L, getTime);
        // The power key is on the matrix and on GPIO0, which the DAL reads as pressed when low
        // (0x20093ce4). Held low, a soft reset waits forever for the key to come up.
        if (!keypadAddGpioKey(kp, keyIdPower, 0, false)) ERR("cannot initialize Zire 72 power key");
        wm9712LsetAuxVoltage(dev->wm9712L, WM9712LauxPinBmon, 4200 / 3);
        pxaGpioSetState(sp->gpio, 0, true);   // power key up
        pxaGpioSetState(sp->gpio, 1, true);   // reset button up
        pxaGpioSetState(sp->gpio, 14, true);  // SD absent
        pxaGpioSetState(sp->gpio, 15, false); // USB cable absent (VBUS, active high)
        pxaGpioSetState(sp->gpio, 37, true);  // low starts MfgTestExt's serial test loop
        pxaGpioSetState(sp->gpio, 94, false); // 32 MiB RAM
        pxaGpioSetState(sp->gpio, 99, true);  // low is external power (the charging bolt); deviceApplyBattery sets it
        // GPIO98 high cuts the card's supply (palmz72.h SD_POWER_N). The ROM switches it off
        // between card accesses and starts the card again from CMD0.
        pxaGpioSetNotif(sp->gpio, 98, [](void *context, uint32_t, bool oldState, bool newState) {
            if (newState && !oldState) vsdPowerOff(static_cast<VSD *>(context));
        }, vsd);
        sp->nand = nullptr;
        return dev;
    }

    if (type == deviceTypePalmTungstenC) {
        tungstenCSetup(dev, sp, kp);
        return dev;
    }

    if (type == deviceTypePalmTungstenT3) {
        dev->tungstenT3 = new TungstenT3Board;
        dev->tungstenT3->Attach(*sp, kp);
        sp->btUart = sp->uarts[3];
        dev->bcm2035 = bcm2035Init(getTime);
        bcm2035SetPowerCheck(dev->bcm2035,
            [](const void* board) { return static_cast<const TungstenT3Board*>(board)->BluetoothOn(); }, dev->tungstenT3);
        bcm2035RegisterWithUart(dev->bcm2035, sp->btUart);
        dev->tungstenT3->SetPowerObserver([dev] { bcm2035PowerChanged(dev->bcm2035); });
        sp->nand = nullptr;
        return dev;
    }

    dev->wm9712L = wm9712LInit(sp->ac97, sp->gpio, 50);
    if (!dev->wm9712L) ERR("Cannot init WM9712L");

    if (type == deviceTypeZire31) {
        constexpr std::pair<KeyId, unsigned> keys[] = {
            {keyIdPower, 2}, {keyIdHard1, 13}, {keyIdHard2, 11}, {keyIdSelect, 14},
            {keyIdLeft, 19}, {keyIdRight, 20}, {keyIdDown, 21}, {keyIdUp, 22},
        };
        for (const auto& [key, pin] : keys)
            if (!keypadAddGpioKey(kp, key, pin, false)) ERR("cannot initialise Zire 31 key");
        pxaGpioSetState(sp->gpio, 1, true);
        pxaGpioSetNotif(sp->gpio, 55, [](void* context, uint32_t, bool oldState, bool newState) {
            if (oldState && !newState) vsdPowerOff(static_cast<VSD*>(context));
        }, vsd);
        deviceSetSdCardInserted(dev, false);
        return dev;
    }

    dev->bcm2035 = bcm2035Init(getTime,sp->gpio);

    dev->nand =
        directNandInit(sp->mem, deviceReschedule, 0x04000002UL, 0x04000004UL, 0x04000000UL,
                       0x00fffff9ul, sp->gpio, 79, &nandSpecs, nandContent, nandSize, pageBuffer);
    if (!dev->nand) ERR("Cannot init NAND");

    if (!keypadAddGpioKey(kp, keyIdHard1, 11, false)) ERR("Cannot init hardkey1 (datebook)\n");

    if (!keypadAddGpioKey(kp, keyIdHard2, 13, false)) ERR("Cannot init hardkey2 (address)\n");

    if (!keypadAddGpioKey(kp, keyIdHard3, 7, false)) ERR("Cannot init hardkey3 (ToDo)\n");

    if (!keypadAddGpioKey(kp, keyIdHard4, 5, false)) ERR("Cannot init hardkey4 (Memos)\n");

    if (!keypadAddGpioKey(kp, keyIdDown, 21, false)) ERR("Cannot init down key\n");

    if (!keypadAddGpioKey(kp, keyIdUp, 22, false)) ERR("Cannot init up key\n");

    if (!keypadAddGpioKey(kp, keyIdLeft, 19, false)) ERR("Cannot init left key\n");

    if (!keypadAddGpioKey(kp, keyIdRight, 20, false)) ERR("Cannot init right key\n");

    if (!keypadAddGpioKey(kp, keyIdSelect, 14, false)) ERR("Cannot init select key\n");

    if (!keypadAddGpioKey(kp, keyIdPower, 2, false))  // XXX: change this to tru eot boot with
                                                      // poewr key inverted. press ESC to release.
        ERR("Cannot init power key\n");

    sp->gpio = sp->gpio;

    pxaGpioSetState(sp->gpio, 1, true);  // reset button

    // HotSync line (palmte2.h HOTSYNC_BUTTON_N), high is not in cradle; low for over 5 s fires the FIQ watchdog.
    if (!keypadAddGpioKey(kp, keyIdHotSync, 4, false)) ERR("Cannot init HotSync line\n");

    pxaGpioSetState(sp->gpio, 35, true); // USB cable absent (palmte2.h USB_DETECT_N)
    pxaGpioSetState(sp->gpio, 40, true);  // no hotsync button pressed [??]

    pxaGpioSetState(sp->gpio, 52, true);  // no manufacturing test mode please

    wm9712LsetAuxVoltage(dev->wm9712L, WM9712LauxPinBmon, 4200 / 3);  // main battery is 4.2V

    deviceSetSdCardInserted(dev, false);

    // yes, this is really swapped
    sp->dbgUart = sp->uarts[3];  // BTUART
    sp->btUart = sp->uarts[1];   // HWUART

    sp->nand = directNandGetNand(dev->nand);
    bcm2035RegisterWithUart(dev->bcm2035, sp->btUart);
    for(unsigned pin:{32u,80u})pxaGpioSetNotif(sp->gpio,pin,
        [](void* context,uint32_t,bool,bool){bcm2035PowerChanged(static_cast<Bcm2035*>(context));},dev->bcm2035);

    return dev;
}

void devicePeriodic(struct Device *dev, uint32_t tier) {
    if (dev->tg50) {
        if (tier == DEVICE_PERIODIC_TIER0) tg50BoardPeriodic(dev->tg50);
        return;
    }
    if (dev->spitzNand) {
        if (tier == DEVICE_PERIODIC_TIER0) nandPeriodic(spitzNandGetNand(dev->spitzNand));
        return;
    }
    if (tier == DEVICE_PERIODIC_TIER0) {if(dev->nand)directNandPeriodic(dev->nand);
if(dev->qci)pxaQciPeriodic(dev->qci);
if(dev->wifi)dev->wifi->Tick();
}
}

uint32_t devicePcmQuietPeriods(struct Device *dev) { return dev->wm9712L ? wm9712LQuietPeriods(dev->wm9712L) : 1; }

void devicePcmPeriodic(struct Device *dev) {
    if (dev->wm9712L) wm9712Lperiodic(dev->wm9712L);
    else if (dev->ucb1400) ucb1400Periodic(dev->ucb1400);
}

WM9712L* deviceTosaCodec(Device* dev) {
    return dev->type == deviceTypeTosa ? dev->wm9712L : nullptr;
}

void deviceTouch(struct Device *dev, int x, int y) {
    if (dev->tg50) { tg50BoardTouch(dev->tg50, x, y); return; }
    if (dev->tungstenT3) { dev->tungstenT3->Touch(x, y); return; }
    if (dev->type == deviceTypeTosa) { tosa::Touch(dev->gpio, dev->wm9712L, x, y); return; }
    if (dev->poodleLocomo) {
        dev->spitzPenDown = x >= 0 && y >= 0;
        if (dev->spitzPenDown) {
            // The stock touch driver swaps and scales the ADC channels
            // before Qt maps them to the rotated portrait panel.
            dev->spitzTouchX = 190 + 3600 * std::min(y, 319) / 319;
            dev->spitzTouchY = 3790 - 3590 * std::min(x, 239) / 239;
        }
        pxaGpioSetState(dev->gpio, corgiPenIrq, !dev->spitzPenDown);
        return;
    }
    if (dev->spitzNand) {
        dev->spitzPenDown = x >= 0 && y >= 0;
        if (dev->spitzPenDown) {
            // Panel X increases down the scanout. Panel Y decreases toward the right.
            const int panelY = y == spitzTabletKeyY ? y : std::min(y, 639);
            dev->spitzTouchX = 250 + 3500 * panelY / 639;
            dev->spitzTouchY = 3750 - 3500 * std::min(x, 479) / 479;
        }
        pxaGpioSetState(dev->gpio, deviceTypeIsCorgi5(dev->type) ? corgiPenIrq : spitzPenIrq, !dev->spitzPenDown);
        return;
    }
    if (dev->ucb1400) {
        // The DAL's default calibration puts the LCD at raw X 843 to 111 and raw Y 70 to 683.
        if (x < 0 || y < 0) ucb1400SetPen(dev->ucb1400, -1, -1);
        else ucb1400SetPen(dev->ucb1400, 843 - (1024 * std::min(x, 319) + 223) / 446,
                           70 + (1024 * std::min(y, 319) + 266) / 533);
        return;
    }
    if (!dev->wm9712L) return;
    if (dev->treoBoot) {
        if (x < 0 || y < 0) wm9712LsetPen(dev->wm9712L, -1, -1, 0);
        else wm9712LsetPen(dev->wm9712L, 280 + 10 * x, 3800 - (3450 * y + 159) / 319, 1000);
        return;
    }
    if (deviceTypeIsPalmTxBoard5(dev->type)) {
        if (x < 0 || y < 0) {
            wm9712LsetPen(dev->wm9712L, -1, -1, 0);
        } else {
            // Both ADC axes decrease toward the right/bottom. The TX has no
            // calibration at first boot, so the panel follows the ROM's default
            // calibration: raw X 3749 to 313 across 0..319 and Y 3943 to 124
            // down 0..479, measured with a pen probe.
            const int adcX = 3749 - (3436 * x + 159) / 319;
            const int adcY = 3943 - (3819 * y + 239) / 479;
            // The TX driver treats high resistance readings (>=320) as pen up.
            wm9712LsetPen(dev->wm9712L, adcX, adcY, 100);
        }
        return;
    }
    if (dev->type == DeviceType5::deviceTypeZire72) {
        // Same panel scheme as the TX; the panel runs 320x440, the screen and then the silkscreen
        // below it. The panel follows the ROM's default calibration (PenResetCalibration): raw X
        // 3837 to 397 across 0..319 and Y 3676 to 420 down 0..439, measured with the pen probe.
        // The first-boot calibration then lands every tap where it was made.
        if (x < 0 || y < 0) wm9712LsetPen(dev->wm9712L, -1, -1, 0);
        else wm9712LsetPen(dev->wm9712L, 3837 - (3440 * x + 159) / 319,
                           3676 - (3256 * y + 219) / 439, 100);
        return;
    }
    if (dev->type == deviceTypeZire31) {
        // Palm OS halves the projected coordinates and adds 23 pixels during calibration.
        // The ADC offsets account for both across the LCD and silkscreen.
        if (x < 0 || y < 0) wm9712LsetPen(dev->wm9712L, -1, -1, 0);
        else wm9712LsetPen(dev->wm9712L, 376 + 20 * x, 4095 - (347 + 16 * y), 100);
        return;
    }
    wm9712LsetPen(dev->wm9712L, (x >= 0 && y >= 0) ? 280 + 10 * x : -1,
                  (x >= 0 && y >= 0) ? 210 + 7 * y : -1, 1000);
}

static void treoMatrixKey(PxaKpc* kpc, DeviceType5 type, uint32_t key, bool down) {
    using Matrix = KeyId[7][8];
    // DAL matrix in MKOUT order, with one bit per MKIN line.
    static constexpr Matrix treo650 = {
        {treoKey(8), treoKey(9), keyIdHard1, keyIdHard2, keyIdHard3, keyIdPower,
         treoKey(35), treoKey(33)},
        {keyIdLeft, keyIdRight, keyIdUp, keyIdDown, keyIdSelect, keyIdVolumeUp,
         keyIdVolumeDown, treoKey(20)},
        {keyIdVoice, treoKey(30), treoKey(31), treoKey(32), keyIdHome, treoKey(28),
         treoKey(29), treoKey(19)},
        {treoKey(18), treoKey(21), treoKey(22), treoKey(23), treoKey(24), treoKey(25),
         treoKey(26), treoKey(27)},
        {treoKey(10), treoKey(11), treoKey(12), treoKey(13), treoKey(14), treoKey(15),
         treoKey(16), treoKey(17)},
        {treoKey(0), treoKey(1), treoKey(2), treoKey(3), treoKey(4), treoKey(5),
         treoKey(6), treoKey(7)},
        {treoKey(34), keyInvalid, keyInvalid, keyInvalid, keyInvalid, keyInvalid,
         keyInvalid, keyInvalid},
    };
    // The 680, the 700p from board revision 4 and the 755p from revision 3.
    static constexpr Matrix treo700p = {
        // keyIdHard4 is the green Send key and keyIdPower the red End key.
        {keyIdPower, treoKey(35), keyIdHard1, keyIdHard2, keyIdHard3, keyIdHome,
         keyIdVoice, keyIdHard4},
        {keyIdLeft, keyIdRight, keyIdUp, keyIdDown, keyIdSelect, keyIdVolumeUp,
         keyIdVolumeDown, treoKey(8)},
        {treoKey(20), treoKey(30), treoKey(31), treoKey(32), treoKey(33), treoKey(28),
         treoKey(29), treoKey(19)},
        {treoKey(18), treoKey(21), treoKey(22), treoKey(23), treoKey(24), treoKey(25),
         treoKey(26), treoKey(27)},
        {treoKey(10), treoKey(11), treoKey(12), treoKey(13), treoKey(14), treoKey(15),
         treoKey(16), treoKey(17)},
        {treoKey(0), treoKey(1), treoKey(2), treoKey(3), treoKey(4), treoKey(5),
         treoKey(6), treoKey(7)},
        {treoKey(9), keyInvalid, keyInvalid, keyInvalid, keyInvalid, keyInvalid,
         keyInvalid, keyInvalid},
    };
    if (type == DeviceType5::deviceTypePalmCentro) {
        // The 700p's matrix, with Home and End swapped, and Phone and Send.
        if (key == keyIdPower) key = keyIdHome;
        else if (key == keyIdHome) key = keyIdPower;
        else if (key == keyIdHard1) key = keyIdHard4;
        else if (key == keyIdHard4) key = keyIdHard1;
    }
    const Matrix& matrix = type == DeviceType5::deviceTypeTreo650 ? treo650 : treo700p;
    if (key == keyIdHotSync) {
        pxaKpcDirectKeyChange(kpc, 0, down);
        return;
    }
    if (key == keyInvalid) return;
    for (unsigned col = 0; col < 7; ++col)
        for (unsigned row = 0; row < 8; ++row)
            if (matrix[col][row] == key) pxaKpcMatrixKeyChange(kpc, row, col, down);
}

void deviceKey(struct Device *dev, uint32_t key, bool down) {
    if (auto* locomo = dev->poodleLocomo) {
        const auto position = zaurus::collieKeyPosition(static_cast<KeyId>(key));
        if (position.valid) {
            locomo->setKey(position.row, position.column, down);
            pxaGpioSetState(dev->gpio, poodleIrq, !locomo->irq());
        }
        return;
    }
    if (dev->treoBoot) {
        if (key == keyIdHold) pxaGpioSetState(dev->gpio, treoPins(dev->type).ringerSwitch, !down);
        else treoMatrixKey(dev->kpc, dev->type, key, down);
        return;
    }
    if (dev->tg50) { tg50BoardKey(dev->tg50, key, down); return; }
    if (dev->tungstenT3) { dev->tungstenT3->Key(key, down); return; }
    if (!deviceTypeIsPalmTxBoard5(dev->type) && dev->type != DeviceType5::deviceTypeZire72) return;
    // [MKOUT column][MKIN row]
    static const KeyId txMatrix[3][4] = {
        {keyIdPower, keyIdHard2, keyIdUp, keyIdRight},
        {keyIdHard1, keyIdHard3, keyInvalid, keyInvalid},
        {keyIdSelect, keyIdHard4, keyIdDown, keyIdLeft},
    };
    // The LifeDrive's DAL table at BigDAL 0x48c00. The side buttons are voice (0x214) and rotate (0x215).
    // Keys 3 and 4 are Files and Favorites. The DAL calls them hard 4 and hard 3.
    static const KeyId lifeDriveMatrix[3][4] = {
        {keyInvalid, keyIdHard2, keyIdHard1, keyIdCameraRotate},
        {keyIdHard3, keyIdHard4, keyIdVoice, keyIdSelect},
        {keyIdUp, keyIdRight, keyIdDown, keyIdLeft},
    };
    // Zire 72 keyBits table at NOR 0x6028.
    static const KeyId zireMatrix[3][4] = {
        {keyIdPower, keyIdHard1, keyIdUp, keyIdRight},
        {keyIdHard4, keyIdHard2, keyInvalid, keyInvalid},
        {keyIdSelect, keyIdHard3, keyIdDown, keyIdLeft},
    };
    if (dev->type == DeviceType5::deviceTypeZire72 && key == keyIdVoice) {
        pxaKpcDirectKeyChange(dev->kpc, 7, down);
        return;
    }
    const auto& matrix = dev->type == deviceTypePalmLifeDrive ? lifeDriveMatrix : deviceTypeIsPalmTxBoard5(dev->type) ? txMatrix : zireMatrix;
    for (uint8_t col = 0; col < 3; col++)
        for (uint8_t row = 0; row < 4; row++)
            if (matrix[col][row] != keyInvalid && matrix[col][row] == key)
                pxaKpcMatrixKeyChange(dev->kpc, row, col, down);
}

bool deviceTaskRequired(struct Device *dev, uint32_t tier) {
    if (dev->tg50) return tier==DEVICE_PERIODIC_TIER0&&tg50BoardTaskRequired(dev->tg50);
    if (dev->spitzNand)
        return tier == DEVICE_PERIODIC_TIER0 && nandTaskRequired(spitzNandGetNand(dev->spitzNand));
    if (tier == DEVICE_PERIODIC_TIER0) {
        return (dev->nand && directNandTaskRequired(dev->nand))
            || (dev->qci && pxaQciTaskRequired(dev->qci))
            || (dev->wifi && dev->wifi->NeedsTick())
            ;
    } else {
        return true;
    }
}

void deviceSetAudioQueue(struct Device *dev, struct AudioQueue *audioQueue) {
    if (dev->tg50) { tg50BoardSetAudioQueue(dev->tg50, audioQueue); return; }
    if (dev->tungstenT3) dev->tungstenT3->SetAudioQueue(audioQueue);
    if (dev->spitzCodec) dev->spitzCodec->SetQueue(audioQueue);
    if (dev->corgiCodec) dev->corgiCodec->SetQueue(audioQueue);
    if (dev->wm9712L) wm9712LsetAudioQueue(dev->wm9712L, audioQueue);
    if (dev->ucb1400) ucb1400SetAudioQueue(dev->ucb1400, audioQueue);
}

bool deviceI2sConnected() { return false; }

void deviceSetSdCardInserted(struct Device *dev, bool inserted) {
    if (dev->tg50 || dev->type == deviceTypeH4350 || dev->type == deviceTypeAximX51v ||
        dev->type == deviceTypeA300 || dev->tungstenT3) return;
    if (dev->poodleLocomo) {
        pxaGpioSetState(dev->gpio, zaurus::poodle::sdDetect, !inserted);
        return;
    }
    // The Treo bootloader tests GPLR3 bit 17 for an empty slot.
    const unsigned pin = dev->treoBoot ? 113 : dev->spitzNand ? 9 :
                         (deviceTypeIsPalmTxBoard5(dev->type) || dev->type == deviceTypeZire72 ? 14 :
                          dev->type == deviceTypePalmTungstenC ? 12 : 10);
    pxaGpioSetState(dev->gpio, pin, !inserted);
}

bool devicePanelEnabled(Device *dev) {
    return !dev->tg50 || tg50BoardPanelEnabled(dev->tg50);
}
uint8_t deviceSpitzPanelBrightness(const Device* dev) {
    if (const auto* locomo = dev->poodleLocomo) {
        const bool panelPowered = locomo->gpioOutput(4) && locomo->gpioOutput(5) && locomo->gpioOutput(6);
        if (!panelPowered) return 0;
        const auto& regs = locomo->state().registers;
        const unsigned duty = std::min(zaurus::collieFrontlight(regs[0xc8 / 4], regs[0xcc / 4]), 194u);
        // The reflective LCD remains visible under room light.
        return 48 + duty * (locomo->gpioOutput(9) ? 207 : 177) / 194;
    }

    constexpr uint16_t backlightOn = 1u << 7, backlightCont = 1u << 6;
    constexpr uint8_t panelRails = 7, picturePowerDown = 4;
    const auto& regs = dev->spitzPanelRegisters;
    const uint8_t written = dev->spitzPanelWritten;
    if (((written & (1u << panelPower)) && (regs[panelPower] & panelRails) != panelRails) ||
        (regs[panelPicture] & picturePowerDown)) return 0;

    // Early boot can lack the timing generator's backlight write.
    if (!(written & (1u << panelDuty))) return 255;
    if (deviceTypeIsCorgi5(dev->type)) return unsigned(regs[panelDuty]) * 255 / 31;
    const uint16_t pins = dev->akitaExpander ? dev->akitaExpander->DrivenHigh()
                                             : spitzPcmciaGpioOutputs(dev->spitzPcmcia, 1);
    const uint16_t on = dev->akitaExpander ? akitaBacklightOn : backlightOn;
    const uint16_t cont = dev->akitaExpander ? akitaBacklightCont : backlightCont;
    if (!(pins & on)) return 0;

    // The active-low CONT pin selects the high range. The stock steps skip duty values 17..32.
    const unsigned duty = regs[panelDuty] + (pins & cont ? 0 : 16);
    return std::min(duty, 32u) * 255 / 32;
}

bool deviceSpitzPanelQvga(const Device* dev) {
    return dev->spitzPanelRegisters[panelResolution] & 1;
}

bool deviceHoldSwitchOn(Device *dev) {
    if (dev->treoBoot) return !pxaGpioInputLevel(dev->gpio, treoPins(dev->type).ringerSwitch);
    return dev->tg50 && tg50BoardHoldSwitchOn(dev->tg50);
}

void deviceSetSpitzLid(Device* dev, bool closed, bool swivelled) {
    if (dev->tg50) { tg50BoardSetLid(dev->tg50, closed, swivelled); return; }
    if (deviceTypeIsCorgi5(dev->type)) {
        spitzPcmciaSetGpioInputs(dev->spitzPcmcia, 0, (closed ? corgiHingeA : 0) | (closed || swivelled ? corgiHingeB : 0));
        return;
    }
    pxaGpioSetState(dev->gpio, spitzHingeA, closed);
    pxaGpioSetState(dev->gpio, spitzHingeB, closed || swivelled);
}

bool deviceSpitzLidClosed(const Device* dev) {
    if (dev->tg50) return tg50BoardLidClosed(dev->tg50);
    if (deviceTypeIsCorgi5(dev->type)) return spitzPcmciaGpioInputs(dev->spitzPcmcia, 0) & corgiHingeA;
    return pxaGpioInputLevel(dev->gpio, spitzHingeA);
}

bool deviceSpitzSwivelled(const Device* dev) {
    if (dev->tg50) return tg50BoardScreenTurned(dev->tg50);
    const bool hinge = deviceTypeIsCorgi5(dev->type)
        ? bool(spitzPcmciaGpioInputs(dev->spitzPcmcia, 0) & corgiHingeB)
        : pxaGpioInputLevel(dev->gpio, spitzHingeB);
    return !deviceSpitzLidClosed(dev) && hinge;
}

bool devicePanelUpsideDown(const Device* dev) {
    return dev->tg50 && tg50BoardPanelReversed(dev->tg50) != tg50BoardScreenTurned(dev->tg50);
}

enum DeviceType5 deviceGetType(struct Device *dev) { return dev->type; }

bool deviceMountMicrodrive(Device* dev, const char* path, bool writable, const char* mediaId) {
    return dev->spitzPcmcia && spitzPcmciaMount(dev->spitzPcmcia, path, writable, mediaId);
}

MicrodriveDisk* deviceMicrodrive(Device* dev) {
    return dev->spitzPcmcia ? spitzPcmciaMicrodrive(dev->spitzPcmcia) : nullptr;
}

ClieNxCf* deviceClieNxCf(const Device* dev) {
    return dev->tg50 && deviceTypeIsClieNx73Board5(dev->type) ? tg50BoardCf(dev->tg50) : nullptr;
}
PxaSocketWifi* deviceSocketWifi(Device* dev) {
    if (auto* cf = deviceClieNxCf(dev)) return cf;
    return dev->prismSocket;
}

SpitzPcmcia* deviceSpitzPcmcia(Device* dev) { return dev->spitzPcmcia; }

bool deviceInsertCompactFlash(Device* dev, bool writeProtected) {
    if (auto* cf = deviceClieNxCf(dev)) return cf->InsertStorage(writeProtected);
    return dev->spitzPcmcia && spitzPcmciaInsertCompactFlash(dev->spitzPcmcia, writeProtected);
}

void deviceEjectCompactFlash(Device* dev) {
    if (auto* cf = deviceClieNxCf(dev)) cf->EjectStorage();
    if (dev->spitzPcmcia) spitzPcmciaEjectCompactFlash(dev->spitzPcmcia);
}

bool deviceCompactFlashInserted(const Device* dev) {
    if (const auto* cf = deviceClieNxCf(dev)) return cf->StorageInserted();
    return dev->spitzPcmcia && spitzPcmciaCompactFlashInserted(dev->spitzPcmcia);
}

void deviceSetCompactFlashWriteProtect(Device* dev, bool locked) {
    if (auto* cf = deviceClieNxCf(dev)) cf->SetWriteProtect(locked);
    if (dev->spitzPcmcia) spitzPcmciaSetCompactFlashWriteProtect(dev->spitzPcmcia, locked);
}

void deviceSetCompactFlashSwapOnLoad(Device* dev, bool allow) {
    if (auto* cf = deviceClieNxCf(dev)) cf->SetSwapOnLoad(allow);
    if (dev->spitzPcmcia) spitzPcmciaSetCompactFlashSwapOnLoad(dev->spitzPcmcia, allow);
}

bool deviceSpitzSdPowered(const Device* dev) {
    return dev->spitzPcmcia && spitzPcmciaSdPowered(dev->spitzPcmcia);
}

void deviceObserveSpitzSdPower(Device* dev, void (*callback)(void*), void* context) {
    if (dev->spitzPcmcia) spitzPcmciaObserveSdPower(dev->spitzPcmcia, callback, context);
}

template <bool Loading, typename Helper>
static void poodleLocomoState(Helper& helper, zaurus::LoCoMo& locomo) {
    auto state = locomo.state();
    helper.DoBuffer16(state.registers.data(), state.registers.size())
          .DoBuffer16(state.keys.data(), state.keys.size()).Do16(state.gpioInputs);
    if constexpr (Loading) locomo.restore(state);
}

template <typename T>
void deviceSave(struct Device *dev, T &savestate) {
    if (deviceHasBluetooth(dev)) {
        deviceSyncBluetoothAddress(dev);
        auto chunk = savestate.GetChunk(ChunkType::bluetoothAddress, 0);
        if (!chunk) ERR("cannot allocate Bluetooth address state");
        SaveChunkHelper helper(*chunk);
        helper.DoBuffer(dev->bluetoothAddress.data(), dev->bluetoothAddress.size());
    }
    if (dev->poodleLocomo) {
        auto chunk = savestate.GetChunk(ChunkType::poodleLocomo, 0);
        if (!chunk) ERR("cannot allocate Poodle LoCoMo state");
        SaveChunkHelper helper(*chunk);
        poodleLocomoState<false>(helper, *dev->poodleLocomo);
    }
    if (dev->spitzNand) {
        spitzNandSave(dev->spitzNand, savestate);
        spitzPcmciaSave(dev->spitzPcmcia, savestate);
        auto panel = savestate.GetChunk(ChunkType::spitzPanel, 0);
        if (!panel) ERR("cannot allocate Spitz panel state");
        SaveChunkHelper panelHelper(*panel);
        panelHelper.DoBuffer(dev->spitzPanelRegisters, sizeof(dev->spitzPanelRegisters))
            .Do8(dev->spitzPanelWritten);
        if (dev->spitzCodec) dev->spitzCodec->Save(savestate);
        if (dev->corgiCodec) dev->corgiCodec->Save(savestate);
        if (dev->akitaExpander) dev->akitaExpander->Save(savestate);
        auto chunk = savestate.GetChunk(spitzAdcChunk, 0);
        if (!chunk) ERR("cannot allocate Spitz ADC state");
        SaveChunkHelper helper(*chunk);
        helper.Do(typename decltype(helper)::Pack8() << dev->spitzAdcPhase << dev->spitzAdcSample);
        auto touch = savestate.GetChunk(ChunkType::spitzTouch, 0);
        if (!touch) ERR("cannot allocate Spitz touch state");
        SaveChunkHelper touchHelper(*touch);
        touchHelper.Do16(dev->spitzTouchSample);

        auto remote = savestate.GetChunk(ChunkType::spitzRemote, 0);
        if (!remote) ERR("cannot allocate Spitz remote state");
        SaveChunkHelper remoteHelper(*remote);
        remoteHelper.DoBool(dev->spitzRemoteInserted);
        if (dev->poodleLocomo || deviceTypeIsCorgi5(dev->type)) remoteHelper.DoBool(dev->spitzBatteryDoorLocked);

        return;
    }
    if (dev->tg50) { tg50BoardSave(dev->tg50, savestate); return; }
    if (dev->type == DeviceType5::deviceTypeTX) {
        auto chunk = savestate.GetChunk(ChunkType::palmTx, 0);
        if (!chunk) ERR("cannot allocate TX board state");
        SaveChunkHelper helper(*chunk);
        helper.Do32(dev->noRamMarker);
    }
    if(dev->wifi)dev->wifi->Save(savestate);
    if (dev->prismSocket) dev->prismSocket->Save(savestate);
    if (dev->wm9712L) wm9712Lsave(dev->wm9712L, savestate);
    if (dev->ucb1400) ucb1400Save(dev->ucb1400, savestate);
    if (dev->tungstenT3) dev->tungstenT3->Save(savestate);
    if (dev->ov9640) ov9640Save(dev->ov9640, savestate);
    if (dev->mt9v111) mt9v111Save(dev->mt9v111, savestate);
    if (dev->qci) pxaQciSave(dev->qci, savestate);
    if (dev->nand) directNandSave(dev->nand, savestate);
    if (dev->bcm2035) bcm2035Save(dev->bcm2035, savestate);
}

std::function<void()> deviceCaptureInput(struct Device *dev) {
    if (dev->tiBluetooth) {
        const auto address = dev->bluetoothAddress;
        return [dev, address] {
            dev->bluetoothAddress = address;
            dev->tiBluetooth->SetAddress(address);
        };
    }
    if (dev->tg50) return tg50BoardCaptureInput(dev->tg50);
    if (dev->spitzNand) {
        const auto x = dev->spitzTouchX, y = dev->spitzTouchY;
        const bool down = dev->spitzPenDown;
        const auto remoteKey = dev->spitzRemoteKey;
        return [dev, x, y, down, remoteKey] {
            dev->spitzRemoteKey = remoteKey;
            dev->spitzTouchX = x;
            dev->spitzTouchY = y;
            dev->spitzPenDown = down;
            pxaGpioSetState(dev->gpio, (dev->poodleLocomo || deviceTypeIsCorgi5(dev->type)) ? corgiPenIrq : spitzPenIrq, !down);
        };
    }
    auto touch = dev->wm9712L ? wm9712CaptureInput(dev->wm9712L)
                 : dev->tungstenT3 ? dev->tungstenT3->CaptureInput() : dev->ucb1400 ? ucb1400CaptureInput(dev->ucb1400) : std::function<void()>{};
    auto radio = bcm2035CaptureInput(dev->bcm2035);
    return [touch, radio] { if (touch) touch(); if (radio) radio(); };
}

template <typename T>
void deviceLoad(struct Device *dev, T &loader, bool preserveInput) {
    if (dev->poodleLocomo) {
        auto chunk = loader.GetChunkOrFail(ChunkType::poodleLocomo, 0, "Poodle LoCoMo");
        if (!chunk) return;
        LoadChunkHelper helper(*chunk);
        poodleLocomoState<true>(helper, *dev->poodleLocomo);
        pxaGpioSetState(dev->gpio, poodleIrq, !dev->poodleLocomo->irq());
    }
    if (dev->spitzNand) {
        spitzNandLoad(dev->spitzNand, loader);
        spitzPcmciaLoad(dev->spitzPcmcia, loader, dev->resetting);
        memset(dev->spitzPanelRegisters, 0, sizeof(dev->spitzPanelRegisters));
        dev->spitzPanelWritten = 0;
        if (loader.HasChunk(ChunkType::spitzPanel)) {
            auto panel = loader.GetChunkOrFail(ChunkType::spitzPanel, 0, "Spitz panel");
            if (!panel) return;
            LoadChunkHelper panelHelper(*panel);
            panelHelper.DoBuffer(dev->spitzPanelRegisters, sizeof(dev->spitzPanelRegisters))
                .Do8(dev->spitzPanelWritten);
            for (uint8_t reg : dev->spitzPanelRegisters)
                if (reg > 31) loader.NotifyError();
            if (panel->HasError()) loader.NotifyError();
        }
        if (dev->spitzCodec) dev->spitzCodec->Load(loader);
        if (dev->corgiCodec) dev->corgiCodec->Load(loader);
        if (dev->akitaExpander) dev->akitaExpander->Load(loader);
        if (loader.HasChunk(spitzAdcChunk)) {
            auto chunk = loader.GetChunkOrFail(spitzAdcChunk, 0, "Spitz ADC");
            if (!chunk) return;
            LoadChunkHelper helper(*chunk);
            helper.Do(typename decltype(helper)::Pack8() << dev->spitzAdcPhase << dev->spitzAdcSample);
            if (dev->spitzAdcPhase > 2) loader.NotifyError();
        } else {
            dev->spitzAdcPhase = dev->spitzAdcSample = 0;
        }
        dev->spitzTouchSample = 0;
        if (loader.HasChunk(ChunkType::spitzTouch)) {
            auto touch = loader.GetChunkOrFail(ChunkType::spitzTouch, 0, "Spitz touch");
            if (!touch) return;
            LoadChunkHelper touchHelper(*touch);
            touchHelper.Do16(dev->spitzTouchSample);
            if (touch->HasError() || dev->spitzTouchSample > 4095) loader.NotifyError();
        }
        if (!dev->resetting) {
            dev->spitzRemoteInserted = false;
            if (loader.HasChunk(ChunkType::spitzRemote)) {
                auto remote = loader.GetChunkOrFail(ChunkType::spitzRemote, 0, "Spitz remote");
                if (!remote) return;
                LoadChunkHelper remoteHelper(*remote);
                remoteHelper.DoBool(dev->spitzRemoteInserted);
                if (dev->poodleLocomo || deviceTypeIsCorgi5(dev->type)) remoteHelper.DoBool(dev->spitzBatteryDoorLocked);
                if (remote->HasError()) loader.NotifyError();
            }
        }
        if (!preserveInput || !dev->spitzRemoteInserted) dev->spitzRemoteKey = SpitzRemoteKey::none;
        spitzUpdateRemoteIrq(*dev);
        if (!preserveInput) dev->spitzPenDown = false;
        pxaGpioSetState(dev->gpio, (dev->poodleLocomo || deviceTypeIsCorgi5(dev->type)) ? corgiPenIrq : spitzPenIrq, !dev->spitzPenDown);
        // GPIO90 retains the door position. Z1 kept it pulled high.
        if (!dev->resetting && !dev->poodleLocomo && !deviceTypeIsCorgi5(dev->type))
            dev->spitzBatteryDoorLocked = pxaGpioInputLevel(dev->gpio, spitzBatteryDoor);
        spitzApplyBattery(*dev);
        return;
    }
    // Sessions from before the address was kept have no chunk, and an unused radio saves
    // zeros; both keep the current address.
    if (deviceHasBluetooth(dev) && !dev->resetting && loader.HasChunk(ChunkType::bluetoothAddress)) {
        auto chunk = loader.GetChunkOrFail(ChunkType::bluetoothAddress, 0, "Bluetooth address");
        if (!chunk) return;
        std::array<uint8_t, 6> address{};
        LoadChunkHelper helper(*chunk);
        helper.DoBuffer(address.data(), address.size());
        if (address != std::array<uint8_t, 6>{}) {
            dev->bluetoothAddress = address;
            deviceApplyBluetoothAddress(dev);
        }
    }
    if (dev->tg50) {
        tg50BoardLoad(dev->tg50, loader, preserveInput);
        deviceApplyBattery(dev);
        return;
    }
    if (dev->type == DeviceType5::deviceTypeTX) {
        auto chunk = loader.GetChunkOrFail(ChunkType::palmTx, 0, "Palm TX board");
        if (!chunk) return;
        LoadChunkHelper helper(*chunk);
        helper.Do32(dev->noRamMarker);
    }
    // The Zires and the Tungstens share PXA chunks with the TX and E2, which also save their NAND board state.
    if ((dev->type == deviceTypeZire31 || dev->type == deviceTypeZire72 || deviceTypeIsPxaTungsten5(dev->type)) &&
        (loader.HasChunk(ChunkType::palmTx) || loader.HasChunk(ChunkType::nand))) {
        loader.NotifyError();
        return;
    }
    if(dev->wifi)dev->wifi->Load(loader);
    if (dev->prismSocket) dev->prismSocket->Load(loader);
    if (dev->wm9712L) wm9712Load(dev->wm9712L, loader, preserveInput);
    if (dev->ucb1400) ucb1400Load(dev->ucb1400, loader, preserveInput);
    if (dev->tungstenT3) dev->tungstenT3->Load(loader, preserveInput);
    if (dev->ov9640 && !ov9640Load(dev->ov9640, loader)) return;
    if (dev->mt9v111 && !mt9v111Load(dev->mt9v111, loader)) return;
    if (dev->qci && !pxaQciLoad(dev->qci, loader)) return;
    if (dev->nand) directNandLoad(dev->nand, loader);
    if (dev->bcm2035) bcm2035Load(dev->bcm2035, loader);
    deviceApplyBattery(dev);
}

template void deviceSave<Savestate<ChunkType>>(Device *dev, Savestate<ChunkType> &savestate);
template void deviceSave<SavestateProbe<ChunkType>>(Device *dev,
                                                    SavestateProbe<ChunkType> &savestate);
template void deviceLoad<SavestateLoader<ChunkType>>(Device *dev,
                                                     SavestateLoader<ChunkType> &loader, bool);

void deviceNetworkPeriodic(Device* dev){
    if(dev->wifi)dev->wifi->Poll();
}

void deviceAttachTreoRadio(Device* dev, frondRadio::GsmModem* radio) {
    wm9712LSetTreoRadio(dev->wm9712L, radio);
}

void deviceAttachTreoRadio(Device* dev, frondRadio::CdmaModem* radio) {
    wm9712LSetTreoRadio(dev->wm9712L, radio);
}

void deviceAttachH4350Bluetooth(Device* dev, H4350Board& board, PxaUart* uart, GetEmuTime clock) {
    dev->tiBluetooth = new TiH4Bluetooth(uart, clock, TiH4Bluetooth::Chip::brf6100);
    board.AttachBluetooth(*dev->tiBluetooth);
}

void deviceAttachX51vBluetooth(Device* dev, X51vBoard& board, PxaUart* uart, GetEmuTime clock) {
    dev->tiBluetooth = new TiH4Bluetooth(uart, clock, TiH4Bluetooth::Chip::brf6150);
    board.AttachBluetooth(*dev->tiBluetooth);
}

void deviceAttachTreoBluetooth(Device* dev, Treo650BootBoard& board, GetEmuTime clock) {
    dev->bcm2035 = bcm2035Init(clock, nullptr, true);
    board.ConnectBluetooth(dev->bcm2035);
}

bool deviceSetBluetooth(Device* dev,const std::string& path,std::string& error){
    if(deviceHasBluetooth(dev))deviceSyncBluetoothAddress(dev);
    if(!path.empty() && deviceHasBluetooth(dev) && dev->bluetoothAddress==std::array<uint8_t,6>{}){
        dev->bluetoothAddress=deviceNewBluetoothAddress();deviceApplyBluetoothAddress(dev);
    }
    if(dev->tg50)return tg50BoardBluetooth(dev->tg50)->SetBackend(path,error);
    if (dev->tiBluetooth) return dev->tiBluetooth->SetBackend(path, error);
    if(!dev->bcm2035){error="No Bluetooth controller on this board.";return false;}
    return bcm2035SetBackend(dev->bcm2035,path,error);
}
std::string deviceBluetoothState(Device* dev) {
    if (dev->tiBluetooth) return dev->tiBluetooth->State();
    if (dev->tg50) return tg50BoardBluetooth(dev->tg50)->State();
    return bcm2035BackendState(dev->bcm2035);
}
void deviceBeginBluetoothCheckpoint(Device* dev) {
    if (dev->tiBluetooth) dev->tiBluetooth->BeginCheckpoint();
    else if (dev->tg50) tg50BoardBluetooth(dev->tg50)->BeginCheckpoint();
    else bcm2035BeginCheckpoint(dev->bcm2035);
}
void deviceEndBluetoothCheckpoint(Device* dev, bool sleeping) {
    if (dev->tiBluetooth) dev->tiBluetooth->EndCheckpoint(sleeping);
    else if (dev->tg50) tg50BoardBluetooth(dev->tg50)->EndCheckpoint(sleeping);
    else bcm2035EndCheckpoint(dev->bcm2035, sleeping);
}
void deviceServiceBluetoothReset(Device* dev){if(dev->tg50)tg50BoardBluetooth(dev->tg50)->ServiceReset();}
void deviceSuspendBluetooth(Device* dev) {
    if (dev->tiBluetooth) dev->tiBluetooth->Suspend();
    else if (dev->tg50) tg50BoardBluetooth(dev->tg50)->Suspend();
    else bcm2035Suspend(dev->bcm2035);
}
void deviceBluetoothPinsChanged(Device* dev){if(dev->tg50){tg50BoardBluetooth(dev->tg50)->PinsChanged();return;}bcm2035PowerChanged(dev->bcm2035);}
void deviceBluetoothStateReplaced(Device* dev) {
    if (dev->tiBluetooth) dev->tiBluetooth->Suspend();
    else if (dev->tg50) tg50BoardBluetooth(dev->tg50)->Reset();
    else bcm2035Suspend(dev->bcm2035);
}
void deviceStopBluetooth(Device* dev){
    delete dev->tiBluetooth;
    dev->tiBluetooth = nullptr;
    if(dev->tg50){tg50BoardBluetooth(dev->tg50)->Reset();return;}
    if(!dev->bcm2035)return;
    if (dev->treoBluetoothUart) pxaUartSetModeObserver(dev->treoBluetoothUart, nullptr, nullptr);
    else if (dev->tungstenT3) dev->tungstenT3->SetPowerObserver(nullptr);
    else if (!dev->treoBoot) {
        const bool tx = deviceTypeIsPalmTxBoard5(dev->type) || dev->type == deviceTypeZire72;
        for (unsigned pin : {tx ? 17u : 32u, tx ? 83u : 80u}) pxaGpioSetNotif(dev->gpio, pin, nullptr, nullptr);
    }
    bcm2035Stop(dev->bcm2035);dev->bcm2035=nullptr;
}

void deviceDestroy(Device *dev) {
    if (!dev) return;
    if (dev->poodleLocomo) {
        memRegionRemove(dev->poodleMem, poodleLocomoBase, zaurus::LoCoMo::windowSize, dev);
        delete dev->poodleLocomo;
    }
    if (dev->spitzNand) {
        if (dev->spitzSsp) pxaSspRemoveClient(dev->spitzSsp, dev);
        pxaGpioSetNotif(dev->gpio, spitzAdcSelect, nullptr, nullptr);
        if (deviceTypeIsCorgi5(dev->type))
            for (unsigned pin : {corgiChargeOn, corgiChargeSleep}) pxaGpioSetNotif(dev->gpio, pin, nullptr, nullptr);
        if (dev->spitzCodec) {
            pxaI2cDeviceRemove(dev->spitzI2c, dev->spitzCodec);
            delete dev->spitzCodec;
        }
        if (dev->corgiCodec) {
            pxaI2cDeviceRemove(dev->spitzI2c, dev->corgiCodec);
            delete dev->corgiCodec;
        }
        if (dev->akitaExpander) {
            pxaI2cDeviceRemove(dev->spitzI2c, dev->akitaExpander);
            delete dev->akitaExpander;
        }
        spitzPcmciaDeinit(dev->spitzPcmcia);
        spitzNandDestroy(dev->spitzNand);
    } else if (dev->mt9v111) {
        pxaQciDestroy(dev->qci);
        mt9v111Destroy(dev->mt9v111);
    } else if (dev->tg50) {
        tg50BoardDestroy(dev->tg50);
    } else if (dev->ucb1400) {
        ucb1400Destroy(dev->ucb1400);
        delete dev->prismSocket;
    } else if (dev->tungstenT3) {
        dev->tungstenT3->Detach();
        delete dev->tungstenT3;
    } else if (dev->type != deviceTypeH4350 && dev->type != deviceTypeAximX51v) {
        return;
    }
    free(dev);
}

void deviceBeginReset(Device *dev) { dev->resetting = true; if (dev->tg50) tg50BoardBeginReset(dev->tg50); }
bool deviceResetting(const Device* dev) { return dev->resetting; }
void deviceEndReset(Device *dev) {
    dev->resetting = false;
    if (dev->tg50) tg50BoardEndReset(dev->tg50);
    deviceApplyBattery(dev);
}

void deviceAudioAdvance(Device *dev, uint64_t ns) { if (dev->tg50) tg50BoardAudioAdvance(dev->tg50, ns); }

void deviceAudioSleepReset(Device *dev) { if (dev->tg50) tg50BoardAudioSleepReset(dev->tg50); }

bool deviceTg50IrPowerEnabled(Device *dev) {
    return dev && dev->tg50 && tg50BoardIrPowerEnabled(dev->tg50);
}
bool deviceSpitzIrPowerEnabled(const Device* dev) {
    if (!dev || !dev->spitzPcmcia) return false;
    if (dev->akitaExpander) return dev->akitaExpander->DrivenLow() & akitaIrShutdown;
    // SCOOP #2 PA11 drives the transceiver's active-high shutdown input.
    constexpr uint16_t irShutdown = 1u << 1;
    return spitzPcmciaGpioDrivenLow(dev->spitzPcmcia, 1, irShutdown);
}

void deviceSetTransportObserver(Device *dev, void (*observer)(void *), void *context) {
    if (dev && dev->tg50) tg50BoardSetTransportObserver(dev->tg50, observer, context);
    if (dev && dev->spitzPcmcia) {
        dev->spitzTransportObserver = observer;
        dev->spitzTransportContext = context;
    }
}

void deviceTg50SetUsbCable(Device *dev, bool connected) {
    if (dev && dev->tg50) tg50BoardSetUsbCable(dev->tg50, connected);
}
void deviceTg50SetAccessoryAux(Device *dev, uint16_t mV) {
    if (dev && dev->tg50) tg50BoardSetAccessoryAux(dev->tg50, mV);
}
void deviceTg50SetConnectorEmpty(Device *dev) {
    if (dev && dev->tg50) tg50BoardSetConnectorEmpty(dev->tg50);
}
uint16_t deviceTg50AccessoryAuxCode(Device *dev) { return dev && dev->tg50 ? tg50BoardAccessoryAuxCode(dev->tg50) : 0; }
UsbDevicePort deviceTg50UsbPort(Device *dev) {
    return dev && dev->tg50 ? tg50BoardUsbPort(dev->tg50) : UsbDevicePort{};
}

bool deviceTg50UsbCableAttached(Device *dev) {
    return dev && dev->tg50 && tg50BoardUsbCableAttached(dev->tg50);
}
bool deviceTg50UsbListening(Device *dev) {
    return dev && dev->tg50 && tg50BoardUsbListening(dev->tg50);
}

TungstenT3Board* deviceTungstenT3(Device* dev) { return dev->tungstenT3; }

MemoryStickController* deviceMemoryStick(Device* d){return d&&d->tg50?tg50BoardMemoryStick(d->tg50):nullptr;}

// The TG50's AK4534 or the WM9712L; the WM9712L ignores these unless its ADC model is on.
void deviceSetInputSource(Device *d, const AudioInputSource *s) {
    if (d->spitzCodec) d->spitzCodec->SetInputSource(s);
    else if (d->corgiCodec) d->corgiCodec->SetInputSource(s);
    else if (d->ucb1400) ucb1400SetInputSource(d->ucb1400, s);
    else if (d->tungstenT3) d->tungstenT3->SetInputSource(s);
    else if (d->tg50) tg50BoardSetInputSource(d->tg50, s);
    else if (d->wm9712L) wm9712LSetInputSource(d->wm9712L, s);
}
void deviceFenceInput(Device *d, bool fence) {
    if (d->spitzCodec) d->spitzCodec->FenceInput(fence);
    else if (d->corgiCodec) d->corgiCodec->FenceInput(fence);
    else if (d->ucb1400) ucb1400FenceInput(d->ucb1400, fence);
    else if (d->tungstenT3) d->tungstenT3->FenceInput(fence);
    else if (d->tg50) tg50BoardFenceInput(d->tg50, fence);
    else if (d->wm9712L) wm9712LFenceInput(d->wm9712L, fence);
    if (d->qci) pxaQciFenceSource(d->qci, fence);
}
void deviceDisarmInput(Device *d) {
    if (d->spitzCodec) d->spitzCodec->SetInputSource(nullptr);
    else if (d->corgiCodec) d->corgiCodec->SetInputSource(nullptr);
    else if (d->ucb1400) ucb1400SetInputSource(d->ucb1400, nullptr);
    else if (d->tungstenT3) d->tungstenT3->SetInputSource(nullptr);
    else if (d->tg50) tg50BoardDisarmInput(d->tg50);
    else if (d->wm9712L) wm9712LDisarmInput(d->wm9712L);
    if (d->qci) pxaQciDisarmSource(d->qci);
}

// The camera source follows the microphone's lifetime: off at start, dropped on sleep, reset,
// a load and leaving the app, fenced in checkpoints.
void deviceSetCameraSource(Device *d, const CameraSource *s) {
    if (d->qci) pxaQciSetSource(d->qci, s);
    else if (d->tg50) tg50BoardSetCameraSource(d->tg50, s);
}
bool deviceCameraNeedsFullRate(const Device *d) {
    // During JPEG encoding QCI stops collecting frames but still clocks the sensor.
    return d && d->qci && (deviceTypeIsTreo700p5(d->type) || d->type == deviceTypePalmCentro) &&
           (pxaQciTaskRequired(d->qci) || pxaQciSensorClocked(d->qci));
}
bool deviceHasCamera(Device *d) { return d && (d->qci || (d->tg50 && tg50BoardHasCamera(d->tg50))); }
void deviceCameraSleepReset(Device *d) {
    if (d->qci) pxaQciReset(d->qci);
    else if (d->tg50) tg50BoardCameraSleepReset(d->tg50);
}

AudioInputDemand deviceInputDemand(Device *d) {
    if (d->corgiCodec) {
        uint32_t numerator{}, denominator{};
        pxaI2sGetRate(d->spitzI2s, numerator, denominator);
        return zaurusWm8731MicDemand(*d, false, numerator, denominator);
    }
    if (d->spitzCodec) {
        uint32_t numerator{}, denominator{};
        pxaI2sGetRate(d->spitzI2s, numerator, denominator);
        return spitzMicDemand(*d, numerator, denominator);
    }
    if (d->tg50) return tg50BoardInputDemand(d->tg50);
    if (d->ucb1400) return ucb1400InputDemand(d->ucb1400);
    if (d->tungstenT3) return d->tungstenT3->InputDemand();
    return d->wm9712L ? wm9712LInputDemand(d->wm9712L) : AudioInputDemand{};
}
