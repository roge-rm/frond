//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "mmiodev_TG50uc.h"
#include "clie_gauge.h"
#include <string.h>
#include <array>
#include <functional>
#include <stdlib.h>
#include "cputil.h"
#include "Tg50Chunks.h"
#include "Tg50Trace.h"
#include "savestate/savestateAll.h"


// TG50 enables +0xa8 for active-low key presses; +0x80 selects rising edges.
//0x100 seems to need to contain 'GA' (it contains 'IO' when an io interrupt has ben triggered it seems)
//0x0c (gpioD lower 4 bits) seems to be device revision id in lower 4 bits. nonzero is required to consider reading battery voltage at all

//164 is also likely an interrupt status word, with mask at 0x140 (or reversed)

//if 100 has 'IO' then irqs are masked by writing 1 to 0x170. unmasked by setting bit 0x0002 in 0x170
// in all cases, also 0x120 has mask which can be read and set (more than bit)

//184, 188, 18c is IRC stuff

//state on a normal clie:
/*	GPIO PORT/REG	00		20		40		60		80		a0		c0		120
	0				e13d	1e40	0000	0000	a010	a110	0000	a110
	1				aaec	9fef	0000	0000	0000	0000	0000	0000
	2				ff00	00ff	0000	0000	ff00	ff00	0000	ff00
	3				0004	0000	0000	0000	0000	0000	0000	0000

	it is thus clear that each gpio port has 8 registers controlling it
	@0x000 is readable input state reg
	@0x020 is direction (1 = out)
	@0x040 is w1 "set hi" reg
	@0x060 is w1 "set lo" reg
	@0x080 is rising edge detect
	@0x0a0 is falling edge detect
	@0x0c0 is accumulates triggered edges, w1c
	@0x120 is whether triggered edges interrupt the main cpu!
*/


#define TG50_UC_BASE	0x08000000ul
#define TG50_UC_SIZE 	0x0220


struct TG50ucGpioPort {
	//sure
	uint16_t latches;
	uint16_t inputs;
	uint16_t direction;
	uint16_t detectRise;
	uint16_t detectFall;
	uint16_t edgesDetected;
	uint16_t edgesCausingIrq;

	//calced
	uint16_t curState, prevState;
};


struct TG50uc {

	struct PxaGpio *gpio;
	int8_t gpioChangeIrqNo;
    int8_t gpioIoIrqNo;

	struct TG50ucGpioPort port[4];			//gpio[3] has revision straps on low 4 bits

    void (*soundAccess)(void*, uint32_t, bool, uint32_t&);
    void* soundContext;
    void (*outputObserver)(void *);
    void *outputContext;
    uint16_t observedMask[4], observedDirection[4], observedHigh[4];
	bool keys[8][8];
	uint32_t keyVals[8][8];
    bool tabletKeys, chargerRegisters;
    uint32_t charger[24];
    ClieBatteryGauge gauge;
    GetEmuTime gaugeTime;
    bool gaugeCharging, gaugeDischarging;
};



static void tg50ucPrvRecalcGpioVals(struct TG50uc *uc, struct TG50ucGpioPort *port);

static bool tg50ucPrvTabletKeysActive(const struct TG50uc *uc) {
    constexpr uint16_t lid = 1u << 10 | 1u << 11;
    return uc->tabletKeys && !(uc->port[0].inputs & lid);
}

