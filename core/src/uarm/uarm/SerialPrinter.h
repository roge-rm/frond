#ifndef FROND_SERIAL_PRINTER_H
#define FROND_SERIAL_PRINTER_H

// A printer on a board's serial port, in the host's place: Frond Printer on a cable. It takes every byte the
// guest sends as print data and asserts CTS, DSR and DCD while it's on, as a printer's cable does. A job ends
// when the guest drops DTR (its port closes or the line driver goes off) and the line then goes quiet for a
// few byte times, when DTR comes up again with more bytes, or when the guest sends nothing for idleNs of
// guest time. Finished jobs join the held output, which the host saves or clears as the IR printer's. A job
// past limit is thrown away whole: the rest of it is refused until its end and counted in Overflows. Guest
// time and DTR come from HostUartPort::ModemSide, its edges from DtrEdges where the port counts them, so a
// drop inside one slice still ends the job; elsewhere DTR is looked at between slices.
//
// Runs on the emulation thread. Not session state: a load or reset takes it off the port and throws away a
// job still coming in, and Service attaches again.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "HostUartPort.h"
#include "RawPrintJob.h"
#include "plp/PlpServices.h"

class SerialPrinter {
   public:
    static constexpr size_t limit = 16u << 20;
    static constexpr uint64_t idleNs = 5000000000ull;

    bool Start(HostUartPort* port, std::string& error) {
        Stop();
        uint64_t now = 0;
        bool dtr = false;
        if (!port || !port->ModemSide(now, dtr)) {
            error = "This serial port takes no printer.";
            return false;
        }
        this->port = port;
        clock = clockMark = 0;
        reconnectAt = 0;
        Now();
        dtrSeen = dtr;
        edges = port->DtrEdges(drops, rises);
        dropPending = refusing = false;
        Service();
        return true;
    }
    void Stop() {
        if (port && attached) port->Detach();
        attached = false;
        port = nullptr;
        plp.reset();
        plpReady = plpFailed = false;
        job.abort();
    }
    bool Active() const { return port != nullptr; }

    // Between slices: attaches, sets the lines and ends a job on a DTR drop or idle.
    void Service() {
        if (!port) return;
        if (pcClock) {
            ServiceWprt();
            return;
        }
        if (!attached) {
            if (!port->Attach(Read, Write, Pending, Detached, this)) return;
            attached = true;
            port->SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
        }
        const uint64_t now = Now();
        Lines(now);
        if (dropPending && now - std::max(lastByte, dropAt) >= QuietNs()) {
            dropPending = false;
            End();
            refusing = false;
        }
        if ((Receiving() || refusing) && now - lastByte >= idleNs) {
            End();
            refusing = dropPending = false;
        }
    }

    // Held output: finished jobs not yet saved or cleared, back to back.
    size_t HeldBytes() const { return held.size(); }
    unsigned HeldJobs() const { return heldJobs; }
    bool Receiving() const { return job.state() == RawPrintJob::State::collecting; }
    size_t ReceivingBytes() const { return Receiving() ? job.size() : 0; }
    // Publishes the held output through output, which must copy the bytes; the held output is empty after.
    // A rejected output (nothing written) keeps the held output for another try.
    RawPrintJob::State Save(RawPrintJob::Output output, void* context) {
        if (!held.size()) return RawPrintJob::State::rejected;
        const auto result = held.finishOrKeep(output, context);
        if (result == RawPrintJob::State::rejected) return result;
        heldJobs = 0;
        held.begin();
        ++activity;
        return result;
    }
    void Clear() {
        held.abort();
        heldJobs = 0;
        held.begin();
        ++activity;
    }
    // Changes whenever a byte arrives or a job ends.
    uint64_t Activity() const { return activity; }
    // printer idle or printer receiving, then the held jobs and bytes.
    std::string Describe() const {
        if (!port) return "off";
        std::string s = Receiving() ? "printer receiving " + std::to_string(job.size())
                        : refusing  ? "printer refusing a job over 16 MB"
                                    : "printer idle";
        if (heldJobs) s += ", " + std::to_string(heldJobs) + " held, " + std::to_string(held.size()) + " bytes";
        if (overflows) s += ", " + std::to_string(overflows) + " too big";
        return s;
    }
    // Jobs thrown away: cut off by a load or reset, too big, or with no room left in the held output.
    unsigned Dropped() const { return dropped; }
    // Of those, the jobs over limit.
    unsigned Overflows() const { return overflows; }
    // A job over limit is being refused until its end.
    bool Refusing() const { return refusing; }
    std::string Status() const {
        // WPRT marks the end of a job, so completed jobs need no idle wait. A raw printer is ready once on.
        return std::string(Active() || HeldBytes() ? "attached " : "off ") +
               (Receiving() ? "receiving" : plpReady || (!pcClock && Active()) ? "ready" : "waiting") +
               " bytes=" + std::to_string(HeldBytes()) + " receiving=" + std::to_string(ReceivingBytes()) +
               " last=none idle=" + (HeldBytes() ? "5000" : "-1");
    }

