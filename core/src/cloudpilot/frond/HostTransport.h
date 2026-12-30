#ifndef FROND_68K_HOST_TRANSPORT_H
#define FROND_68K_HOST_TRANSPORT_H

// Cloudpilot's serial transport for one side of the DragonBall UART (the cradle serial port or
// the IR port) on a host link. Bytes from the host reach the guest no faster than the baud
// rate the guest set, so a burst from the host doesn't overrun the UART's receive FIFO.

#include <algorithm>

#include "EmCPU68K.h"
#include "EmSession.h"
#include "EmTransportSerial.h"
#include "HostLink.h"
#include "HardwareLab.h"

// Bytes the guest could have received since the mark at its baud rate (10 bits a byte), up to 64.
// Time is the guest's system cycles, or the clock passed in.
class BaudCredit68k {
   public:
    void Restart() { Restart(gSession->GetSystemCycles()); }
    void Restart(uint64_t now) { mark = now; }
    // No credit left over, counting again from now.
    void Reset(uint64_t now) {
        credit = 0;
        mark = now;
    }
    long Take(long baud) { return Take(baud, gSession->GetSystemCycles()); }
    long Take(long baud, uint64_t now) {
        const double perByte = gSession->GetClocksPerSecond() * 10.0 / std::max<long>(baud, 300);
        if (now > mark && perByte > 0) {
            const long more = long(double(now - mark) / perByte);
            if (more > 0) {
                credit = std::min<long>(credit + more, 64);
                mark += uint64_t(more * perByte);
            }
        } else if (now < mark) {
            mark = now;
        }
        return credit;
    }
    BaudCredit68k& operator-=(long used) {
        credit -= used;
        return *this;
    }

   private:
    long credit{0};
    uint64_t mark{0};
};

// Delay in guest cycles for a host link or guest nanoseconds for an infrared peer.
// Data stays in the original receive queue. A lost byte still uses line time.
struct LinkConditions68k {
    uint64_t start{};
    bool waiting{};
    unsigned rx{}, tx{};

    uint64_t ReadyAt(uint64_t now, uint64_t ticks) {
        if (!waiting || now < start) {
            waiting = true;
            start = now;
        }
        return start + ticks;
    }
    static bool Lose(unsigned& fraction, unsigned percent) {
        fraction += percent;
        if (fraction < 100) return false;
        fraction -= 100;
        return true;
    }
    void Received(void* data, long& count, unsigned loss) {
        if (count > 0) waiting = false;
        if (!loss) return;
        auto* bytes = static_cast<uint8_t*>(data);
        long kept = 0;
        for (long i = 0; i < count; ++i)
            if (!Lose(rx, loss)) bytes[kept++] = bytes[i];
        count = kept;
    }
    template<class Send>
    void Write(const void* data, long count, unsigned loss, Send send) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        if (!loss) return send(bytes, size_t(count));
        for (long i = 0; i < count; ++i)
            if (!Lose(tx, loss)) send(bytes + i, 1);
    }
};

class HostTransport68k : public EmTransportSerial {
   public:
    explicit HostTransport68k(HostLink68k& link) : link(link) {}

    bool Open() override {
        conditions = {};
        open = true;
        link.DropReceived();
        credit.Reset(Now());
        waiting = false;
        idleUntil = 0;
        return true;
    }
    bool Close() override {
        open = false;
        return true;
    }
    bool IsOpen() const { return open; }

    bool Read(long& count, void* data) override {
        const long allowed = Allowed();
        count = long(link.Take(static_cast<uint8_t*>(data), size_t(std::max(0L, std::min(count, allowed)))));
        credit -= count;
        if (link.Available() == 0) waiting = false;
        if (FrameGapOn() && count > 0 && static_cast<uint8_t*>(data)[count - 1] == kIrdaEof)
            idleUntil = Now() + FrameGapCycles();
        conditions.Received(data, count, Loss());
        return true;
    }
    bool Write(long& count, const void* data) override {
        if (open && count > 0 && Online())
            conditions.Write(data, count, Loss(), [&](const uint8_t* bytes, size_t n) { link.Send(bytes, n); });
        return true;
    }
    bool CanRead() override { return open && Allowed() > 0; }
    bool CanWrite() override { return open; }
    size_t BytesPending() override { return open ? std::min<size_t>(link.Available(), size_t(Allowed())) : 0; }

