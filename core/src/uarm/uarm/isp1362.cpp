#include "isp1362.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr uint16_t chipId = 0x3630;
// The connector's pins: the ID pin high, then power and a session for either side with a cable in, or the session over.
constexpr uint16_t cableIn = 0x1b, cableOut = 0x05;
}

Isp1362::Isp1362(GetEmuTime time, Reschedule reschedule, std::function<void(bool)> line,
                 std::function<void(bool)> deviceLine)
    : time(time), reschedule(reschedule), line(std::move(line)),
      devicePin(std::move(deviceLine)), deviceHalf([this](bool level) {
          deviceLow = !level;
          UpdateLine();
      }),
      trace(std::getenv("FROND_ISP1362_TRACE") != nullptr) {
    Reset();
}

bool Isp1362::Wide(unsigned index) { return index <= atlLast || index == directAddress || index == otgTimer; }

void Isp1362::Reset() {
    command = half = latch = 0;
    deviceHalf.Reset();
    timerEnd = 0;
    SoftReset();
}

void Isp1362::SoftReset() {
    plain.fill(0);
    wide.fill(0);
    memory.fill(0);
    portStatus[0] = portStatus[1] = 0;
    resetEnd = busyUntil = frameBase = 0;
    pointer = left = next = 0;
    wide[0] = 0x10;
    wide[0x0d] = 0x2edf;
    wide[rootHubA] = 2;
    if (port2) port2->BusReset();
    UpdateLine();
}

void Isp1362::Refresh() {
    UpdateLine();
    deviceHalf.Refresh();
}

void Isp1362::SetCable(bool attached) {
    if (attached == deviceHalf.Cable()) return;
    deviceHalf.SetCable(attached);
    // Every pin that changed has its bit in the OTG interrupt register.
    plain[otgInterrupt] |= cableIn ^ cableOut;
    if (plain[otgEnable] & plain[otgInterrupt]) Raise(otg);
}

void Isp1362::UpdateLine() {
    // One pin can carry both halves' interrupts.
    const bool shared = plain[hardware] & oneInterrupt;
    line(!((plain[pinInterrupt] & plain[pinEnable]) || (shared && deviceLow)));
    devicePin(shared || !deviceLow);
}

void Isp1362::Raise(uint32_t bits) {
    plain[pinInterrupt] |= uint16_t(bits);
    UpdateLine();
}

bool Isp1362::OprLevel() const {
    return (wide[interruptEnable] & master) && (wide[interruptStatus] & wide[interruptEnable] & 0x7f);
}

void Isp1362::UpdateOpr(bool before) {
    if (OprLevel() && !before) Raise(opr);
}

void Isp1362::PortChanged(unsigned port, uint32_t change) {
    portStatus[port] |= change;
    const bool before = OprLevel();
    wide[interruptStatus] |= rootHubChange;
    UpdateOpr(before);
}

// A port sees its device only with the port's power on.
void Isp1362::ConnectPorts() {
    auto& status = portStatus[1];
    const bool there = (status & powered) && port2 && port2->Connected();
    if (there == bool(status & connected)) return;
    status = there ? status | connected : status & ~(connected | enabled | resetting);
    if (port2) port2->BusReset();
    if (trace) std::fprintf(stderr, "USB port 2 %s\n", there ? "connected" : "disconnected");
    PortChanged(1, connectChange);
}

void Isp1362::WritePort(unsigned port, uint32_t value) {
    auto& status = portStatus[port];
    status &= ~(value & 0x1f0000);
    if (value & 0x200) status &= ~(powered | enabled | resetting);
    if (value & powered) status |= powered;
    if (value & 1) status &= ~enabled;
    if ((value & 2) && (status & connected)) status |= enabled;
    if ((value & resetting) && (status & connected)) {
        status = (status & ~enabled) | resetting;
        resetEnd = Now() + 10 * frameNs;
        if (port2) port2->BusReset();
    }
    ConnectPorts();
    reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
}

uint32_t Isp1362::Read(unsigned index) {
    switch (index) {
        case interruptDisable: return wide[interruptEnable];
        case frameRemaining:
            return Operational() ? uint32_t(12000 - (Now() - frameBase) % frameNs * 12000 / frameNs) & 0x3fff : 0;
        case frameNumber:
            return Operational() ? uint32_t((Now() - frameBase) / frameNs) & 0xffff : 0;
        case port1: return portStatus[0];
        case port2Register: return portStatus[1];
        case intlDone:
        case atlDone: {
            const uint32_t value = wide[index];
            wide[index] = 0;
            return value;
        }
        case chip: return chipId;
        case otgStatus: return deviceHalf.Cable() ? cableIn : cableOut;
        default: return Wide(index) ? wide[index] : plain[index];
    }
}

