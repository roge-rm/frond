#include "sibo_ssd.h"
#include "sibo_accessories.h"

#include <algorithm>
#include <cerrno>
#include <fstream>
#include <system_error>
#include "storage/Io.h"
#include "sync/Sha256.h"

namespace sibo {
namespace {

bool stockAcornSpell(const std::vector<uint8_t>& bytes) {
    return bytes.size() == acornSpellBytes && bytes[0] == 0xa5 && bytes[1] == 0xf1 &&
           frondSync::Sha256Hex(bytes.data(), bytes.size()) ==
               acornSpellSha256;
}

constexpr std::array<uint8_t, 7> signature{'F', 'R', 'S', 'S', 'D', 1, 0};

bool readImage(const std::filesystem::path& path, unsigned skip, std::vector<uint8_t>& bytes,
               std::string& error) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (size < skip || size - skip > (8 << 20)) {
        error = "Can't read SSD image or image size is out of range.";
        return false;
    }
    bytes.resize(size - skip);
    in.seekg(skip);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
        error = "Can't read SSD image.";
        return false;
    }
    return true;
}

int lockImage(const std::filesystem::path& path, std::string& error) {
    auto lock = path;
    lock += ".lock";
    const int fd = ::open(lock.c_str(), O_CREAT | O_CLOEXEC | O_RDWR, 0600);
    if (fd < 0) {
        error = std::error_code(errno, std::generic_category()).message();
        return -1;
    }
    if (frondStorage::tryLock(fd)) return fd;
    close(fd);
    error = "The SSD is in use.";
    return -1;
}

bool storeImage(const std::filesystem::path& path, SsdType type, const std::vector<uint8_t>& bytes,
                std::string& error) {
    const auto folder = frondStorage::folderOf(path);
    std::filesystem::path temporary;
    if (!frondStorage::createTemp(folder, ".frond-ssd-", temporary)) {
        error = "Can't make a temporary SSD image.";
        return false;
    }
    const auto tag = static_cast<uint8_t>(type);
    const frondStorage::Fd fd(::open(temporary.c_str(), O_WRONLY | O_CLOEXEC));
    const bool ok = fd.fd >= 0 && frondStorage::writeAllAt(fd.fd, signature.data(), signature.size(), 0) &&
                    frondStorage::writeAllAt(fd.fd, &tag, 1, signature.size()) &&
                    frondStorage::writeAllAt(fd.fd, bytes.data(), bytes.size(), signature.size() + 1) &&
                    fsync(fd.fd) == 0 && ::rename(temporary.c_str(), path.c_str()) == 0 &&
                    frondStorage::syncDir(folder);
    if (!ok) {
        error = std::error_code(errno, std::generic_category()).message();
        frondStorage::removePath(temporary);
    }
    return ok;
}

bool createImage(const std::filesystem::path& path, SsdType type, const std::vector<uint8_t>& bytes,
                 std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(frondStorage::folderOf(path), ec);
    if (ec) {
        error = ec.message();
        return false;
    }
    const frondStorage::Fd lock(lockImage(path, error));
    if (lock.fd < 0) return false;
    // Every creator takes the same lock before checking the name on disk.
    if (std::filesystem::exists(std::filesystem::symlink_status(path, ec))) {
        error = "An SSD with that name already exists.";
        return false;
    }
    if (ec && ec != std::errc::no_such_file_or_directory) {
        error = ec.message();
        return false;
    }
    return storeImage(path, type, bytes, error);
}

}

const char* ssdTypeName(SsdType type) {
    switch (type) {
        case SsdType::ram: return "ram";
        case SsdType::flash1: return "flash1";
        case SsdType::flash2: return "flash2";
        case SsdType::rom: return "rom";
    }
    return "";
}

bool ssdSizeSupported(SsdType type, unsigned kib) {
    switch (type) {
        case SsdType::ram: return kib == 128 || kib == 512 || kib == 1024 || kib == 2048;
        case SsdType::flash1: return kib == 128 || kib == 256 || kib == 512 || kib == 1024 || kib == 2048;
        case SsdType::flash2: return kib == 1024 || kib == 2048 || kib == 4096 || kib == 8192;
        case SsdType::rom: return ssdSizeSupported(SsdType::flash1, kib) ||
                                 ssdSizeSupported(SsdType::flash2, kib);
    }
    return false;
}

bool Ssd::create(const std::filesystem::path& path, SsdType type, unsigned kib, std::string& error) {
    if (type == SsdType::rom || !ssdSizeSupported(type, kib)) {
        error = "Unsupported blank SSD type or capacity.";
        return false;
    }
    return createImage(path, type, std::vector<uint8_t>(kib * 1024, type == SsdType::ram ? 0 : 0xff), error);
}

