#ifndef FROND_NEWTON_NATIVE_DOCK_JOB_H
#define FROND_NEWTON_NATIVE_DOCK_JOB_H

#include <atomic>
#include <memory>
#include <optional>
#include <string_view>

#include "BackgroundJob.h"
#include "HostUartPort.h"
#include "newton/DockServices.h"
#include "newton_machine.h"

namespace frondNative {

inline std::optional<frondNewton::DockAction> NewtonAction(std::string_view name) {
    using frondNewton::DockAction;
    if (name == "install") return DockAction::install;
    if (name == "applications") return DockAction::applications;
    if (name == "remove") return DockAction::remove;
    if (name == "backup") return DockAction::backup;
    if (name == "restore") return DockAction::restore;
    if (name == "notes") return DockAction::notes;
    if (name == "names") return DockAction::names;
    if (name == "dates") return DockAction::dates;
    if (name == "sync") return DockAction::sync;
    return std::nullopt;
}

template <class Machine> class NewtonDockJob {
   public:
    explicit NewtonDockJob(Machine& machine) : machine(machine) {}
    ~NewtonDockJob() {
        Cancel();
        worker.Wait();
        if (attached) machine.serialPort().Detach();
    }

    bool Start(frondNewton::DockJob job, std::string& error) {
        if (Busy()) {
            error = "A Newton Dock operation is already running.";
            return false;
        }
        if (frondNewton::ChangesNewton(job.action) && !machine.saveState(checkpoint, error)) return false;

        pipe = std::make_shared<frondSync::SyncPipe>();
        auto& port = machine.serialPort();
        attached = port.Attach(Read, Write, Active, Detached, this);
        if (!attached || !port.SetInputs(hostUartCts | hostUartDsr | hostUartDcd)) {
            if (attached) port.Detach();
            attached = false;
            checkpoint.clear();
            pipe.reset();
            error = "The Newton serial port is busy.";
            return false;
        }
        cancelled = false;
        finishedAt.reset();
        progress = 0;
        worker.Start([this, job = std::move(job)] {
            try {
                frondSync::SyncPipe::End stream(pipe);
                result = frondNewton::RunDockJob(stream, job, [this](unsigned done, unsigned total) {
                    progress = (uint64_t(done) << 32) | total;
                });
            } catch (const std::exception& problem) {
                result = {false, problem.what()};
            }
        });
        return true;
    }

    bool Busy() const { return worker.Busy(); }

    uint64_t Progress() const { return progress; }

    void Cancel() {
        cancelled = true;
        if (pipe) pipe->Close();
    }

    // Only the emulation thread touches the port, machine state and checkpoint.
    std::optional<frondNewton::DockJobResult> Service() {
        if (!worker.Busy()) return std::nullopt;
        if (attached && pipe->PendingToDevice()) machine.serialPort().Kick();
        if (!worker.Finished()) return std::nullopt;
        if (attached && !cancelled && pipe->PendingToDevice()) {
            const auto now = std::chrono::steady_clock::now();
            if (!finishedAt) finishedAt = now;
            if (now - *finishedAt < std::chrono::milliseconds(250)) return std::nullopt;
        }
        worker.Wait();
        if (attached) machine.serialPort().Detach();
        attached = false;
        pipe.reset();
        if (cancelled && !result.ok) result.message = "Newton Dock operation cancelled.";
        if (!result.ok && !checkpoint.empty()) {
            std::string why;
            if (!machine.loadState(checkpoint.data(), checkpoint.size(), why))
                result.message += " Could not reload the pre-Dock checkpoint: " + why;
        }
        checkpoint.clear();
        return std::move(result);
    }

   private:
    static uint_fast16_t Read(void* context) {
        auto& self = *static_cast<NewtonDockJob*>(context);
        uint8_t byte = 0;
        return self.pipe->HostToDevice(&byte, 1) ? byte : hostUartNone;
    }
    static void Write(uint_fast16_t value, void* context) {
        auto& self = *static_cast<NewtonDockJob*>(context);
        if (value <= 0xff) {
            const auto byte = uint8_t(value);
            if (!self.pipe->DeviceToHost(&byte, 1)) self.pipe->Close();
        }
    }
    static bool Active(void* context) {
        return static_cast<NewtonDockJob*>(context)->pipe->PendingToDevice() > 0;
    }
    static void Detached(void* context) {
        auto& self = *static_cast<NewtonDockJob*>(context);
        self.attached = false;
        // The host closes its effective cable if the guest resets.
        self.pipe->Close();
    }

    Machine& machine;
    std::shared_ptr<frondSync::SyncPipe> pipe;
    std::vector<uint8_t> checkpoint;
    BackgroundJob worker;
    std::optional<std::chrono::steady_clock::time_point> finishedAt;
    frondNewton::DockJobResult result;
    std::atomic<uint64_t> progress{};
    bool attached{}, cancelled{};
};

}  // namespace frondNative
#endif