void Isp1362::Write(unsigned index, uint32_t value) {
    const bool oprBefore = OprLevel();
    switch (index) {
        case 0:
        case frameRemaining:
        case frameNumber:
        case intlDone:
        case intlCurrent:
        case atlDone:
        case atlCurrent:
        case chip:
        case otgStatus: return;
        case control:
            if ((value & 0xc0) == 0x80 && !Operational()) frameBase = Now();
            wide[control] = value;
            break;
        case commandStatus:
            // The reset bit clears itself, the reset is over by the next access.
            if (value & 1) wide[control] = (wide[control] & ~0xc0u) | 0xc0;
            break;
        case interruptStatus: wide[index] &= ~value; break;
        case interruptEnable: wide[interruptEnable] |= value; UpdateOpr(oprBefore); break;
        case interruptDisable: wide[interruptEnable] &= ~value; break;
        case rootHubA: wide[index] = (value & ~0xffu) | 2; break;
        case rootHubStatus:
            // Power for the ports that aren't switched one by one.
            if (value & 0x10001)
                for (unsigned port = 0; port < 2; ++port) WritePort(port, value & 0x10000 ? uint32_t(powered) : 0x200u);
            break;
        case port1:
        case port2Register: WritePort(index - port1, value); break;
        case softReset:
            if ((value & 0xff) == 0xf6) SoftReset();
            break;
        case pinInterrupt:
            plain[index] &= uint16_t(~value);
            UpdateLine();
            break;
        case pinEnable:
            plain[index] = uint16_t(value);
            UpdateLine();
            break;
        case hardware:
            plain[index] = uint16_t(value);
            UpdateLine();
            break;
        case directAddress:
            wide[index] = value;
            pointer = value & (memory.size() - 1);
            left = value >> 16;
            break;
        case otgInterrupt: plain[index] &= uint16_t(~value); break;
        case otgTimer:
            wide[index] = value;
            timerEnd = value & master ? Now() + uint64_t(value & 0xffffff) * 10000 : 0;
            break;
        default:
            if (Wide(index)) wide[index] = value;
            else plain[index] = uint16_t(value);
            break;
    }
    reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
}

uint16_t Isp1362::DataRead() {
    const unsigned index = command & 0x7f;
    if (index == directData) {
        const uint16_t value = uint16_t(memory[pointer] | memory[(pointer + 1) % memory.size()] << 8);
        pointer = (pointer + 2) % memory.size();
        return value;
    }
    if (!Wide(index)) {
        const uint16_t value = uint16_t(Read(index));
        if (trace) std::fprintf(stderr, "USB R %02x %04x\n", index, value);
        return value;
    }
    // The high half comes from the same read as the low one.
    half ^= 1;
    if (!half) return latch;
    const uint32_t value = Read(index);
    if (trace) std::fprintf(stderr, "USB R %02x %08x\n", index, value);
    latch = uint16_t(value >> 16);
    return uint16_t(value);
}

void Isp1362::DataWrite(uint16_t value) {
    if (!(command & 0x80)) return;
    const unsigned index = command & 0x7f;
    if (index == directData) {
        memory[pointer] = uint8_t(value);
        memory[(pointer + 1) % memory.size()] = uint8_t(value >> 8);
        pointer = (pointer + 2) % memory.size();
        return;
    }
    uint32_t whole = value;
    if (Wide(index)) {
        half ^= 1;
        if (half) {
            latch = value;
            return;
        }
        whole = uint32_t(value) << 16 | latch;
    }
    if (trace) std::fprintf(stderr, "USB W %02x %08x\n", index, whole);
    Write(index, whole);
}

bool Isp1362::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& usb = *static_cast<Isp1362*>(context);
    const uint32_t offset = address & 0x3ffffff;
    if (offset >= Isp1362::size || (offset & 3) || size == 1) return false;
    uint16_t value = 0;
    if (write) std::memcpy(&value, data, 2);
    switch (offset) {
        case hostCommand:
            if (write) {
                usb.command = value & 0xff;
                usb.half = 0;
            }
            break;
        case hostData:
            if (write) usb.DataWrite(value);
            else value = usb.DataRead();
            break;
        case deviceCommandPort:
            if (write && usb.trace) std::fprintf(stderr, "USB device command %02x\n", value & 0xff);
            if (write) usb.deviceHalf.Command(uint8_t(value));
            break;
        case deviceData:
            if (write) usb.deviceHalf.WriteData(value);
            else value = usb.deviceHalf.ReadData();
            if (usb.trace) std::fprintf(stderr, "USB device %c %04x\n", write ? 'W' : 'R', value);
            break;
    }
    if (!write) {
        std::memset(data, 0, size);
        std::memcpy(data, &value, 2);
    }
    return true;
}

// The buffer holds two isochronous areas, then the interrupt list and the bulk and control list.
uint32_t Isp1362::ListBase(bool bulk) const {
    return uint32_t(plain[istlSize]) * 2 + (bulk ? plain[intlSize] : 0);
}