bool Ssd::import(const std::filesystem::path& path, const std::filesystem::path& source,
                 SsdType type, std::string& error) {
    std::vector<uint8_t> bytes;
    if (!readImage(source, 0, bytes, error)) return false;
    if (bytes.size() % 1024 || !ssdSizeSupported(type, bytes.size() / 1024)) {
        error = "Unsupported raw SSD image size for this type.";
        return false;
    }
    return createImage(path, type, bytes, error);
}

bool Ssd::isAcornSpell() const { return kind == SsdType::rom && stockAcornSpell(image); }

bool Ssd::saveCopy(const std::filesystem::path& path, std::string& error) const {
    return createImage(path, kind, image, error);
}

bool Ssd::loadAcornSpell(const std::filesystem::path& path, std::string& error) {
    if (inserted()) {
        error = "An SSD is already inserted.";
        return false;
    }
    std::vector<uint8_t> bytes;
    if (!readImage(path, 0, bytes, error)) return false;
    if (!stockAcornSpell(bytes)) {
        error = "Expected a 512 KiB Acorn Spell SSD image.";
        return false;
    }
    file = path;
    kind = SsdType::rom;
    image = std::move(bytes);
    chipShift = 18;
    chipCount = 2;
    reset(*clock);
    return true;
}

Ssd::~Ssd() {
    if (lockFd >= 0) close(lockFd);
}

bool Ssd::load(const std::filesystem::path& path, std::string& error) {
    if (inserted()) {
        error = "An SSD is already inserted.";
        return false;
    }
    const int fd = lockImage(path, error);
    if (fd < 0) return false;

    std::ifstream in(path, std::ios::binary);
    std::array<uint8_t, signature.size()> magic{};
    in.read(reinterpret_cast<char*>(magic.data()), magic.size());
    const auto tag = in.get();
    if (magic != signature || tag < 0 || tag > static_cast<int>(SsdType::rom)) {
        close(fd);
        error = "Can't read Frond SSD header.";
        return false;
    }
    const auto type = static_cast<SsdType>(tag);
    std::vector<uint8_t> bytes;
    if (!readImage(path, magic.size() + 1, bytes, error)) {
        close(fd);
        return false;
    }
    if (bytes.size() % 1024 || !ssdSizeSupported(type, bytes.size() / 1024)) {
        close(fd);
        error = "Unsupported SSD image size for this type.";
        return false;
    }
    lockFd = fd;
    kind = type;
    file = path;
    image = std::move(bytes);
    const auto capacity = kib();
    if (kind == SsdType::flash2) {
        chipShift = capacity == 8192 ? 21 : 20;
    } else {
        chipShift = capacity < 512 ? 17 : capacity <= 1024 ? 18 : capacity == 2048 ? 19 :
                    capacity == 4096 ? 20 : 21;
    }
    chipCount = image.size() >> chipShift;
    reset(*clock);
    return true;
}

bool Ssd::flush(std::string& error) {
    if (!changed) return true;
    if (!backedUp) {
        auto backup = file;
        backup += ".bak";
        std::vector<uint8_t> original;
        if (!readImage(file, signature.size() + 1, original, error) ||
            !storeImage(backup, kind, original, error))
            return false;
        backedUp = true;
    }
    if (!storeImage(file, kind, image, error)) return false;
    changed = false;
    return true;
}

bool Ssd::writePending() const {
    return std::any_of(chips.begin(), chips.end(), [&](const FlashChip& chip) {
        return chip.readyAt > clock->peripheralClockCount();
    });
}

void Ssd::resetBus() {
    address = 0;
    control = addressBytes = mode = counter = 0;
    asic5 = programVoltage = false;
}

void Ssd::reset(const Asic9& asic) {
    clock = &asic;
    chips = {};
    resetBus();
}

uint8_t Ssd::info() const {
    const unsigned typeCode = kind == SsdType::rom ? 7 : static_cast<unsigned>(kind);
    return (typeCode << 5) | ((chipCount - 1) << 3) | (chipShift - 14);
}

void Ssd::increment() {
    if (asic5) {
        if (!(mode & 6)) address = (address & ~255u) | uint8_t(++counter);
    } else {
        ++address;
    }
}

uint32_t Ssd::offset() const {
    if (!asic5) return address & 0x00ffffff;
    const unsigned select = (address >> 22) & 3;
    return (select << chipShift) | (address & ((1u << chipShift) - 1));
}

