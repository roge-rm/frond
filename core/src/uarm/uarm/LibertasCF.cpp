#include "LibertasCF.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "LibertasFirmware.h"
#include "cputil.h"
namespace {
using libertas::le16;
using libertas::put16;
}  // namespace
LibertasCF::LibertasCF(ArmMem* memory, PxaGpio* pins, Reschedule scheduler, GetEmuTime emuClock,
                       NetworkSimulation* mode, const LibertasCFWiring& board)
    : wiring(board),
      network(mode),
      gpio(pins),
      schedule(scheduler),
      clock(emuClock),
      trace(getenv("FROND_WIFI_TRACE") != nullptr) {
    if (!memRegionAdd(memory, wiring.io, 0x10000, Memory, this) ||
        !memRegionAdd(memory, wiring.attribute, 0x10000, Memory, this))
        ERR("cannot map the Wi-Fi card");
    for (auto pin : {wiring.power1, wiring.power2, wiring.reset}) pxaGpioSetNotif(gpio, pin, Power, this);
    Reset();
    irqDirty = false;
    network->AttachWifi(this, [this] { DropLink(); });
}
void LibertasCF::Reset() {
    mask = 0x1f;
    cause = commandLength = txLength = 0;
    configured = false;
    associated = false;
    network->wifi.Disconnect();
    if (!network->Frozen()) router.reset();
    rx.clear();
    rxPosition = 0;
    helper = running = bootAck = false;
    bootHeader = true;
    firmwareRequest = 16;
    command.clear();
    response.clear();
    tx.clear();
    responsePosition = 0;
    joinReply = 0;
    attribute.fill(0);
    Dirty();
}
// GPIO notifications run before the GPIO bank finishes updating its levels.
// Defer pin writes to the existing device scheduler to avoid re-entering it.
void LibertasCF::Dirty() {
    irqDirty = true;
    schedule.rescheduleCb(schedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0);
}
void LibertasCF::Tick() {
    Sync();
    if (irqDirty) {
        irqDirty = false;
        UpdateIrq();
    }
}
void LibertasCF::UpdateIrq() {
    libertas::Lab().Trace("Libertas CF interrupt", cause & ~mask & 0x1f);
    pxaGpioSetState(gpio, wiring.irq, !(enabled && power1 && power2 && !reset && (cause & ~mask & 0x1f)));
}
void LibertasCF::Power(void* context, uint32_t pin, bool, bool value) {
    auto& self = *static_cast<LibertasCF*>(context);
    if (self.trace) fprintf(stderr, "WIFI GPIO %u=%u\n", pin, unsigned(value));
    if (pin == self.wiring.power1) self.power1 = value;
    if (pin == self.wiring.power2) self.power2 = value;
    if (pin == self.wiring.reset) self.reset = value;
    if (!self.power1 || !self.power2 || self.reset) self.Reset();
    self.Dirty();
}
void LibertasCF::Command() {
    // Model the CF bootloader transport, rather than executing the radio CPU.
    // The helper requests 16-byte headers followed by the specified data length.
    if (!running) {
        bootAck = true;
        if (!helper) {
            if (!commandLength) {
                helper = true;
                running = !wiring.helper;
                if (running) traced = 0;
                if (trace) fprintf(stderr, running ? "WIFI firmware running\n" : "WIFI helper loaded\n");
            }
        } else if (bootHeader && command.size() >= 16) {
            const uint32_t op = le16(command, 0) | uint32_t(le16(command, 2)) << 16;
            const uint32_t count = le16(command, 8) | uint32_t(le16(command, 10)) << 16;
            if (op == 4 && count == 0) {
                running = true;
                traced = 0;
                if (trace) fprintf(stderr, "WIFI firmware running\n");
            } else if (op == 1 && count && count <= 4096) {
                firmwareRequest = count;
                bootHeader = false;
            } else if (trace)
                fprintf(stderr, "WIFI invalid boot header %u %u\n", op, count);
        } else {
            firmwareRequest = 16;
            bootHeader = true;
        }
        command.clear();
        return;
    }
    if (command.size() < 8) return;
    const auto declared = le16(command, 2);
    if (declared < 8 || declared > 3072 || declared > command.size()) {
        command.clear();
        return;
    }
    command.resize(declared);
    const auto id = le16(command, 0);
    if (trace && id != 0x5e && id != 0x13) {
        fprintf(stderr, "WIFI CMD %04x length %zu seq %u\n", id, command.size(), le16(command, 4));
        for (size_t i = 0; i < std::min<size_t>(command.size(), 96); ++i)
            fprintf(stderr, "%02x%s", command[i], i % 16 == 15 ? "\n" : " ");
        fprintf(stderr, "\n");
    }
    response = libertas::Reply(command, network->GetMode() == NetworkSimulation::wireless, associated, false,
                               !wiring.helper, &network->wifi);
    if ((id == 0x12 || id == 0x50) && associated && !router) {
        router = std::make_unique<frondNet::WifiRouter>();
        router->Wireless();
    }
    if (id == 0x24 || id == 0x26) {
        if (!network->Frozen()) router.reset();
        rx.clear();
        rxPosition = 0;
    }
    // The CF response length includes eight trailing transport bytes, which
    // Palm's driver (like Libertas) subtracts before parsing the command.
    response.resize(response.size() + 8, 0);
    responsePosition = 0;
    // Joining takes a few exchanges with the access point. The LifeDrive's glue library only notes that a join is
    // under way after the driver has sent it, and drops an answer that comes before that.
    joinReply = id == 0x50 && !wiring.helper ? clock.getTimeF(clock.userdata) + 20000000 : 0;
    if (dropCommand) {
        response.clear();
        dropCommand = false;
        joinReply = 0;
    } else if (!joinReply) cause |= 8;
    if (trace)
        fprintf(stderr, "WIFI RESPONSE %04x mask=%x cause=%x power=%u%u reset=%u\n", id, mask,
                cause, power1, power2, reset);
    command.clear();
    UpdateIrq();
}
void LibertasCF::Send() {
    if (trace && !network->wifi.Protected()) {
        fprintf(stderr, "WIFI TX %zu bytes\n", tx.size());
        for (size_t i = 0; i < std::min<size_t>(tx.size(), 64); ++i)
            fprintf(stderr, "%02x%s", tx[i], i % 16 == 15 ? "\n" : " ");
        fprintf(stderr, "\n");
    }
    if (!network->Frozen() && associated && tx.size() >= 24 &&
        network->GetMode() == NetworkSimulation::wireless) {
        const uint32_t offset = libertas::le32(tx, 8);
        const uint16_t length = le16(tx, 12);
        if (offset >= 24 && length >= 14 && length <= 1518 && offset <= tx.size() &&
            length <= tx.size() - offset) {
            // Normal restore discards host sockets but retains association and
            // the transmit FIFO. A guest can finish that FIFO before Poll runs.
            if (!router) {
                router = std::make_unique<frondNet::WifiRouter>();
                router->Wireless();
            }
            if (dropData) dropData = false;
            else if (network->wifi.Send(tx.data() + offset, length))
                router->Input(tx.data() + offset, length, clock.getTimeF(clock.userdata));
        }
    }
    tx.clear();
    if (dropTxDone) dropTxDone = false;
    else cause |= 1;
    UpdateIrq();
}
void LibertasCF::DropLink() {
    router.reset();
    tx.clear();
    rx.clear();
    rxPosition = 0;
    cause &= ~2;
    if (associated) {
        associated = false;
        network->wifi.Disconnect();
        cause |= 0x10;
    }
    UpdateIrq();
}
void LibertasCF::Poll() {
    if (!Sync()) return;
    if (joinReply && clock.getTimeF(clock.userdata) >= joinReply) {
        joinReply = 0;
        cause |= 8;
        UpdateIrq();
    }
    if (associated && !network->Frozen() && network->wifi.Lost(clock.getTimeF(clock.userdata)))
        DropLink();
    if (joinReply || network->Frozen() || !associated ||
        network->GetMode() != NetworkSimulation::wireless)
        return;
    if (!router) {
        router = std::make_unique<frondNet::WifiRouter>();
        router->Wireless();
    }
    if (network->wifi.Protected() && rx.size() < 64) {
        const auto frame = network->wifi.Next();
        if (!frame.empty()) rx.push_back(libertas::ReceiveFrame(frame, wiring.helper ? 4 : libertas::noise8305));
    }
    router->Poll(clock.getTimeF(clock.userdata));
    std::vector<uint8_t> bytes;
    while (rx.size() < 64 && router->Receive(bytes)) {
        if (!network->wifi.Receive(bytes.data())) continue;
        if (trace)
            fprintf(stderr, "WIFI RX %zu bytes ethertype=%02x%02x\n", bytes.size(), bytes[12],
                    bytes[13]);
        rx.push_back(wiring.helper ? libertas::ReceiveFrame(bytes) : libertas::ReceiveFrame(bytes, libertas::noise8305));
    }
    // Palm masks the GPIO edge while it handles a frame. Keep the next frame queued
    // until the driver can latch its interrupt.
    if (!rx.empty() && pxaGpioFallingEdgeEnabled(gpio, wiring.irq)) {
        cause |= 2;
        UpdateIrq();
    }
}
bool LibertasCF::Access(uint32_t pa, uint_fast8_t size, bool write, void* data) {
    if (size != 1 && size != 2 && size != 4) return false;
    if (!Sync() || !power1 || !power2 || reset) {
        if (!write) memset(data, 0xff, size);
        return true;
    }
    const auto offset = pa & 0xffff;
    uint32_t value = 0;
    if (write) memcpy(&value, data, size);
    if (pa >= wiring.attribute) {
        if (offset + size > attribute.size()) {
            if (!write) memset(data, 0, size);
            return true;
        }
        if (write) {
            memcpy(attribute.data() + offset, data, size);
            if (offset == 0x200) configured = value & 1;
        } else
            memcpy(data, attribute.data() + offset, size);
    } else if (write) {
        switch (offset) {
            case 0x04:
                mask = value;
                break;
            case 0x18:
                commandLength = value;
                command.clear();
                break;
            case 0x1a:
                for (unsigned i = 0; i < size && command.size() < 4096; ++i)
                    command.push_back(value >> (8 * i));
                break;
            case 0x14:
                txLength = value;
                tx.clear();
                break;
            case 0x16:
                for (unsigned i = 0; i < size && tx.size() < 4096; ++i)
                    tx.push_back(value >> (8 * i));
                break;
            case 0x02:
                if (value & 4) Command();
                if (value & 1) Send();
                if (value & 2) {
                    if (trace)
                        fprintf(stderr, "WIFI RX ACK position=%zu size=%zu\n", rxPosition,
                                rx.empty() ? 0 : rx.front().size());
                    if (!rx.empty()) rx.pop_front();
                    rxPosition = 0;
                    cause &= ~2;
                }
                break;
            case 0x22:
                // IRQ W1C acknowledges notification, not the unread response.
                cause &= ~value;
                break;
        }
        UpdateIrq();
    } else {
        switch (offset) {
            case 0x04:
                value = mask;
                break;
            case 0x20:
                value = (!running || bootAck) ? 4
                                              : (5 | (responsePosition < response.size() ? 8 : 0) |
                                                 (rx.empty() ? 0 : 2) | ((cause & 0x10) ? (9 << 8) | 0x10 : 0));
                bootAck = false;
                break;
            case 0x22:
                value = cause;
                break;
            case 0x1c:
                value = wiring.chip;
                break;
            case 0x28:
                value = firmwareRequest;
                break;
            case 0x3e:
                value = helper ? 0x5a00 : 0;
                break;
            case 0x3f:
                value = helper ? 0x5a : 0;
                break;
            case 0x24:
                value = rx.empty() ? 0 : rx.front().size();
                break;
            case 0x10:
                for (unsigned i = 0; i < size; ++i)
                    if (!rx.empty() && rxPosition < rx.front().size())
                        value |= uint32_t(rx.front()[rxPosition++]) << (8 * i);
                break;
            case 0x30:
                value = response.size();
                break;
            case 0x12:
                for (unsigned i = 0; i < size; ++i)
                    if (responsePosition < response.size())
                        value |= uint32_t(response[responsePosition++]) << (8 * i);
                break;
        }
        memcpy(data, &value, size);
    }
    if (trace && traced++ < 350 && offset != 0x1a && offset != 0x12 && offset != 0x16 && offset != 0x10)
        fprintf(stderr, "WIFI %c %08x/%u=%08x\n", write ? 'W' : 'R', pa, unsigned(size), value);
    return true;
}