static uint16_t tg50ucPrvMatrixInputs(const struct TG50uc *uc)
{
    uint16_t senses = 0xff00;
    // Sense lines 1, 2, 4 and 6 of row 0 are app keys 1 to 4. The tablet row has them the other way round.
    constexpr uint8_t appSenses = 0x56;
    const bool tablet = tg50ucPrvTabletKeysActive(uc);
    if (tablet && (uc->port[0].direction & 8) && !(uc->port[0].latches & 8)) {
        constexpr uint8_t app[4] = {1, 2, 4, 6};
        for (unsigned i = 0; i < 4; ++i)
            if (uc->keys[0][app[i]]) senses &= ~(1u << (app[3 - i] + 8));
    }
    for (unsigned col = 0; col < 8; ++col) {
        bool drivenLow = false, drivenHigh = false;
        for (unsigned row = 0; row < 8; ++row) {
            if (!(uc->port[2].direction & (1u << row)) || !uc->keys[row][col]) continue;
            if (tablet && row == 0 && (appSenses & (1u << col))) continue;
            if (uc->port[2].latches & (1u << row)) drivenHigh = true;
            else drivenLow = true;
        }
        // Keep uARM's high result for conflicting row drivers.
        if (drivenLow && !drivenHigh) senses &= ~(1u << (col + 8));
    }
    return (uc->port[2].inputs & 0x00ff) | senses;
}

static void tg50ucPrvRecalcKeypadMatrix(struct TG50uc *uc) {
    uc->port[2].inputs = tg50ucPrvMatrixInputs(uc);
    tg50ucPrvRecalcGpioVals(uc, &uc->port[2]);
}

static void tg50ucPrvRecalcGpioIrqs(struct TG50uc *uc)
{
    const bool keys = uc->port[2].edgesDetected & uc->port[2].edgesCausingIrq;
    const bool io = (uc->port[0].edgesDetected & uc->port[0].edgesCausingIrq) ||
                    (uc->port[1].edgesDetected & uc->port[1].edgesCausingIrq);
    if (uc->gpioChangeIrqNo >= 0)
        pxaGpioSetState(uc->gpio, uc->gpioChangeIrqNo, !keys);
    if (uc->gpioIoIrqNo >= 0)
        pxaGpioSetState(uc->gpio, uc->gpioIoIrqNo, !io);
}

static void tg50ucPrvRecalcGpioVals(struct TG50uc *uc, struct TG50ucGpioPort *port)
{
	uint16_t diff, wentHi, wentLo;

	port->prevState = port->curState;
	port->curState = (port->latches & port->direction) | (port->inputs & ~port->direction);

	diff = port->prevState ^ port->curState;
	wentHi = diff & port->curState;
	wentLo = diff & port->prevState;

	port->edgesDetected |= wentLo & port->detectFall;
	port->edgesDetected |= wentHi & port->detectRise;
	tg50ucPrvRecalcGpioIrqs(uc);
}

static void tg50ucNotifyOutputs(TG50uc *uc) {
    bool changed = false;
    for (unsigned i = 0; i < 4; ++i) {
        const uint16_t direction = uc->port[i].direction & uc->observedMask[i];
        const uint16_t high = uc->port[i].latches & direction;
        changed |= direction != uc->observedDirection[i] || high != uc->observedHigh[i];
        uc->observedDirection[i] = direction;
        uc->observedHigh[i] = high;
    }
    if (changed && uc->outputObserver) uc->outputObserver(uc->outputContext);
}
bool tg50ucGpioIsOutput(const TG50uc *uc, unsigned port, unsigned pin) {
    return uc && port < 4 && pin < 16 && (uc->port[port].direction & (1u << pin));
}
void tg50ucSetOutputObserver(TG50uc *uc, const uint16_t masks[4], void (*observer)(void *), void *context) {
    uc->outputObserver = nullptr;
    for (unsigned i = 0; i < 4; ++i) uc->observedMask[i] = masks[i];
    tg50ucNotifyOutputs(uc);
    uc->outputContext = context;
    uc->outputObserver = observer;
}

void tg50ucReset(struct TG50uc *uc)
{
    for (auto &port : uc->port) {
        port.direction = port.latches = port.detectRise = port.detectFall = 0;
        port.edgesDetected = port.edgesCausingIrq = 0;
    }
    memset(uc->charger, 0, sizeof(uc->charger));
    // Reset keeps the external switches and keys, but releases all row drivers.
    tg50ucPrvRecalcKeypadMatrix(uc);
    for (auto &port : uc->port)
        port.prevState = port.curState = port.inputs;
    tg50ucPrvRecalcGpioIrqs(uc);
    tg50ucNotifyOutputs(uc);
}