void Ssd::transmit(Frame frame, uint8_t value) {
    if (!inserted()) return;
    if (frame == Frame::null) {
        resetBus();
        return;
    }
    if (frame == Frame::control) {
        control = value;
        addressBytes = 0;
        if (value == 0x42) asic5 = true;
        if (value == 0x46) asic5 = false;
        // The ROM sends the increment frame without a data byte between flash writes.
        if (!asic5 && value == 0x82) ++address;
        return;
    }
    switch (control & 15) {
        case 0:
            write(offset(), value);
            if (asic5 || (control & 0x10)) increment();
            break;
        case 1:
            if (asic5 && (mode & 6) == 2) address = (address & ~255u) | value;
            break;
        case 2:
            if (asic5) mode = value;
            break;
        case 3:
            if (asic5) {
                if (addressBytes) address = (address & 0xffffu) | (unsigned(value) << 16);
                else {
                    address = (address & 0xff00ffu) | (unsigned(value) << 8);
                    if (!(mode & 6)) {
                        counter = 0;
                        address &= ~255u;
                    }
                }
                addressBytes = 1;
            } else {
                if (!addressBytes) address = 0;
                address |= uint32_t(value) << (addressBytes * 8);
                addressBytes = (addressBytes + 1) & 3;
            }
            break;
        case 7:
            if (!asic5) programVoltage = value & 0x10;
            break;
    }
}

uint8_t Ssd::receive() {
    if (!inserted()) return 0;
    if (control == 0x46 || control == 0x42) return info();
    if ((control & 0xcf) == 0xc0) {
        const auto value = read(offset());
        if (asic5 || (control & 0x10)) increment();
        return value;
    }
    if (asic5 && (control & 0xcf) == 0xc1 && (mode & 6) == 2) return address;
    if (asic5 && (control & 0xcf) == 0xc2) increment();
    return 0;
}

uint8_t Ssd::read(uint32_t at) const {
    if (at >= image.size()) return 0xff;
    if (kind == SsdType::ram || kind == SsdType::rom) return image[at];
    const auto& chip = chips[at >> chipShift];
    const bool ready = chip.readyAt <= clock->peripheralClockCount();
    switch (chip.command) {
        case 0x90:
            if (at & 1) {
                if (kind == SsdType::flash2) return chipShift == 21 ? 0xa0 : 0xa2;
                return chipShift == 17 ? 0xb4 : chipShift == 18 ? 0xbd : 0xa7;
            }
            return 0x89;
        case 0x70: return (ready ? 0x80 : 0) | chip.errors;
        case 0xa0: return ready ? image[at] : 0xff;
        case 0x20: return ready ? image[at] : 0;
        default: return image[at];
    }
}

void Ssd::write(uint32_t at, uint8_t value) {
    if (at >= image.size() || kind == SsdType::rom) return;
    if (kind == SsdType::ram) {
        changed |= image[at] != value;
        image[at] = value;
        return;
    }
    const bool type2 = kind == SsdType::flash2;
    const auto now = clock->peripheralClockCount();
    auto& chip = chips[at >> chipShift];
    if (type2 && now < chip.readyAt) {
        if (value == 0x70) chip.command = 0x70;
        return;
    }
    if (chip.command == 0x40) {
        if (!programVoltage) {
            chip.errors |= 0x08;
            chip.command = type2 ? 0x70 : 0xff;
            return;
        }
        chip.errors |= (image[at] & value) == value ? 0 : 0x10;
        changed |= image[at] != (image[at] & value);
        image[at] &= value;
        chip.readyAt = now + Asic9::oscillatorHz / (type2 ? 10000 : 100000);
        chip.command = type2 ? 0x70 : 0xa0;
    } else if (chip.command == 0x20 && value == (type2 ? 0xd0 : 0x20)) {
        if (!programVoltage) {
            chip.errors |= 0x08;
            chip.command = type2 ? 0x70 : 0xff;
            return;
        }
        const unsigned shift = type2 ? 16 : chipShift;
        auto begin = image.begin() + ((at >> shift) << shift);
        std::fill_n(begin, 1u << shift, 0xff);
        changed = true;
        chip.readyAt = now + Asic9::oscillatorHz / (type2 ? 2 : 100);
        chip.command = type2 ? 0x70 : 0xa0;
    } else {
        switch (value) {
            case 0x00:
            case 0xff: chip.command = 0xff; break;
            case 0x10:
            case 0x40: chip.command = 0x40; break;
            case 0x50:
                chip.errors = 0;
                if (type2) chip.command = 0x70;
                break;
            case 0x20:
            case 0x70:
            case 0x90:
            case 0xa0:
            case 0xc0: chip.command = value == 0xc0 ? 0xa0 : value; break;
        }
    }
}

}
