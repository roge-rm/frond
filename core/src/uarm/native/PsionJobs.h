#ifndef FROND_PSION_JOBS_H
#define FROND_PSION_JOBS_H

// The emulated Psion under the link jobs, over cable or infrared, and the organiser sync and program start, which run
// on the link's own callbacks. Runs on the emulation thread.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#pragma push_macro("errNone")
#undef errNone
#include "IrPlp.h"
#include "PsionDeviceJobs.h"
#include "sync/PsionSync.h"
#pragma pop_macro("errNone")
#include "soc_Revo.h"

namespace frondNative {

using PsionJob = std::function<void(frondPlp::Remote&, std::function<void(frondPlp::JobResult)>)>;

// The Psion's own clock as Unix time, so the link doesn't move it.
inline uint32_t psionUnixTime(WindermereMachine& machine) {
    const auto* strongArm = machine.strongArmSoc();
    return (strongArm ? strongArm->rtcSeconds() : machine.soc.rtc.seconds) + 946684800u;
}

// soc on its serial port, or over infrared with the link kept in infrared between jobs.
class SocPsion final : public PsionMachine {
   public:
    SocPsion(SocRevo& soc, std::unique_ptr<IrPlp>* infrared) : soc(soc), kept(infrared) {}
    ~SocPsion() override { Disconnect(false); }

    bool Save() override {
        if (!soc.Save()) return false;
        const Buffer b = soc.GetSavestate();
        saved.assign(static_cast<const uint8_t*>(b.data), static_cast<const uint8_t*>(b.data) + b.size);
        return true;
    }
    bool Load() override {
        // Its peer on the machine goes with the load.
        if (kept) kept->reset();
        return soc.Load(saved.size(), saved.data());
    }

    frondPlp::Host* Connect(PsionJobReply& why) override {
        port = soc.SerialHostPort();
        WindermereMachine& machine = soc.Machine();
        if (!port && !kept) {
            why = {false, "unsupported", "This device has no serial port."};
            return nullptr;
        }
        if (kept) {
            if (!*kept) {
                auto ir = std::make_unique<IrPlp>(*soc.InfraredHostPort());
                if (!ir->Attach()) {
                    why = {false, "busy", "The infrared port is in use."};
                    return nullptr;
                }
                *kept = std::move(ir);
            }
            before = (*kept)->BytesMoved();
            host = &(*kept)->Plp();
        } else {
            cable = std::make_unique<frondPlp::Host>([&machine] { return machine.uartTimeNs(); });
            host = cable.get();
            const bool attached = port->Attach(
                [](void* c) {
                    auto* self = static_cast<SocPsion*>(c);
                    const uint_fast16_t byte = frondPlp::Host::ReadByte(self->host);
                    if (byte < 0x100) self->moved++;
                    return byte;
                },
                [](uint_fast16_t byte, void* c) {
                    auto* self = static_cast<SocPsion*>(c);
                    self->moved++;
                    frondPlp::Host::WriteByte(byte, self->host);
                },
                [](void* c) { return frondPlp::Host::HasBytes(static_cast<SocPsion*>(c)->host); },
                [](void* c) { static_cast<SocPsion*>(c)->detached = true; }, this);
            if (!attached) {
                cable.reset();
                host = nullptr;
                why = {false, "busy", "The serial port can't take the link just now."};
                return nullptr;
            }
            port->SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
        }
        host->ncp.hostTime = [&machine] { return psionUnixTime(machine); };
        if (cable) host->Start();
        // A Psion asleep is woken with its On key first.
        if (soc.PowerSleeping()) soc.JamKey(keyIdPower, 100);
        return host;
    }
    void Disconnect(bool keep) override {
        if (!host) return;
        if (cable && !detached) port->Detach();
        if (kept && (!keep || Stopped())) kept->reset();
        host = nullptr;
        cable.reset();
    }
    void Run() override {
        const uint64_t hz = soc.CoreHz();
        soc.Run(hz / 500, hz);
        if (kept) (*kept)->Service();
        else host->Service();
    }
    bool Stopped() override { return detached || (kept && *kept && (*kept)->WasReplaced()) || soc.Halted(); }
    uint64_t LinkNs() const override { return kept ? soc.InfraredHostPort()->Time() : soc.Machine().uartTimeNs(); }
    uint64_t Moved() const override { return kept && *kept ? (*kept)->BytesMoved() - before : moved; }
    std::string NoAnswer() const override {
        return kept ? "The Psion didn't answer over infrared. In System, set Remote link to Off, then Infrared and try again."
                    : "The Psion didn't answer on the serial port. In System, open Tools > Remote link and select Cable at 115200.";
    }

   private:
    SocRevo& soc;
    std::unique_ptr<IrPlp>* const kept;
    HostUartPort* port{nullptr};
    std::unique_ptr<frondPlp::Host> cable;
    frondPlp::Host* host{nullptr};
    std::vector<uint8_t> saved;
    uint64_t moved{0}, before{0};
    bool detached{false};
};

// settle runs once the link is gone: with true after a job that worked (false back fails the job, so the checkpoint
// is loaded), with false after one that didn't, once the checkpoint is loaded.
using PsionSettle = std::function<bool(bool ok, std::string& message)>;

// Runs job with the link on the machine's port. A failure loads the state from before the job. cancelled is asked
// between slices.
inline PsionJobReply runPsionJob(PsionMachine& machine, const PsionJob& job, const std::function<bool()>& cancelled,
                                 const PsionSettle& settle = {}) {
    if (!machine.Save()) return {false, "checkpoint", "The machine couldn't be checkpointed before the job."};
    PsionJobReply reply;
    frondPlp::Host* host = machine.Connect(reply);
    if (!host) return reply;
    bool started = false, finished = false;
    frondPlp::JobResult result{-1, ""};
    std::unique_ptr<frondPlp::HostRemote> remote;
    host->ncp.ready = [&] {
        // NCP comes up again after the Psion restarts the link; the job runs once.
        if (started) return;
        started = true;
        remote = std::make_unique<frondPlp::HostRemote>(*host);
        job(*remote, [&](frondPlp::JobResult r) {
            if (finished) return;
            result = std::move(r);
            finished = true;
        });
    };
    if (host->ncp.Ready()) host->ncp.ready();
    PsionJobWatch watch(machine, cancelled, 0);
    for (;;) {
        if (finished) {
            reply = {result.ok(), result.ok() ? "done" : "psion", result.message};
            break;
        }
        if (!watch.Go(reply)) break;
        if (!started && watch.Ns() >= uint64_t(psionAnswerMs) * 1000000) {
            reply = {false, "no-link", machine.NoAnswer()};
            break;
        }
        machine.Run();
    }
    host->ncp.ready = nullptr;
    host->AfterGuestTime(0, {});
    // An error reported by a read-only job can leave a healthy connection for the next job.
    machine.Disconnect(finished && host->ncp.Ready());
    remote.reset();
    if (reply.ok && settle && !settle(true, reply.message)) {
        reply.ok = false;
        reply.code = "failed";
    }
    if (!reply.ok) putPsionBack(machine, reply.message, {});
    if (!reply.ok && settle) settle(false, reply.message);
    return reply;
}

}  // namespace frondNative

#endif
