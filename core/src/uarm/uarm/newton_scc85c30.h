#ifndef FROND_NEWTON_SCC85C30_H
#define FROND_NEWTON_SCC85C30_H

#include <array>
#include <cstdint>
#include <cstddef>

#include "HostUartPort.h"

class NewtonScc85c30 {
  public:
    NewtonScc85c30() { setInfraredTransmit(false); }
    uint8_t access(unsigned channel, bool data, bool write, uint8_t value, uint64_t clocks);
    void advance(uint64_t clocks);
    uint64_t nextEventClock() const;
    bool irq() const { return (master & 8) && pending(); }
    HostUartPort& port() { return channels[0]; }
    HostUartPort& infraredPort() { return channels[1]; }
    void setInfraredTransmit(bool enabled) { channels[1].externalTransmit = enabled; }
    void detach() { channels[0].detachPeer(); channels[1].detachPeer(); }
    void resetChannel(unsigned channel);

    // LToUDP carries LLAP with the flags and FCS stripped.
    static constexpr std::size_t maxLocalTalkFrame = 603;
    using SendFrame = void (*)(const uint8_t*, std::size_t, void*);
    void setLocalTalk(SendFrame send, void* context);
    bool receiveLocalTalk(const uint8_t* frame, std::size_t size);
    bool canReceiveLocalTalk() const;
    bool takeLocalTalkDmaByte(unsigned channel, uint8_t& value);

    template <class A> void infraredState(A& a) { a.DoBool(channels[1].txExternal); }

    template <class A> void localTalkState(A& a) {
        for (auto& channel : channels) channel.localTalkState(a);
    }

    template <class A> void state(A& a) {
        a.Do8(master).Do8(vector);
        for (auto& channel : channels) channel.state(a);
    }

  private:
    class Channel final : public HostUartPort {
      public:
        bool Attach(Read read, Write write, Active active, Detached detached, void* context) override;
        void Detach() override;
        bool SetInputs(uint8_t asserted) override;
        bool WantsInput() const override;
        bool ReceiverEnabled() const override;
        uint32_t DisableCount() const override { return disabled; }
        void Kick() override { startReceive(now); }
        HostUartMode Mode() const override;
        bool Rts() const override { return wr[5] & 2; }
        bool Dtr() const override { return wr[5] & 0x80; }
        void detachPeer();
        void advance(uint64_t clocks);
        void reset();
        uint8_t readData();
        void writeData(uint8_t value);
        void writeRegister(unsigned index, uint8_t value);
        uint8_t status() const;
        uint8_t pending() const;
        uint64_t nextEventClock() const;

        template <class A> void state(A& a) {
            a.DoBuffer(wr.data(), wr.size()).DoBuffer(rx.data(), rx.size());
            a.Do8(selected).Do8(rxCount).Do8(rxByte).Do8(txByte).Do8(txHolding).Do8(errors);
            a.DoBool(firstReceive).DoBool(txValid).DoBool(txPending).DoBool(extPending);
            a.Do64(rxAt).Do64(txAt).Do64(now).Do32(disabled);
            a.Require(selected < wr.size() && rxCount <= rx.size() &&
                      (!rxAt || rxAt > now) && (!txAt || txAt > now), "SCC queue and clock");
        }

        template <class A> void localTalkState(A& a) {
            a.DoBuffer(inFrame.data(), inFrame.size()).DoBuffer(outFrame.data(), outFrame.size());
            a.Do32(inSize).Do32(inPos).Do32(outSize);
            a.DoBool(eof).DoBool(eofDmaTransferred).DoBool(underrun).DoBool(closing).DoBool(outOverflow);
            a.Require(inSize <= inFrame.size() && inPos <= inSize && outSize <= outFrame.size() &&
                      (!(inSize || outSize || closing || eof) || sdlc()) &&
                      (!closing || txAt), "SCC SDLC state");
        }

        std::array<uint8_t, 16> wr{};
        uint8_t selected = 0, errors = 0;
        bool firstReceive = true, txPending = false, extPending = false;

      private:
        bool async() const { return (wr[4] & 0xc) != 0; }
        bool sdlc() const { return (wr[4] & 0x3c) == 0x20; }
        bool sdlcReceiveEnabled() const { return sdlc() && (wr[3] & 1); }
        void startFrameReceive(uint64_t clocks);
        void finishFrame();
        void abortFrame();
        bool loopback() const { return wr[14] & 0x10; }
        bool canTransmit() const;
        uint64_t frameClocks() const;
        void startTransmit(uint64_t clocks);
        void startReceive(uint64_t clocks);
        void receiveByte(uint8_t value);

        std::array<uint8_t, 3> rx{};
        uint8_t rxCount = 0, rxByte = 0, txByte = 0, txHolding = 0;
        bool txValid = false, externalTransmit = true, txExternal = true;
        uint64_t rxAt = 0, txAt = 0, now = 0;
        uint8_t inputs = 0;
        uint32_t disabled = 0;
        Read readPeer = nullptr;
        Write writePeer = nullptr;
        Active peerReady = nullptr;
        Detached peerDetached = nullptr;
        void* context = nullptr;

        std::array<uint8_t, maxLocalTalkFrame + 2> inFrame{};
        std::array<uint8_t, maxLocalTalkFrame> outFrame{};
        uint32_t inSize = 0, inPos = 0, outSize = 0;
        bool eof = false, eofDmaTransferred = false;
        bool underrun = true, closing = false, outOverflow = false;
        SendFrame sendFrame = nullptr;
        void* frameContext = nullptr;

        friend class NewtonScc85c30;
    };

    uint8_t pending() const { return uint8_t(channels[0].pending() << 3) | channels[1].pending(); }
    std::array<Channel, 2> channels;
    uint8_t master = 0, vector = 0;
};

#endif
