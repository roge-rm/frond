#ifndef FROND_SOC_SA11X0_H
#define FROND_SOC_SA11X0_H

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

#include "soc_Windermere.h"
#include "sa1110_dma.h"
#include "sa1110_udc.h"
#include "sa11x0_mcp_audio.h"

class Sa11x0 {
   public:
    static constexpr uint32_t base = 0x80000000, size = 0x40000000;
    static constexpr uint32_t cardBase = 0x20000000, cardEnd = 0x40000000;

    enum class Reset : uint32_t { none, hardware = 1, software = 2, watchdog = 4, sleep = 8 };
    enum class CardSpace { io, attribute, memory };
    using CardAccess = std::function<bool(unsigned, CardSpace, uint32_t, unsigned, bool, uint32_t&)>;

    explicit Sa11x0(bool sa1110, bool livePeripherals = false)
        : sa1110(sa1110), liveDmaUsb(sa1110 && livePeripherals) { reset(Reset::hardware); }
    uint32_t dramDecodeBytes(unsigned bank, unsigned columns) const;
    uint32_t dramControl() const { return memory[0]; }
    uint16_t staticConfig(unsigned chip) const;
    Sa1110Udc& usbDevice() { return udc; }
    Sa1110Dma::Memory dmaMemory;
    void enableJornadaSerial() { jornadaSerial = true; }
    bool dmaArmed() const;
    bool dmaNeedsStep() const;
    bool serviceDma();
    void reset(Reset cause, uint32_t seconds = 0);
    Reset takeReset();
    bool access(uint32_t address, unsigned width, bool write, uint32_t& value);
    bool accessCard(uint32_t address, unsigned width, bool write, uint32_t& value);
    // True if a device advanced to a point that can change the interrupt pins.
    bool advance(uint64_t ns);
    uint64_t nsToEvent() const;
    uint64_t osCounterAfter(uint64_t ns) const;
    uint32_t cpuHz() const;
    bool gpioDrivingLow(unsigned pin) const;
    void setGpio(unsigned pin, bool level, bool detectEdge = true);
    bool receive(unsigned port, uint8_t byte);
    bool gpioLevel(unsigned pin) const;
    uint32_t peripheralOutputs() const { return sleep ? 0 : ppDirection & ppLevel; }
    bool alternateBusGranted() const;
    bool uartRxEnabled(unsigned port) const;
    bool uartRxInterruptEnabled(unsigned port) const;
    bool uartTxEnabled(unsigned port) const;
    bool uartRxRoom(unsigned port) const;
    uint32_t uartBaud(unsigned port) const;
    uint32_t uartFormat(unsigned port) const;
    bool uartSir() const { return uartSelected(1) && (uarts[1].control[4] & 1); }
    bool ser2UartSelected() const { return uartSelected(1); }
    void clearSerialHostPhase(unsigned port) { serialHostLeft[port - 1] = 0; }
    template <class A> void stateInternalSerialHost(A& a, unsigned port) {
        auto& left = serialHostLeft[port - 1];
        a.Do64(left).Require(left <= 1'000'000'000, "internal serial clock");
    }
    unsigned interruptPins() const {
        const uint32_t active = pending() & interruptMask;
        return (active & ~interruptLevel ? 1 : 0) | (active & interruptLevel ? 2 : 0);
    }
    bool irq() const { return interruptPins() & 1; }
    bool fiq() const { return interruptPins() & 2; }
    bool idleWake() const { return pending() & (interruptControl ? interruptMask : UINT32_MAX); }
    bool sleeping() const { return sleep; }
    uint32_t rtcSeconds() const { return rtcCount; }
    void forwardClock(uint64_t seconds);
    template <class A> void state(A& a) {
        a.DoBuffer32(memory, 13).DoBuffer32(usb, 13);
        for (auto& channel : dma) a.DoBuffer32(channel, 8);
        if (liveDmaUsb) {
            udc.state(a);
            for (auto& channel : dma)
                a.Require(channel[3] <= 0xff && channel[5] <= 0x1fff && channel[7] <= 0x1fff, "SA-1110 DMA");
            stateSerialHost(a);
        }
        a.Do32(interruptMask).Do32(interruptLevel).Do32(interruptControl);
        a.Do32(gpioIn).Do32(gpioOut).Do32(gpioDir).Do32(gpioAlt).Do32(gpioRise).Do32(gpioFall).Do32(gpioEdge);
        a.Do32(ppDirection).Do32(ppLevel).Do32(ppAssign).Do32(ppSleep);
        a.Do32(pmStatus).Do32(scratchPad).Do32(wakeEnable).Do32(pmConfig).Do32(pll).Do32(gpioSleep);
        a.Do32(resetStatus).Do32(testControl).DoEnum(resetPending, 9).DoBool(sleep);
        a.Require(resetPending == Reset::none || resetPending == Reset::hardware || resetPending == Reset::software ||
                  resetPending == Reset::watchdog || resetPending == Reset::sleep, "StrongARM reset");
        a.Require(cpuHz() != 0 && interruptControl <= 1, "StrongARM clock and interrupts");
        a.Do32(osCount).DoBuffer32(osMatch, 4).Do32(osStatus).Do32(osEnable).Do32(watchdog).Do64(osRemainder);
        a.Do32(rtcAlarm).Do32(rtcCount).Do32(rtcTrim).Do32(rtcStatus).Do64(rtcRemainder).Do32(rtcTicks);
        a.Require(osRemainder < 1000000000 && rtcRemainder < 1000000000 &&
                  rtcTicks <= (rtcTrim & 0xffff), "StrongARM timer phase");
        a.DoBuffer32(gpClock, 5).DoBuffer32(hssp, 8).DoBuffer32(mcp, 7).Do32(hsspControl).Do32(mcpControl);
        if (mcpCodec) {
            a.Do32(mcpCommand).Do64(mcpLeft);
            a.Require(mcpCommand <= 0x1fffff && mcpLeft <= maxMcpFrameNs(), "StrongARM MCP command");
        }
        for (auto& uart : uarts) {
            a.DoBuffer32(uart.control, 5).Do64(uart.txLeft).Do64(uart.rxIdle).Do8(uart.shifter);
            a.DoBool(uart.overrun).DoBool(uart.idle);
            stateFifo(a, uart.tx, 8);
            stateFifo(a, uart.rx, 12);
        }
        a.DoBuffer32(sspControl, 2).Do32(sspStatus).Do64(sspLeft);
        stateFifo(a, sspTx, 8);
        stateFifo(a, sspRx, 8);
        a.Require(sspTx.empty() == !sspLeft, "StrongARM SSP transmit phase");
        a.DoBuffer32(lcd.control, 4).DoBuffer32(lcd.dbar, 2).DoBuffer32(lcd.current, 2)
            .Do32(lcd.status).Do64(lcd.frameLeft);
    }
    // The 820's serial host phase is saved in its own section, so sessions without it still load.
    bool serialHostSeparate() const { return jornadaSerial && !liveDmaUsb; }
    template <class A> void stateSerialHost(A& a) {
        for (auto& left : serialHostLeft) a.Do64(left).Require(left <= 1'000'000'000, "StrongARM serial clock");
    }
    bool sspReceiveEnabled() const { return sspControl[1] & 1; }
    bool lcdEnabled() const { return !sleep && lcd.on(); }
    uint64_t nsToLcdLine() const;
    uint64_t nsSinceLcdLine() const;

    struct Frame {
        unsigned width = 0, height = 0, depth = 0;
        std::vector<uint16_t> rgb565;
    };
    bool frame(const WinLcdRead& read, Frame& out) const;

    CardAccess card;
    // The last argument is the time left in this advance after the byte.
    std::function<void(unsigned, uint8_t, uint64_t)> serialTx;
    struct SerialHost {
        std::function<bool()> active;
        std::function<uint_fast16_t(uint64_t)> read;
    };
    SerialHost serialHosts[3];
    // The second argument is the nanoseconds from this frame to the end of advance().
    std::function<uint16_t(uint16_t, uint64_t)> sspTransfer;
    std::function<void()> sspStopped;
    // External words per second for boards clocking SSP from a companion.
    std::function<uint32_t()> sspExternalWordRate;
    // Codec register address, write flag and data. Returns the value latched by the codec.
    std::function<uint16_t(unsigned, bool, uint16_t)> mcpCodec;
    std::function<uint16_t(uint16_t, bool, bool, uint32_t, uint32_t)> mcpAudioTransfer;
    struct CodecAudioDirections { bool play, record; };
    std::function<CodecAudioDirections()> mcpAudioDirections;
    uint32_t mcpExternalClock = 0;
    const Sa11x0McpAudio& mcpAudioPort() const { return mcpAudio; }
    template <class A> void stateMcpAudio(A& a) { mcpAudio.state(a, mcpExternalClock); }
    void restoreLegacyMcpAudio() {
        mcpAudio = {};
        mcpAudio.updateClock(mcp[0], mcpControl, mcpExternalClock);
        if (mcpCodec && (mcp[0] & Sa11x0McpAudio::enabledBit)) {
            if (mcpAudioDirections) {
                const auto directions = mcpAudioDirections();
                mcpAudio.directions(directions.play, directions.record);
            } else {
                const uint16_t control = mcpCodec(8, false, 0);
                mcpAudio.directions(control & 0x8000, control & 0x4000);
            }
        }
    }

   private:
    struct Uart {
        uint32_t control[5]{};
        std::deque<uint8_t> tx, rx;
        uint64_t txLeft = 0, rxIdle = 0;
        uint8_t shifter = 0;
        bool overrun = false, idle = false;
        unsigned divisor() const { return ((control[1] & 15) << 8) + (control[2] & 0xff) + 1; }
        uint64_t byteNs() const;
        void start();
        bool receive(uint8_t byte);
        bool access(unsigned reg, bool write, uint32_t& value);
        uint32_t status() const;
        bool interrupt() const;
    };

    struct Lcd {
        uint32_t control[4]{}, dbar[2]{}, current[2]{}, status = 0;
        uint64_t frameLeft = 0;
        bool on() const { return control[0] & 1; }
        bool dual() const { return (control[0] & 0x84) == 4; }
        unsigned width() const { return (control[1] & 0x3f0) + 16; }
        unsigned panelHeight() const { return (control[2] & 0x3ff) + 1; }
        unsigned linesPerFrame() const {
            const uint32_t vertical = control[2];
            return panelHeight() + ((vertical >> 10) & 63) + 1 + ((vertical >> 16) & 255) + (vertical >> 24);
        }
        uint64_t frameNs(uint32_t hz) const;
        void advance(uint64_t ns, uint32_t hz);
        bool access(unsigned reg, bool write, uint32_t& value, uint32_t hz);
        bool interrupt() const;
    };

    uint32_t pending() const;
    uint32_t dmaInterrupts() const;
    bool accessIcp(unsigned reg, bool write, uint32_t& value);
    uint32_t peripheralPins() const;
    bool uartSelected(unsigned index) const {
        return index == 0 ? (gpClock[0] & 1) || (ppAssign & (1u << 12)) :
               index == 1 ? !(hssp[0] & 1) : true;
    }
    bool accessTimers(uint32_t address, bool write, uint32_t& value);
    bool accessSystem(uint32_t address, bool write, uint32_t& value);
    bool accessSerial(uint32_t address, bool write, uint32_t& value);
    bool advanceSerial(uint64_t ns);
    uint64_t serialEvent() const;
    bool advanceRtc(uint64_t ns);
    bool advanceOst(uint64_t ns);

    template <class A, class T> static void stateFifo(A& a, std::deque<T>& fifo, size_t max) {
        std::vector<T> data;
        if constexpr (!A::loading) data.assign(fifo.begin(), fifo.end());
        a.DoVector(data, max);
        if constexpr (A::loading) if (a.ok()) fifo.assign(data.begin(), data.end());
    }

    bool sa1110, liveDmaUsb;
    bool jornadaSerial = false;
    Sa1110Udc udc;
    uint32_t interruptMask = 0, interruptLevel = 0, interruptControl = 0;
    uint32_t gpioIn = 0, gpioOut = 0, gpioDir = 0, gpioAlt = 0;
    uint32_t gpioRise = 0, gpioFall = 0, gpioEdge = 0;
    uint32_t ppDirection = 0, ppLevel = 0, ppAssign = 0, ppSleep = 0;
    uint32_t pmStatus = 0, scratchPad = 0, wakeEnable = 3, pmConfig = 0, pll = 0, gpioSleep = 0;
    uint32_t resetStatus = 0, testControl = 0;
    Reset resetPending = Reset::none;
    bool sleep = false;
    uint32_t osCount = 0, osMatch[4]{}, osStatus = 0, osEnable = 0, watchdog = 0;
    uint64_t osRemainder = 0;
    uint32_t rtcAlarm = 0, rtcCount = 0, rtcTrim = 0, rtcStatus = 0;
    uint64_t rtcRemainder = 0;
    uint32_t rtcTicks = 0;
    uint32_t memory[13]{}, dma[6][8]{}, usb[13]{};
    // A codec command and its reply fit within two 64-bit frames.
    static constexpr uint64_t mcpFrameNs(uint32_t clock) {
        return (128'000'000'000ull + clock - 1) / clock;
    }

    uint64_t maxMcpFrameNs() const {
        return mcpFrameNs(mcpExternalClock ? mcpExternalClock / 4 : 9'584'640);
    }
    bool dmaRequestLive(unsigned request) const;
    bool dmaChannelLive(const uint32_t (&channel)[8]) const;
    Sa11x0McpAudio mcpAudio;
    uint32_t mcpCommand = 0;
    uint64_t mcpLeft = 0;
    uint32_t gpClock[5]{}, hssp[8]{}, mcp[7]{}, hsspControl = 0, mcpControl = 0;
    Uart uarts[3];
    uint64_t serialHostLeft[3]{};
    uint32_t sspControl[2]{}, sspStatus = 0;
    std::deque<uint16_t> sspTx, sspRx;
    uint64_t sspLeft = 0;
    uint64_t sspWordNs() const;
    Lcd lcd;
};

#endif
