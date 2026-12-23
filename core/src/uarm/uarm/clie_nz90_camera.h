#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "get_emu_time.h"
#include "isp1362.h"

// The NZ90's camera, a USB device inside the machine (CamLib and UsbCamVdClDrv). It takes vendor requests, answers
// each with a report on its interrupt pipe and hands over finished JPEG files in blocks. Its viewfinder picture goes
// to the companion chip's camera port (ClieNxCamera). Runs on the emulator thread.
class ClieNz90Camera final : public Isp1362Device {
   public:
    // picture fills width x height RGB24 pixels with what the camera sees.
    using Picture = std::function<void(uint32_t width, uint32_t height, std::vector<uint8_t>& rgb)>;
    ClieNz90Camera(GetEmuTime, std::function<bool()> powered, Picture picture);

    void Reset();

    bool Connected() const override { return powered(); }
    void BusReset() override;
    int Setup(unsigned address, const uint8_t packet[8]) override;
    int In(unsigned address, unsigned endpoint, uint8_t* data, unsigned size) override;
    int Out(unsigned address, unsigned endpoint, const uint8_t* data, unsigned size) override;
    bool InReady(unsigned address, unsigned endpoint) const override;
    // The viewfinder's lines come right to left unless register 0x33 is set, and the ROM turns them back round. The
    // app takes its thumbnail from the lines after a capture as they are, so those come left to right.
    bool Mirrored() const { return !(registers[0x33 * 8] & 1) && file.empty(); }
    // Whether the viewfinder is running: from half a second after register 0x0f is set.
    bool Viewing() const { return viewfinderAt && Now() >= viewfinderAt; }
    // A report is on its way.
    bool TaskRequired() const { return reportCount != 0; }

    template <typename H> void State(H& h) {
        h.Do32(address).Do32(nextAddress).Do32(configured).DoBuffer(request.data(), request.size()).Do32(received)
            .Do32(replySize).Do32(replySent).DoBuffer(reply.data(), reply.size()).Do32(stalled)
            .DoBuffer(registers.data(), registers.size()).Do32(reportCount);
        if (reportCount > reports.size()) reportCount = 0;
        for (auto& report : reports) h.Do64(report.at).DoBuffer(report.data.data(), report.data.size());
        uint32_t size = uint32_t(file.size());
        h.Do32(size).Do32(blockAt).Do32(blockLeft).Do32(blockReport).Do64(viewfinderAt);
        if (size > maxFile) size = 0;
        if (file.size() != size) file.resize(size);
        if (size) h.DoBuffer(file.data(), size);
        if (blockAt > size || blockLeft > size - blockAt) blockAt = blockLeft = 0;
        if (received > reply.size()) received = 0;
        if (replySize > reply.size()) replySize = 0;
        if (replySent > replySize) replySent = replySize;
    }

   private:
    static constexpr uint32_t maxFile = 4u << 20;
    struct Report {
        uint64_t at;
        std::array<uint8_t, 8> data;
    };
    uint64_t Now() const { return time.getTimeF(time.userdata); }
    void Reply(const uint8_t* data, unsigned size);
    void Standard();
    void Vendor();
    void Send(uint64_t delay, uint16_t code, uint8_t events, uint8_t registerNumber = 0);
    void Capture();
    static unsigned RegisterSize(unsigned number);

    GetEmuTime time;
    std::function<bool()> powered;
    Picture picture;
    bool trace;

    uint32_t address{}, nextAddress{}, configured{};
    std::array<uint8_t, 8> request{};
    uint32_t received{}, replySize{}, replySent{}, stalled{};
    std::array<uint8_t, 1032> reply{};  // the data stage, either way
    std::array<uint8_t, 256 * 8> registers{};
    std::array<Report, 16> reports{};
    uint32_t reportCount{};
    std::vector<uint8_t> file;
    uint32_t blockAt{}, blockLeft{}, blockReport{};
    uint64_t viewfinderAt{};
};