    explicit SerialPrinter(std::function<uint32_t()> pcClock = {}) : pcClock(std::move(pcClock)) { held.begin(); }

   private:
    void ServiceWprt() {
        const auto now = Now();
        // Stock Word can stop sending on Cancel without marking the last reply.
        if ((Receiving() || refusing) && now - lastByte >= idleNs) plpFailed = true;
        if (!attached || plpFailed || (plp && plp->link.GetState() == frondPlp::Link::State::down)) {
            if (attached) port->Detach();
            DetachedWprt(this);
            plp.reset();
            plpReady = plpFailed = false;
            if (now < reconnectAt) return;
            reconnectAt = now + 1000000000;
            plp = std::make_unique<frondPlp::Host>([this] { return Now(); });
            plp->ncp.hostTime = pcClock;
            if (!port->Attach(
                    [](void* c) { return frondPlp::Host::ReadByte(static_cast<SerialPrinter*>(c)->plp.get()); },
                    [](uint_fast16_t b, void* c) { frondPlp::Host::WriteByte(b, static_cast<SerialPrinter*>(c)->plp.get()); },
                    [](void* c) { return frondPlp::Host::HasBytes(static_cast<SerialPrinter*>(c)->plp.get()); },
                    DetachedWprt, this)) {
                plp.reset();
                return;
            }
            attached = true;
            port->SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
            plp->ncp.ready = [this] {
                plp->wprt.Open([this](bool opened) {
                    if (!opened) { plpFailed = true; return; }
                    plp->wprt.Init([this](bool ready) {
                        plpReady = ready;
                        plpFailed = !ready;
                        if (ready) GetWprt();
                    });
                });
            };
            plp->Start();
        }
        plp->Service();
        if (plp->link.Pending()) port->Kick();
    }
    static void DetachedWprt(void* context) {
        auto& self = *static_cast<SerialPrinter*>(context);
        self.plpReady = false;
        Detached(&self);
    }
    void GetWprt() {
        plp->wprt.Get([this](int32_t status, const frondPlp::Bytes& packet) {
            using frondPlp::Wprt;
            if (status || packet.empty() || (packet[0] != Wprt::morePacket && packet[0] != Wprt::lastPacket)) {
                plpFailed = true;
                return;
            }
            lastByte = Now();
            if (Wprt::Cancelled(packet)) {
                job.abort();
                refusing = false;
            } else {
                if (!Receiving() && !refusing) job.begin();
                // Keep reply boundaries for pages split over several WPRT packets.
                const auto size = uint32_t(packet.size());
                const uint8_t prefix[] = {uint8_t(size), uint8_t(size >> 8), uint8_t(size >> 16), uint8_t(size >> 24)};
                if (!refusing && (!job.append(prefix, sizeof prefix) || !job.append(packet.data(), packet.size()))) {
                    ++dropped;
                    ++overflows;
                    refusing = true;
                }
                if (packet[0] == Wprt::lastPacket) {
                    End();
                    refusing = false;
                }
            }
            ++activity;
            GetWprt();
        });
    }
    // Guest nanoseconds at the port, carried on across a load that moves the clock back.
    uint64_t Now() {
        uint64_t t = 0;
        bool dtr = false;
        port->ModemSide(t, dtr);
        if (t > clockMark) clock += t - clockMark;
        clockMark = t;
        return clock;
    }
    // Bytes at 10 bits each for twice a 16-byte FIFO at the port's rate, at least 20 ms: what can still come
    // out after the guest drops DTR with its FIFO full.
    uint64_t QuietNs() const {
        const uint32_t baud = port ? port->Mode().baud : 0;
        const uint64_t fifo = baud ? 320ull * 1000000000ull / baud : 0;
        return std::max<uint64_t>(fifo, 20000000ull);
    }
    // DTR's edges since the last look: a drop during a job starts the quiet wait, a rise after it with the job
    // not yet ended ends it, as more bytes then belong to the next job. With DTR low and no drop during the
    // job, only idleNs ends it.
    void Lines(uint64_t now) {
        uint64_t t = 0;
        bool dtr = false;
        port->ModemSide(t, dtr);
        uint32_t d = 0, r = 0;
        bool fell = false, rose = false;
        if (edges && port->DtrEdges(d, r)) {
            fell = d != drops;
            rose = r != rises;
            drops = d;
            rises = r;
        } else {
            fell = dtrSeen && !dtr;
            rose = !dtrSeen && dtr;
        }
        dtrSeen = dtr;
        // A drop only ends the job coming in at the time.
        const bool busy = Receiving() || refusing;
        if (fell && busy && !dropPending) {
            dropPending = true;
            dropAt = now;
        }
        // Up again after a drop (or a blip inside one look): the job before it is over.
        if (dropPending && rose) {
            dropPending = false;
            End();
            refusing = false;
        }
        // Up and down again since the last look: it's low now, so wait again.
        if (fell && !dtr && (Receiving() || refusing) && !dropPending) {
            dropPending = true;
            dropAt = now;
        }
    }
    void End() {
        if (!Receiving()) return;
        ++activity;
        if (job.size() > held.limit() - held.size()) {
            job.abort();
            ++dropped;
            return;
        }
        struct Into {
            static RawPrintJob::Publication Append(void* context, const uint8_t* data, size_t size) {
                return static_cast<RawPrintJob*>(context)->append(data, size) ? RawPrintJob::Publication::published
                                                                              : RawPrintJob::Publication::rejected;
            }
        };
        if (job.finish(Into::Append, &held) == RawPrintJob::State::published) {
            ++heldJobs;
        } else {
            heldJobs = 0;
            held.begin();
        }
    }
    static uint_fast16_t Read(void*) { return hostUartNone; }
    static void Write(uint_fast16_t value, void* context) {
        auto& self = *static_cast<SerialPrinter*>(context);
        if (value & ~0xffu) return;
        const uint8_t byte = uint8_t(value);
        const uint64_t now = self.Now();
        self.Lines(now);
        self.lastByte = now;
        ++self.activity;
        if (self.refusing) return;
        if (!self.Receiving()) self.job.begin();
        if (!self.job.append(&byte, 1)) {
            // Over limit: the job is gone and the rest of it is refused.
            ++self.dropped;
            ++self.overflows;
            self.refusing = true;
        }
    }
    static bool Pending(void*) { return false; }
    static void Detached(void* context) {
        auto& self = *static_cast<SerialPrinter*>(context);
        self.attached = false;
        self.refusing = self.dropPending = false;
        if (self.job.abort()) {
            ++self.dropped;
            ++self.activity;
        }
    }

    HostUartPort* port{nullptr};
    std::function<uint32_t()> pcClock;
    std::unique_ptr<frondPlp::Host> plp;
    uint64_t reconnectAt{0};
    bool plpReady{false}, plpFailed{false};
    bool attached{false};
    RawPrintJob job{limit}, held{limit};
    unsigned heldJobs{0}, dropped{0}, overflows{0};
    uint64_t activity{0}, lastByte{0}, clock{0}, clockMark{0}, dropAt{0};
    uint32_t drops{0}, rises{0};
    bool edges{false}, dtrSeen{false}, dropPending{false}, refusing{false};
};

#endif
