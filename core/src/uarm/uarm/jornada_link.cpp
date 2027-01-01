#include "jornada_link.h"

#include <optional>

#include "sa1110_wince_machine.h"
#include "zaurus_collie_board.h"

namespace {
constexpr unsigned infraredUart = 2, cableUart = 3;
constexpr unsigned cablePowerPin = 8, dcdPin = 15, dtrPin = 17, ctsPin = 18, rtsPin = 19;
constexpr uint32_t cablePower820 = 1u << 12, infraredModePin = 1u << 14;

class ByteTime {
   public:
    ByteTime(std::optional<uint64_t>& clock, uint64_t time) : clock(clock), previous(clock) { clock = time; }
    ~ByteTime() { clock = previous; }

   private:
    std::optional<uint64_t>& clock;
    std::optional<uint64_t> previous;
};
}

struct JornadaLink::Ports {
    Ports(Sa1110WinCeMachine& machine, bool jornada820, bool collie)
        : machine(machine), jornada820(jornada820),
          collie(collie ? &static_cast<zaurus::CollieBoard&>(machine.board()) : nullptr), serial(*this), infrared(*this) {}

    Sa11x0& soc() const { return machine.peripherals(); }
    uint64_t now() const { return byteTime.value_or(machine.nanoseconds()); }
    uint64_t atByte(uint64_t remainingNs) const { return machine.nanoseconds() - remainingNs; }
    bool cablePowered() const {
        return !soc().sleeping() && (collie || (jornada820 ? (soc().peripheralOutputs() & cablePower820) != 0
                                                           : soc().gpioLevel(cablePowerPin)));
    }

    Sa1110WinCeMachine& machine;
    const bool jornada820;
    zaurus::CollieBoard* const collie;
    std::optional<uint64_t> byteTime;

    struct Serial final : HostUartPort {
        explicit Serial(Ports& ports) : ports(ports) {}

        bool Attach(Read nextRead, Write nextWrite, Active nextActive, Detached nextDetached, void* nextContext) override {
            if (read && context != nextContext) return false;
            read = nextRead;
            write = nextWrite;
            active = nextActive;
            detached = nextDetached;
            context = nextContext;
            receiverOn = ReceiverEnabled();
            ports.soc().clearSerialHostPhase(cableUart);
            ports.soc().serialHosts[cableUart - 1] = {
                [this] { return WantsInput(); },
                [this](uint64_t remainingNs) {
                    ByteTime clock(ports.byteTime, ports.atByte(remainingNs));
                    return !active || active(context) ? read(context) : hostUartNone;
                }};
            linesChanged();
            return true;
        }

        void release() {
            ports.soc().serialHosts[cableUart - 1] = {};
            ports.soc().clearSerialHostPhase(cableUart);
            read = nullptr;
            write = nullptr;
            active = nullptr;
            detached = nullptr;
            context = nullptr;
        }

        void Detach() override {
            release();
            SetInputs(0);
        }

        bool SetInputs(uint8_t asserted) override {
            inputs = asserted;
            modemPins();
            return true;
        }

        bool WantsInput() const override {
            const bool rts = ports.collie ? ports.collie->serialRts() : !ports.soc().gpioLevel(rtsPin);
            return read && ReceiverEnabled() && rts && ports.soc().uartRxRoom(cableUart);
        }
        bool ReceiverEnabled() const override {
            return ports.cablePowered() && ports.soc().uartRxEnabled(cableUart);
        }
        uint32_t DisableCount() const override {
            observeReceiver();
            return disables;
        }
        void Kick() override {}
        HostUartMode Mode() const override {
            const auto& soc = ports.soc();
            return {soc.uartBaud(cableUart), soc.uartFormat(cableUart), ReceiverEnabled(),
                    ports.cablePowered() && soc.uartTxEnabled(cableUart)};
        }
        bool ModemSide(uint64_t& ns, bool& dtr) const override {
            ns = ports.now();
            dtr = dtrLevel();
            return true;
        }
        bool DtrEdges(uint32_t& drops, uint32_t& rises) const override {
            drops = dtrDrops;
            rises = dtrRises;
            return true;
        }

        void modemPins() {
            const auto asserted = ports.cablePowered() ? inputs : 0;
            if (ports.collie) return ports.collie->setSerialInputs(asserted);
            ports.soc().setGpio(ctsPin, !(asserted & hostUartCts));
            // The stock driver reports DSR and DCD together from this input.
            ports.soc().setGpio(dcdPin, !(asserted & hostUartDcd));
        }
        bool dtrLevel() const {
            return ports.cablePowered() && (ports.collie ? ports.collie->serialDtr() : !ports.soc().gpioLevel(dtrPin));
        }
        void observeReceiver() const {
            const bool on = ReceiverEnabled();
            if (receiverOn && !on) ++disables;
            receiverOn = on;
        }
        void linesChanged() {
            if (read || write) modemPins();
            observeReceiver();
            const bool dtr = dtrLevel();
            if (dtr != lastDtr) ++(dtr ? dtrRises : dtrDrops);
            lastDtr = dtr;
        }
        void replaced() {
            if (!read && !write) return;
            const auto notify = detached;
            auto* host = context;
            release();
            inputs = 0;
            if (notify) notify(host);
        }

