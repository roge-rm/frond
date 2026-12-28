#ifndef FROND_TOSA_SLOTS_H
#define FROND_TOSA_SLOTS_H

#include <array>
#include <cstdint>

#include "cf_ata.h"
#include "sdcard.h"

struct ArmMem;
struct PxaGpio;
enum class ChunkType : uint32_t;
template <typename T> class SavestateLoader;

class TosaSlots {
   public:
    explicit TosaSlots(SdCardStore& main, SdCardStore& jacket);
    ~TosaSlots();

    bool Attach(ArmMem*, PxaGpio*);
    void Reset();
    void SetJacket(bool attached);
    bool JacketAttached() const { return jacketAttached; }
    bool Insert(unsigned slot, bool writeProtected);
    void Eject(unsigned slot);
    bool Inserted(unsigned slot) const;
    void SetWriteProtect(unsigned slot, bool locked);
    void AllowMainSwapOnLoad(bool allow) { mainSwapOnLoad = allow; }

    void SetSd(bool inserted, bool writeProtected);
    bool SdPowered() const;
    void ObserveSdPower(void (*callback)(void*), void* context);
    uint16_t GpioOutputs(unsigned slot) const;
    void ObserveOutputs(void (*callback)(void*, unsigned), void* context);

    template <typename T> void LegacyScoopState(T& helper) {
        for (auto& socket : sockets)
            for (uint16_t& reg : socket.scoop) helper.Do16(reg);
    }
    template <typename T> void Save(T&);
    void Load(SavestateLoader<ChunkType>&, bool resetting);

   private:
    using CardId = std::array<char, SD_CARD_ID_MAX_LEN + 1>;

    struct Socket {
        TosaSlots* owner;
        SdCardStore* store;
        unsigned index;
        std::array<uint16_t, 11> scoop{};
        CfConfig config{};
        CfAta ata{};
        CardId id{};
        uint32_t sectors{};
        uint64_t epoch{};
        bool writable{};

        bool Inserted() const;
        bool Present() const;
        bool Powered() const;
        bool Ready() const;
        void UpdateReadyPin();
        void ResetAta();
        void ResetCard();
        CfAta::Bus Bus();
        template <typename T> void State(T&);
    };

    static bool ScoopAccess(void*, uint32_t, uint_fast8_t, bool, void*);
    static bool SocketAccess(void*, uint32_t, uint_fast8_t, bool, void*);
    void UpdateDetect();
    void SdPowerChanged(bool previous);

    ArmMem* memory{};
    PxaGpio* gpio{};
    std::array<Socket, 2> sockets;
    bool jacketAttached{};
    bool sdInserted{};
    bool sdWriteProtected{};
    bool mainSwapOnLoad{};
    void (*sdPowerCallback)(void*){};
    void* sdPowerContext{};
    void (*outputsCallback)(void*, unsigned){};
    void* outputsContext{};
};

#endif
