#ifndef FROND_USB_DRIVE_H
#define FROND_USB_DRIVE_H
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Serves the disks of a USB mass storage device (SCSI over the bulk-only transport) to a host program as a
// network block device: fixed newstyle NBD, one client at a time, one export per LUN named by its number.
// UsbBusHost moves the bulk packets, `Link` carries the NBD bytes. The greeting waits until a disk is ready.
// Every call runs on the emulator thread and times are emulated. Nothing here is session state.
class UsbDrive {
   public:
    struct Link {
        std::function<size_t()> sendSpace;
        std::function<size_t(const uint8_t*, size_t)> send;
        std::function<size_t(uint8_t*, size_t)> receive;
        std::function<size_t()> pending;
        std::function<uint64_t()> peer;  // 0 without a client, else a number that changes with the client
    };
    static constexpr unsigned sectorSize = 512, maxLuns = 4;
    static constexpr unsigned chunkSectors = 64;             // sectors in one SCSI command
    static constexpr uint32_t maxRequest = 32u << 20;        // bytes in one NBD request
    static constexpr uint64_t settleNs = 500000000, pollNs = 1000000000, retryNs = 250000000;
    static constexpr uint64_t timeoutNs = 20000000000;       // for one SCSI command

    struct Lun {
        bool ready{false};
        bool unsupported{false};  // has sectors of another size; only checked for a disk change
        uint64_t sectors{0};
        std::string name;
    };

    explicit UsbDrive(Link link) : link(std::move(link)) {}

    void Start(uint64_t now, unsigned luns);  // the device is configured
    void Stop();                              // the device left: a waiting request fails
    // The link was opened again: its peer numbers start over, so the client from before is forgotten.
    void LinkOpened() { SetClient(0); }

    // The next bulk OUT packet, false when there's none.
    bool OutPacket(uint8_t* packet, unsigned mps, unsigned& size, uint64_t now);
    bool WantIn() const { return stage == Stage::dataIn || stage == Stage::status; }
    void InPacket(const uint8_t* data, unsigned size, unsigned mps);
    void Stalled();  // a bulk endpoint halted; the host clears it
    // Answers the client and starts work. NextWake is when it next needs a call by itself.
    void Service(uint64_t now);
    uint64_t NextWake() const;
    bool ClientWaiting() const;
    // The transport broke: the host resets the device.
    bool Failed() const { return failed; }

    bool Running() const { return running; }
    bool ClientConnected() const { return state != Client::none; }
    const std::vector<Lun>& Luns() const { return luns; }
    std::vector<std::string> TakeMessages() { return std::move(messages); }

   private:
    enum class Stage { idle, command, dataIn, dataOut, status };
    enum class Purpose { inquiry, ready, capacity, sense, read, write, flush };
    enum class Client { none, greeting, flags, options, transmission, closed };
    struct Request {
        bool active{false};
        uint16_t type{0};
        std::array<uint8_t, 8> handle{};
        uint64_t offset{0};
        uint32_t length{0}, done{0};
        uint64_t retryAt{0};  // the disk is getting ready: when to send the command again
    };

    void Command(Purpose purpose, unsigned lun, uint64_t sector = 0, unsigned sectors = 0);
    void Complete(bool ok);
    void Identify();
    void NextChunk();
    void Finish(uint32_t error);
    void ServiceClient();
    void SetClient(uint64_t number);
    bool Take(size_t size);
    void Option(uint32_t option, uint32_t length);
    void OptionReply(uint32_t option, uint32_t type, const std::vector<uint8_t>& data = {});
    int FindExport(const std::string& name) const;
    void Flush();

    Link link;
    bool running{false}, failed{false};
    uint64_t now{0}, wakeAt{0}, deadline{0};
    std::vector<Lun> luns;
    std::vector<std::string> messages;

    Stage stage{Stage::idle};
    Purpose purpose{Purpose::inquiry}, failedPurpose{Purpose::inquiry};
    unsigned lun{0}, retries{0}, probeRetries{0};
    uint32_t tag{0};
    std::array<uint8_t, 31> cbw{};
    uint32_t dataLength{0}, moved{0};
    std::vector<uint8_t> data;       // of the command, from or to the device
    bool orphan{false};              // its client has gone
    uint64_t commandSector{0};
    unsigned commandSectors{0};
    unsigned identifying{0};         // the LUN being looked at
    bool identify{false};
    bool probing{false};             // the command under way is one of Identify's

    Client state{Client::none};
    uint64_t peer{0};
    bool noZeroes{false};
    int exported{-1};
    std::vector<uint8_t> in, out;    // NBD bytes from and to the client
    size_t outSent{0};
    Request request;
    std::vector<uint8_t> payload;    // a write's data, or what a read has so far
};
#endif