static bool tg50ucPrvMemAccessF(void* userData, uint32_t pa, uint_fast8_t size, bool write, void* buf)
{
	struct TG50uc *uc = (struct TG50uc*)userData;
	bool handled = true;
	uint32_t val = 0;

	pa -= TG50_UC_BASE;


	if (size == 4) {

		if (write)
			val = *(uint32_t*)buf;

		switch (pa) {
			case 0x00:	//GPIOA state (RO)
			case 0x04:	//GPIOB state (RO)
			case 0x08:	//GPIOC state (RO)
			case 0x0c:	//GPIOD state (RO)
				if (write)
					handled = false;
				else
					val = uc->port[(pa >> 2) & 3].curState;
				break;

			case 0x20:	//GPIOA direction (RW)
			case 0x24:	//GPIOD direction (RW)
			case 0x28:	//GPIOC direction (RW)
			case 0x2c:	//GPIOD direction (RW)
                if (write) {
                    auto &port = uc->port[(pa >> 2) & 3];
                    port.direction = val;
                    if (((pa >> 2) & 3) == 2) tg50ucPrvRecalcKeypadMatrix(uc);
                    else if (tg50ucPrvTabletKeysActive(uc) && ((pa >> 2) & 3) == 0) {
                        tg50ucPrvRecalcGpioVals(uc, &port);
                        tg50ucPrvRecalcKeypadMatrix(uc);
                    }
                    else tg50ucPrvRecalcGpioVals(uc, &port);
                } else val = uc->port[(pa >> 2) & 3].direction;
				break;

			case 0x40:	//GPIOA set (reads give the latches)
			case 0x44:	//GPIOB set (reads give the latches)
			case 0x48:	//GPIOC set (reads give the latches)
			case 0x4c:	//GPIOD set (reads give the latches)
				if (!write)
					val = uc->port[(pa >> 2) & 3].latches;  // the NX60 and NX70V USB driver reads port B's
				else {
					uc->port[(pa >> 2) & 3].latches |= val;
					tg50ucPrvRecalcKeypadMatrix(uc);
					tg50ucPrvRecalcGpioVals(uc, &uc->port[(pa >> 2) & 3]);
				}
				break;

			case 0x60:	//GPIOA clear (WO)
			case 0x64:	//GPIOB clear (WO)
			case 0x68:	//GPIOC clear (WO)
			case 0x6c:	//GPIOD clear (WO)
				if (!write)
					handled = false;
				else {
					uc->port[(pa >> 2) & 3].latches &=~ val;
					tg50ucPrvRecalcKeypadMatrix(uc);
					tg50ucPrvRecalcGpioVals(uc, &uc->port[(pa >> 2) & 3]);
				}
				break;

			case 0x80:	//GPIOA risingEdgeDetect (RW)
			case 0x84:	//GPIOA risingEdgeDetect (RW)
			case 0x88:	//GPIOA risingEdgeDetect (RW)
			case 0x8c:	//GPIOA risingEdgeDetect (RW)
				if (write)
					uc->port[(pa >> 2) & 3].detectRise = val;
				else
					val = uc->port[(pa >> 2) & 3].detectRise;
				break;

			case 0xa0:	//GPIOA fallingEdgeDetect (RW)
			case 0xa4:	//GPIOA fallingEdgeDetect (RW)
			case 0xa8:	//GPIOA fallingEdgeDetect (RW)
			case 0xac:	//GPIOA fallingEdgeDetect (RW)
				if (write)
					uc->port[(pa >> 2) & 3].detectFall = val;
				else
					val = uc->port[(pa >> 2) & 3].detectFall;
				break;

			case 0xc0:	//GPIOA edgesDetected (R, w1c)
			case 0xc4:	//GPIOB edgesDetected (R, w1c)
			case 0xc8:	//GPIOC edgesDetected (R, w1c)
			case 0xcc:	//GPIOD edgesDetected (R, w1c)
				if (write) {
					uc->port[(pa >> 2) & 3].edgesDetected &=~ val;
					tg50ucPrvRecalcGpioIrqs(uc);
				}
				else
					val = uc->port[(pa >> 2) & 3].edgesDetected;
				break;

			case 0x100:	//version query?
				if (write)
					handled = false;
				else
					val = 0x4741;	//'GA'
				break;

			case 0x120:	//GPIOA edgeDetectCausesIrq (RW)
			case 0x124:	//GPIOB edgeDetectCausesIrq (RW)
			case 0x128:	//GPIOC edgeDetectCausesIrq (RW)
			case 0x12c:	//GPIOD edgeDetectCausesIrq (RW)
				if (write) {
					uc->port[(pa >> 2) & 3].edgesCausingIrq = val;
					tg50ucPrvRecalcGpioIrqs(uc);
				}
				else
					val = uc->port[(pa >> 2) & 3].edgesCausingIrq;
				break;

			//high-power ir things
			case 0x180:
			case 0x184:
			case 0x188:
			case 0x18c:
			case 0x194:
				//fallthrough

			case 0x140:
			case 0x164:
			case 0x210:		//same as reset ???
				break;

			case 0x200:
			case 0x204:
                if (uc->soundAccess) uc->soundAccess(uc->soundContext, pa, write, val);
				break;

			default:
                if (uc->chargerRegisters && pa >= 0x1a0 && pa < 0x200 && !(pa & 3)) {
                    auto &reg = uc->charger[(pa - 0x1a0) / 4];
                    // The two gauge channels. Bit 3 of a status register is no reply, as from the empty second one.
                    if (pa == 0x1c0 && !write) val = 0;
                    else if (pa == 0x1e0 && !write) val = 8;
                    else if (write) {
                        reg = val;
                        const uint32_t address = uc->charger[10], data = uc->charger[11];
                        if (pa == 0x1c4)
                            uc->gauge.advance(address, uc->gaugeTime.getTimeF(uc->gaugeTime.userdata),
                                              uc->gaugeCharging, uc->gaugeDischarging);
                        if (pa == 0x1c4 && val == 0x15) uc->charger[12] = uc->gauge.read(address);
                        if (pa == 0x1c4 && val == 0x19) uc->gauge.write(address, uint8_t(data));
                    }
                    else val = reg;
                    break;
                }
				handled = false;
				break;
		}

		if (!write)
			*(uint32_t*)buf = val;

		if (handled) {

			if (write)
				TG50_TRACE( " * UC 0x%08lx -> [0x%08lx]\n", (unsigned long)val, (unsigned long)pa);
			else
				TG50_TRACE( " * UC [0x%08lx] -> 0x%08lx\n", (unsigned long)pa, (unsigned long)val);
		}
		else {

			if (write)
				TG50_TRACE( " * UC 0x%08lx -> [0x%08lx] FAILED\n", (unsigned long)val, (unsigned long)pa);
			else
				TG50_TRACE( " * UC [0x%08lx] -> (4 bytes) FAILED\n", (unsigned long)pa);
		}

        if (handled && write) tg50ucNotifyOutputs(uc);
		return handled;
	}
	else if (size == 1) {

        if (pa == 0x210 && write && *(uint8_t*)buf == 0xff) {
            // The startup command also runs on resume; GPIO configuration stays powered.
            return true;
        }

		if (write)
			TG50_TRACE( " * UC 0x%02x -> [0x%08x] FAILED\n", *(uint8_t*)buf, pa);
		else
			TG50_TRACE( " * UC [0x%08x] -> (1 byte) FAILED\n", pa);

		return false;
	}
	else {

		TG50_TRACE( "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__, write ? "write" : "read", size, (unsigned long)pa);
		return false;
	}

	return true;
}

struct TG50uc* tg50ucInit(struct ArmMem *physMem, struct PxaGpio *gpio, int8_t gpioChangeIrqNo, const uint32_t *keyMap, int8_t gpioIoIrqNo)
{
	struct TG50uc *uc = (struct TG50uc*)malloc(sizeof(*uc));
	unsigned r, c;

	if (!uc)
		ERR("cannot alloc TG50's UC");

	memset(uc, 0, sizeof (*uc));

	uc->gpio = gpio;
	uc->gpioChangeIrqNo = gpioChangeIrqNo;
    uc->gpioIoIrqNo = gpioIoIrqNo;

	tg50ucReset(uc);

	tg50ucGpioSetInState(uc, 0, 4, true);	//hold switch off
	tg50ucGpioSetInState(uc, 0, 13, true);	//not charging (A13 low = charging)
	tg50ucGpioSetInState(uc, 0, 14, true);	//no external power (A14 and A2 both low = external power)
	tg50ucGpioSetInState(uc, 0, 15, true);	//headphones removed
	tg50ucGpioSetInState(uc, 3, 2, true);	//revision 4 (0100)

	for (r = 0; r < 8; r++) {
		for (c = 0; c < 8; c++)
			uc->keyVals[r][c] = *keyMap++;
	}

	if (!memRegionAdd(physMem, TG50_UC_BASE, TG50_UC_SIZE, tg50ucPrvMemAccessF, uc))
		ERR("cannot add TG50's UC to MEM\n");

	return uc;
}

void tg50ucSetSoundAccess(TG50uc* uc, void (*access)(void*, uint32_t, bool, uint32_t&), void* context) {
    uc->soundAccess = access;
    uc->soundContext = context;
}

void tg50ucRestoreSoundIrq(TG50uc* uc, bool high) {
    constexpr uint16_t mask = 1u << 8;
    auto& port = uc->port[0];
    if (bool(port.inputs & mask) == high) return;
    port.inputs = (port.inputs & ~mask) | (high ? mask : 0);
    const auto value = ((port.latches & port.direction) | (port.inputs & ~port.direction)) & mask;
    port.curState = (port.curState & ~mask) | value;
    port.prevState = (port.prevState & ~mask) | value;
}

void tg50ucGpioSetInState(struct TG50uc *uc, unsigned port, unsigned pin, bool hi)
{
	if (port >= 4 || pin >= 16) return;
	// An unchanged pin leaves the port as it is: a recalc would still move prevState, and the battery
	// setting is put back after every load.
	if (!(uc->port[port].inputs & (1u << pin)) == !hi) return;
	if (hi)
		uc->port[port].inputs |= 1 << pin;
	else
		uc->port[port].inputs &=~ (1 << pin);

	tg50ucPrvRecalcGpioVals(uc, &uc->port[port]);
	if (uc->tabletKeys && port == 0 && (pin == 10 || pin == 11)) tg50ucPrvRecalcKeypadMatrix(uc);
}

void tg50ucEnableTabletKeys(TG50uc *uc) { uc->tabletKeys = true; }
void tg50ucEnableChargerRegisters(TG50uc *uc, GetEmuTime time) {
    uc->chargerRegisters = true;
    uc->gauge = {};
    uc->gaugeTime = time;
    uc->gaugeCharging = false;
    uc->gaugeDischarging = true;
}
void tg50ucSetGaugeCharging(TG50uc *uc, bool externalPower, bool charging) {
    uc->gaugeCharging = charging;
    uc->gaugeDischarging = !externalPower;
    // The NZ90 also has A2, low on external power. Its battery screen goes by it.
    if (uc->chargerRegisters) tg50ucGpioSetInState(uc, 0, 2, !externalPower);
}
void tg50ucSetGaugeBattery(TG50uc *uc, unsigned percent, unsigned millivolts) {
    if (uc->chargerRegisters) uc->gauge.setBattery(percent, millivolts);
}

bool tg50ucGpioInState(const TG50uc *uc, unsigned port, unsigned pin) {
    return port < 4 && pin < 16 && (uc->port[port].inputs & (1u << pin));
}
bool tg50ucGpioState(const TG50uc *uc, unsigned port, unsigned pin) {
    return port < 4 && pin < 16 && (uc->port[port].curState & (1u << pin));
}

void tg50ucSetKeyPressed(struct TG50uc *uc, uint32_t sdlKey, bool pressed)
{
	bool changed = false;
	unsigned r, c;

	for (r = 0; r < 8; r++) {
		for (c = 0; c < 8; c++) {
			if (sdlKey && uc->keyVals[r][c] == sdlKey) {
				if (!uc->keys[r][c] != !pressed) {

					changed = true;
					uc->keys[r][c] = pressed;
				}
			}
		}
	}

	if (changed)
		tg50ucPrvRecalcKeypadMatrix(uc);
}

void tg50ucDestroy(TG50uc *uc) { free(uc); }
void tg50ucRefreshIrq(TG50uc *uc) { tg50ucPrvRecalcGpioIrqs(uc); tg50ucNotifyOutputs(uc); }
std::function<void()> tg50ucCaptureInput(TG50uc *uc) {
    std::array<bool, 64> keys{};
    for (unsigned i = 0; i < 64; ++i) keys[i] = uc->keys[i / 8][i % 8];
    return [uc, keys] {
        for (unsigned i = 0; i < 64; ++i) uc->keys[i / 8][i % 8] = keys[i];
    };
}

template <typename H> static void tg50ucState(TG50uc &state, H &h) {
    for (auto &p : state.port) { h.Do16(p.latches).Do16(p.inputs).Do16(p.direction).Do16(p.detectRise).Do16(p.detectFall).Do16(p.edgesDetected).Do16(p.edgesCausingIrq).Do16(p.curState).Do16(p.prevState); }
    for (auto &row : state.keys) for (auto &key : row) h.DoBool(key);
    if (state.chargerRegisters) {
        for (auto &reg : state.charger) h.Do32(reg);
        state.gauge.state(h);
    }
}
template <typename T> void tg50ucSave(TG50uc *uc, T &savestate) {
    auto *chunk = savestate.GetChunk(tg50UcChunk, 0);
    if (!chunk) ERR("cannot allocate TG50 model state");
    SaveChunkHelper h(*chunk);
    tg50ucState(*uc, h);
}
template <typename T> bool tg50ucLoad(TG50uc *uc, T &loader, bool preserveInput) {
    auto *chunk = loader.GetChunkOrFail(tg50UcChunk, 0, "TG50 tg50uc");
    if (!chunk) return false;
    auto next = *uc;
    LoadChunkHelper h(*chunk);
    tg50ucState(next, h);
    if (chunk->HasError()) { loader.NotifyError(); return false; }
    // Host input is restored separately before rollback loading.
    if (preserveInput) memcpy(next.keys, uc->keys, sizeof(next.keys));
    else memset(next.keys, 0, sizeof(next.keys));
    *uc = next;
    if (!preserveInput) {
        auto &port = uc->port[2];
        port.inputs = tg50ucPrvMatrixInputs(uc);
        port.prevState = port.curState = (port.latches & port.direction) | (port.inputs & ~port.direction);
    }
    // Board refreshes output pins after GPIO, IC and all models have loaded.
    return true;
}
template void tg50ucSave<Savestate<ChunkType>>(TG50uc*, Savestate<ChunkType>&);
template void tg50ucSave<SavestateProbe<ChunkType>>(TG50uc*, SavestateProbe<ChunkType>&);
template bool tg50ucLoad<SavestateLoader<ChunkType>>(TG50uc*, SavestateLoader<ChunkType>&, bool);