        Ports& ports;
        Read read{};
        Write write{};
        Active active{};
        Detached detached{};
        void* context{};
        uint8_t inputs = 0;
        bool lastDtr = false;
        uint32_t dtrDrops = 0, dtrRises = 0;
        mutable bool receiverOn = false;
        mutable uint32_t disables = 0;
    } serial;

    struct Infrared final : HostInfraredPort {
        explicit Infrared(Ports& ports) : ports(ports) {}

        uint64_t Time() override { return ports.now(); }
        bool SetHooks(const SerialHostHooks* next) override {
            hooks = next ? *next : SerialHostHooks{};
            ports.soc().clearSerialHostPhase(infraredUart);
            auto& receive = ports.soc().serialHosts[infraredUart - 1];
            receive = {};
            if (hooks.pending && hooks.read) {
                receive.active = [this] {
                    return ReceiveEnabled() && ports.soc().uartRxRoom(infraredUart);
                };
                receive.read = [this](uint64_t remainingNs) {
                    ByteTime clock(ports.byteTime, ports.atByte(remainingNs));
                    return hooks.pending(hooks.context) ? hooks.read(hooks.context) : hostUartNone;
                };
            }
            return true;
        }

        // The UART's electrical raw mode and the HSSP are separate from the SIR transceiver.
        bool PowerEnabled() override {
            const auto& soc = ports.soc();
            if (soc.sleeping() || !soc.ser2UartSelected()) return false;
            if (ports.collie) return soc.uartSir() && ports.collie->infraredPowered();
            const bool externalMode = soc.peripheralOutputs() & infraredModePin;
            if (!externalMode) return soc.uartSir();
            if (!ports.jornada820 || soc.uartSir()) return false;
            // The 820 can send SIR through its external transceiver in UART mode.
            const uint32_t baud = soc.uartBaud(infraredUart);
            const bool sirRate = baud == 9600 || baud == 19200 || baud == 38400 ||
                                 baud == 57600 || baud == 115200;
            // Changing direction can leave both UART enables off while the transceiver stays on.
            return sirRate && soc.uartFormat(infraredUart) == 8;
        }
        bool ReceiveEnabled() override {
            return PowerEnabled() && ports.soc().uartRxEnabled(infraredUart);
        }
        HostUartMode Mode() override {
            const auto& soc = ports.soc();
            return {soc.uartBaud(infraredUart), soc.uartFormat(infraredUart), ReceiveEnabled(),
                    PowerEnabled() && soc.uartTxEnabled(infraredUart)};
        }
        void Kick() override {}
        bool HostIoPaused() override { return false; }
        bool Sleeping() override { return ports.soc().sleeping(); }
        bool KeyboardAttached() override { return false; }

        Ports& ports;
        SerialHostHooks hooks{};
    } infrared;
};

JornadaLink::JornadaLink(Sa1110WinCeMachine& machine, bool jornada820, bool collie)
    : ports(std::make_unique<Ports>(machine, jornada820, collie)) {}

JornadaLink::~JornadaLink() {
    ports->serial.release();
    ports->infrared.SetHooks(nullptr);
}

HostUartPort* JornadaLink::serialPort() { return &ports->serial; }
HostInfraredPort* JornadaLink::infraredPort() { return &ports->infrared; }

void JornadaLink::transmit(unsigned port, uint8_t byte, uint64_t remainingNs) {
    ByteTime clock(ports->byteTime, ports->atByte(remainingNs));
    if (port == cableUart && ports->serial.write && ports->serial.Mode().transmit)
        ports->serial.write(byte, ports->serial.context);
    if (port == infraredUart && ports->infrared.hooks.write && ports->infrared.Mode().transmit)
        ports->infrared.hooks.write(byte, ports->infrared.hooks.context);
}

void JornadaLink::linesChanged() {
    ports->serial.linesChanged();
    const auto& hooks = ports->infrared.hooks;
    if (hooks.modeChanged) hooks.modeChanged(hooks.context);
}

void JornadaLink::replaced() {
    ports->serial.replaced();
    ports->soc().clearSerialHostPhase(infraredUart);
    const auto& hooks = ports->infrared.hooks;
    if (hooks.replaced) hooks.replaced(hooks.context);
    linesChanged();
}