    // On the IR side, with the guest UART in IrDA mode, SIR frames (BOF ... EOF) from the host
    // reach the guest with the line idle between them for at least FrameGapCycles. A Palm's IrDA
    // stack leaves milliseconds between frames, which the host link loses when the guest receiving
    // runs behind the sender.
    void SetFrameGap(bool on) { frameGap = on; }

    void SetRTS(RTSControl) override {}
    void SetDTR(bool) override {}
    void SetBreak(bool) override {}
    bool RequiresSync() override { return false; }
    void OnTransactionStateChange(EmUARTDragonball::TransactionState, EmUARTDragonball::TransactionState) override {}

    // Called between slices. Follows the guest's line driver for this side, which a session
    // load doesn't report; with the port closed, what the host sends is dropped.
    void Service(bool lineDriverOn) {
        if (lineDriverOn != open) lineDriverOn ? Open() : Close();
        if (!Online()) {
            conditions = {};
            idleUntil = 0;
            link.DropQueued();
        } else if (!open) link.DropReceived();
        TrackArrival();
    }

    // Tests drive the clock with this.
    static inline uint64_t (*testClock)() = nullptr;

   private:
    LinkConditions68k conditions;
    bool Online() const { return frameGap ? frondLab::Current().irOnline : frondLab::Current().serialOnline; }
    unsigned Loss() const { return frameGap ? frondLab::Current().irLoss : frondLab::Current().serialLoss; }
    unsigned Delay() const { return frameGap ? frondLab::Current().irDelayMs : frondLab::Current().serialDelayMs; }
    // The host link has no arrival times. Start counting when bytes first appear
    // so an idle spell cannot deliver a whole reply before Palm OS re-arms RX.
    void TrackArrival() {
        const bool any = link.Available() > 0;
        if (any && !waiting) {
            waitingSince = Now();
            credit.Reset(waitingSince);
        }
        if (!any || !Delay()) conditions.waiting = false;
        else conditions.ReadyAt(Now(), 0);
        waiting = any;
    }
    long Credit() {
        TrackArrival();
        return waiting ? credit.Take(config.fBaud, Now()) : 0;
    }
    // Credit, held at zero during a frame gap and stopping after the frame's EOF. Credit starts
    // again from the end of the gap, so the next frame comes in at the line's rate after it.
    long Allowed() {
        if (!Online()) return 0;
        if (FrameGapOn() && idleUntil) {
            const uint64_t now = Now();
            // A gap reaching past a full one from now was set before a load moved the clock back.
            if (idleUntil > now + FrameGapCycles()) idleUntil = now;
            if (now < idleUntil) {
                TrackArrival();
                return 0;
            }
            // From the gap's end, or from when the bytes came if that was later.
            TrackArrival();
            if (waiting) credit.Reset(std::max(idleUntil, waitingSince));
            idleUntil = 0;
        }
        long c = Credit();
        if (c > 0 && Delay()) {
            const auto now = Now();
            if (now < conditions.ReadyAt(now, uint64_t(double(gSession->GetClocksPerSecond()) * Delay() / 1000.0)))
                return 0;
            c = 1;
        }
        if (!FrameGapOn()) return c;
        return std::min<long>(c, long(link.CountThrough(kIrdaEof)));
    }
    // 5 ms: the T415 drops an SNRM that follows a XID frame much closer than that, and the
    // Palm stacks seen leave 10 ms or more there.
    uint64_t FrameGapCycles() const { return uint64_t(gSession->GetClocksPerSecond() * 0.005); }
    bool FrameGapOn() const { return frameGap && config.fIrda; }
    // The CPU's own cycle count, which moves mid-slice; the system count only moves between slices.
    static uint64_t Now() {
        return testClock ? testClock() : gCPU68K ? gCPU68K->CycleNow() : gSession->GetSystemCycles();
    }
    static constexpr uint8_t kIrdaEof = 0xc1;
    bool frameGap{false};
    uint64_t idleUntil{0};
    bool waiting{false};
    uint64_t waitingSince{0};

    HostLink68k& link;
    bool open{false};
    BaudCredit68k credit;
};

#endif
