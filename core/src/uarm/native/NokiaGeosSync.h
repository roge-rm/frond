#pragma once

#include "NokiaGeosSoc.h"
#include "device/GeosSession.h"
#include "sync/SyncManager.h"

namespace frondNative {

inline frondDevice::Result<frondDevice::JobReport> syncGeos(NokiaGeosSoc& machine, const std::function<bool()>& stop,
                                                           std::string exported = {}, std::string generation = {}) {
    using namespace frondDevice;
    using Status = frondSync::SyncStatus;
    auto& manager = frondSync::SyncManager::Get();
    const auto options = manager.Options();
    if (options.machineKey.empty())
        return {{ErrorCode::refused, {}, 0, true, "Choose a machine in Sync settings first."}};
    if (manager.Status().state == Status::State::syncing)
        return {{ErrorCode::busy, {}, 0, true, "A sync is already running."}};

    SyncRequest request;
    request.root = manager.Root();
    request.profile = options.profile;
    request.deviceKey = frondSync::MachineDeviceKey(options.machineKey);
    std::atomic<bool> interrupted{false};
    GeosSession session([&]() -> Result<std::string> {
        if (!generation.empty()) return {{}, std::move(exported)};
        using Transfer = NokiaGeosSoc::ContactResult;
        std::string data;
        const auto result = machine.ReceiveContacts(data, [&] { return interrupted || stop(); });
        if (result == Transfer::busy)
            return {{ErrorCode::busy, {}, 0, true, "The Nokia cable is already in use."}};
        if (result == Transfer::cancelled)
            return {{ErrorCode::cancelled, {}, 0, true, "Contacts receive cancelled."}};
        if (result != Transfer::complete)
            return {{ErrorCode::incomplete, {}, 0, true, "PC Suite did not finish exporting Contacts."}};
        return {{}, std::move(data)};
    }, [&] { interrupted = true; }, !generation.empty(), generation);
    JobControl control;
    control.progress = [&](const Progress&) {
        if (stop()) session.Cancel();
    };
    control.decideMatch = [&](const auto& change) {
        auto answer = manager.DecideMatch(change);
        if (stop()) session.Cancel();
        return answer;
    };
    manager.Update([](Status& status) {
        const auto count = status.syncs;
        status = {};
        status.syncs = count;
        status.state = Status::State::syncing;
        status.transport = "serial";
        status.stage = "receiving";
        status.item = "Contacts";
    });
    Result<JobReport> result;
    try {
        result = session.Sync(request, control);
    } catch (const std::exception& e) {
        result.error = {ErrorCode::failed, {}, 0, false, e.what()};
    }
    machine.SetFramebufferDirty();
    if (!result.ok() && result.error.message.empty()) result.error.message = ErrorCodeName(result.error.code);
    manager.Update([&](Status& status) {
        status.state = result.ok() ? Status::State::done : Status::State::failed;
        status.message = result.ok() ? result.value.message : result.error.message;
        ++status.syncs;
    });
    return result;
}

}  // namespace frondNative