bool LibertasCF::Sync() {
    // The radio is soldered in on a real TX, so the chip is always there. Outside
    // Virtual Wi-Fi the access point is out of range: scans find nothing, joins time
    // out, frames are dropped and host connections close. Palm resets if its driver
    // powers the radio up and finds no chip.
    if (!enabled) {
        // Older sessions saved an absent chip outside Wi-Fi mode.
        enabled = true;
        Reset();
    } else if (network->GetMode() != NetworkSimulation::wireless && router &&
               !network->Frozen()) {
        router.reset();
    }
    return true;
}
void LibertasCF::Load(SavestateLoader<ChunkType>& loader) {
    if (!network->Frozen()) router.reset();
    if (!loader.HasChunk(ChunkType::libertasCF)) {
        enabled = true;
        Reset();
        power1 = pxaGpioGetState(gpio, wiring.power1) == PxaGpioStateHigh;
        power2 = pxaGpioGetState(gpio, wiring.power2) == PxaGpioStateHigh;
        reset = pxaGpioGetState(gpio, wiring.reset) == PxaGpioStateHigh;
        irqDirty = false;
        return;
    }
    auto* chunk = loader.GetChunkOrFail(ChunkType::libertasCF, 0, "Wi-Fi card");
    if (!chunk) return;
    valid = true;
    LoadChunkHelper state(*chunk);
    Transfer(state);
    valid &= !(mask & ~0x1f) && !(cause & ~0x1f) && commandLength <= 4097 && txLength <= 4096 &&
             firmwareRequest > 0 && firmwareRequest <= 4096 && !(firmwareRequest & 1) &&
             responsePosition <= response.size() &&
             rxPosition <= (rx.empty() ? 0 : rx.front().size()) &&
             (!associated || (enabled && running && helper && power1 && power2 && !reset)) &&
             (!running || helper);
    for (const auto& packet : rx) valid &= packet.size() >= 42 && packet.size() <= 1560;
    if (!valid) {
        Reset();
        loader.NotifyError();
    }
}
