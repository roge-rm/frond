#pragma once

#include "Applications.h"
#include "DeviceSession.h"
#include "../net/MRouterInstall.h"

#include <memory>

namespace frondDevice {

// Bind one claimed PC link. Only supply services proved on this connection.
// current checks its claim generation, including after a reconnect. Open a new
// device for a new claim. Only wake can be called from another thread.
struct SymbianLink {
    using Stop = std::function<bool()>;
    using Open = std::function<std::unique_ptr<frondNet::mRouterFiles::Stream>(Stop)>;
    std::function<bool()> current;
    std::function<void()> wake;
    std::function<void(int, const Stop&)> idle;
    // The 9300's OBEX root yields drives only. The transport owns parsing and close.
    std::function<Result<std::vector<std::string>>(const Stop&)> drives;
    // Open a fresh service stream per call. Capture stop by value and check it in each bounded guest pump.
    Open files, installer;
    frondNet::mRouterFiles::InstallClient::Ask ask;
    // Files lists drives. Grant directory reads and internal drive uploads separately.
    // Stage copies a SIS to C:/ with create-only semantics. It never starts INSTSRV.
    bool list{}, read{}, create{}, replace{}, stage{};
};

class SymbianDevice final : public Session {
   public:
    SymbianDevice(int deviceType, Access access, SymbianLink link);
    Applications& Apps() { return apps; }

   private:
    class AppView final : public Applications {
       public:
        explicit AppView(SymbianDevice& device) : device(device) {}
        ApplicationCapabilities Can() const override;
        Result<std::vector<Application>> List(const JobControl&) override;
        Error Launch(const ApplicationId&) override;
        Result<JobReport> Remove(const ApplicationId&, Removal, const JobControl&) override;
        Result<ApplicationInstall> Install(const Package&, const std::optional<ApplicationId>&,
                                           const JobControl&) override;
        Result<StagedPackage> Stage(const Package&, const JobControl&) override;
        void Cancel() override { device.Cancel(); }
       private:
        SymbianDevice& device;
    } apps{*this};

    SymbianLink link;
    bool p900{};
    void DoWake() override;
    Error DoIdle(int ms) override;
    Result<std::vector<Volume>> DoVolumes() override;
    Result<std::vector<Entry>> DoList(const Path&) override;
    Result<uint64_t> DoRead(const Path&, const Sink&) override;
    Result<uint64_t> DoWrite(const Path&, WriteMode, const Source&) override;
    Result<StagedPackage> DoStage(const Package&, const JobControl&) override;
    Result<JobReport> DoInstall(const Package&, const JobControl&) override;

    Error Check();
    void Checkpoint();
    template<class T, class Work> Result<T> Transfer(Work work);
    std::unique_ptr<frondNet::mRouterFiles::Stream> Open(const SymbianLink::Open&, bool* committing = nullptr);
};

}  // namespace frondDevice
