#include "tc6393_usb.h"

#include <cstring>
#include <utility>

#include "mem.h"

namespace {
constexpr uint32_t configBase = 0x10000300;
constexpr uint32_t ohciBase = 0x10000a00;
constexpr uint32_t sramBase = 0x10010000;
constexpr unsigned ohciSize = 0x5c;
constexpr unsigned registerBase = 0x10, memoryEnable = 0x40, usbControl = 0x4c;
constexpr unsigned interruptControl = 0x50;
constexpr uint8_t usbEnable = 1, externalDisable = 4, internalDisable = 8;
}

Tc6393Usb::Tc6393Usb(GetEmuTime time, std::function<void(bool)> irq,
                     std::function<void()> reschedule)
    : time(time), irq(std::move(irq)),
      host({[this](uint32_t offset, unsigned size) {
                return (config[memoryEnable] & 1) && offset <= sram.size() &&
                       size <= sram.size() - offset;
            },
            [this](uint32_t offset, void* data, unsigned size, bool write) {
                return TransferSram(offset, data, size, write);
            },
            2, true, true},
           [this](bool level) { irqLevel = level; UpdateIrq(); }, std::move(reschedule)) {}

Tc6393Usb::~Tc6393Usb() {
    if (!memory) return;
    memRegionRemove(memory, configBase, config.size(), this);
    memRegionRemove(memory, ohciBase, ohciSize, this);
    memRegionRemove(memory, sramBase, sram.size(), this);
}

bool Tc6393Usb::Attach(ArmMem* mem) {
    if (memory || !memRegionAdd(mem, configBase, config.size(), Access, this)) return false;
    memory = mem;
    return memRegionAdd(mem, ohciBase, ohciSize, Access, this) &&
           memRegionAdd(mem, sramBase, sram.size(), Access, this);
}

void Tc6393Usb::Reset() {
    config = {};
    sram = {};
    clocked = false;
    host.ResetController();
    UpdateBus();
}

void Tc6393Usb::SetClock(bool enabled) {
    if (clocked == enabled) return;
    clocked = enabled;
    UpdateBus();
}

void Tc6393Usb::UpdateBus() {
    const auto base = config[registerBase] | (config[registerBase + 1] << 8);
    const auto control = config[usbControl];
    host.SetPortPower(!(control & externalDisable), !(control & internalDisable));
    host.SetBus(clocked && base == (ohciBase & 0xffff) && (control & usbEnable),
                control & usbEnable, time.getTimeF(time.userdata));
    UpdateIrq();
}

void Tc6393Usb::UpdateIrq() {
    if (irq) irq(irqLevel && (config[interruptControl] & 2));
}

bool Tc6393Usb::TransferSram(uint32_t offset, void* data, unsigned size, bool write) {
    if (offset > sram.size() || size > sram.size() - offset) return false;
    if (write) std::memcpy(sram.data() + offset, data, size);
    else std::memcpy(data, sram.data() + offset, size);
    return true;
}

bool Tc6393Usb::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& usb = *static_cast<Tc6393Usb*>(context);
    if (address >= sramBase) return usb.TransferSram(address - sramBase, data, size, write);
    if (address >= ohciBase) {
        if (size != 4 || (address & 3)) return false;
        uint32_t value{};
        if (write) {
            std::memcpy(&value, data, size);
            usb.host.Tick(usb.time.getTimeF(usb.time.userdata));
        }
        if (!usb.host.AccessRegister((address - ohciBase) / 4, write, value)) return false;
        if (!write) std::memcpy(data, &value, size);
        return true;
    }
    auto& config = usb.config;
    const unsigned offset = address - configBase;
    if (offset >= config.size() || size > config.size() - offset) return false;
    if (write) {
        std::memcpy(config.data() + offset, data, size);
        usb.UpdateBus();
    } else {
        std::memcpy(data, config.data() + offset, size);
    }
    return true;
}
