#ifndef SpringboardGps_h
#define SpringboardGps_h

#include <array>
#include <cstdint>
#include <optional>
#include <string>

class SpringboardGps {
   public:
    bool SetPosition(const std::string& position);
    void UseHost();
    bool SetHostFix(const std::string& position);
    bool UsesHost() const { return useHost; }
    bool HasHostFix() const { return hostPosition.has_value(); }
    std::string ManualPosition() const;
    void Reset();
    void Service(uint64_t now);
    uint8_t Read(unsigned reg);
    void Write(unsigned reg, uint8_t value);
    bool Irq() const { return (mcr & 8) && Interrupt() != 1; }

    template <typename T>
    void Save(T& chunk) {
        chunk.Put32(manualPosition.latitude);
        chunk.Put32(manualPosition.longitude);
        chunk.PutBool(useHost);
        chunk.Put16(divisor);
        chunk.Put8(ier);
        chunk.Put8(lcr);
        chunk.Put8(mcr);
        chunk.Put8(scratch);
        chunk.Put8(fcr);
        chunk.Put8(efr);
        chunk.PutBool(txInterrupt);
        chunk.PutBool(replyPending);
        chunk.Put32(command.size());
        std::array<char, 32> bytes{};
        command.copy(bytes.data(), bytes.size());
        chunk.PutBuffer(bytes.data(), bytes.size());
        chunk.PutString(useHost ? std::string() : data.substr(nextByte), 1024);
    }

    template <typename T>
    bool Load(T& chunk) {
        const auto lat = static_cast<int32_t>(chunk.Get32());
        const auto lon = static_cast<int32_t>(chunk.Get32());
        if (lat < -900000000 || lat > 900000000 || lon < -1800000000 || lon > 1800000000)
            return false;
        manualPosition = {lat, lon};
        useHost = chunk.GetBool();
        hostPosition.reset();
        divisor = chunk.Get16();
        ier = chunk.Get8();
        lcr = chunk.Get8();
        mcr = chunk.Get8();
        scratch = chunk.Get8();
        fcr = chunk.Get8();
        efr = chunk.Get8();
        txInterrupt = chunk.GetBool();
        replyPending = chunk.GetBool();
        const auto commandLength = chunk.Get32();
        std::array<char, 32> bytes{};
        if (commandLength > bytes.size()) return false;
        chunk.GetBuffer(bytes.data(), bytes.size());
        command.assign(bytes.data(), commandLength);
        data = chunk.GetString(1024);
        nextByte = ready = 0;
        restorePending = true;
        return true;
    }

   private:
    uint8_t Interrupt() const;
    void ReceiveCommand(uint8_t byte);
    bool DataReady() const { return nextByte < ready; }
    std::string Sentences(uint64_t second) const;

    struct Coordinates {
        // Ten-millionths of a degree.
        int32_t latitude, longitude;
    };
    static std::optional<Coordinates> ParsePosition(const std::string& position);
    Coordinates manualPosition{481173000, 115166667};
    std::optional<Coordinates> hostPosition;
    bool useHost{};
    std::string data, command;
    size_t nextByte{}, ready{};
    uint64_t lastSecond{UINT64_MAX};
    uint64_t paceStart{};
    bool restorePending{}, drainingRestore{};
    uint16_t divisor{};
    uint8_t ier{}, lcr{}, mcr{}, scratch{}, fcr{}, efr{};
    bool txInterrupt{true}, replyPending{};
};

#endif
