#include "spitz_pcmcia.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <string_view>
#include <sys/file.h>

#include "Dcf660w.h"
#include "FileCardBacking.h"
#include "PosixCompat.h"
#include "cf_ata.h"
#include "mem.h"
#include "pxa_GPIO.h"
#include "savestate/savestateAll.h"
#include "sdcard.h"
#include "spitz_cf_ethernet.h"
#include "storage/Io.h"

namespace {
constexpr uint32_t scoopBase[] = {0x10800000, 0x08800040};
constexpr uint32_t scoopSize = 0x2c;
constexpr uint32_t socketBase[] = {0x20000000, 0x30000000};
constexpr uint32_t socketSize = 0x10000000;
constexpr uint32_t spaceSize = 0x04000000;
constexpr unsigned cfSlot = 0, microdriveSlot = 1;
constexpr unsigned detectPin[] = {94, 93}, readyPin[] = {105, 106};

enum ScoopRegister {
    mcr, cdr, csr, cpr, ccr, irm, imr, isr, gpcr, gpwr, gprr,
};
constexpr uint16_t cardVoltage = 0x03, sdPower = 0x04, powerOutput = 0x80;
constexpr uint16_t powerGood = 0x8040;
constexpr uint16_t cardReset = 0x80;
constexpr uint16_t ioCard = 0x10;
constexpr uint16_t socketReady = 0x02;
constexpr uint16_t socketEmpty = 0x04;
constexpr uint16_t batteryGood = 0x30;
constexpr uint16_t noXVoltage = 0x80;

constexpr auto sectorBytes = CfAta::sectorBytes;
constexpr auto maxSectors = CfAta::maxSectors;
constexpr uint32_t savestateVersion = 4;
using MediaId = std::array<uint8_t, SD_CARD_ID_MAX_LEN>;

bool validMicrodriveId(std::string_view id) {
    return id.size() == MediaId{}.size() &&
           std::all_of(id.begin(), id.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

bool syncFile(int fd) {
    int result;
    do result = fsync(fd); while (result != 0 && errno == EINTR);
    return result == 0;
}

struct Socket {
    PxaGpio* gpio;
    unsigned slot;
    int disk = -1;
    uint64_t diskDevice = 0, diskInode = 0;
    MediaId mediaId{};
    std::shared_ptr<FileCardBacking> overlay{};
    uint64_t cardEpoch = 0;
    uint32_t sectors = 0;
    bool writable = false;
    uint16_t scoop[11]{};
    CfConfig config{};
    CfAta ata{};
    std::optional<SpitzCfEthernet> ethernet{};
    std::optional<Dcf660w> wifi{};

    bool Removable() const { return slot == cfSlot; }
    bool Present() const { return ethernet.has_value() || wifi.has_value() || BlockPresent(); }
    bool BlockPresent() const {
        return Removable() ? sectors && cardEpoch == sdCardStore(1).epoch() : disk >= 0;
    }
    bool Powered() const { return Present() && (scoop[cpr] & cardVoltage); }
    bool CardReset() const { return (scoop[ccr] & cardReset) || (wifi ? wifi->InReset() : config.ResetAsserted()); }
    bool Ready() const { return Powered() && !CardReset(); }

    bool ReadSector(uint32_t lba, uint8_t* data) {
        if (Removable()) return sdCardStore1Read(lba, data);
        const uint64_t offset = uint64_t(lba) * sectorBytes;
        if (overlay) return overlay->Read(offset, sectorBytes, data);
        return frondStorage::readAllAt(disk, data, sectorBytes, offset);
    }

    bool WriteSector(uint32_t lba, const uint8_t* data) {
        if (Removable()) return sdCardStore1Write(lba, data);
        const uint64_t offset = uint64_t(lba) * sectorBytes;
        if (overlay) return overlay->Write(offset, sectorBytes, data);
        return frondStorage::writeAllAt(disk, data, sectorBytes, offset);
    }

    bool Flush() const {
        if (!Present() || !writable) return true;
        if (Removable()) return bool(sdCardStore(1).snapshot());
        if (overlay) return bool(overlay->Snapshot());
        return syncFile(disk);
    }

    void UpdatePins() {
        pxaGpioSetState(gpio, detectPin[slot], !Present());
        // READY is active high in memory mode. IREQ is active low in I/O mode.
        const bool request = wifi ? wifi->IrqAsserted() : ethernet ? ethernet->Irq() : ata.Irq();
        const bool io = (scoop[mcr] & ioCard) || (wifi ? wifi->IoConfigured() : config.IoMode());
        pxaGpioSetState(gpio, readyPin[slot], io ? !Ready() || !request : Ready());
    }

    void ResetAta() {
        ata = {};
        if (ethernet) ethernet->Reset();
        if (wifi) wifi->Reset();
        UpdatePins();
    }

    void ResetCard() {
        config = {};
        ResetAta();
    }

    CfAta::Bus AtaBus() {
        return {sectors, writable, Removable(), this,
                [](void* context, uint32_t lba, uint8_t* data) {
                    return static_cast<Socket*>(context)->ReadSector(lba, data);
                },
                [](void* context, uint32_t lba, const uint8_t* data) {
                    return static_cast<Socket*>(context)->WriteSector(lba, data);
                },
                [](void* context) { return static_cast<Socket*>(context)->Flush(); },
                [](void* context) { static_cast<Socket*>(context)->UpdatePins(); }};
    }

    uint8_t Attribute(uint32_t offset, bool write, uint8_t value) {
        if (!Powered() || (offset & 1)) return 0xff;
        if (wifi) {
            if (scoop[ccr] & cardReset) return 0xff;
            if (write) {
                wifi->WriteAttribute(offset, value);
                UpdatePins();
            }
            return wifi->ReadAttribute(offset);
        }
        const bool isConfigRegister = offset >= CfConfig::base && offset <= CfConfig::base + 6;
        if (ethernet && !isConfigRegister) return Ready() ? ethernet->Attribute(offset) : 0xff;
        const uint8_t result = config.Attribute(offset, write, value, true, Ready(),
                                                ethernet ? ethernet->Irq() : ata.PendingIrq(), !Removable(),
                                                true /* primaryModes, which MAINTE needs */);
        if (write && offset == CfConfig::base) {
            if (config.ResetAsserted()) ResetAta();
            UpdatePins();
        }
        return result;
    }

    template <typename T>
    void SaveLoad(T& chunk) {
        config.SaveLoad(chunk);
        ata.SaveLoad(chunk);
    }

    void SetWriteProtect(bool locked) {
        writable = !locked;
        if (locked) ata.AbortWrite(AtaBus());
    }

    bool ValidTransfer() const { return ata.ValidTransfer(sectors); }
};
}  // namespace

struct SpitzPcmcia {
    ArmMem* mem;
    Socket sockets[2];
    unsigned socketCount;
    void (*gpioOutputsChanged)(void*, unsigned){};
    void* gpioOutputsContext{};
    void (*sdPowerChanged)(void*){};
    void* sdPowerContext{};
    bool swapOnLoad = false;
    SpitzCfEthernet::Transmit ethernetTransmit{};
    void* ethernetContext{};
    void (*wifiTransmit)(void*, const uint8_t*, size_t){};
    void* wifiContext{};
    bool wifiNetworkAvailable{};
};

namespace {
bool validAccessSize(uint_fast8_t size) { return size == 1 || size == 2 || size == 4; }

void configureWifiHost(SpitzPcmcia* pcmcia) {
    auto& wifi = *pcmcia->sockets[cfSlot].wifi;
    wifi.transmitFrame = [pcmcia](const auto& frame) {
        if (pcmcia->wifiTransmit) pcmcia->wifiTransmit(pcmcia->wifiContext, frame.data(), frame.size());
    };
    wifi.SetNetworkAvailable(pcmcia->wifiNetworkAvailable);
}

bool scoopAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* buf) {
    auto& pcmcia = *static_cast<SpitzPcmcia*>(context);
    const unsigned slot = pa >= scoopBase[0] ? 0 : 1;
    const uint32_t offset = pa - scoopBase[slot];
    auto* data = static_cast<uint8_t*>(buf);
    if (!validAccessSize(size) || (offset & 3) + size > 4) return false;
    auto& socket = pcmcia.sockets[slot];
    auto& regs = socket.scoop;
    const auto reg = offset / 4;
    uint16_t value = regs[reg];
    if (write) {
        if (reg == csr || reg == gprr) return true;
        const bool wasPowered = socket.Powered();
        const bool wasReset = socket.CardReset();
        const bool wasSdPowered = slot == cfSlot && (regs[cpr] & sdPower);
        for (unsigned i = 0; i < size && (offset & 3) + i < 2; ++i) {
            const unsigned shift = ((offset & 3) + i) * 8;
            value = (value & ~(0xffu << shift)) | (uint16_t(data[i]) << shift);
        }
        regs[reg] = reg == cpr ? value & ~powerGood : value;
        if ((reg == cpr && wasPowered != socket.Powered()) ||
            (reg == ccr && !wasReset && socket.CardReset()))
            socket.ResetCard();
        else
            socket.UpdatePins();
        if ((reg == gpcr || reg == gpwr) && pcmcia.gpioOutputsChanged)
            pcmcia.gpioOutputsChanged(pcmcia.gpioOutputsContext, slot);
        if (slot == cfSlot && reg == cpr && wasSdPowered != bool(regs[cpr] & sdPower) &&
            pcmcia.sdPowerChanged)
            pcmcia.sdPowerChanged(pcmcia.sdPowerContext);
    } else {
        if (reg == csr) {
            value = socket.Present() ? batteryGood | noXVoltage : socketEmpty;
            if (socket.Ready()) value |= socketReady;
        }
        if (reg == cpr && (value & powerOutput) && (value & cardVoltage)) value |= powerGood;
        if (reg == gprr) value = regs[gpcr] & regs[gpwr];
        for (unsigned i = 0; i < size; ++i) data[i] = uint32_t(value) >> (((offset & 3) + i) * 8);
    }
    return true;
}

bool socketAccess(void* context, uint32_t pa, uint_fast8_t size, bool write, void* buf) {
    auto& pcmcia = *static_cast<SpitzPcmcia*>(context);
    if (!validAccessSize(size)) return false;
    auto* data = static_cast<uint8_t*>(buf);
    const auto slot = pa >= socketBase[microdriveSlot] ? microdriveSlot : cfSlot;
    auto& socket = pcmcia.sockets[slot];
    uint32_t offset = pa - socketBase[slot];
    const uint32_t space = offset / spaceSize;
    offset %= spaceSize;
    if (space == 2) {
        for (unsigned i = 0; i < size; ++i) {
            const auto byte = socket.Attribute(offset + i, write, write ? data[i] : 0);
            if (!write) data[i] = byte;
        }
        return true;
    }
    if (socket.wifi) {
        if (space == 0 && size >= 2 && !(offset & 1) && socket.Ready()) {
            for (unsigned byte = 0; byte < size; byte += 2) {
                if (write) {
                    socket.wifi->WriteIo(offset + byte, uint16_t(data[byte] | (uint16_t(data[byte + 1]) << 8)));
                } else {
                    const auto word = socket.wifi->ReadIo(offset + byte);
                    data[byte] = uint8_t(word);
                    data[byte + 1] = uint8_t(word >> 8);
                }
            }
            socket.UpdatePins();
        } else if (!write) {
            memset(data, 0xff, size);
        }
        return true;
    }
    const auto mode = socket.config.IoMode();
    if (socket.ethernet) {
        if (space == 0 && mode == 1 && socket.Ready()) {
            socket.ethernet->Access(offset, write, data, size, pcmcia.ethernetTransmit, pcmcia.ethernetContext);
            socket.UpdatePins();
        } else if (!write) {
            memset(data, 0xff, size);
        }
        return true;
    }
    // Memory mode also has a 1 KiB data FIFO at 0x400.
    if (space == 3 && mode == 0 && (offset & ~0x3ffu) == 0x400) offset &= 1;
    if (space == 0 && mode == 1) offset &= 0xf;
    if (space == 0 && (mode == 2 || mode == 3)) {
        // Primary and secondary I/O: task file at 0x1f0 or 0x170, device control at 0x3f6 or 0x376.
        const uint32_t task = mode == 2 ? 0x1f0 : 0x170;
        if (offset - task < 8) offset -= task;
        else if (offset - (task + 0x206) < 2) offset = offset - (task + 0x206) + 0xe;
        else offset = UINT32_MAX;
    }
    const bool taskFile = (space == 0 && mode >= 1 && mode <= 3) || (space == 3 && mode == 0);
    if (!taskFile || !socket.Ready() || offset > 0xf) {
        if (!write) memset(data, 0xff, size);
        return true;
    }
    socket.ata.Access(socket.AtaBus(), offset, size, write, data);
    return true;
}
}  // namespace

SpitzPcmcia* spitzPcmciaInit(ArmMem* mem, PxaGpio* gpio, bool hasMicrodrive) {
    auto* pcmcia = new SpitzPcmcia{
        .mem = mem, .sockets = {{gpio, cfSlot}, {gpio, microdriveSlot}}, .socketCount = hasMicrodrive ? 2u : 1u,
    };
    for (unsigned i = 0; i < pcmcia->socketCount; ++i) {
        if (!memRegionAdd(mem, scoopBase[i], scoopSize, scoopAccess, pcmcia) ||
            !memRegionAdd(mem, socketBase[i], socketSize, socketAccess, pcmcia)) {
            spitzPcmciaDeinit(pcmcia);
            return nullptr;
        }
    }
    spitzPcmciaReset(pcmcia);
    return pcmcia;
}

void spitzPcmciaDeinit(SpitzPcmcia* pcmcia) {
    if (!pcmcia) return;
    for (unsigned i = 0; i < pcmcia->socketCount; ++i) {
        memRegionRemove(pcmcia->mem, scoopBase[i], scoopSize, pcmcia);
        memRegionRemove(pcmcia->mem, socketBase[i], socketSize, pcmcia);
    }
    auto& drive = pcmcia->sockets[microdriveSlot];
    drive.overlay.reset();
    if (drive.disk >= 0) close(drive.disk);
    delete pcmcia;
}

void spitzPcmciaReset(SpitzPcmcia* pcmcia) {
    for (unsigned i = 0; i < pcmcia->socketCount; ++i) {
        auto& socket = pcmcia->sockets[i];
        memset(socket.scoop, 0, sizeof(socket.scoop));
        socket.scoop[mcr] = 0x0100;
        socket.ResetCard();
    }
}

uint16_t spitzPcmciaGpioOutputs(const SpitzPcmcia* pcmcia, unsigned slot) {
    if (slot >= pcmcia->socketCount) return 0;
    const auto& regs = pcmcia->sockets[slot].scoop;
    return regs[gpcr] & regs[gpwr];
}

bool spitzPcmciaGpioDrivenLow(const SpitzPcmcia* pcmcia, unsigned slot, uint16_t mask) {
    if (slot >= pcmcia->socketCount) return false;
    const auto& regs = pcmcia->sockets[slot].scoop;
    return (regs[gpcr] & ~regs[gpwr] & mask) == mask;
}

void spitzPcmciaObserveGpioOutputs(SpitzPcmcia* pcmcia, void (*callback)(void*, unsigned), void* context) {
    pcmcia->gpioOutputsChanged = callback;
    pcmcia->gpioOutputsContext = context;
}

bool spitzPcmciaSdPowered(const SpitzPcmcia* pcmcia) {
    return pcmcia->sockets[cfSlot].scoop[cpr] & sdPower;
}

void spitzPcmciaObserveSdPower(SpitzPcmcia* pcmcia, void (*callback)(void*), void* context) {
    pcmcia->sdPowerChanged = callback;
    pcmcia->sdPowerContext = context;
}

bool spitzPcmciaMount(SpitzPcmcia* pcmcia, const char* path, bool writable, const char* mediaId) {
    auto& socket = pcmcia->sockets[microdriveSlot];
    if (pcmcia->socketCount <= microdriveSlot || !path || socket.Present() ||
        (mediaId && !validMicrodriveId(mediaId))) return false;
    int flags = (writable ? O_RDWR : O_RDONLY) | O_CLOEXEC;
    if (mediaId) flags |= O_NOFOLLOW;
#ifdef O_BINARY
    flags |= O_BINARY;
#endif
    frondStorage::Fd candidate(open(path, flags));
    if (candidate.fd < 0 || flock(candidate.fd, (writable ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
        return false;
#ifndef _WIN32
    struct flock imageLock{};
    imageLock.l_type = writable ? F_WRLCK : F_RDLCK;
    imageLock.l_whence = SEEK_SET;
    if (fcntl(candidate.fd, F_OFD_SETLK, &imageLock) != 0) return false;
#endif
    struct stat st{};
    frondPosix::FileStamp stamp;
    if (fstat(candidate.fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        !frondPosix::ReadFileStamp(candidate.fd, st, stamp)) return false;
    const auto bytes = frondStorage::sizeOf(candidate.fd);
    if (bytes <= 0 || bytes % sectorBytes || bytes / sectorBytes > maxSectors) return false;

    if (writable && mediaId) {
        const std::filesystem::path image(path);
        struct stat named{};
        if (stat(path, &named) != 0 || !frondPosix::FileMatchesPath(candidate.fd, image, st, named))
            return false;
        const auto root = image.parent_path() / (".gen-" + image.filename().string() + "-root");
        std::error_code ec;
        // The machine save owns the commit point. A working overlay has no published root.
        if (std::filesystem::exists(root, ec) || ec || !FileCardBacking::DiscardGenerations(image))
            return false;
        FileCardOptions options;
        options.identity = mediaId;
        options.recoverRootlessBase = true;
        auto overlay = FileCardBacking::Open(image, bytes, 0, options);
        if (!overlay || !overlay->DurableIs(image) || overlay->RootGenerationId() != 0) return false;
        if (stat(path, &named) != 0 || !frondPosix::FileMatchesPath(candidate.fd, image, st, named))
            return false;
        socket.overlay = std::move(overlay);
    }

    socket.disk = candidate.fd;
    socket.diskDevice = stamp.dev;
    socket.diskInode = stamp.ino;
    if (mediaId) std::copy_n(mediaId, socket.mediaId.size(), socket.mediaId.begin());
    candidate.fd = -1;
    socket.sectors = bytes / sectorBytes;
    socket.writable = writable;
    socket.ResetCard();
    return true;
}

bool spitzPcmciaFlushMicrodrive(const SpitzPcmcia* pcmcia) {
    const auto& drive = pcmcia->sockets[microdriveSlot];
    return !drive.Present() || !drive.writable || syncFile(drive.disk);
}

bool spitzPcmciaForEachMicrodriveChange(const SpitzPcmcia* pcmcia, const CardBacking::OverlayFn& fn) {
    const auto& overlay = pcmcia->sockets[microdriveSlot].overlay;
    if (!overlay) return true;
    auto pin = overlay->Snapshot();
    return pin && overlay->ForEachOverlayIn(*pin, fn);
}

bool spitzPcmciaWriteMicrodriveBase(SpitzPcmcia* pcmcia, uint64_t offset, const void* data, size_t count) {
    const auto& drive = pcmcia->sockets[microdriveSlot];
    return drive.overlay && data && cardRangeOk(drive.overlay->Size(), offset, count) &&
           frondStorage::writeAllAt(drive.disk, data, count, offset);
}

bool spitzPcmciaResetMicrodriveOverlay(SpitzPcmcia* pcmcia) {
    const auto& overlay = pcmcia->sockets[microdriveSlot].overlay;
    return !overlay || overlay->Rollback();
}

bool spitzPcmciaInsertCompactFlash(SpitzPcmcia* pcmcia, bool writeProtected) {
    auto& socket = pcmcia->sockets[cfSlot];
    const auto& card = sdCardStore(1);
    const auto sectors = card.sectorCount();
    if (socket.Present() || !sectors || sectors > maxSectors || !*card.getId()) return false;
    socket.mediaId = {};
    const auto id = std::string_view(card.getId());
    std::copy(id.begin(), id.end(), socket.mediaId.begin());
    socket.cardEpoch = card.epoch();
    socket.sectors = sectors;
    socket.writable = !writeProtected;
    socket.ResetCard();
    return true;
}

void spitzPcmciaEjectCompactFlash(SpitzPcmcia* pcmcia) {
    auto& socket = pcmcia->sockets[cfSlot];
    if (socket.ethernet || socket.wifi) return;
    socket.sectors = 0;
    socket.mediaId = {};
    socket.writable = false;
    socket.ResetCard();
}

bool spitzPcmciaCompactFlashInserted(const SpitzPcmcia* pcmcia) {
    return pcmcia->sockets[cfSlot].BlockPresent();
}

void spitzPcmciaSetCompactFlashWriteProtect(SpitzPcmcia* pcmcia, bool locked) {
    auto& socket = pcmcia->sockets[cfSlot];
    if (socket.BlockPresent()) socket.SetWriteProtect(locked);
}

void spitzPcmciaSetCompactFlashSwapOnLoad(SpitzPcmcia* pcmcia, bool allow) {
    pcmcia->swapOnLoad = allow;
}

bool spitzPcmciaInsertEthernet(SpitzPcmcia* pcmcia) {
    auto& socket = pcmcia->sockets[cfSlot];
    if (socket.Present()) return false;
    socket.ethernet.emplace();
    socket.ResetCard();
    return true;
}

void spitzPcmciaEjectEthernet(SpitzPcmcia* pcmcia) {
    auto& socket = pcmcia->sockets[cfSlot];
    if (!socket.ethernet) return;
    socket.ethernet.reset();
    socket.ResetCard();
}

bool spitzPcmciaEthernetInserted(const SpitzPcmcia* pcmcia) {
    return pcmcia->sockets[cfSlot].ethernet.has_value();
}

bool spitzPcmciaEthernetReceive(SpitzPcmcia* pcmcia, const uint8_t* frame, size_t size) {
    auto& socket = pcmcia->sockets[cfSlot];
    if (!socket.ethernet || !socket.Ready() || socket.config.IoMode() != 1) return false;
    const bool accepted = socket.ethernet->Receive(frame, size);
    socket.UpdatePins();
    return accepted;
}

void spitzPcmciaEthernetTransmit(SpitzPcmcia* pcmcia,
                              void (*transmit)(void*, const uint8_t*, size_t), void* context) {
    pcmcia->ethernetTransmit = transmit;
    pcmcia->ethernetContext = context;
}

bool spitzPcmciaInsertWifi(SpitzPcmcia* pcmcia) {
    auto& socket = pcmcia->sockets[cfSlot];
    if (socket.Present()) return false;
    socket.wifi.emplace();
    socket.ResetCard();
    configureWifiHost(pcmcia);
    return true;
}

void spitzPcmciaEjectWifi(SpitzPcmcia* pcmcia) {
    auto& socket = pcmcia->sockets[cfSlot];
    if (!socket.wifi) return;
    socket.wifi.reset();
    socket.ResetCard();
}

bool spitzPcmciaWifiInserted(const SpitzPcmcia* pcmcia) {
    return pcmcia->sockets[cfSlot].wifi.has_value();
}

bool spitzPcmciaWifiAssociated(const SpitzPcmcia* pcmcia) {
    const auto& socket = pcmcia->sockets[cfSlot];
    return socket.wifi && socket.Ready() && socket.wifi->Associated();
}

void spitzPcmciaWifiNetworkAvailable(SpitzPcmcia* pcmcia, bool available) {
    pcmcia->wifiNetworkAvailable = available;
    auto& socket = pcmcia->sockets[cfSlot];
    if (!socket.wifi) return;
    socket.wifi->SetNetworkAvailable(available);
    socket.UpdatePins();
}

bool spitzPcmciaWifiReceive(SpitzPcmcia* pcmcia, const uint8_t* frame, size_t size) {
    if (!frame || size < 14 || size > 1514 || !spitzPcmciaWifiAssociated(pcmcia)) return false;
    auto& socket = pcmcia->sockets[cfSlot];
    const bool accepted = socket.wifi->ReceiveFrame({frame, frame + size});
    socket.UpdatePins();
    return accepted;
}

void spitzPcmciaWifiTransmit(SpitzPcmcia* pcmcia,
                          void (*transmit)(void*, const uint8_t*, size_t), void* context) {
    pcmcia->wifiTransmit = transmit;
    pcmcia->wifiContext = context;
}

template <typename T>
void spitzPcmciaSave(SpitzPcmcia* pcmcia, T& savestate) {
    auto chunk = savestate.GetChunk(ChunkType::spitzPcmcia, savestateVersion);
    if (!chunk) return;
    SaveChunkHelper helper(*chunk);
    auto& internal = pcmcia->sockets[microdriveSlot];
    auto& external = pcmcia->sockets[cfSlot];
    const bool portable = internal.mediaId[0] != 0;
    helper.Do32(internal.sectors).Do64(portable ? 0 : internal.diskDevice)
        .Do64(portable ? 0 : internal.diskInode).DoBool(internal.writable);
    for (auto& socket : pcmcia->sockets) helper.DoBuffer16(socket.scoop, std::size(socket.scoop));
    internal.SaveLoad(helper);
    const bool inserted = external.BlockPresent();
    MediaId absent{};
    helper.DoBuffer(internal.mediaId.data(), internal.mediaId.size())
        .Do32(inserted ? external.sectors : 0)
        .DoBuffer(inserted ? external.mediaId.data() : absent.data(), absent.size());
    const bool ethernet = external.ethernet.has_value(), wifi = external.wifi.has_value();
    if (inserted || ethernet || wifi) external.SaveLoad(helper);
    else {
        auto empty = Socket{external.gpio, cfSlot};
        empty.SaveLoad(helper);
    }
    helper.DoBool(ethernet);
    if (ethernet) external.ethernet->SaveLoad(helper);
    helper.DoBool(wifi);
    if (wifi) {
        auto bytes = external.wifi->Save();
        helper.Do32(uint32_t(bytes.size())).DoBuffer(bytes.data(), bytes.size());
    }
}

template <typename T>
void spitzPcmciaLoad(SpitzPcmcia* pcmcia, T& loader, bool resetting) {
    uint32_t version;
    auto chunk = loader.GetChunkOrFail(ChunkType::spitzPcmcia, savestateVersion, "Spitz PCMCIA", version);
    if (!chunk) return;
    if (version == 0) {
        logPrintf("Spitz PCMCIA state lacks the Microdrive image identity");
        loader.NotifyError();
        return;
    }
    auto restored = *pcmcia;
    auto& internal = restored.sockets[microdriveSlot];
    auto& external = restored.sockets[cfSlot];
    LoadChunkHelper helper(*chunk);
    uint32_t mediaSectors = 0, cfSectors = 0;
    uint64_t diskDevice = 0, diskInode = 0;
    bool writable = false;
    MediaId mediaId{}, cfId{};
    helper.Do32(mediaSectors).Do64(diskDevice).Do64(diskInode).DoBool(writable);
    for (auto& socket : restored.sockets) helper.DoBuffer16(socket.scoop, std::size(socket.scoop));
    internal.SaveLoad(helper);
    if (version >= 2) {
        helper.DoBuffer(mediaId.data(), mediaId.size()).Do32(cfSectors).DoBuffer(cfId.data(), cfId.size());
        external.SaveLoad(helper);
    }
    const bool initial = resetting && !mediaSectors && !diskDevice && !diskInode && !writable && mediaId == MediaId{};
    const bool sameInternal = mediaSectors == internal.sectors && writable == internal.writable &&
        (mediaId == MediaId{} ? diskDevice == internal.diskDevice && diskInode == internal.diskInode :
                               mediaId == internal.mediaId && !diskDevice && !diskInode);
    if (!initial && !sameInternal) {
        logPrintf("Spitz PCMCIA state requires the same Microdrive image and access mode");
        loader.NotifyError();
        return;
    }
    bool ethernet = false;
    std::optional<SpitzCfEthernet> restoredEthernet;
    if (version >= 3) {
        helper.DoBool(ethernet);
        if (ethernet) restoredEthernet.emplace().SaveLoad(helper);
    }
    bool wifi = false;
    std::optional<Dcf660w> restoredWifi;
    if (version >= 4) {
        helper.DoBool(wifi);
        if (wifi) {
            uint32_t length = 0;
            helper.Do32(length);
            if (!length || length > Dcf660w::maxSnapshotBytes) {
                loader.NotifyError();
                return;
            }
            std::vector<uint8_t> bytes(length);
            helper.DoBuffer(bytes.data(), bytes.size());
            if (chunk->HasError() || !restoredWifi.emplace().Load(bytes.data(), bytes.size())) {
                loader.NotifyError();
                return;
            }
        }
    }
    const bool sameExternal = external.BlockPresent() ? cfSectors == external.sectors && cfId == external.mediaId
                                                     : !cfSectors && cfId == MediaId{};
    const bool allowedSwap = pcmcia->swapOnLoad && (!external.BlockPresent() || !cfSectors);
    if ((ethernet && wifi) || ((ethernet || wifi) && (cfSectors || cfId != MediaId{} || external.BlockPresent())) ||
        (!sameExternal && !resetting && !allowedSwap)) {
        logPrintf("Spitz PCMCIA state requires the same CompactFlash card");
        loader.NotifyError();
        return;
    }
    if (chunk->HasError() || !internal.ValidTransfer() ||
        (sameExternal && !external.ValidTransfer()) ||
        (internal.ata.Writing() && !internal.writable)) {
        loader.NotifyError();
        return;
    }
    if (!sameExternal || version == 1 || (resetting && (external.ethernet || external.wifi))) {
        external.config = {};
        external.ata = {};
        if (!resetting) external.scoop[cpr] &= ~cardVoltage;
    }
    if (!resetting) {
        external.ethernet = std::move(restoredEthernet);
        external.wifi = std::move(restoredWifi);
    } else {
        if (external.ethernet) external.ethernet->Reset();
        if (external.wifi) external.wifi->Reset();
    }
    *pcmcia = std::move(restored);
    if (pcmcia->sockets[cfSlot].wifi) configureWifiHost(pcmcia);
    for (unsigned i = 0; i < pcmcia->socketCount; ++i) pcmcia->sockets[i].UpdatePins();
    auto& liveExternal = pcmcia->sockets[cfSlot];
    if (!liveExternal.writable) liveExternal.ata.AbortWrite(liveExternal.AtaBus());
}

template void spitzPcmciaSave(SpitzPcmcia*, Savestate<ChunkType>&);
template void spitzPcmciaSave(SpitzPcmcia*, SavestateProbe<ChunkType>&);
template void spitzPcmciaLoad(SpitzPcmcia*, SavestateLoader<ChunkType>&, bool);