// The next transfer that would get an answer from its device, or -1.
int Isp1362::FindTransfer(bool bulk) const {
    if (!Operational() || !(plain[bufferStatus] & (bulk ? 8 : 4))) return -1;
    const uint32_t skip = wide[bulk ? atlSkip : intlSkip], last = wide[bulk ? atlLast : intlLast];
    const uint32_t stride = plain[bulk ? atlBlock : intlBlock] + 8u, base = ListBase(bulk);
    if (!last) return -1;
    unsigned entries = 0;
    while (entries < 32 && last >> entries) ++entries;
    for (unsigned i = 0; i < entries; ++i) {
        const unsigned index = (next + i) % entries;
        const uint32_t at = base + index * stride;
        if ((skip >> index & 1) || at + stride > memory.size()) continue;
        const uint8_t* ptd = &memory[at];
        if (!(ptd[1] & 8)) continue;
        const bool reachable = (portStatus[1] & enabled) && port2;
        if ((ptd[5] >> 2 & 3) != 2 || !reachable || port2->InReady(ptd[6] & 0x7f, ptd[3] >> 4)) return int(index);
    }
    return -1;
}

void Isp1362::Transfer(bool bulk, unsigned index) {
    const uint32_t stride = plain[bulk ? atlBlock : intlBlock] + 8u;
    uint8_t* ptd = &memory[ListBase(bulk) + index * stride];
    uint8_t* data = ptd + 8;
    const unsigned endpoint = ptd[3] >> 4, address = ptd[6] & 0x7f, direction = ptd[5] >> 2 & 3;
    const unsigned packet = std::max(1u, ptd[2] | (ptd[3] & 3u) << 8);
    const unsigned total = std::min<unsigned>(ptd[4] | (ptd[5] & 3u) << 8, stride - 8);
    unsigned actual = ptd[0] | (ptd[1] & 3u) << 8, toggle = ptd[1] >> 2 & 1, code = 0, packets = 0;
    if (actual > total) actual = 0;
    bool done = false;
    while (!done) {
        const unsigned room = std::min(packet, total - actual);
        int result = Isp1362Device::silent;
        if ((portStatus[1] & enabled) && port2) {
            // A SETUP is always 8 bytes, a device doesn't answer a shorter one.
            result = direction == 0   ? (total >= 8 ? port2->Setup(address, data) : int(Isp1362Device::silent))
                     : direction == 2 ? port2->In(address, endpoint, data + actual, room)
                                      : port2->Out(address, endpoint, data + actual, room);
        }
        if (result == Isp1362Device::nak) break;
        ++packets;
        if (result < 0) {
            code = result == Isp1362Device::stall ? 4 : 5;
            done = true;
            break;
        }
        const unsigned moved = direction == 2 ? unsigned(result) : room;
        actual += moved;
        toggle ^= 1;
        done = actual >= total;
        if (direction == 2 && moved < room) {
            code = 9;
            done = true;
        }
    }
    ptd[0] = uint8_t(actual);
    ptd[1] = uint8_t((done ? code : 0xf) << 4 | (done ? 0 : 8) | toggle << 2 | (actual >> 8 & 3));
    next = index + 1;
    // 12 Mbit/s, with a packet's overhead.
    busyUntil = Now() + uint64_t(actual) * 667 + (packets + 1) * 10000ull;
    if (trace)
        std::fprintf(stderr, "USB %s %u address %u endpoint %u %s %u of %u code %u%s\n", bulk ? "bulk" : "interrupt",
                     index, address, endpoint, direction == 0 ? "setup" : direction == 1 ? "out" : "in", actual, total,
                     code, done ? "" : " waits");
    if (!done) return;
    wide[bulk ? atlDone : intlDone] |= 1u << index;
    Raise(bulk ? atl : intl);
}

bool Isp1362::TaskRequired() const {
    if (resetEnd || timerEnd) return true;
    if ((portStatus[1] & powered) && (port2 && port2->Connected()) != bool(portStatus[1] & connected)) return true;
    return FindTransfer(false) >= 0 || FindTransfer(true) >= 0;
}

void Isp1362::Periodic() {
    const uint64_t now = Now();
    ConnectPorts();
    if (resetEnd && now >= resetEnd) {
        resetEnd = 0;
        if (portStatus[1] & resetting) {
            portStatus[1] = (portStatus[1] & ~resetting) | enabled;
            PortChanged(1, resetChange);
        }
    }
    if (timerEnd && now >= timerEnd) {
        timerEnd = 0;
        wide[otgTimer] &= ~master;
        plain[otgInterrupt] |= 0x400;
        if (plain[otgEnable] & 0x400) Raise(otg);
    }
    if (now < busyUntil) return;
    if (const int index = FindTransfer(false); index >= 0) Transfer(false, unsigned(index));
    else if (const int other = FindTransfer(true); other >= 0) Transfer(true, unsigned(other));
}
