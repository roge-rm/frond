#include "SymbianConnections.h"
#ifndef FROND_DESKTOP_CONTROL_H
#define FROND_DESKTOP_CONTROL_H

#include "NokiaGeosSync.h"
#include "Be300Soc.h"
#include "CasioFiles.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include "AttentionState.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

#include "BackgroundJob.h"
#include "BoardLab.h"
#include "Commands.h"
#include "GuestTrials.h"
#include "WifiSecurity.h"
#include "DesktopMatches.h"
#include "device_profile5.h"
#include "ReadOnlyGuest.h"
#include "HostSerial.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "SerialModem.h"
#pragma GCC diagnostic pop
#include "RawPrintFile.h"
#include "SerialPrinter.h"
#include "PsionJobs.h"
#include "soc_Sibo.h"
#include <charconv>
#include "HostInfrared.h"
#include "UsbHostBridge.h"
#include "JornadaSoc.h"
#include "RitaSoc.h"
#include "jornada_usb_backend.h"
#include "Nokia770Soc.h"
#include "HostSensors.h"
#include "NokiaN8x0Soc.h"
#include "NokiaN900Soc.h"
#include "../../common/sync/ActiveSync.h"
#include "../../common/sync/SyncManager.h"
#include "../../common/sync/SyncStore.h"
#include "clie_nx_cf.h"
#include "soc_PXA.h"
#include "soc_TungstenT.h"
#include "x51v_board.h"
#include "soc_HpLx.h"
#include "soc_Ipaq210.h"
#include "pxa270_OHCI.h"
#include "soc_S3C2442.h"
#include "rx5915_board.h"
#include "pxa_UART.h"
#include "PalmOrientation.h"
#include "native_boundary.h"
#include "CPU.h"
#include "SdImage.h"
#include "MemoryStickImage.h"
#include "mmiodev_MemoryStickController.h"
#include "app_launcher.h"
#include "md5.h"
#include "GuestExport.h"
#include "GuestDatabaseOps.h"
#include "RunningPalmApplications.h"
#include "GuestFiles.h"
#include "guest_tools/GuestJobs.h"
#include "net/MRouterFileSession.h"
#include "sync/NokiaBusLink.h"
#include "device/PhoneFileSession.h"
#include "sync/PhoneBackup.h"
#include "sync/PhoneSync.h"
#include "HelenSoc.h"
#include "LindaSoc.h"
#include "LindaFiles.h"
#include "FileUtil.h"
#include "db_backup.h"
#include "db_installer.h"
#include "session/session_file5.h"
#include "MachineSession.h"
#include "MagicCapSoc.h"
#include "magiccap/CardPackage.h"
#include "MsProCards.h"
#include "CardSwap.h"
#include "CardReinsert.h"
#include "CardTool.h"
#include "CardInstall.h"
#include "DeviceEmulatorSoc.h"
#include "ZaurusPackage.h"
#include "ZaurusPcLink.h"

// Private Unix socket, owned by the launcher; DesktopChannel has the framing. Only the emulation
// thread dispatches requests.
class DesktopControl {
    static X51vBoard* X51v(SoC* soc) {
        auto* pxa = dynamic_cast<SocPXA*>(soc);
        return pxa ? pxa->AximX51vBoard() : nullptr;
    }

 public:
    // saveOnLoss: the session the launcher saves on close, or empty to quit without saving when it goes.
    DesktopControl(const std::string& path, bool sound, std::string saveOnLoss = {})
        : channel(path), sound(sound), saveOnLoss(std::move(saveOnLoss)), zaurusPcLink(path) { EnableDesktopMatches(channel); }
    void event(const char* name, const std::string& message = {}) { channel.Event(name, message); }
    void microphoneChanged(commands::Context& ctx) {
        const auto state = ctx.microphone ? ctx.microphone->State() : "off";
        if (state == lastMicrophone || (state == "off" && lastMicrophone.empty())) return;
        lastMicrophone = state; event("microphone", state);
    }
    // A camera event when the source changes, for example back to the pattern on sleep.
    void cameraChanged(commands::Context& ctx) {
        const auto state = ctx.camera ? ctx.camera->State() : "pattern";
        if (state == lastCamera || (state == "pattern" && lastCamera.empty())) return;
        lastCamera = state; event("camera", state);
    }
    void psionKeyboardChanged(const SocRevo& soc) {
        const std::string layout = soc.KeyboardLayout();
        if (lastPsionKeyboard == layout) return;
        lastPsionKeyboard = layout;
        event("psion-keyboard", layout);
    }
    // Pushes the serial state when it changes, for example on a peer connect or hangup.
    void serialChanged(commands::Context& ctx) {
        // Clients that never use serial never see the event.
        const auto state = SerialState(ctx);
        if (state == lastSerial || (state == "off" && lastSerial.empty())) return;
        lastSerial = state;
        event("serial", state);
    }
    // The sync manager's state when it changes, and a HotSync press waiting on the USB bus.
    void syncChanged(commands::Context& ctx) {
        cancelReplacedSyncPress(ctx);
        const auto status = frondSync::SyncManager::Get().Status();
        const bool syncing = status.state == frondSync::SyncStatus::State::syncing;
        if (syncing) syncEnded = false;
        else if (lastSyncing) {
            syncEnded = true;
            syncEndedAt = std::chrono::steady_clock::now();
        }
        lastSyncing = syncing;
        if (syncPressBridge) {
            // A press after a sync waits for the device to leave the bus, a press for a new cable for it to come
            // up. Either goes in by syncPressBy anyway: a Zodiac's USB only comes up once HotSync runs.
            const bool up = ctx.usb->Host()->GetPhase() == UsbBusHost::Phase::running;
            if (syncPressAfterSync != up || std::chrono::steady_clock::now() > syncPressBy) {
                syncPressBridge = nullptr;
                if (!ctx.soc->PressHotSync()) event("sync", "failed usb: The HotSync button could not be pressed.");
            }
        }
        const auto state = status.Describe();
        if (state == lastSync || (state == "off" && lastSync.empty())) return;
        lastSync = state;
        event("sync", state);
    }
    // Same for the USB bridge.
    void usbChanged(commands::Context& ctx) {
        const auto state = UsbState(ctx);
        if (state == lastUsb || (state == "off" && lastUsb.empty())) return;
        lastUsb = state;
        event("usb", state);
    }

    // "controller on" once a game controller is plugged in, "off" once none is; the launcher can hide
    // its touch controls by it.
    void controllerChanged(bool connected) {
        if (connected == lastController) return;
        lastController = connected; event("controller", connected ? "on" : "off");
    }
    // A cue event for the window: "on" while the guest's rumble is on and no game controller can play it.
    void rumbleChanged(bool cue) {
        if (cue == lastRumbleCue) return;
        lastRumbleCue = cue; event("rumble", cue ? "on" : "off");
    }

    // The guest's LED and vibrate motor (AttentionState.h), "led=green vibrate=1", sent on a change only.
    void attentionChanged(const AttentionState& state) {
        if (attentionSent && state == lastAttention) return;
        // Nothing to say until something first lights or buzzes.
        if (!attentionSent && state == AttentionState{}) return;
        attentionSent = true; lastAttention = state;
        event("attention", state.Describe());
    }

    void infraredChanged(commands::Context& ctx) {
        const auto state=ctx.infrared ? ctx.infrared->Describe() : "off";
        if (state==lastInfrared || (state=="off" && lastInfrared.empty())) return;
        lastInfrared=state;event("infrared",state);
    }

    static const DeviceCapabilities5& capabilities(commands::Context& ctx) {
        return deviceProfile5(ctx.soc->GetDeviceType())->capabilities;
    }

    void bluetoothChanged(commands::Context& ctx) {
        if (!capabilities(ctx).bluetooth && !dynamic_cast<RitaSoc*>(ctx.soc)) return;
        const auto state=ctx.soc->BluetoothState();
        if(state==lastBluetooth || (state=="off" && lastBluetooth.empty()))return;
        lastBluetooth=state;event("bluetooth",state);
    }

    void pcLinkChanged(commands::Context& ctx) {
        auto* rita = dynamic_cast<RitaSoc*>(ctx.soc);
        if (!rita) return;
        const std::string_view state = rita->PcLinkState();
        if (state == lastPcLink) return;
        lastPcLink = state;
        event("pc-link", lastPcLink);
    }

    bool PanelVisible() const { return channel.PanelVisible(); }

    // The save when the launcher went away failed; the core exits non-zero.
    bool SaveFailed() const { return saveFailed; }
    bool poll(commands::Context& ctx) {
        // PCLASRV times out after idle. Let CE observe unplug before the next request.
        if (casioLink && casioLink->NowNs() - casioLastUse >= 4000000000ULL) closeCasio();
        if (psionIrLink && psionIrLink->WasReplaced()) psionIrLink.reset();
        if (ctx.soc->GetDeviceType() == deviceTypeGeofoxOne && !psionIrLink &&
            (!ctx.infrared || !ctx.infrared->Active())) {
            auto* port = ctx.soc->InfraredHostPort();
            // Geofox sends discovery as soon as Remote Link enables SIR.
            if (port->PowerEnabled()) {
                auto link = std::make_unique<frondNative::IrPlp>(*port);
                if (link->Attach()) psionIrLink = std::move(link);
            }
        }
        if (psionIrLink) psionIrLink->Service();
        if (!pcLinkCloseRequest.empty()) {
            if (!zaurusPcLink.FinishClose()) return !channel.Flush() && lost(ctx);
            channel.Reply(pcLinkCloseRequest, true, "closed", {});
            pcLinkCloseRequest.clear();
        }
        finishApplicationList(ctx);
        // No request is taken while a save writes in the background: it answers when it's done,
        // and everything after it, a quit or a card change too, waits behind it.
        if (pendingSave) {
            if (!saveJob.Finished()) return !channel.Flush() && lost(ctx);
            finishSave(ctx);
            // Step 3's file work paused the guest; don't catch up that wall time.
            ctx.mainLoop.PauseAt(timestampUsec());
        }
        serviceJobs(ctx);
        DesktopChannel::Request request;
        switch (channel.Receive(request)) {
            case DesktopChannel::Poll::closed: return lost(ctx);
            case DesktopChannel::Poll::handled: return false;
            case DesktopChannel::Poll::idle:
                if (GuestDatabaseOps::FinishDue(timestampUsec())) finishInstalls(ctx);
                break;
            case DesktopChannel::Poll::request: {
                const auto& command = request.command;
                const bool work = command == "geos-sync" || command == "geos-pccom-contacts-state" || command.rfind("applications-", 0) == 0 || command.rfind("magiccap-", 0) == 0 || command == "guest-ready" || command == "save" || (command == "install" || command == "install-copy") || (command == "export" || command == "export-db") || command == "db-list" || command == "reset" || command == "hard-reset" || command == "zaurus-update-mode" || command == "launch-app" || (command == "sync-start" && request.argument == "network") || command == "delete-db" || command == "input-replay" || command.rfind("checkpoint-", 0) == 0 || command == "zaurus-install" || (command.rfind("psion-", 0) == 0 && command != "psion-keyboard-state") ||
                                  command.rfind("pc-files-", 0) == 0 || (command.rfind("phone-", 0) == 0 && command != "phone-power" && command != "phone-sim" && command != "phone-signal" && command != "phone-state") ||
                                  command == "tosa-jacket" ||
                                  (command.rfind("jacket-cf-", 0) == 0 && command != "jacket-cf-state") ||
                                  (command.rfind("cf-", 0) == 0 && command != "cf-state" &&
                                   command != "cf-identity" && command != "cf-protection") || (command.rfind("sd-", 0) == 0 && command != "sd-state") || (command.rfind("sd2-", 0) == 0 && command != "sd2-state") || (command.rfind("ms-",0)==0&&command!="ms-state"&&command!="ms-type"&&command!="ms-protection");
                // Installs sent one after another finish together once they stop coming; any other
                // command except a read-only query waits for that first.
                const bool readOnly = command == "window-id" || command == "app-active" || command == "irda-stats" || command == "guest-log" || command.compare(0, 4, "job-") == 0 ||
                                      (command.size() > 6 && command.compare(command.size() - 6, 6, "-state") == 0);
                if (GuestDatabaseOps::FinishWaiting() && command != "install" && command != "install-copy" && !readOnly)
                    finishInstalls(ctx);
                if (work) {
                    // Host calls only drop capture for their length; the user's choice stays and capture comes back.
                    if (ctx.microphone) ctx.microphone->Suspend();
                    ctx.audioDriver.Pause();
                }
                if (ctx.stopMotor && (command == "save" || command == "reset" || command == "hard-reset"))
                    ctx.stopMotor();
                if (command == "save" && ctx.camera) ctx.camera->Disarm();
                Reply result;
                bool deferred = false;
                try {
                    if (command == "save")
                        deferred = startSave(ctx, request.argument, request.id, result);
                    else if (command == "guest-log" || command.compare(0, 4, "job-") == 0)
                        deferred = guestJob(ctx, request, result);
                    else if (command == "zaurus-pc-link-close" &&
                             (deviceTypeIsZaurusNand5(ctx.soc->GetDeviceType()) || ctx.soc->GetDeviceType() == deviceTypeZaurusCollie || ctx.soc->GetDeviceType() == deviceTypeA300)) {
                        zaurusPcLink.BeginClose();
                        pcLinkCloseRequest = request.id;
                        deferred = true;
                    } else
                        result = dispatch(ctx, command, request.argument, request.id);
                } catch (const GuestFiles::Cancelled& error) {
                    result = {false, "cancelled", error.what()};
                } catch (const InjectedCallError& error) {
                    result = {false, "timeout", error.what()};
                } catch (const std::exception& error) {
                    result = {false, "failed", error.what()};
                }
                if (work) {
                    // File I/O and Palm API injection deliberately pause playback; do not catch up that wall time.
                    if (sound) ctx.audioDriver.Start();
                    ctx.mainLoop.PauseAt(timestampUsec());
                }
                if (!deferred) channel.Reply(request.id, result.ok, result.code, result.message);
                break;
            }
        }
        if (!channel.Flush()) return lost(ctx);
        return quit && channel.OutputEmpty();
    }

    // Waits for a save still writing and finishes it, for a core about to stop.
    void finishPendingSave(commands::Context& ctx) {
        if (pendingSave) finishSave(ctx);
    }

 private:
    std::unique_ptr<frondNative::IrPlp> psionIrLink;
    // The socket closed. When the launcher went away without asking to quit, the session is saved
    // where its close would have saved it, here on the emulation thread like a save request.
    // The sync notifies and the launcher relaunch for installs sent one after another
    // (GuestDatabaseOps::InstallLater), with playback paused like any host call.
    void finishInstalls(commands::Context& ctx) {
        if (ctx.microphone) ctx.microphone->Suspend();
        ctx.audioDriver.Pause();
        GuestDatabaseOps::FinishPending(*ctx.soc, timestampUsec());
        if (sound) ctx.audioDriver.Start();
        ctx.mainLoop.PauseAt(timestampUsec());
    }

    GuestTrials trials;
    struct JobWait { std::string request; uint32_t job; };
    std::vector<JobWait> jobWaits;

    // Time limits, the screen a failed job asked for and the requests that wait for a job.
    void serviceJobs(commands::Context& ctx) {
        auto* jobs = ctx.soc->GuestJobs();
        if (!jobs) return;
        jobs->service();
        if (const auto* path = jobs->screenWanted()) jobs->screenTaken(ctx.saveScreen && ctx.saveScreen(*path));
        for (size_t i = 0; i < jobWaits.size();) {
            if (!jobs->settled(jobWaits[i].job)) {
                ++i;
                continue;
            }
            const auto reply = jobs->state(jobWaits[i].job);
            channel.Reply(jobWaits[i].request, reply.ok, reply.code, reply.text);
            jobWaits.erase(jobWaits.begin() + std::ptrdiff_t(i));
        }
    }

    bool lost(commands::Context& ctx) {
        closeCasio();
        finishPendingSave(ctx);
        zaurusPcLink.Close();
        if (auto* machine = dynamic_cast<NokiaGeosSoc*>(ctx.soc)) machine->CancelManagedRestore();
        if (GuestDatabaseOps::FinishWaiting() && !saveOnLoss.empty() && !quit && channel.Lost() && !channel.QuitPending())
            finishInstalls(ctx);
        if (saveOnLoss.empty() || quit || !channel.Lost() || channel.QuitPending()) return true;
        if (ctx.microphone) ctx.microphone->Disarm();
        ctx.audioDriver.Pause();
        saveFailed = !frondNative::saveMachine(saveOnLoss, *ctx.soc, ctx.sessionPath, ctx.sessionFolder);
        if (saveFailed)
            std::cerr << "desktop: the launcher went away and the session could not be saved" << std::endl;
        else
            std::cout << "desktop: the launcher went away, session saved to " << saveOnLoss << std::endl;
        return true;
    }
    bool flush() { return channel.Flush(); }

    bool lastRumbleCue{false};
    bool lastController{false};
    AttentionState lastAttention{};
    bool attentionSent{false};
    std::string lastMicrophone, lastCamera, lastSerial, lastUsb, lastInfrared, lastBluetooth, lastSync;
    std::string lastPcLink = "off";
    std::string lastPsionKeyboard;
    const UsbHostBridge* syncPressBridge{nullptr};
    uint64_t syncPressRoute{0};
    bool syncPressAfterSync{false};
    std::chrono::steady_clock::time_point syncPressBy;
    // When the last sync ended, as syncChanged saw it.
    bool lastSyncing{false}, syncEnded{false};
    std::chrono::steady_clock::time_point syncEndedAt;
    // How long a press waits for a new cable's device to come up, and how long after a sync the guest may
    // still be closing it.
    static constexpr auto syncPressUsbWait = std::chrono::seconds(2);
    static constexpr auto syncCloseWait = std::chrono::seconds(10);

    void queueSyncPress(const commands::Context& ctx, bool afterSync) {
        syncPressBridge = ctx.usb;
        syncPressRoute = ctx.usb->RouteGeneration();
        syncPressAfterSync = afterSync;
        syncPressBy = std::chrono::steady_clock::now() + (afterSync ? syncCloseWait : syncPressUsbWait);
    }
    // A sync over the Sync Manager's USB route has just ended and the device is still on the bus: its HotSync
    // app is still closing the sync, and the Zodiac ROM loses a cradle press then (seen, not traced).
    bool guestClosingSync(const commands::Context& ctx) const {
        if (!ctx.usb || ctx.usb->GetConfig().kind != HostSerial::Kind::syncManager || !ctx.usb->Host() ||
            ctx.usb->Host()->GetPhase() != UsbBusHost::Phase::running)
            return false;
        const auto state = frondSync::SyncManager::Get().Status().state;
        if (state != frondSync::SyncStatus::State::done && state != frondSync::SyncStatus::State::failed) return false;
        // An end syncChanged hasn't seen yet is a new one.
        return lastSyncing || (syncEnded && std::chrono::steady_clock::now() - syncEndedAt < syncCloseWait);
    }

    void cancelReplacedSyncPress(const commands::Context& ctx) {
        if (!syncPressBridge) return;
        if (ctx.usb == syncPressBridge && ctx.usb->RouteGeneration() == syncPressRoute &&
            ctx.usb->GetConfig().kind == HostSerial::Kind::syncManager && ctx.usb->Host()) return;
        syncPressBridge = nullptr;
        event("sync", "failed usb: The Sync Manager USB route changed.");
    }
    static std::string UsbState(commands::Context& ctx) {
        if (!ctx.usb) return "off";
        auto state = ctx.usb->Describe();
        if (ctx.soc->GetDeviceType() == deviceTypeNokia770 && state.rfind("storage-probe ", 0) == 0)
            state.replace(0, sizeof("storage-probe") - 1, "on");
        return state == "off" && !ctx.usbError.empty() ? "off " + ctx.usbError : state;
    }
    // on: playing, muted: playing silence, off: no device open or paused by audio-off.
    std::string SoundState(commands::Context& ctx) const {
        if (!sound || !ctx.audioDriver.Running()) return "off";
        return ctx.audioDriver.Muted() ? "muted" : "on";
    }
    // The sync manager's state, then the profile the next HotSync uses when one is set.
    static std::string SyncState() {
        auto& manager = frondSync::SyncManager::Get();
        const auto profile = manager.Options().profile;
        return manager.Status().Describe() + (profile.empty() ? "" : "; profile " + profile);
    }
    static std::string SerialState(commands::Context& ctx) {
        if (ctx.modem && ctx.modem->Active()) return ctx.modem->Describe();
        if (ctx.wprtPrinter && ctx.wprtPrinter->Active()) return "plp-printer " + ctx.wprtPrinter->Status();
        if (ctx.serialPrinter && ctx.serialPrinter->Active()) return ctx.serialPrinter->Describe();
        if (!ctx.serial) return "off";
        const auto state = ctx.serial->Describe();
        return state == "off" && !ctx.serialError.empty() ? "off " + ctx.serialError : state;
    }
    struct Reply { bool ok{false}; std::string code{"failed"}, message; };

    // True when the reply comes later, from serviceJobs.
    bool guestJob(commands::Context& ctx, const DesktopChannel::Request& request, Reply& result) {
        auto* jobs = ctx.soc->GuestJobs();
        if (!jobs && request.command == "guest-log" && ctx.soc->GuestProfiler()) {
            const auto reply = ctx.soc->GuestProfiler()->command(request.command, request.argument);
            result = {reply.ok, reply.code, reply.text};
            return false;
        }
        if (!jobs) {
            result = {false, "unsupported", "Start a machine that has the guest channel with --guest-channel."};
            return false;
        }
        if (jobWaits.size() >= 16 && (request.command == "job-wait" || request.command == "job-launch")) {
            result = {false, "busy", "Too many requests are waiting for jobs."};
            return false;
        }
        const auto reply = jobs->command(request.command, request.argument);
        result = {reply.ok, reply.code, reply.text};
        if (!reply.waitFor) return false;
        jobWaits.push_back({request.id, reply.waitFor});
        return true;
    }
    void finishApplicationList(commands::Context& ctx) {
        if (!applicationListPending) return;
        const auto job = applicationList.lock();
        if (job && job->Running()) return;
        applicationListPending = false;
        applicationList.reset();
        if (!job) event("winmo-apps-error", "The Windows Mobile connection closed.");
        else if (!job->ApplicationError().empty()) event("winmo-apps-error", job->ApplicationError());
        else event("winmo-apps", job->Applications());
        if (ctx.usb->RouteGeneration() != applicationListUsbGeneration) return;
        if (applicationListCable) ctx.usb->Stop();
        else if (auto* device = dynamic_cast<SocS3C2442*>(ctx.soc)) device->StopActiveSync();
        else if (auto* ipaq = dynamic_cast<SocIpaq210*>(ctx.soc)) ipaq->StopActiveSync();
        else if (auto* x51v = X51v(ctx.soc)) x51v->StopActiveSync();
    }
    // A save request: the snapshot and any card or NAND journal here on the emulation thread, then
    // the .frond compressed and written on saveJob while the guest runs. True when the reply waits
    // for that write; false with `result` set when the save failed before it.
    bool startSave(commands::Context& ctx, const std::string& path, const std::string& id, Reply& result) {
        if (ctx.testPalmWifi) {
            result = {false, "test-mode", "Session saves are disabled in Palm Wi-Fi test runs."};
            return false;
        }
        if (!frondPosix::IsAbsolutePath(path)) {
            result = {false, "argument", "An absolute file path is required."};
            return false;
        }
        if (!frondNative::managedMicrodriveFolder().empty()) {
            const bool ok = frondNative::saveMachine(path, *ctx.soc, ctx.sessionPath, ctx.sessionFolder);
            result = ok ? Reply{true, "saved", "Session saved."} : Reply{false, "save", "Could not save device state."};
            return false;
        }
        // Tests: the whole save on this thread to FROND_SAVE_REFERENCE first, at the same instant,
        // to compare with what the background write gives. Not for sessions with a card or NAND.
        if (const char* reference = std::getenv("FROND_SAVE_REFERENCE")) {
            const auto synchronous = std::chrono::steady_clock::now();
            const bool ok = frondNative::saveMachine(reference, *ctx.soc);
            std::cerr << "save timing: synchronous reference " << (ok ? "" : "failed ") << saveTimingMs(synchronous)
                      << " ms" << std::endl;
        }
        const auto started = std::chrono::steady_clock::now();
        auto save = std::make_unique<frondNative::MachineSave>();
        if (!frondNative::beginMachineSave(path, *ctx.soc, *save, ctx.sessionPath, ctx.sessionFolder)) {
            result = {false, "save", "Could not save device state."};
            return false;
        }
        pendingSave = std::move(save);
        pendingSaveId = id;
        saveStarted = started;
        saveGuestTime = ctx.soc->GetTime();
        // The job reads only *pendingSave, which nothing else touches until it finishes.
        auto* job = pendingSave.get();
        saveJob.Start([job] { frondNative::writeMachineSave(*job); });
        saveBlockedMs = saveTimingMs(started);
        if (std::getenv("FROND_SAVE_TEST_WRITES")) testWrites(ctx);
        return true;
    }
    // Tests: while the background write runs, writes "FROND-BG-MARK-n" (n counts saves) to the last
    // NAND page and the last SD sector, as the guest might. Only for test copies of sessions.
    void testWrites(commands::Context& ctx) {
        const std::string mark = "FROND-BG-MARK-" + std::to_string(++testMarks) + ".";
        if (auto* chip = ctx.soc->GetNand(); chip && nandRawBytes(chip)) {
            std::vector<uint8_t> page(nandPageBytes(chip), 0xff);
            std::memcpy(page.data(), mark.data(), mark.size());
            const bool ok = nandWriteRawPage(chip, uint32_t(nandRawBytes(chip) / page.size() - 1), page.data());
            std::cerr << "save test: NAND " << (ok ? "" : "not ") << "marked " << mark << std::endl;
        }
        if (sdCardInitialized() && sdCardSectorCount()) {
            std::vector<uint8_t> sector(SD_SECTOR_SIZE, 0);
            std::memcpy(sector.data(), mark.data(), mark.size());
            const bool ok = sdCardWrite(uint32_t(sdCardSectorCount() - 1), sector.data());
            std::cerr << "save test: SD " << (ok ? "" : "not ") << "marked " << mark << std::endl;
        }
        if (auto& second = sdCardStore(1); second.initialized() && second.sectorCount()) {
            std::vector<uint8_t> sector(SD_SECTOR_SIZE, 0);
            std::memcpy(sector.data(), mark.data(), mark.size());
            const bool ok = second.write(uint32_t(second.sectorCount() - 1), sector.data());
            std::cerr << "save test: SD2 " << (ok ? "" : "not ") << "marked " << mark << std::endl;
        }
    }
    unsigned testMarks{};
    // Emulation thread: waits for saveJob, finishes the card and NAND files and answers.
    void finishSave(commands::Context& ctx) {
        const auto waited = std::chrono::steady_clock::now();
        saveJob.Wait();
        const auto finishing = std::chrono::steady_clock::now();
        const bool ok = frondNative::finishMachineSave(*pendingSave, *ctx.soc);
        if (saveTimingWanted())
            std::cerr << "save timing: emulation thread " << saveBlockedMs + saveTimingMs(waited) << " ms (snapshot "
                      << saveBlockedMs << " ms, waited " << std::chrono::duration<double, std::milli>(finishing - waited).count()
                      << " ms, finish " << saveTimingMs(finishing) << " ms), whole save " << saveTimingMs(saveStarted)
                      << " ms, guest time " << saveGuestTime << " at snapshot, " << ctx.soc->GetTime() << " when written"
                      << std::endl;
        pendingSave.reset();
        if (ok) channel.Reply(pendingSaveId, true, "saved", "Session saved.");
        else channel.Reply(pendingSaveId, false, "save", "Could not save device state.");
        pendingSaveId.clear();
    }
    // Declared before saveJob, so saveJob joins first when this goes.
    std::unique_ptr<frondNative::MachineSave> pendingSave;
    BackgroundJob saveJob;
    std::string pendingSaveId;
    std::chrono::steady_clock::time_point saveStarted;
    double saveBlockedMs{};
    uint64_t saveGuestTime{};
    static std::string encode(const std::string& value) { return DesktopChannel::Encode(value); }
    static bool decode(const std::string& value, std::string& out) { return DesktopChannel::Decode(value, out); }
    bool cancelFiles(const std::string& job) {
        const auto state = channel.CheckCancel(job);
        if (state == DesktopChannel::Cancel::gone) throw GuestFiles::Cancelled();
        return state == DesktopChannel::Cancel::cancelled;
    }
    std::shared_ptr<CasioFiles> casioLink;
    std::unique_ptr<frondDevice::Session> casioSession;

    uint64_t casioLastUse{}, casioDetached{};
    void closeCasio() {
        if (casioLink && casioLink->Acquired()) casioDetached = casioLink->NowNs();
        casioSession.reset();
        casioLink.reset();
    }

    Reply casioFiles(Be300Soc& soc, const std::string& command, const std::string& argument,
                     const std::string& job) {
        if (command == "pc-files-close") {
            closeCasio();
            return {true, "closed", {}};
        }
        const bool list = command == "pc-files-list", download = command == "pc-files-get";
        const bool replace = command == "pc-files-put-replace";
        const bool upload = replace || command == "pc-files-put";
        if (!list && !upload && !download && command != "pc-files-delete")
            return {false, "unsupported", "PC Connect cannot do that."};
        if (argument.empty() && list) return {true, "files", "d\t0\t" + encode("C:") + "\n"};

        std::string path, host;
        const auto split = argument.find('\n');
        if ((download || upload) != (split != std::string::npos) ||
            !decode(argument.substr(0, split), path) ||
            ((download || upload) && (!decode(argument.substr(split + 1), host) ||
                                      host.find(char(0)) != std::string::npos ||
                                      !frondPosix::IsAbsolutePath(host))))
            return {false, "argument", "Invalid file paths."};
        if (path.rfind("C:/", 0) != 0 || (!list && path.back() == '/'))
            return {false, "argument", "Choose an absolute Casio path."};
        if (path.size() > 3 && path.back() == '/') path.pop_back();
        if (path.find(char(0)) != std::string::npos || path.find("//") != std::string::npos ||
            path.find_first_of("\\:*?\"<>|", 3) != std::string::npos)
            return {false, "argument", "Invalid Casio path."};
        for (size_t pos = 3; pos < path.size();) {
            const auto end = path.find('/', pos);
            auto part = path.substr(pos, end - pos);
            if (part == "." || part == "..") return {false, "argument", "Invalid Casio path."};
            if (end == std::string::npos) break;
            pos = end + 1;
        }
        frondDevice::Path remote{"root", path.substr(2)};
        std::ifstream input;
        if (upload) {
            input.open(std::filesystem::u8path(host), std::ios::binary);
            if (!input) return {false, "read", "Could not open the host file."};
        }
        auto next = std::chrono::steady_clock::time_point{};
        auto cancelled = [&] {
            auto now = std::chrono::steady_clock::now();
            if (now >= next) {
                event("file-progress", "");
                flush();
                next = now + std::chrono::seconds(1);
            }
            return cancelFiles(job);
        };
        try {
            if (!casioLink) {
                // Allow a socket-change interrupt between a close and an immediate reopen.
                while (casioDetached && soc.GetTime() - casioDetached < 500000000) {
                    GuestFiles::CheckCancel(cancelled);
                    auto then = soc.GetTime();
                    soc.Run(soc.CoreHz() / 1000, 0);
                    if (soc.GetTime() == then) break;
                }
                casioLink = std::make_shared<CasioFiles>(soc);
                if (!casioLink->Acquired()) {
                    closeCasio();
                    return {false, "busy", "The Casio dock is in use."};
                }
            }
            casioLink->poll = [&] { GuestFiles::CheckCancel(cancelled); return true; };
            struct Clear {
                std::shared_ptr<CasioFiles> link;
                uint64_t& last;
                ~Clear() { last = link->NowNs(); link->poll = {}; }
            } clear{casioLink, casioLastUse};
            if (!casioSession) {
                if (casioLink->Connect()) {
                    auto opened = frondDevice::OpenCasio(casioLink, frondDevice::Access::readWrite);
                    casioSession = std::move(opened.value);
                }
                if (!casioSession) {
                    closeCasio();
                    return {false, "connect", "Could not open PC Connect over USB."};
                }
            }
            auto check = [&](const frondDevice::Error& error) {
                if (error.ok()) return;
                if (!casioSession->Usable()) closeCasio();
                throw std::runtime_error(std::string("PC Connect: ") + frondDevice::ErrorCodeName(error.code));
            };
            if (list) {
                auto listing = casioSession->List(remote);
                check(listing.error);
                std::string result;
                for (const auto& entry : listing.value) {
                    result += std::string(entry.folder ? "d\t" : "f\t") + std::to_string(entry.size.value_or(0)) +
                              '\t' + encode(entry.name) + '\n';
                    if (result.size() > 500000) return {false, "size", "This folder listing is too large."};
                }
                return {true, "files", result};
            }
            if (download) {
                writeAtomicFile(host, cancelled, [&](auto writer) {
                    check(casioSession->Read(remote, [&](const uint8_t* data, size_t n) {
                        writer(data, n);
                        return true;
                    }).error);
                });
            } else if (upload) {
                using frondDevice::WriteMode;
                auto mode = replace ? WriteMode::replace : WriteMode::create;
                auto result = casioSession->Write(remote, mode, [&](uint8_t* data, size_t n) {
                    input.read(reinterpret_cast<char*>(data), n);
                    return input.bad() || (input.fail() && !input.eof()) ? -1L : long(input.gcount());
                });
                if (result.error.code == frondDevice::ErrorCode::alreadyExists)
                    return {false, "exists", "A file with that name already exists."};
                check(result.error);
            } else check(casioSession->Remove(remote));
            return {true, "changed", "Casio files updated."};
        } catch (...) {
            closeCasio();
            throw;
        }
    }

    // A job over a P800, P900 or P910i's PC link. A cable attached for the job comes off after it.
    struct PhoneJob {
        DesktopControl& control;
        RitaSoc& rita;
        const std::string id;
        bool attached{false};
        std::string shown;
        std::chrono::steady_clock::time_point next{};
        ~PhoneJob() {
            std::string ignored;
            if (attached) rita.SetPcLink(false, ignored);
        }
        bool Connect(std::string& why) {
            if (rita.PcLink()) return true;
            return attached = rita.SetPcLink(true, why);
        }
        // Runs the guest for a moment and sends the progress each second, without a look at whether the job was stopped.
        void Run(const std::string& text = {}) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= next) {
                next = now + std::chrono::seconds(1);
                control.event("file-progress", "");
                if (!text.empty() && text != shown) control.event("job-progress", shown = text);
                control.flush();
            }
            rita.Run(rita.CoreHz() / 200, 0);
        }
        void Pump(const std::string& text = {}) {
            GuestFiles::CheckCancel([&] { return control.cancelFiles(id); });
            Run(text);
        }
        // The phone takes a few seconds to register once the cable is in.
        void WaitForLink() {
            for (int i = 0; i < 30 * 200 && !rita.PcLink()->Registered(); ++i) Pump();
        }
        // The event is the kind, then the text and each item in hex, with 1 or 0 before an item that is on or off. The
        // answer is "no", or "yes" with the item chosen or a 1 or 0 for each.
        frondNet::mRouterFiles::InstallAnswer Ask(const frondNet::mRouterFiles::InstallQuestion& question) {
            using Kind = frondNet::mRouterFiles::InstallQuestion::Kind;
            std::string text = question.kind == Kind::notice ? "notice" : question.kind == Kind::confirm ? "confirm" :
                               question.kind == Kind::choose ? "choose" : "options";
            text += '\n' + encode(question.text);
            for (size_t i = 0; i < question.items.size(); ++i)
                text += '\n' + (question.kind == Kind::options ? std::string(question.on[i] ? "1" : "0") : std::string()) + encode(question.items[i]);
            control.event("job-question", text);
            control.flush();
            std::string answer;
            while (Pump(), !control.channel.TakeAnswer(id, answer)) {}
            frondNet::mRouterFiles::InstallAnswer out;
            out.yes = answer.compare(0, 3, "yes") == 0;
            const auto rest = answer.size() > 4 ? answer.substr(4) : std::string();
            if (question.kind == Kind::choose) out.choice = unsigned(std::strtoul(rest.c_str(), nullptr, 10));
            for (const char c : rest) out.on.push_back(c == '1');
            return out;
        }
    };
    // The phone as it was before a restore, with its card. Loaded back unless the restore finishes.
    struct PhoneCheckpoint {
        RitaSoc& rita;
        std::vector<uint8_t> state;
        std::shared_ptr<const CardSnapshot> card;
        bool cardPinned{false}, protect{false};
        void Take() {
            if (!rita.Save()) throw std::runtime_error("The phone couldn't be saved before the restore.");
            const auto saved = rita.GetSavestate();
            const auto* bytes = static_cast<const uint8_t*>(saved.data);
            state.assign(bytes, bytes + saved.size);
            if (auto* stick = rita.GetMemoryStick(); msCtrlrPresent(stick)) {
                cardPinned = msCtrlrSaveCheckpoint(stick, card, protect);
                if (!cardPinned) throw std::runtime_error("The card couldn't be saved before the restore.");
            }
        }
        bool GoBack() {
            bool ok = rita.Load(state.size(), state.data());
            if (auto* stick = rita.GetMemoryStick(); cardPinned && msCtrlrPresent(stick))
                ok = msCtrlrRestoreCheckpoint(stick, card, protect) && ok;
            rita.SetFramebufferDirty();
            return ok;
        }
    };
    uint64_t nokiaFilesRoute{}, nokiaFilesClosedAt{};
    Reply nokiaPcJob(commands::Context& ctx, HelenSoc& helen, const std::string& id, frondSync::NokiaService service,
                     const std::function<Reply(frondDevice::Session&)>& files = {}, bool modify = false) {
        if (!ctx.usb) return {false, "unsupported", "The 9300 USB host is unavailable."};
        auto& usb = *ctx.usb;
        const bool attached = !usb.Host();
        std::string why;
        if (attached && !usb.StartCable(&helen, why)) return {false, "pc-link", why};
        bool fine = false;
        struct Cable {
            UsbHostBridge& usb;
            HelenSoc& helen;
            bool attached;
            const bool& fine;
            ~Cable() {
                if (attached) usb.Stop();
                else if (!fine) {
                    std::string ignored;
                    if (!usb.StartCable(&helen, ignored)) usb.Stop();
                }
            }
        } cable{usb, helen, attached, fine};
        auto next = std::chrono::steady_clock::time_point{};
        bool writing = false;  // a sync finishes its writes once they start
        bool cancelled = false;
        const auto checkCancel = [&] {
            if (cancelFiles(id)) {
                cancelled = true;
                throw GuestFiles::Cancelled();
            }
        };
        frondDevice::Session* activeFiles = nullptr;
        const auto pump = [&](bool quick) {
            if (activeFiles) {
                if (cancelFiles(id)) activeFiles->Cancel();
            } else if (!writing) checkCancel();
            const auto now = std::chrono::steady_clock::now();
            if (now >= next) {
                next = now + std::chrono::seconds(1);
                event("file-progress", "");
                flush();
            }
            if (helen.Halted()) throw std::runtime_error("The 9300 stopped during the PC link.");
            helen.Run(helen.CoreHz() / (quick ? 100000 : 200), 0);
        };
        frondSync::NokiaBusLink cableLink(*usb.Host(), [&] { return helen.GetUsbPort(); }, pump, service);
        frondSync::ObexClient link(cableLink, frondSync::NokiaBusLink::guestTimed);
        if (service == frondSync::NokiaService::sync) {
            const auto message = frondSync::PhoneSync::RunNokia(link, [&] {
                if (!writing) checkCancel();
                writing = true;
            });
            fine = link.Reusable();
            return {true, "synced", message};
        }
        if (files) {
            // A second connection too soon after SET_INTERFACE can hang the stock file server.
            // Count time spent in the browser towards the interval, on this cable only.
            fine = true;
            checkCancel();
            if (nokiaFilesClosedAt && nokiaFilesRoute == usb.RouteGeneration()) {
                for (int i = 0; i < 320 && helen.GetTime() - nokiaFilesClosedAt < 1'600'000'000; ++i)
                    pump(false);
            }
            fine = false;
            Reply reply;
            {
                using namespace frondDevice;
                PhoneFileSession session(link, modify ? Access::readWrite : Access::readOnly);
                if (cancelled) throw GuestFiles::Cancelled();
                if (!session.Opened().ok()) return nokiaFileError(session.Opened());
                checkCancel();
                // Let the service abort a transfer and check what reached the phone before closing.
                activeFiles = &session;
                struct Finish {
                    Session*& active;
                    ~Finish() { active = nullptr; }
                } finish{activeFiles};
                reply = files(session);
            }
            fine = link.Reusable();
            nokiaFilesClosedAt = helen.GetTime();
            nokiaFilesRoute = usb.RouteGeneration();
            return reply;
        }
        link.Connect(frondSync::obexFilesTarget);
        const auto list = link.Get("x-obex/folder-listing");
        link.Disconnect();
        fine = true;
        return {true, "files", std::string(list.begin(), list.end())};
    }

    Reply phoneJob(commands::Context& ctx, const std::string& command, const std::string& argument, const std::string& id) {
        if (auto* helen = dynamic_cast<HelenSoc*>(ctx.soc); helen && command == "phone-sync")
            return nokiaPcJob(ctx, *helen, id, frondSync::NokiaService::sync);
        auto* rita = dynamic_cast<RitaSoc*>(ctx.soc);
        if (!rita) return {false, "unsupported", "This device has no mRouter PC link."};
        const auto device = rita->GetDeviceType();
        PhoneJob job{*this, *rita, id};
        const frondSync::PhoneBackup::Options options{device == deviceTypeSonyEricssonP800 ? "P800" : device == deviceTypeSonyEricssonP910 ? "P910i" : "P900",
                                                      msCtrlrInserted(rita->GetMemoryStick())};
        if (command == "phone-backups") {
            // Only reads the profile's folder.
            frondNet::MRouterNetwork none;
            std::string text;
            for (const auto& name : frondSync::PhoneBackup(none, options, {}, {}, {}).List()) text += encode(name) + '\n';
            return {true, "backups", text};
        }
        std::string name, why;
        frondSync::Bytes sis;
        if (command == "install") {
            const auto file = std::filesystem::u8path(argument);
            name = file.filename().u8string();
            std::error_code sizeError;
            const auto size = std::filesystem::file_size(file, sizeError);
            if (sizeError || size >= (64u << 20) || !frondSync::IsSisFileName(name))
                return {false, "install", "Choose a readable .sis file up to 64 MB."};
            sis.resize(size);
            std::ifstream input(file, std::ios::binary);
            if (!input.read(reinterpret_cast<char*>(sis.data()), std::streamsize(size))) return {false, "read", "Couldn't read the .sis file."};
            why = frondSync::SisProblem(sis);
            if (!why.empty()) return {false, "install", why};
        }
        if (!job.Connect(why)) return {false, "pc-link", why};
        if (command == "phone-sync" || command == "install") {
            job.WaitForLink();
            frondSync::PhoneSync sync(*rita->PcLink(), [&] { job.Pump(); }, [&] { job.Run(); },
                                      [&](const auto& question) { return job.Ask(question); });
            if (command == "install") return {true, "installed", sync.Install(name, sis)};
            return {true, "synced", sync.Run()};
        }
        frondSync::PhoneBackup backup(*rita->PcLink(), options, [&](const std::string& text) { job.Pump(text); }, [&] { job.Run(); }, [&] { rita->Reset(); });
        if (command == "phone-backup") return {true, "done", backup.Backup()};
        PhoneCheckpoint before{*rita};
        try {
            return {true, "done", backup.Restore(argument, [&] { before.Take(); })};
        } catch (const std::exception& error) {
            const bool cancelled = dynamic_cast<const GuestFiles::Cancelled*>(&error);
            const std::string message = cancelled ? "Cancelled." : error.what();
            if (before.state.empty()) {
                if (cancelled) throw;
                return {false, "restore", message};
            }
            if (!before.GoBack()) return {false, "restore", message + " The phone couldn't be put back as it was. Close the machine without saving."};
            if (cancelled) throw;
            return {false, "restore", message + " The phone is back as it was before the restore."};
        }
    }
    static Reply nokiaFileError(const frondDevice::Error& error) {
        using frondDevice::ErrorCode;
        if (error.code == ErrorCode::cancelled) throw GuestFiles::Cancelled();
        return {false, error.code == ErrorCode::alreadyExists ? "exists" : frondDevice::ErrorCodeName(error.code),
                error.message};
    }

    Reply nokiaFiles(frondDevice::Session& session, const std::string& command, const std::string& path,
                     const std::string& host, const std::string& job, bool plp = false) {
        using namespace frondDevice;
        Path target;
        if (!path.empty()) {
            target.volume = path.substr(0, plp ? 1 : 2);
            target.path = path.substr(2);
            if (target.path.size() > 1 && target.path.back() == '/') target.path.pop_back();
        }
        if (command == "pc-files-list") {
            std::string result;
            const auto add = [&](const std::string& name, bool folder, uint64_t size) {
                result += std::string(folder ? "d\t" : "f\t") + std::to_string(size) + '\t' + encode(name) + '\n';
                if (result.size() > 500000) throw std::runtime_error("This folder listing is too large.");
            };
            if (path.empty()) {
                const auto drives = session.Volumes();
                if (!drives.ok()) return nokiaFileError(drives.error);
                for (const auto& drive : drives.value)
                    if (drive.present && drive.can.list) add(drive.id, true, 0);
            } else {
                const auto entries = session.List(target);
                if (!entries.ok()) return nokiaFileError(entries.error);
                for (const auto& entry : entries.value) add(entry.name, entry.folder, entry.size.value_or(0));
            }
            return {true, "files", result};
        }
        if (command == "pc-files-get") {
            writeAtomicFile(host, [&] { return cancelFiles(job); }, [&](const auto& writeBytes) {
                // Return a stop signal so OBEX can abort before the host file is unwound.
                std::exception_ptr writeError;
                const auto got = session.Read(target, [&](const uint8_t* data, size_t size) {
                    try {
                        writeBytes(data, size);
                        return true;
                    } catch (...) {
                        writeError = std::current_exception();
                        return false;
                    }
                });
                if (writeError) std::rethrow_exception(writeError);
                if (!got.ok()) {
                    if (got.error.code == ErrorCode::cancelled) throw GuestFiles::Cancelled();
                    throw std::runtime_error(got.error.message);
                }
            });
            return {true, "exported", "Phone file exported."};
        }
        if (command == "pc-files-delete") {
            // The phone deletes hidden contents too, even when a folder looks empty.
            const auto entry = session.Stat(target);
            if (!entry.ok()) return nokiaFileError(entry.error);
            if (entry.value.folder) return {false, "refused", "Delete folders on the phone."};
            const auto removed = session.Remove(target);
            if (!removed.ok()) return nokiaFileError(removed);
        } else if (command == "pc-files-mkdir") {
            const auto made = session.MakeFolder(target);
            if (!made.ok()) return nokiaFileError(made);
        } else {
            std::ifstream input(std::filesystem::u8path(host), std::ios::binary);
            if (!input) return {false, "read", "Could not open the host file."};
            const auto mode = command == "pc-files-put-replace" ? WriteMode::replace : WriteMode::create;
            bool readFailed = false;
            const auto sent = session.Write(target, mode, [&](uint8_t* data, size_t count) -> long {
                input.read(reinterpret_cast<char*>(data), count);
                readFailed = input.bad() || (input.fail() && !input.eof());
                return readFailed ? -1L : long(input.gcount());
            });
            if (readFailed) {
                std::string message = "Could not read the host file.";
                if (!sent.ok() && sent.error.code != ErrorCode::cancelled) message += " " + sent.error.message;
                return {false, "read", message};
            }
            if (!sent.ok()) return nokiaFileError(sent.error);
        }
        return {true, "changed", "Phone files updated."};
    }

    uint64_t lindaUnplugged{};
    Reply lindaFiles(LindaSoc& soc, const std::string& command, const std::string& path,
                     const std::string& host, const std::string& job, bool modify) {
        if (path.empty()) return {true, "files", "d\t0\t" + encode("C:") + "\n"};
        if (path[0] != 'C') return {false, "refused", "Choose a file on C:."};
        using frondDevice::Access;
        GuestFiles::CheckCancel([&] { return cancelFiles(job); });
        LindaFiles files(soc, modify ? Access::readWrite : Access::readOnly, lindaUnplugged);
        auto next = std::chrono::steady_clock::time_point{};
        files.poll = [&] {
            const auto now = std::chrono::steady_clock::now();
            if (now >= next) {
                next = now + std::chrono::seconds(1);
                event("file-progress", "");
                flush();
            }
            try { return cancelFiles(job); }
            catch (const GuestFiles::Cancelled&) { return true; }
        };
        const auto opened = files.Open();
        if (!opened.ok()) return nokiaFileError(opened);
        return nokiaFiles(files.session, command, path, host, job, true);
    }

    Reply pcFiles(commands::Context& ctx, const std::string& command, const std::string& argument,
                  const std::string& job) {
        if (auto* be = dynamic_cast<Be300Soc*>(ctx.soc)) return casioFiles(*be, command, argument, job);
        auto* rita = dynamic_cast<RitaSoc*>(ctx.soc);
        auto* helen = dynamic_cast<HelenSoc*>(ctx.soc);
        auto* linda = dynamic_cast<LindaSoc*>(ctx.soc);
        if (linda && command == "pc-files-close") return {true, "closed", {}};
        if (!rita && !helen && !linda) return {false, "unsupported", "This device has no phone file service."};
        auto* network = rita ? rita->PcLink() : nullptr;
        if (rita && !network) return {false, "pc-link", "Connect the phone in PC connect mode."};
        const bool download = command == "pc-files-get";
        const bool replace = command == "pc-files-put-replace";
        const bool upload = command == "pc-files-put" || replace;
        const bool list = command == "pc-files-list";
        const bool mkdir = command == "pc-files-mkdir";
        const bool remove = command == "pc-files-delete";
        if (!download && !upload && !list && !mkdir && !remove)
            return {false, "argument", "Unknown phone file command."};

        std::string path, host;
        const auto split = argument.find('\n');
        if ((download || upload) != (split != std::string::npos) ||
            !decode(argument.substr(0, split), path) ||
            ((download || upload) && (!decode(argument.substr(split + 1), host) ||
                                      host.find(char(0)) != std::string::npos ||
                                      !frondPosix::IsAbsolutePath(host))))
            return {false, "argument", "Invalid file paths."};
        const bool folder = !path.empty() && path.back() == '/';
        if ((!list || !path.empty()) &&
            (path.size() < 3 || path[0] < 'A' || path[0] > 'Z' || path[1] != ':' || path[2] != '/' ||
             path.size() > 1024 || path.find_first_of("\\*?\"<>|\r\n\t", 3) != std::string::npos ||
             path.find(':', 2) != std::string::npos || path.find(char(0)) != std::string::npos ||
             path.find("//") != std::string::npos || (!list && path.size() == 3) ||
             ((upload || download) && folder)))
            return {false, "argument", "Choose an absolute phone path."};
        for (size_t start = 3; start < path.size();) {
            const auto slash = path.find('/', start);
            const auto name = path.substr(start, slash == std::string::npos ? slash : slash - start);
            if (name == "." || name == "..") return {false, "argument", "Choose an absolute phone path."};
            if (slash == std::string::npos) break;
            start = slash + 1;
        }
        if (linda) {
            if (replace || mkdir || (remove && folder))
                return {false, "unsupported", "The Nokia cable cannot do that."};
            return lindaFiles(*linda, command, path, host, job, upload || remove);
        }
        if (helen) {
            if (remove && folder) return {false, "refused", "Delete folders on the phone."};
            return nokiaPcJob(ctx, *helen, job, frondSync::NokiaService::files,
                              [&](frondDevice::Session& session) { return nokiaFiles(session, command, path, host, job); },
                              upload || mkdir || remove);
        }
        std::replace(path.begin(), path.end(), '/', '\\');
        const auto stagingFolder = [](char drive) { return std::string(1, drive) + ":\\System\\Temp"; };
        if (upload) {
            const auto leaf = path.find_last_of('\\');
            if (frondStorage::fat::sameName(path.substr(0, leaf), stagingFolder(path[0])) &&
                frondNet::mRouterFiles::IsUploadStageName(path.substr(leaf + 1)))
                return {false, "argument", "This phone filename is reserved for temporary uploads."};
        }
        const GuestFiles::Cancel cancel = [this, job] { return cancelFiles(job); };
        GuestFiles::CheckCancel(cancel);
        std::ifstream input;
        if (upload) {
            input.open(std::filesystem::u8path(host), std::ios::binary);
            if (!input) return {false, "read", "Could not open the host file."};
        }

        frondNet::mRouterFiles::Session transport(*network, [&] {
            GuestFiles::CheckCancel(cancel);
            rita->Run(rita->CoreHz() / 200, 0);
        });
        frondNet::mRouterFiles::Client phone(transport);
        const auto cleanup = [&](char drive) {
            auto& checked = rita->PcUploadsChecked(drive);
            if (checked) return;
            try {
                phone.RemoveStaleUploads(stagingFolder(drive));
                checked = true;
            } catch (const frondNet::mRouterFiles::GuestError&) {
                if (upload) throw;
            }
        };
        if (!path.empty() && (upload || path[0] == 'C' || path[0] == 'D')) {
            cleanup(path[0]);
        }
        if (list) {
            const auto entries = path.empty() ? phone.Drives() : phone.List(path);
            std::string result;
            for (const auto& entry : entries) {
                if (path.empty() && entry.name == "D:" && !msCtrlrInserted(rita->GetMemoryStick())) continue;
                if (path.empty() && (entry.name == "C:" || entry.name == "D:")) cleanup(entry.name[0]);
                result += std::string(entry.folder ? "d\t" : "f\t") + std::to_string(entry.size) +
                          '\t' + encode(entry.name) + '\n';
                if (result.size() > 500000)
                    return {false, "size", "This folder listing is too large."};
            }
            return {true, "files", result};
        }
        auto nextProgress = std::chrono::steady_clock::time_point{};
        const auto progress = [&] {
            const auto now = std::chrono::steady_clock::now();
            if (now < nextProgress) return;
            nextProgress = now + std::chrono::seconds(1);
            event("file-progress", "");
            flush();
        };
        if (download) {
            writeAtomicFile(host, cancel, [&](const auto& writeBytes) {
                phone.Download(path, [&](const auto& bytes) {
                    writeBytes(bytes.data(), bytes.size());
                    progress();
                });
            });
            return {true, "exported", "Phone file exported."};
        }
        if (upload) {
            const auto temporaryFolder = stagingFolder(path[0]);
            try { phone.Mkdir(temporaryFolder); }
            catch (const frondNet::mRouterFiles::GuestError& error) {
                if (error.code != frondNet::mRouterFiles::alreadyExists) throw;
            }
            const auto temporary = temporaryFolder + "\\Frond-" + std::to_string(timestampUsec()) + ".part";
            auto& checked = rita->PcUploadsChecked(path[0]);
            checked = false;
            try {
                phone.Upload(path, temporary, [&](uint8_t* bytes, size_t count) {
                    GuestFiles::CheckCancel(cancel);
                    input.read(reinterpret_cast<char*>(bytes), count);
                    if (input.bad() || (input.fail() && !input.eof()))
                        throw std::runtime_error("Could not read the host file.");
                    if (input.gcount()) progress();
                    return size_t(input.gcount());
                }, replace);
                checked = true;
            } catch (const frondNet::mRouterFiles::GuestError& error) {
                if (error.code == frondNet::mRouterFiles::alreadyExists &&
                    error.operation == frondNet::mRouterFiles::renameFile) {
                    phone.RemoveUpload(temporary);
                    checked = true;
                    return {false, "exists", error.what()};
                }
                throw;
            }
        } else if (mkdir) {
            phone.Mkdir(path);
        } else {
            phone.Delete(path, folder);
        }
        return {true, "changed", "Phone files updated."};
    }
    template <class Writer>
    static void writeAtomicFile(const std::string& path, const GuestFiles::Cancel& cancel, Writer writer) {
        const auto target = std::filesystem::u8path(path);
        const auto temporaryName = '.' + target.filename().u8string() + ".tmp-XXXXXX";
        std::string temporary = (target.parent_path() / std::filesystem::u8path(temporaryName)).u8string();
        const int file = mkstemp(temporary.data());
        if (file < 0) throw std::runtime_error("cannot create output file: " + std::string(strerror(errno)));
        bool open = true;
        try {
            writer([file](const uint8_t* data, size_t size) {
                while (size) {
                    const auto n = write(file, data, size);
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) throw std::runtime_error("cannot write output file");
                    data += n;
                    size -= n;
                }
            });
            if (fsync(file) < 0) throw std::runtime_error("cannot flush output file");
            const auto closed = close(file); open = false;
            if (closed < 0) throw std::runtime_error("cannot close output file");
            GuestFiles::CheckCancel(cancel);
            if (rename(temporary.c_str(), path.c_str()) < 0) throw std::runtime_error("cannot replace output file");
            // Makes the rename itself durable; a failure here leaves the new file in place.
            const auto slash = path.rfind('/');
            const int folder = ::open(slash == std::string::npos ? "." : slash == 0 ? "/" : path.substr(0, slash).c_str(),
                                      O_RDONLY | O_DIRECTORY);
            if (folder >= 0) { fsync(folder); ::close(folder); }
        } catch (...) {
            if (open) close(file);
            unlink(temporary.c_str());
            throw;
        }
    }
    static void writeAtomic(const std::string& path, const void* bytes, size_t size,
                            const GuestFiles::Cancel& cancel = {}) {
        writeAtomicFile(path, cancel, [&](const auto& writeBytes) {
            writeBytes(static_cast<const uint8_t*>(bytes), size);
        });
    }
    // Progress for SD create/import/export: an sd-progress event ("done total" in bytes) at each
    // whole percent, and a cancel-files for this job stops it.
    frondSdCandidate::Progress sdProgress(const std::string& job) {
        auto last = std::make_shared<int>(-1);
        return [this, job, last](uint64_t done, uint64_t total) {
            const int percent = total ? int(done * 100 / total) : 100;
            if (percent != *last) {
                *last = percent;
                event("sd-progress", std::to_string(done) + " " + std::to_string(total));
                flush();
            }
            try {
                return !cancelFiles(job);
            } catch (...) {
                return false;
            }
        };
    }
    // The second SD slot's commands (the Zodiac's), as the sd- ones on sdCardStore(1).
    Reply dispatchSecondSd(commands::Context& ctx, const std::string& command, const std::string& path, const std::string& job) {
        if (ctx.soc->GetDeviceType() == deviceTypeNokiaN810 &&
            (command == "sd2-create" || command == "sd2-insert" || command == "sd2-eject" ||
             command == "sd2-put-in" || command == "sd2-take-out" || command == "sd2-set-protection"))
            return {false, "unsupported", "Internal Storage is built into this tablet."};
        auto& store = sdCardStore(1);
        auto& soc = *ctx.soc;
        if (command == "sd2-state") return {true, "card", !store.initialized() ? "none" : soc.Sd2Inserted() ? "inserted" : "ejected"};
        if (command == "sd2-create" || command == "sd2-insert") {
            if (soc.Sd2Inserted()) return {false, "busy", "Eject the current card before replacing it."};
            const auto device = soc.GetDeviceType();
            const auto progress = sdProgress(job);
            frondNative::SdResult result;
            if (command == "sd2-create") {
                if (path.empty() || path.size() > 4 || path.find_first_not_of("0123456789") != std::string::npos)
                    return {false, "size", frondNative::sdCreateSizes(device)};
                result = frondNative::createSdCard(ctx.sessionFolder, device, unsigned(std::stoul(path)), progress, 1);
            } else {
                struct stat st{};
                if (::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
                    (!frondSd::validSize(uint64_t(st.st_size)) || !frondNative::sdImageFits(device, uint64_t(st.st_size))))
                    return {false, "size", frondNative::sdImageSizes(device)};
                result = frondNative::loadSdImage(ctx.sessionFolder, device, path, progress, 1);
            }
            if (!result.ok) return {false, result.code, result.message};
            frondNative::slotCards().sd2Protected = false;
            soc.SetSd2WriteProtect(false);
            if (!soc.Sd2Insert()) return {false, "size", "The second slot can't take this card."};
            return {true, "inserted", "SD card inserted in the second slot."};
        }
        if (command == "sd2-take-out") {
            if (!store.initialized()) return {false, "empty", "This session has no card in the second slot."};
            if (soc.Sd2Inserted()) return {false, "busy", "Eject the card before taking it out."};
            frondNative::CardIdentity identity{};
            const bool protect = frondNative::slotCards().sd2Protected;
            const auto result = frondNative::takeOutFileCard(ctx.sessionFolder, frondMachine::kindSd2, protect, identity);
            if (!result.ok) return {false, result.code, result.message};
            frondNative::slotCards().sd2Protected = false;
            soc.SetSd2WriteProtect(false);
            return {true, "taken-out", frondNative::takenOutReply(identity, protect)};
        }
        if (command == "sd2-put-in") {
            frondNative::CardIdentity identity{};
            bool protect = false;
            if (!frondNative::parsePutIn(path, identity, protect))
                return {false, "argument", "Use the card's 64-digit identity, then protected or writable."};
            const auto result = frondNative::putInSd2(ctx.sessionFolder, soc.GetDeviceType(), identity, protect);
            if (!result.ok) return {false, result.code, result.message};
            soc.SetSd2WriteProtect(protect);
            if (!soc.Sd2Insert()) return {false, "size", "The second slot can't take this card."};
            return {true, "inserted", "SD card inserted in the second slot."};
        }
        if (command == "sd2-eject") {
            if (!store.initialized() || !soc.Sd2Inserted()) return {false, "empty", "No card is inserted in the second slot."};
            soc.Sd2Eject();
            frondNative::noteEjected(soc);
            return {true, "ejected", "SD card ejected from the second slot. Its contents remain in this session."};
        }
        if (command == "sd2-reinsert") {
            if (!store.initialized()) return {false, "empty", "This session has no card in the second slot."};
            if (!soc.Sd2Insert()) return {false, "size", "The second slot can't take this card."};
            return {true, "inserted", "SD card inserted in the second slot."};
        }
        if (command == "sd2-export") {
            if (!store.initialized()) return {false, "empty", "This session has no card in the second slot."};
            if (soc.Sd2Inserted()) return {false, "busy", "Eject the card before exporting its image."};
            const auto result = frondNative::exportSd(path, sdProgress(job), 1);
            if (!result.ok) return {false, result.code, result.message};
            return {true, "exported", "SD image exported."};
        }
        return {false, "command", "Unknown second SD slot command."};
    }
    Reply dispatchJacketCf(commands::Context& ctx, const std::string& command,
                           const std::string& path, const std::string& job) {
        auto* tosa = dynamic_cast<SocPXA*>(ctx.soc);
        if (!tosa || tosa->GetDeviceType() != deviceTypeTosa)
            return {false, "unsupported", "This command requires an SL-6000L."};
        auto& store = sdCardStore(2);
        auto& protect = frondNative::slotCards().jacketCfProtected;
        const bool inserted = tosa->TosaJacketCfInserted();
        if (command == "jacket-cf-insert" || command == "jacket-cf-export") {
            if (!frondPosix::IsAbsolutePath(path))
                return {false, "argument", "An absolute file path is required."};
        } else if (command != "jacket-cf-protect" && !path.empty()) {
            return {false, "argument", "This command takes no argument."};
        }
        if (command == "jacket-cf-state")
            return {true, "card", !store.initialized() ? "none" : inserted ? "inserted" : "ejected"};
        if (command == "jacket-cf-insert" || command == "jacket-cf-reinsert") {
            if (!tosa->TosaJacketAttached()) return {false, "jacket", "Attach the jacket first."};
            if (inserted) return {false, "busy", "Eject the current CF card first."};
            if (command == "jacket-cf-insert") {
                const auto result = frondNative::loadSdImage(ctx.sessionFolder, deviceTypeTosa, path,
                                                             sdProgress(job), 2, true);
                if (!result.ok) return {false, result.code, result.message};
                protect = false;
            }
            if (!tosa->InsertTosaJacketCf(protect))
                return {false, "card", "Could not insert the jacket CF card."};
            return {true, "inserted", "Jacket CF card inserted."};
        }
        if (command == "jacket-cf-eject") {
            if (!inserted) return {false, "empty", "No jacket CF card is inserted."};
            tosa->EjectTosaJacketCf();
            return {true, "ejected", "Jacket CF card ejected."};
        }
        if (command == "jacket-cf-export") {
            if (inserted) return {false, "busy", "Eject the jacket CF card before exporting its image."};
            const auto result = frondNative::exportSd(path, sdProgress(job), 2);
            if (!result.ok) return {false, result.code, result.message};
            return {true, "exported", "Jacket CF image exported."};
        }
        if (command == "jacket-cf-protect" || command == "jacket-cf-protection") {
            if (!store.initialized()) return {false, "empty", "This session has no jacket CF card."};
            if (command == "jacket-cf-protect") {
                if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
                if (inserted) return {false, "busy", "Eject the jacket CF card before changing write protection."};
                protect = path == "on";
            }
            return {true, "protection", protect ? "read-only" : "writable"};
        }
        return {false, "command", "Unknown jacket CF command."};
    }

    Reply dispatchCompactFlash(commands::Context& ctx, SoC& soc, const std::string& command,
                               const std::string& path, const std::string& job) {
        auto& store = sdCardStore(1);
        auto& protect = frondNative::slotCards().cfProtected;
        const auto device = soc.GetDeviceType();
        const bool inserted = soc.CompactFlashInserted();
        const bool file = command == "cf-insert" || command == "cf-export";
        if (file && !frondPosix::IsAbsolutePath(path))
            return {false, "argument", "An absolute file path is required."};
        if (!file && command != "cf-create" && command != "cf-put-in" && command != "cf-protect" && !path.empty())
            return {false, "argument", "This command takes no argument."};
        if (command == "cf-state")
            return {true, "card", !store.initialized() ? "none" : inserted ? "inserted" : "ejected"};
        const bool puttingIn = command == "cf-put-in" && !frondMachine::endsWith(path, " ejected");
        if (auto* casio = dynamic_cast<Be300Soc*>(&soc); casio && casio->AccessoryInserted() &&
            (command == "cf-create" || command == "cf-insert" || command == "cf-reinsert" || puttingIn))
            return {false, "busy", "Eject the current CF card first."};
        if (device == deviceTypeGeofoxOne && static_cast<SocRevo&>(soc).Machine().pcCardModemInserted() &&
            (command == "cf-create" || command == "cf-insert" || command == "cf-reinsert" || puttingIn))
            return {false, "busy", "Eject the PC Card modem first."};
        if (deviceTypeIsZaurus5(device) && static_cast<SocPXA&>(soc).GetSpitzCfNetwork() != SpitzCfNetwork::off &&
            (command == "cf-create" || command == "cf-insert" || command == "cf-reinsert" || puttingIn))
            return {false, "busy", "Eject the CF network card first."};
        if (device == deviceTypeIpaq210 && static_cast<SocIpaq210&>(soc).GetCfNetwork() != SocIpaq210::CfNetwork::off &&
            (command == "cf-create" || command == "cf-insert" || command == "cf-reinsert" || puttingIn))
            return {false, "busy", "Eject the CF network card first."};
        if (auto* pxa = dynamic_cast<SocPXA*>(&soc); pxa && pxa->ClieCf() && pxa->ClieCf()->WifiInserted() &&
            (command == "cf-create" || command == "cf-insert" || command == "cf-reinsert" || puttingIn))
            return {false, "busy", "Eject the Wi-Fi card first."};
        if (command == "cf-create" || command == "cf-insert") {
            if (inserted) return {false, "busy", "Eject the current CF card before replacing it."};
            if (command == "cf-create" && (path.empty() || path.size() > 4 || path.find_first_not_of("0123456789") != std::string::npos))
                return {false, "size", "Enter the CompactFlash card size in MiB."};
            const auto result = command == "cf-create"
                ? frondNative::createSdCard(ctx.sessionFolder, device, unsigned(std::stoul(path)), sdProgress(job), 1, true)
                : frondNative::loadSdImage(ctx.sessionFolder, device, path, sdProgress(job), 1, true);
            if (!result.ok) return {false, result.code, result.message};
            protect = false;
        } else if (command == "cf-put-in") {
            if (inserted) return {false, "busy", "Eject the current CF card before replacing it."};
            frondNative::CardIdentity identity{};
            bool readOnly = false;
            const std::string_view suffix = " ejected";
            const bool ejected = frondMachine::endsWith(path, suffix);
            const auto description = ejected ? path.substr(0, path.size() - suffix.size()) : path;
            if (!frondNative::parsePutIn(description, identity, readOnly))
                return {false, "argument", "Use the card's 64-digit identity, then protected or writable."};
            const auto result = frondNative::openFileCard(ctx.sessionFolder, frondMachine::kindCf, device, identity);
            if (!result.ok) return {false, result.code, result.message};
            protect = readOnly;
            if (ejected) return {true, "ejected", "CF card is ready to reinsert."};
        } else if (!store.initialized()) {
            return {false, "empty", "This session has no CF card."};
        }
        if (command == "cf-create" || command == "cf-insert" || command == "cf-put-in" || command == "cf-reinsert") {
            if (inserted) return {false, "busy", "The CF card is already inserted."};
            frondNative::settleEject(soc, true);
            if (!soc.InsertCompactFlash(protect)) return {false, "card", "Could not insert the CF card."};
            return {true, "inserted", "CF card inserted."};
        }
        if (command == "cf-eject") {
            if (!inserted) return {false, "empty", "No CF card is inserted."};
            soc.EjectCompactFlash();
            if (soc.CompactFlashInserted()) return {false, "card", "Could not flush the CF card."};
            frondNative::noteEjected(soc, true);
            return {true, "ejected", "CF card ejected. Its contents remain in this session."};
        }
        if (command == "cf-protect" || command == "cf-protection") {
            if (command == "cf-protect") {
                if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
                if (inserted) return {false, "busy", "Eject the card before changing write protection."};
                protect = path == "on";
                soc.SetCompactFlashWriteProtect(protect);
            }
            return {true, "protection", protect ? "read-only" : "writable"};
        }
        if (command == "cf-identity") {
            frondNative::CardIdentity identity{};
            const auto* id = store.getId();
            std::memcpy(identity.data(), id, std::min(identity.size(), std::strlen(id)));
            return {true, "card", frondNative::takenOutReply(identity, protect)};
        }
        if (command == "cf-take-out") {
            if (inserted) return {false, "busy", "Eject the card before taking it out."};
            frondNative::CardIdentity identity{};
            const auto result = frondNative::takeOutFileCard(ctx.sessionFolder, frondMachine::kindCf, protect, identity);
            if (!result.ok) return {false, result.code, result.message};
            return {true, "taken-out", frondNative::takenOutReply(identity, protect)};
        }
        if (command == "cf-export") {
            if (inserted) return {false, "busy", "Eject the card before exporting its image."};
            const auto result = frondNative::exportSd(path, sdProgress(job), 1);
            if (!result.ok) return {false, result.code, result.message};
            return {true, "exported", "CF image exported."};
        }
        return {false, "command", "Unknown CompactFlash command."};
    }
    // A host call refused: the Palm is asleep (a list, or still asleep after the power press), or
    // Palm OS isn't at a point that takes host calls.
    static Reply notReady(commands::Context& ctx) {
        if (frondNative::guestAsleep(*ctx.soc)) return {false, "asleep", "The Palm is asleep. Turn it on and try again."};
        return {false, "not-ready", "Wait for Palm OS to reach a supported application boundary."};
    }

    // Install, launch, files, backup and restore over Frond's PLP link on the Psion's serial port.
    // Files paths are as for ms-files: "/Documents/Notes" on C:, two hexadecimal ones for get,
    // put and rename.
    Reply dispatchPsion(commands::Context& ctx, SocRevo& revo, const std::string& command, const std::string& path,
                        const std::string& job) {
        using frondPlp::JobResult;
        using frondPlp::Remote;
        const auto device = revo.GetDeviceType();
        const bool hasContacts = device != deviceTypePsionSeries5 && device != deviceTypeOregonOsaris && device != deviceTypeGeofoxOne;
        // A closed channel counts as cancelled here, so the job lets go of the port before the throw.
        const auto cancelled = [this, job] {
            try {
                return cancelFiles(job);
            } catch (const GuestFiles::Cancelled&) {
                return true;
            }
        };
        auto& machine = revo.Machine();
        if (deviceTypeIsPsionStrongArm5(device) && revo.PowerSleeping()) {
            // EPOC closes SIR on suspend and reopens it after resume.
            psionIrLink.reset();
            revo.JamKey(keyIdPower, 100);
            const uint64_t hz = revo.CoreHz();
            const uint64_t resumeEnd = revo.GetTime() + 400000000;
            while (!revo.Halted() && revo.GetTime() < resumeEnd) {
                if (cancelled()) return {false, "cancelled", "Cancelled."};
                revo.Run(hz / 50, hz);
            }
            revo.SetFramebufferDirty();
        }
        const bool overInfrared = deviceTypeIsPsionStrongArm5(device)
            ? machine.infraredOn()
            : (device == deviceTypePsionSeries5 || device == deviceTypeOregonOsaris || device == deviceTypeGeofoxOne) &&
                machine.infraredPowered();
        if (overInfrared && ctx.infrared && ctx.infrared->Active())
            return {false, "busy", "The infrared port is in use. Set Infrared to Off first."};
        const std::string state = SerialState(ctx);
        if (!overInfrared && state != "off" && state.rfind("off ", 0) != 0)
            return {false, "busy", "The serial port is in use (" + state + "). Set Serial to Off first."};
        frondNative::SocPsion psion(revo, overInfrared ? &psionIrLink : nullptr);
        const auto printing = [&] { return !overInfrared && ctx.wprtPrinter && ctx.wprtPrinter->Active(); };
        const Reply printerBusy{false, "busy", "Turn off Printer via PC to use the serial link."};
        // A program's start, on the link itself.
        auto run = [&](const frondNative::PsionJob& work) {
            if (printing()) return printerBusy;
            auto r = frondNative::runPsionJob(psion, work, cancelled);
            revo.SetFramebufferDirty();
            return Reply{r.ok, r.code, r.message};
        };
        using Access = frondDevice::Access;
        using frondDevice::Session;
        auto access = [&](Access how, const frondNative::PsionWork& work, uint64_t bytes = 0) {
            if (printing()) return printerBusy;
            frondDevice::PsionOptions options;
            options.access = how;
            options.keepClockAndCalculator = device == deviceTypeOregonOsaris;
            auto r = frondNative::runPsionDeviceJob(psion, options, work, cancelled, bytes);
            revo.SetFramebufferDirty();
            return Reply{r.ok, r.code, r.message};
        };
        auto readHost = [](const std::string& file, std::vector<uint8_t>& out, size_t most) {
            std::ifstream input(file, std::ios::binary | std::ios::ate);
            const auto size = input ? input.tellg() : std::streampos(-1);
            if (size < 0 || uint64_t(size) > most) return false;
            out.resize(size_t(size));
            input.seekg(0);
            return out.empty() || bool(input.read(reinterpret_cast<char*>(out.data()), std::streamsize(out.size())));
        };
        if (command == "install") {
            if (!frondPosix::IsAbsolutePath(path)) return {false, "argument", "An absolute file path is required."};
            std::vector<uint8_t> sis;
            if (!readHost(path, sis, 16u << 20)) return {false, "read", "Choose a readable .sis file up to 16 MB."};
            const std::string name = std::filesystem::u8path(path).filename().u8string();
            return access(Access::readWrite, [&](Session& session, std::string& message) {
                return frondNative::psionReport(session.Install({name, sis, "C"}), message);
            }, sis.size());
        }
        if (command == "launch-app") {
            if (path.empty() || path.size() > 255) return {false, "argument", "Enter an EPOC program name or path."};
            return run([app = frondPlp::Utf8ToLatin1(path)](Remote& remote, std::function<void(JobResult)> done) {
                frondPlp::LaunchApp(remote, app, std::move(done));
            });
        }
        if (command == "psion-sync") {
            if (!path.empty()) return {false, "argument", "This command takes no argument."};
            if (printing()) return printerBusy;
            frondDevice::PsionOptions options;
            options.keepClockAndCalculator = device == deviceTypeOregonOsaris;
            // Closing the Geofox's temporary Agenda process through RPCS raises WSERV 49.
            options.agendaAlarmsOnOpen = device == deviceTypeGeofoxOne;
            options.hasContacts = hasContacts;
            options.overInfrared = overInfrared;
            auto r = frondNative::syncPsion(psion, options, cancelled);
            revo.SetFramebufferDirty();
            return Reply{r.ok, r.code, r.message};
        }
        if (command == "psion-backup" || command == "psion-restore") {
            if (!frondPosix::IsAbsolutePath(path)) return {false, "argument", "An absolute folder path is required."};
            return access(Access::readWrite, [&](Session& session, std::string& message) {
                return frondNative::psionReport(command == "psion-backup" ? session.Backup({"C", path})
                                                                          : session.Restore({path}), message);
            });
        }
        std::string psionPath = path, other;
        if (command == "psion-get" || command == "psion-put" || command == "psion-rename") {
            const auto split = path.find('\n');
            if (split == std::string::npos || path.find('\n', split + 1) != std::string::npos)
                return {false, "argument", "Two hexadecimal paths are required."};
            psionPath.clear();
            if (!decode(path.substr(0, split), other) || !decode(path.substr(split + 1), psionPath))
                return {false, "argument", "Invalid file paths."};
            if (command == "psion-rename") std::swap(psionPath, other);
        }
        std::string epoc;
        if (!frondNative::psionPath(psionPath, 'C', epoc, command == "psion-files"))
            return {false, "argument", "Use an absolute C: path like /Documents/Notes, without \\ : * ? \" < > |."};
        if (command == "psion-files") {
            std::string text;
            Reply r = access(Access::readOnly, [&](Session& session, std::string&) {
                return frondNative::listPsion(session, psionPath, encode, text);
            });
            if (!r.ok) return r;
            return {true, "files", text};
        }
        if (command == "psion-get") {
            if (!frondPosix::IsAbsolutePath(other)) return {false, "argument", "An absolute host file path is required."};
            std::vector<uint8_t> data;
            Reply r = access(Access::readOnly, [&](Session& session, std::string&) {
                return frondNative::getPsion(session, psionPath, data);
            });
            if (!r.ok) return r;
            writeAtomic(other, data.data(), data.size(), cancelled);
            return {true, "exported", "Psion file exported."};
        }
        Reply r;
        if (command == "psion-put") {
            if (!frondPosix::IsAbsolutePath(other)) return {false, "argument", "An absolute host file path is required."};
            std::vector<uint8_t> contents;
            if (!readHost(other, contents, 16u << 20)) return {false, "size", "Choose a readable host file up to 16 MB."};
            r = access(Access::readWrite, [&](Session& session, std::string&) {
                return frondNative::putPsion(session, psionPath, contents);
            }, contents.size());
        } else if (command == "psion-mkdir") {
            r = access(Access::readWrite, [&](Session& session, std::string&) { return session.MakeFolder({"C", psionPath}); });
        } else if (command == "psion-delete") {
            r = access(Access::readWrite, [&](Session& session, std::string&) { return session.Remove({"C", psionPath}); });
        } else if (command == "psion-rename") {
            std::string name;
            if (!frondNative::psionPath("/" + other, 'C', name, false) || other.find('/') != std::string::npos)
                return {false, "argument", "Use a name without / \\ : * ? \" < > |."};
            const std::string to = psionPath.substr(0, psionPath.rfind('/') + 1) + other;
            r = access(Access::readWrite, [&](Session& session, std::string&) { return session.Rename({"C", psionPath}, to); });
        } else {
            return {false, "unknown", "Unknown Psion command."};
        }
        if (!r.ok) return r;
        return {true, "changed", "Psion C: updated."};
    }
    Reply dispatchSibo(commands::Context& ctx, const std::string& command, const std::string& arg) {
        auto* soc = dynamic_cast<SocSibo*>(ctx.soc);
        if (!soc) return {false, "unsupported", "This machine has no SIBO controls."};
        if (command == "sibo-barcode-scan") {
            std::string error;
            if (!soc->ScanBarcode(arg, error)) return {false, "scanner", error};
            return {true, "done", {}};
        }
        if (command == "sibo-barcode") {
            if (!deviceTypeIsWorkabout5(soc->GetDeviceType()))
                return {false, "unsupported", "This machine has no Workabout barcode input."};
            if (!ctx.replay.Finished()) return {false, "busy", "Wait for the current key presses to finish."};
            if (!ctx.replay.LoadWorkaboutText(arg, soc->GetDeviceType(), soc->IntegratedLaser()))
                return {false, "argument", "Use 1–256 characters available on the Workabout keypad."};
            ctx.replayStartedAt = commands::replayClockUsec(ctx);
            return {true, "done", {}};
        }
        if (command == "sibo-key") {
            if (!ctx.replay.Finished()) return {false, "busy", "Wait for the current key press to finish."};
            const auto type = soc->GetDeviceType();
            if (deviceTypeIsWorkabout5(type)) {
                KeyId key = keyInvalid;
                if (arg == "on") key = siboKey(0, type == deviceTypePsionWorkaboutMx ? 7 : 8, type);
                else if (arg == "off") key = siboKey(6, 5, type);
                else if (arg == "contrast") key = siboKey(6, 6, type);
                else if (arg == "backlight") key = siboKey(7, 6, type);
                else return {false, "argument", "Unknown Workabout key."};
                ctx.replay.LoadKeyPress(key);
            } else if (deviceTypeIsAsic1Sibo5(type)) {
                const auto modifier = siboKey(6, 4, type);
                if (arg == "on") ctx.replay.LoadKeyPress(siboKey(10, 0, type));
                else if (arg == "off") ctx.replay.LoadKeyPress(siboKey(0, 0, type), modifier);
                else if (arg == "contrast-down") ctx.replay.LoadKeyPress(siboKey(0, 4, type), modifier);
                else if (arg == "contrast-up") ctx.replay.LoadKeyPress(siboKey(3, 0, type), modifier);
                else return {false, "argument", "Unknown Series 3 key."};
            } else if (type == deviceTypePsionSiena) {
                const auto psion = siboKey(2, 7, type);
                if (arg == "on") ctx.replay.LoadKeyPress(siboKey(0, 8, type));
                else if (arg == "off") ctx.replay.LoadKeyPress(siboKey(5, 7, type));
                else if (arg == "contrast-down") ctx.replay.LoadKeyPress(siboKey(2, 4, type), psion);
                else if (arg == "contrast-up") ctx.replay.LoadKeyPress(siboKey(3, 4, type), psion);
                else if (arg == "ir-send") ctx.replay.LoadKeyPress(siboKey(1, 8, type));
                else if (arg == "ir-receive") ctx.replay.LoadKeyPress(siboKey(2, 8, type));
                else return {false, "argument", "Unknown Siena key."};
            } else if (arg == "backlight" && deviceTypeSiboHasBacklight5(type))
                ctx.replay.LoadKeyPress(siboKey(4, 0), siboKey(0, 7));
            else if (arg == "contrast-down") ctx.replay.LoadKeyPress(siboKey(3, 1), siboKey(0, 7));
            else if (arg == "contrast-up") ctx.replay.LoadKeyPress(siboKey(7, 4), siboKey(0, 7));
            else if (arg == "off") ctx.replay.LoadKeyPress(siboKey(7, 1), siboKey(0, 7));
            else if (arg == "on") ctx.replay.LoadKeyPress(siboKey(7, 8));
            else return {false, "argument", "Unknown SIBO key."};
            ctx.replayStartedAt = commands::replayClockUsec(ctx);
            return {true, "done", {}};
        }
        if (ctx.sessionFolder.empty()) return {false, "ssd", "Open a machine folder first."};
        const auto folder = std::filesystem::path(ctx.sessionFolder) / "cards";
        std::string error;
        if (command == "sibo-ssd-door") {
            if (arg != "open" && arg != "closed") return {false, "argument", "Use open or closed."};
            soc->SetSsdDoor(arg == "open");
        } else if (command == "sibo-ssd-eject") {
            if (arg != "A" && arg != "B") return {false, "argument", "Choose slot A or B."};
            if (!soc->EjectSsd(arg == "B", error)) return {false, "ssd", error};
        } else if (command == "sibo-ssd-insert" || command == "sibo-ssd-create") {
            const auto space = arg.find(' ');
            const auto spec = arg.substr(0, space);
            const auto name = space == std::string::npos ? std::string{} : arg.substr(space + 1);
            if (name.empty() || name == "." || name == ".." || name.size() > 200 ||
                name.find_first_of("/\\\r\n") != std::string::npos || name.find(char(0)) != std::string::npos)
                return {false, "argument", "Enter an SSD name without slashes or line breaks."};
            const auto file = folder / (name + ".frondssd");
            if (command == "sibo-ssd-insert") {
                if (spec != "A" && spec != "B") return {false, "argument", "Choose slot A or B."};
                std::error_code ec;
                if (std::filesystem::is_symlink(file, ec) || !std::filesystem::is_regular_file(file, ec))
                    return {false, "ssd", "The SSD image is missing."};
                if (!soc->InsertSsd(spec == "B", file, error)) return {false, "ssd", error};
            } else {
                const auto colon = spec.find(':');
                const auto type = spec.substr(0, colon);
                unsigned kib = 0;
                const std::string size = colon == std::string::npos ? std::string{} : spec.substr(colon + 1);
                const auto result = std::from_chars(size.data(), size.data() + size.size(), kib);
                if (result.ec != std::errc{} || result.ptr != size.data() + size.size() ||
                    (type != "ram" && type != "flash1" && type != "flash2"))
                    return {false, "argument", "Choose an SSD type and size."};
                const auto kind = type == "ram" ? sibo::SsdType::ram : type == "flash1" ? sibo::SsdType::flash1 : sibo::SsdType::flash2;
                if (!sibo::Ssd::create(file, kind, kib, error)) return {false, "ssd", error};
            }
        } else if (command != "sibo-ssd-state" || !arg.empty()) {
            return {false, "argument", "Unknown SIBO SSD command."};
        }
        std::string state = soc->SsdDoorOpen() ? "open" : "closed";
        for (unsigned slot = 0; slot < 2; ++slot) {
            state += '\n';
            if (const auto* card = soc->GetSsd(slot)) state += encode(card->name());
        }
        std::error_code ec;
        if (std::filesystem::is_directory(folder, ec)) {
            for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
                if (it->path().extension() == ".frondssd" && !it->is_symlink(ec) && it->is_regular_file(ec))
                    state += '\n' + encode(it->path().stem().string());
            }
        }
        return {true, soc->HasFactorySpell() ? "ssd-factory-spell" : "ssd", state};
    }

    Reply dispatchMaemo(SoC& soc, const std::string& command, const std::string& argument) {
        auto* maemo = dynamic_cast<NokiaN8x0Soc*>(&soc);
        auto* n900 = dynamic_cast<NokiaN900Soc*>(&soc);
        if (!maemo && !n900) return {false, "unsupported", "This control requires an N800, N810 or N900."};
        if (command == "maemo-temperature" || command == "maemo-light" ||
            command == "maemo-proximity" || command == "maemo-acceleration") {
            const auto reply = frondSensors::set(soc.GetDeviceType(), command, argument, [&](const auto& value) {
                if (command == "maemo-temperature") maemo->SetTemperature(value.x);
                else if (command == "maemo-light") {
                    if (n900) n900->SetAmbientLight(value.x, value.y);
                    else maemo->SetAmbientLight(value.x, value.y);
                } else if (command == "maemo-proximity") n900->SetProximity(value.x);
                else n900->SetAcceleration(value.x, value.y, value.z);
            });
            return {reply.ok, reply.code, reply.message};
        }
        if (n900 && (command == "maemo-slide" || command == "maemo-camera-open")) {
            const bool slide = command == "maemo-slide";
            if (!argument.empty()) {
                if (argument != "on" && argument != "off") return {false, "argument", "Use on or off."};
                if (slide) n900->SetSlideOpen(argument == "on");
                else n900->SetCameraCover(argument == "on");
            }
            return {true, "switch", (slide ? n900->SlideOpen() : n900->CameraCoverOpen()) ? "on" : "off"};
        }
        if (n900 && command != "maemo-fm") return {false, "unsupported", "This control is unavailable on the N900."};
        if (command == "maemo-usb-host") {
            if (!argument.empty() && !maemo->SetGuestUsbHost(argument))
                return {false, "usb-host", "Disconnect the current USB connection first, or check the drive image."};
            return {true, "usb-host", maemo->GuestUsbHostState()};
        }
        if (command == "maemo-location") {
            if (soc.GetDeviceType() != deviceTypeNokiaN810)
                return {false, "unsupported", "Serial GPS requires an N810."};
            bool valid = true;
            if (argument == "off") maemo->DisableGps();
            else if (argument == "host") valid = maemo->UseHostGps();
            else if (argument == "unavailable") valid = maemo->SetGpsHostFix("");
            else if (argument.rfind("manual ", 0) == 0) valid = maemo->SetGpsPosition(argument.substr(7));
            else if (argument.rfind("fix ", 0) == 0) valid = maemo->SetGpsHostFix(argument.substr(4));
            else if (!argument.empty()) valid = false;
            if (!valid) return {false, "argument", "The serial GPS setting or position is invalid."};
            return {true, maemo->GpsSource(), maemo->GpsSource() + " " + maemo->GpsManual()};
        }
        if (command == "maemo-fm") {
            if (soc.GetDeviceType() != deviceTypeNokiaN800 && !n900)
                return {false, "unsupported", "FM radio requires an N800 or N900."};
            const auto setStation = [&](unsigned hz, const std::string& wave) {
                return n900 ? n900->SetFmStation(hz, wave) : maemo->SetFmStation(hz, wave);
            };
            if (argument == "off") setStation(0, {});
            else if (!argument.empty()) {
                const auto separator = argument.find(' ');
                unsigned hz = 0;
                const auto end = argument.data() + (separator == std::string::npos ? argument.size() : separator);
                const auto read = std::from_chars(argument.data(), end, hz);
                if (separator == std::string::npos || read.ec != std::errc{} || read.ptr != end ||
                    !frondPosix::IsAbsolutePath(argument.substr(separator + 1)) ||
                    !setStation(hz, argument.substr(separator + 1)))
                    return {false, "argument", "Choose a station frequency and a 44.1 kHz, 16-bit stereo WAV."};
            }
            const auto hz = n900 ? n900->FmFrequency() : maemo->FmFrequency();
            return {true, "station", hz ? std::to_string(hz) : "off"};
        }
        const auto get = [&]() -> std::optional<bool> {
            if (command == "maemo-slide" && soc.GetDeviceType() == deviceTypeNokiaN810) return maemo->SlideOpen();
            if (command == "maemo-keyboard-lock" && soc.GetDeviceType() == deviceTypeNokiaN810)
                return maemo->KeyboardLocked();
            if (command == "maemo-camera-open" && soc.GetDeviceType() == deviceTypeNokiaN800)
                return maemo->CameraOpen();
            if (command == "maemo-camera-turn" && soc.GetDeviceType() == deviceTypeNokiaN800)
                return maemo->CameraTurned();
            return std::nullopt;
        };
        if (!get()) return {false, "unsupported", "This switch is unavailable on this model."};
        if (!argument.empty()) {
            if (argument != "on" && argument != "off") return {false, "argument", "Use on or off."};
            const bool on = argument == "on";
            if (command == "maemo-slide") maemo->SetSlideOpen(on);
            else if (command == "maemo-keyboard-lock") maemo->SetKeyboardLocked(on);
            else if (command == "maemo-camera-open") maemo->SetCameraOpen(on);
            else maemo->SetCameraTurned(on);
        }
        return {true, "switch", *get() ? "on" : "off"};
    }

    std::vector<std::string> magicCapInstalledPackages, magicCapCardPackages;

    Reply dispatchMagicCap(MagicCapSoc& board, const std::string& command, const std::string& arg) {
        using Operation = MagicCap::Link::Operation;
        if (command == "magiccap-package") {
            std::vector<uint8_t> card;
            return {true, board.machine.copyCard(0, card) ? "present" : "absent", ""};
        }
        if (command == "magiccap-restore")
            return {false, "unsupported", "Restore using the Magic Cap Storeroom."};
        if (board.GetDeviceType() == deviceTypeMotorolaEnvoy && command == "magiccap-delete")
            return {false, "unsupported", "This operation is unavailable on the Envoy."};
        if (command == "magiccap-connect" || command == "magiccap-disconnect") {
            if (!arg.empty()) return {false, "argument", "This command takes no argument."};
            if (command == "magiccap-disconnect") {
                board.link.detach();
                return {true, "done", "Frond Link disconnected."};
            }
            std::string error;
            if (!board.link.attach(error)) return {false, "serial", error};
            return {true, "done", "Open Frond Link on the device."};
        }
        if (command == "magiccap-sync") {
            if (!arg.empty()) return {false, "argument", "This command takes no argument."};
            frondSync::PimSyncCounts counts;
            std::string error;
            if (!board.link.syncProfile(frondSync::SyncManager::Get().Options(), counts, error))
                return {false, "sync", error};
            return {true, "done", std::to_string(counts.downloaded) + " downloaded, " +
                    std::to_string(counts.uploaded) + " uploaded, " + std::to_string(counts.deleted) +
                    " deleted, " + std::to_string(counts.conflicts) + " conflicts."};
        }
        if (command == "magiccap-eject") {
            if (arg != "1 discard" && arg != "2 discard")
                return {false, "argument", "Export the card first to keep changes to the mounted copy."};
            if (!board.machine.isSleeping())
                return {false, "awake", "Put the device to sleep before ejecting the card."};
            const unsigned slot = arg.front() - '1';
            if (!board.machine.removeCard(slot)) return {false, "card", "That slot is empty."};
            if (slot == 0) {
                board.link.detach();
                magicCapInstalledPackages.clear();
            }
            magicCapCardPackages.clear();
            return {true, "done", "Card ejected."};
        }
        if (command == "magiccap-export-card1" || command == "magiccap-export-card2") {
            if (!frondPosix::IsAbsolutePath(arg))
                return {false, "argument", "An absolute file path is required."};
            std::error_code error;
            if (std::filesystem::exists(arg, error) || error)
                return {false, "file", "Choose a new card image path."};
            const unsigned slot = command.back() - '1';
            std::vector<uint8_t> card;
            if (!board.machine.copyCard(slot, card)) return {false, "card", "That slot is empty."};
            if (!frondSession::writeAtomicFrond(arg, card.data(), card.size()))
                return {false, "file", "The card image could not be exported."};
            return {true, "done", "Card image saved."};
        }
        if (command == "magiccap-helper" || command == "magiccap-stage" || command == "magiccap-backup-card") {
            if (!frondPosix::IsAbsolutePath(arg))
                return {false, "argument", "An absolute file path is required."};
            std::error_code error;
            const auto size = std::filesystem::file_size(arg, error);
            if (error || !size || size > MagicCap::MemoryCard::maxBytes)
                return {false, "file", "The card or package could not be read."};
            std::unique_ptr<uint8_t[]> input;
            size_t length{};
            if (!util::ReadFile(arg, input, length) || length != size)
                return {false, "file", "The card or package could not be read."};
            std::vector<uint8_t> bytes(input.get(), input.get() + length);
            if (command != "magiccap-backup-card") {
                std::vector<uint8_t> card;
                if (!MagicCap::WrapPackage(bytes, card))
                    return {false, "format", "This file is not a supported Magic Cap package."};
                bytes = std::move(card);
            }
            const auto slot = command == "magiccap-helper" ? 0u : 1u;
            if (!board.machine.insertCard(slot, std::make_shared<RamCardBacking>(std::move(bytes)),
                                          MagicCap::MemoryCard::Kind::sram))
                return {false, "card", "The slot is occupied or the SRAM image has an invalid size."};
            magicCapCardPackages.clear();
            if (slot == 0) {
                board.link.detach();
                magicCapInstalledPackages.clear();
            }
            return {true, "done", slot == 0 ? "Connect, then open Frond Link on the device." : "Card inserted."};
        }

        Operation operation;
        if (command == "magiccap-apps" || command == "magiccap-card-apps") operation = Operation::list;
        else if (command == "magiccap-install") operation = Operation::install;
        else if (command == "magiccap-delete") operation = Operation::remove;
        else if (command == "magiccap-backup") operation = Operation::backup;
        else return {false, "command", "Unknown Magic Cap command."};

        unsigned index = 0;
        if (operation == Operation::list) {
            if (!arg.empty()) return {false, "argument", "This command takes no argument."};
            index = command == "magiccap-card-apps" ? 2 : 0;
        } else if (operation == Operation::backup) {
            if (!frondPosix::IsAbsolutePath(arg))
                return {false, "argument", "An absolute file path is required."};
            std::error_code error;
            if (std::filesystem::exists(arg, error) || error)
                return {false, "file", "Choose a new backup image path."};
            std::vector<uint8_t> card;
            if (!board.machine.copyCard(1, card))
                return {false, "card", "Insert a writable SRAM card in slot 2."};
        } else {
            const auto result = std::from_chars(arg.data(), arg.data() + arg.size(), index);
            const bool valid = index >= 1 && index <= 254;
            if (result.ec != std::errc{} || result.ptr != arg.data() + arg.size() || !valid)
                return {false, "argument", "Invalid package index or location."};
        }

        MagicCap::Link::Reply reply;
        std::string error;
        if (operation == Operation::install || operation == Operation::remove) {
            const auto location = operation == Operation::remove ? 0 : 2;
            auto& listed = location == 0 ? magicCapInstalledPackages : magicCapCardPackages;
            if (index > listed.size())
                return {false, "packages", "List the packages and select one first."};
            if (!board.link.request(Operation::list, location, reply, error)) return {false, "link", error};
            if (reply.names != listed) {
                listed.clear();
                return {false, "packages", "The packages changed. List them again."};
            }
        }
        if (!board.link.request(operation, uint8_t(index), reply, error)) return {false, "link", error};
        board.SetFramebufferDirty();
        if (operation == Operation::list) {
            (index == 0 ? magicCapInstalledPackages : magicCapCardPackages) = reply.names;
            constexpr char digits[] = "0123456789abcdef";
            std::string rows;
            for (const auto& name : reply.names) {
                for (const unsigned char byte : name) {
                    rows += digits[byte >> 4];
                    rows += digits[byte & 15];
                }
                rows += '\n';
            }
            return {true, "packages", rows};
        }
        if (operation == Operation::backup) {
            magicCapCardPackages.clear();
            std::vector<uint8_t> card;
            if (!board.machine.copyCard(1, card) || !frondSession::writeAtomicFrond(arg, card.data(), card.size()))
                return {false, "file", "The backup is on the card, but could not be exported."};
            return {true, "done", "Backup saved."};
        }
        magicCapInstalledPackages.clear();
        return {true, "done", operation == Operation::install ? "Package installed." : "Package deleted."};
    }

    std::unique_ptr<frondNative::RunningPalmApplications> runningApps;

    Reply dispatch(commands::Context& ctx, const std::string& command, const std::string& path, const std::string& job) {
        if (command == "reset" || command == "hard-reset") runningApps.reset();
        if (command.rfind("applications-", 0) == 0) {
            if (ctx.soc->GetDeviceType() != deviceTypeTX)
                return {false, "unsupported", "Unavailable on this handheld."};
            if (pendingSave || syncPressBridge ||
                syscallDispatchInProgress(ctx.soc->GetSyscallDispatch()) ||
                frondSync::SyncManager::Get().Status().state == frondSync::SyncStatus::State::syncing)
                return {false, "busy", "The handheld is busy."};
            if (frondNative::guestAsleep(*ctx.soc) &&
                ((command != "applications-launch" && command != "applications-remove" &&
                  command != "applications-install") || !GuestDatabaseOps::Wake(*ctx.soc)))
                return {false, "busy", "The handheld is asleep."};
            if (!runningApps) runningApps = std::make_unique<frondNative::RunningPalmApplications>(*ctx.soc);
            try {
                auto result = frondDevice::applicationCommand(runningApps->api, command, path);
                return {result.ok, std::move(result.code), std::move(result.message)};
            } catch (...) {
                runningApps.reset();
                return {false, "uncertain", "Check the handheld before trying again."};
            }
        }
        if (command.rfind("magiccap-", 0) == 0) {
            auto* board = dynamic_cast<MagicCapSoc*>(ctx.soc);
            return board ? dispatchMagicCap(*board, command, path)
                         : Reply{false, "unsupported", "Frond Link requires a Magic Cap machine."};
        }
        if (command.rfind("maemo-", 0) == 0) return dispatchMaemo(*ctx.soc, command, path);
        if (command == "scan-barcode") {
            if (ctx.soc->GetDeviceType() == deviceTypePsionNetPad) {
                std::string error;
                if (!static_cast<SocRevo&>(*ctx.soc).Machine().scanNetPadBarcode(path, error))
                    return {false, "scanner", error};
                return {true, "done", {}};
            }
            return dispatchSibo(ctx, "sibo-barcode-scan", path);
        }
        if (command.rfind("sibo-", 0) == 0) return dispatchSibo(ctx, command, path);
        if (command.rfind("zaurus-pc-link-", 0) == 0) {
            const auto device = ctx.soc->GetDeviceType();
            if ((!deviceTypeIsZaurusNand5(device) && device != deviceTypeZaurusCollie && device != deviceTypeA300) || !ctx.usb)
                return {false, "unsupported", "PC Link is unavailable on this device."};
            auto result = zaurusPcLink.Command(*ctx.usb, *ctx.soc, command, path);
            return {result.ok, std::move(result.code), std::move(result.message)};
        }
        if (command == "tosa-jacket" || command == "tosa-jacket-state") {
            if (ctx.soc->GetDeviceType() != deviceTypeTosa)
                return {false, "unsupported", "This command requires an SL-6000L."};
            auto& tosa = static_cast<SocPXA&>(*ctx.soc);
            if (command == "tosa-jacket") {
                if (path != "on" && path != "off")
                    return {false, "argument", "Use on or off."};
                tosa.SetTosaJacketAttached(path == "on");
            } else if (!path.empty()) {
                return {false, "argument", "This command takes no argument."};
            }
            return {true, "jacket", tosa.TosaJacketAttached() ? "on" : "off"};
        }
        if (command.rfind("jacket-cf-", 0) == 0)
            return dispatchJacketCf(ctx, command, path, job);
        if (auto* casio = dynamic_cast<Be300Soc*>(ctx.soc); casio) {
            if (command == "cf-modem" || command == "cf-camera" || command == "cf-network") {
                std::string result;
                if (command == "cf-camera" && path == "out" && ctx.camera) ctx.camera->Disarm();
                const bool ok = casio->CardCommand(command,path,result);
                return {ok, ok ? command : "card", result};
            }
            if (command == "cf-card") {
                if (path.empty()) return {true, command, casio->CompactFlashInserted() ? "in" : "out"};
                if (path != "in" && path != "out") return {false, "argument", "Use in or out."};
                return dispatchCompactFlash(ctx, *casio, path == "in" ? "cf-reinsert" : "cf-eject", "", job);
            }
        }
        if (command.rfind("cf-", 0) == 0) {
            if (!ctx.soc->HasCompactFlashSlot())
                return {false, "unsupported", "This device has no CompactFlash slot."};
            return dispatchCompactFlash(ctx, *ctx.soc, command, path, job);
        }
        if (command == "zaurus-install") {
            if (!deviceTypeIsZaurusNand5(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "This command requires a supported Zaurus with NAND."};
            auto& spitz = static_cast<SocPXA&>(*ctx.soc);
            if (ctx.sessionFolder.empty()) return {false, "folder", "Save the machine before queuing an IPK."};
            auto& store = sdCardStore(path.rfind("cf ", 0) == 0 ? 1 : 0);
            auto before = store.snapshot();
            const auto result = frondNative::queueZaurusPackage(spitz, path);
            if (!result.ok) return {false, result.code, result.message};

            std::filesystem::path target = ctx.sessionFolder;
            if (!saveOnLoss.empty()) target = saveOnLoss;
#ifdef __ANDROID__
            else if (ctx.sessionPath.empty()) target /= frondMachine::androidSession;
#endif
            frondNative::MachineSave save;
            if (!frondNative::beginMachineSave(target, spitz, save, ctx.sessionPath, ctx.sessionFolder, false,
                                               path.rfind("cf ", 0) == 0 ? 1 : 0)) {
                store.restore(before);
                return {false, "save", "Could not save the package queue."};
            }
            frondNative::writeMachineSave(save);
            if (!save.published) store.restore(before);
            before.reset();
            if (!frondNative::finishMachineSave(save, spitz))
                return {false, "save", "Could not finish saving the package queue."};
            return {true, result.code, result.message};
        }
        if (command == "psion-case") {
            const auto device = ctx.soc->GetDeviceType();
            if (!deviceTypeIsPsionEpoc5(device) || device == deviceTypeGeofoxOne || device == deviceTypePsionNetPad)
                return {false, "unsupported", "This device has no Psion case switch."};
            auto& psion = static_cast<SocRevo*>(ctx.soc)->Machine();
            if (!path.empty()) {
                if (path != "open" && path != "closed")
                    return {false, "argument", "Use open or closed."};
                psion.setCaseOpen(path == "open");
            }
            return {true, "hardware", psion.caseOpen() ? "open" : "closed"};
        }
        // The rx5915's GPS position, with maemo-location's arguments.
        if (command == "gps-location") {
            auto* s3c = dynamic_cast<SocS3C2442*>(ctx.soc);
            auto* board = s3c ? s3c->Rx5915() : nullptr;
            if (!board) return {false, "unsupported", "This device has no built-in GPS."};
            bool valid = true;
            if (path == "off") board->disableGps();
            else if (path == "host") valid = board->useHostGps();
            else if (path == "unavailable") valid = board->setGpsHostFix("");
            else if (path.rfind("manual ", 0) == 0) valid = board->setGpsPosition(path.substr(7));
            else if (path.rfind("fix ", 0) == 0) valid = board->setGpsHostFix(path.substr(4));
            else if (!path.empty()) valid = false;
            if (!valid) return {false, "argument", "The GPS setting or position is invalid."};
            const std::string source = board->gpsSource();
            return {true, source, source + " " + board->gpsReceiver().manualPosition()};
        }
        // The setting, and with an argument a new one, which the next hard reset takes.
        if (command == "rom-language") {
            auto* s3c = dynamic_cast<SocS3C2442*>(ctx.soc);
            auto* board = s3c ? s3c->Rx5915() : nullptr;
            if (!board) return {false, "unsupported", "This device has one language."};
            if (!path.empty()) {
                std::string why;
                if (path != "original" && path != "english") return {false, "argument", "Use original or english."};
                if (!board->setEnglish(path == "english", why))
                    return {false, "language", "English isn't available for this ROM: " + why};
            }
            return {true, "rom-language", board->english() ? "english" : "original"};
        }
        if (command == "psion-power" || command == "netpad-display") {
            if (ctx.soc->GetDeviceType() != deviceTypePsionNetPad)
                return {false, "unsupported", "This command requires a netPad."};
            if (!path.empty()) return {false, "argument", "This command takes no argument."};
            if (command == "psion-power") {
                ctx.soc->JamKey(keyIdPower, 120);
                return {true, "button", {}};
            }
            const auto& machine = static_cast<const SocRevo*>(ctx.soc)->Machine();
            return {true, "netpad-display", std::string(machine.netPadTransflective() ? "transflective" : "reflective") +
                                                (machine.netPadPortrait() ? " portrait" : " landscape")};
        }
        if (command == "psion-keyboard-state") {
            const auto device = ctx.soc->GetDeviceType();
            if (device != deviceTypePsion5mxPro && device != deviceTypePsionSeries5 &&
                device != deviceTypeOregonOsaris && device != deviceTypeGeofoxOne)
                return {false, "unsupported", "This device has a fixed keyboard layout."};
            if (!path.empty()) return {false, "argument", "This command takes no argument."};
            return {true, "layout", static_cast<const SocRevo*>(ctx.soc)->KeyboardLayout()};
        }
        if (auto* revo = dynamic_cast<SocRevo*>(ctx.soc);
            revo && revo->SerialHostPort() && (command == "install" || command == "launch-app" || command.rfind("psion-", 0) == 0))
            return dispatchPsion(ctx, *revo, command, path, job);
        if (command == "zaurus-usb-host") {
            const bool tosa = ctx.soc->GetDeviceType() == deviceTypeTosa;
            if (!tosa && !deviceTypeIsSpitz5(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "This command requires a Zaurus with USB host."};
            auto& spitz = static_cast<SocPXA&>(*ctx.soc);
            if (!tosa && !path.empty() && path != "off" && ctx.usb && ctx.usb->Host())
                return {false, "usb-host", "Disconnect the USB cable first."};
            if (!path.empty() && !spitz.SetSpitzUsbDrive(path == "off" ? std::string{} : path))
                return {false, "usb-host", "Could not attach the USB drive. Check the disk image and USB connection."};
            return {true, "zaurus-usb-host", spitz.SpitzUsbHostState()};
        }
        if (command == "ipaq-usb-host" || command == "ipaq-usb-print") {
            if (ctx.soc->GetDeviceType() == deviceTypeHpJornada820 && command == "ipaq-usb-host") {
                auto& jornada = static_cast<JornadaSoc&>(*ctx.soc);
                if (!path.empty() && path != "off" && path != "mouse")
                    return {false, "argument", "Choose Mouse or Off."};
                if (!path.empty() && !jornada.SetUsbMouse(path == "mouse"))
                    return {false, command, "Could not change the USB mouse connection."};
                return {true, command, jornada.UsbMouseState()};
            }
            auto* ipaq = dynamic_cast<SocIpaq210*>(ctx.soc);
            if (!ipaq) return {false, "unsupported", "This command requires an HP iPAQ 210."};
            if (command == "ipaq-usb-print") {
                if (!frondPosix::IsAbsolutePath(path))
                    return {false, "argument", "Choose an absolute print output path."};
                RawPrintFile output(path);
                if (!ipaq->UsbDock().FinishPrint(RawPrintFile::Output, &output))
                    return {false, command, output.error.empty() ? "Nothing to save." : output.error};
            } else if (!path.empty() && !ipaq->SetUsbDock(path)) {
                return {false, command, "Could not attach the USB device. Check the disk image and dock connection."};
            }
            return {true, command, ipaq->UsbDockState()};
        }
        if (command == "hp-panel-key") {
            if (ctx.soc->GetDeviceType() != deviceTypeHp360lx)
                return {false, "unsupported", "This command requires an HP 360LX."};
            if (!ctx.replay.Finished()) return {false, "busy", "Wait for the current key press or replay to finish."};
            if (path == "backlight") ctx.replay.LoadKeyPress(hp360lxKey(57));
            else if (path == "contrast-down") ctx.replay.LoadKeyPress(hp360lxKey(49), hp360lxKey(56));
            else if (path == "contrast-up") ctx.replay.LoadKeyPress(hp360lxKey(50), hp360lxKey(56));
            else return {false, "argument", "Choose backlight, contrast-down or contrast-up."};
            ctx.replayStartedAt = commands::replayClockUsec(ctx);
            return {true, "hp-panel-key", path};
        }
        if (const auto reply = trials.command(ctx, command, path)) return {reply->ok, reply->code, reply->text};
        if (command.compare(0, 8, "profile-") == 0) {
            auto* profiler = ctx.soc->GuestProfiler();
            if (!profiler)
                return {false, "unsupported", ctx.soc->GuestToolsStopForGdb()
                    ? "The guest profiler is unavailable with GDB on this machine." : "The guest profiler is unavailable for this machine."};
            const auto reply = profiler->command(command, path);
            return {reply.ok, reply.code, reply.text};
        }
        if (command == "hp-cf-socket") {
            if (ctx.soc->GetDeviceType() != deviceTypeHp360lx)
                return {false, "unsupported", "This command requires an HP 360LX."};
            auto& hp = static_cast<SocHpLx&>(*ctx.soc);
            if (!path.empty() && path != "cf" && path != "pc-card")
                return {false, "argument", "Use cf or pc-card."};
            if (!path.empty() && !hp.SetCfInPcCard(path == "pc-card"))
                return {false, "card", "Eject the current card first."};
            return {true, "hp-cf-socket", hp.CfInPcCard() ? "pc-card" : "cf"};
        }
        if (command == "wavelan-card" || command == "wavelan-card-state") {
            if (ctx.soc->GetDeviceType() != deviceTypePsionNetBook && ctx.soc->GetDeviceType() != deviceTypePsionNetPad)
                return {false, "unsupported", "WaveLAN is unavailable for this machine."};
            auto& machine = static_cast<SocRevo&>(*ctx.soc).Machine();
            if (command == "wavelan-card") {
                if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
                std::string error;
                if (!machine.setWaveLan(path == "on", error)) return {false, "card", error};
            } else if (!path.empty()) {
                return {false, "argument", "This command takes no argument."};
            }
            return {true, "wavelan-card", machine.waveLanAssociated() ? "connected" :
                                         machine.waveLanInserted() ? "inserted" : "off"};
        }
        if (command == "netpad-gsm-card" || command == "netpad-gsm-card-state") {
            if (ctx.soc->GetDeviceType() != deviceTypePsionNetPad)
                return {false, "unsupported", "This command requires a netPad."};
            auto& machine = static_cast<SocRevo&>(*ctx.soc).Machine();
            if (command == "netpad-gsm-card") {
                if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
                if (!machine.netPadGsmSupported())
                    return {false, "unsupported", "GSM/GPRS requires netPad ROM build 247."};
                std::string error;
                if (!machine.setNetPadGsm(path == "on", error)) return {false, "card", error};
            } else if (!path.empty()) {
                return {false, "argument", "This command takes no argument."};
            }
            return {true, "netpad-gsm-card", !machine.netPadGsmSupported() ? "unsupported" :
                                              machine.netPadGsmConnected() ? "connected" :
                                              machine.netPadGsmInserted() ? "inserted" : "off"};
        }
        if (command == "netbook-ethernet" || command == "netbook-ethernet-state") {
            if (ctx.soc->GetDeviceType() != deviceTypePsionNetBook)
                return {false, "unsupported", "This command requires a netBook."};
            auto& machine = static_cast<SocRevo&>(*ctx.soc).Machine();
            if (command == "netbook-ethernet") {
                if (path != "ethernet" && path != "off") return {false, "argument", "Use ethernet or off."};
                std::string error;
                if (!machine.setPcCardEthernet(path == "ethernet", error)) return {false, "card", error};
            } else if (!path.empty()) {
                return {false, "argument", "This command takes no argument."};
            }
            return {true, "netbook-ethernet", machine.pcCardEthernetInserted() ? "ethernet" : "off"};
        }
        const bool series7Modem = command == "series7-modem" || command == "series7-modem-state";
        if (series7Modem || command == "geofox-modem" || command == "geofox-modem-state") {
            const auto device = series7Modem ? deviceTypePsionSeries7 : deviceTypeGeofoxOne;
            const auto* name = series7Modem ? "series7-modem" : "geofox-modem";
            if (ctx.soc->GetDeviceType() != device &&
                !(series7Modem && ctx.soc->GetDeviceType() == deviceTypePsionNetBook))
                return {false, "unsupported", series7Modem ? "This command requires a Series 7 or netBook." :
                                                            "This command requires a Geofox One."};
            auto& machine = static_cast<SocRevo&>(*ctx.soc).Machine();
            if (command == name) {
                if (path != "modem" && path != "off")
                    return {false, "argument", "Use modem or off."};
                std::string error;
                if (!machine.setPcCardModem(path == "modem", error)) return {false, "card", error};
            } else if (!path.empty()) {
                return {false, "argument", "This command takes no argument."};
            }
            return {true, name, machine.pcCardModemState()};
        }
        if (command == "hp-pc-card") {
            if (auto* jornada = dynamic_cast<JornadaSoc*>(ctx.soc); jornada && !jornada->IsCollie()) {
                if (!path.empty() && !jornada->SetPcCard(path))
                    return {false, "card", "Eject the current card first. Use modem, ethernet or off."};
                return {true, "hp-pc-card", jornada->PcCardState()};
            }
            if (ctx.soc->GetDeviceType() != deviceTypeHp360lx)
                return {false, "unsupported", "This command requires an HP 360LX."};
            auto& hp = static_cast<SocHpLx&>(*ctx.soc);
            if (!path.empty() && !hp.SetPcCard(path))
                return {false, "card", "Eject the current card first. Use modem, ethernet or off."};
            return {true, "hp-pc-card", hp.PcCardState()};
        }
        if (command == "zaurus-cf-network") {
            if (!deviceTypeIsZaurus5(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "This command requires a Zaurus SL-C3000."};
            auto& spitz = static_cast<SocPXA&>(*ctx.soc);
            if (!path.empty()) {
                auto mode = SpitzCfNetwork::off;
                if (path == "ethernet") mode = SpitzCfNetwork::ethernet;
                else if (path == "wifi") mode = SpitzCfNetwork::wifi;
                else if (path != "off") return {false, "argument", "Use ethernet, wifi or off."};

                const auto attached = spitz.GetSpitzCfNetwork();
                if (mode != SpitzCfNetwork::off) {
                    if (spitz.CompactFlashInserted())
                        return {false, "busy", "Eject the CF storage card first."};
                    if (attached != SpitzCfNetwork::off && attached != mode)
                        return {false, "busy", "Eject the current CF network card first."};
                    if (attached == SpitzCfNetwork::off) frondNative::settleEject(spitz, true);
                }
                if (!spitz.SetSpitzCfNetwork(mode))
                    return {false, "network", "Could not attach the CF network card."};
                if (mode == SpitzCfNetwork::off && attached != SpitzCfNetwork::off)
                    frondNative::noteEjected(spitz, true);
            }
            return {true, "zaurus-cf-network", spitz.SpitzCfNetworkState()};
        }
        if (command == "ipaq-cf-network") {
            auto* ipaq = dynamic_cast<SocIpaq210*>(ctx.soc);
            if (!ipaq) return {false, "unsupported", "This command requires an HP iPAQ 210."};
            if (!path.empty()) {
                using Network = SocIpaq210::CfNetwork;
                Network mode = Network::off;
                if (path == "ne2000") mode = Network::ne2000;
                else if (path == "ethernet") mode = Network::ethernet;
                else if (path != "off") return {false, "argument", "Use ne2000, ethernet or off."};
                const auto attached = ipaq->GetCfNetwork();
                if (mode != Network::off) {
                    if (ipaq->CompactFlashInserted() || (attached != Network::off && attached != mode))
                        return {false, "busy", "Eject the current CF card first."};
                    if (attached == Network::off) frondNative::settleEject(*ipaq, true);
                }
                if (!ipaq->SetCfNetwork(mode))
                    return {false, "network", "Could not attach the CF network card."};
                if (mode == Network::off && attached != Network::off)
                    frondNative::noteEjected(*ipaq, true);
            }
            return {true, command, ipaq->CfNetworkState()};
        }
        if (command == "clie-cf-network") {
            auto* pxa = dynamic_cast<SocPXA*>(ctx.soc);
            auto* slot = pxa ? pxa->ClieCf() : nullptr;
            if (!slot) return {false, "unsupported", "This command requires a CLIE NX73V or NX80V."};
            if (path == "wifi" && !slot->WifiInserted()) {
                if (slot->StorageInserted()) return {false, "busy", "Eject the CF storage card first."};
                frondNative::settleEject(*pxa, true);
                if (!slot->InsertWifi()) return {false, "network", "Could not insert the Wi-Fi card."};
            } else if (path == "off" && slot->WifiInserted()) {
                slot->EjectWifi();
                frondNative::noteEjected(*pxa, true);
            } else if (!path.empty() && path != "wifi" && path != "off") {
                return {false, "argument", "Use wifi or off."};
            }
            return {true, command, slot->WifiState()};
        }
        if (command == "zaurus-sd-family") {
            if (!deviceTypeIsZaurus5(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "This command requires a Zaurus SL-C3000."};
            auto& spitz = static_cast<SocPXA&>(*ctx.soc);
            if (!path.empty()) {
                if (path != "sd" && path != "mmc") return {false, "argument", "Use sd or mmc."};
                if (!spitz.SetSpitzMmcCard(path == "mmc"))
                    return {false, "busy", "Eject the card before changing the card type."};
            }
            return {true, "card-family", spitz.SpitzMmcCard() ? "mmc" : "sd"};
        }
        // On a Memory Stick device the card store holds a Memory Stick Pro, reached through ms-*.
        // This comes before the argument checks so every sd-* command gets the same answer.
        if (command.rfind("sd-", 0) == 0) {
            if (isNokiaGeosRunner(ctx.soc->GetDeviceType()) && command != "sd-state")
                return {false, "unsupported", "Nokia 9110 MMC is attached when the emulator starts."};
            if (ctx.soc->GetMemoryStick())
                return command == "sd-state" && path.empty() ? Reply{true, "card", "none"}
                                                             : Reply{false, "unsupported", "This device has no SD slot."};
        }
        if (command.rfind("sd2-", 0) == 0 && !ctx.soc->HasSecondSdSlot())
            return {false, "unsupported", "This device has no second SD slot."};
        const bool sdProtection = command == "sd-protection" || command == "sd2-protection";
        const bool sdReadOnly = command == "sd-read-only" || command == "sd2-read-only";
        if (sdProtection || sdReadOnly) {
            if (!deviceProfileSdWriteProtection5(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "Write protection isn't available on this SD slot."};
            const bool second = command.rfind("sd2-", 0) == 0;
            if (!sdCardStore(second ? 1 : 0).initialized()) return {false, "empty", "This session has no card in that slot."};
            auto& slots = frondNative::slotCards();
            bool& protectedSlot = second ? slots.sd2Protected : slots.sdProtected;
            if (sdReadOnly) {
                if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
                if (second ? ctx.soc->Sd2Inserted() : ctx.soc->SdInserted())
                    return {false, "busy", "Eject the card before changing write protection."};
                protectedSlot = path == "on";
                if (second) ctx.soc->SetSd2WriteProtect(protectedSlot);
                else ctx.soc->SetSdWriteProtect(protectedSlot);
            } else if (!path.empty()) return {false, "argument", "This command takes no argument."};
            return {true, "protection", protectedSlot ? "read-only" : "writable"};
        }
        if (command == "nokia-pc-files") {
            if (!path.empty()) return {false, "argument", "This command takes no argument."};
            if (auto* helen = dynamic_cast<HelenSoc*>(ctx.soc))
                return nokiaPcJob(ctx, *helen, job, frondSync::NokiaService::files);
            return {false, "unsupported", "This device has no Nokia PC Suite link."};
        }
        if (command.rfind("pc-files-", 0) == 0) return pcFiles(ctx, command, path, job);
        if (command == "phone-sync" || command == "phone-backup" || command == "phone-backups" || command == "phone-restore") {
            if (path.empty() != (command != "phone-restore"))
                return {false, "argument", command == "phone-restore" ? "Choose a backup." : "This command takes no argument."};
            return phoneJob(ctx, command, path, job);
        }
        const bool msFilesCommand = command == "ms-files" || command == "ms-get" || command == "ms-put" ||
            command == "ms-mkdir" || command == "ms-delete" || command == "ms-rename";
        const bool fileCommand = command == "save" || (command == "install" || command == "install-copy") || (command == "export" || command == "export-db") || command == "sd-insert" || command == "sd-export" || command == "sd2-insert" || command == "sd2-export" || command == "ms-insert" || command == "ms-export" || command == "input-replay";
        if (fileCommand && !frondPosix::IsAbsolutePath(path)) return {false, "argument", "An absolute file path is required."};
        if (!fileCommand && !msFilesCommand && command != "geos-lid" && command != "geos-pccom-share" && command != "geos-pccom-backup" && command != "geos-pccom-restore" && command != "fold" && command != "sd-create" && command != "ms-create" && command != "sd-put-in" && command != "ms-put-in" && command != "sd2-create" && command != "sd2-put-in" && command != "ms-read-only" && command != "launch-app" && command != "delete-db" && command != "db-list" && command != "network-mode" && command != "hardware-lab" && command != "wifi-security" && command != "wifi-fault" && command != "wifi-lab" && command != "keyboard-attach" && command != "keyboard-key" && command != "gamepad" && command != "gamepad-key" && command != "controller-map" && command != "rumble" && command != "app-active" && command != "serial-mode" && command != "usb-mode" && command != "irda-mode" && command != "irprinter" && command != "serialprinter" && command != "wprt-printer" && command != "printer" && command != "bluetooth-mode" && command != "pc-link-mode" && command != "sound-mode" && command != "display" && command != "microphone-mode" && command != "camera-mode" && command != "hold" && command != "phone-power" && command != "phone-sim" && command != "phone-signal" && command != "battery" && command != "rita-flip" && command != "zaurus-lid" && command != "treo-lid" && command != "swivel" && command != "zaurus-battery-door" && command != "ipaq-battery-door" && command != "headphones" && command != "headphones-preference" && command != "zaurus-remote" && command != "zaurus-remote-key" && command != "cradle-button" && command != "voice-key" && command != "cradle" && command != "speed" && command != "sync-profile" && command != "sync-start" && command != "activesync-start" && command != "activesync-answer" && !path.empty()) return {false, "argument", "This command takes no argument."};
        if (command == "install") {
            if (dynamic_cast<RitaSoc*>(ctx.soc)) return phoneJob(ctx, command, path, job);
            if (X51v(ctx.soc)) {
                const auto file = std::filesystem::u8path(path);
                const auto name = file.filename().u8string();
                std::error_code sizeError;
                const auto size = std::filesystem::file_size(file, sizeError);
                if (sizeError || size < 36 || size > (64u << 20) || !frondSync::IsCabFileName(name))
                    return {false, "install", "Choose a valid Windows Mobile CAB file."};
                frondSync::Bytes bytes(size);
                std::ifstream input(file, std::ios::binary);
                if (!input.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) ||
                    input.peek() != std::char_traits<char>::eof())
                    return {false, "read", "Couldn't read the CAB file."};
                auto& sync = frondSync::SyncManager::Get();
                const auto options = sync.Options();
                const auto key = options.machineKey.empty() ? std::string{} : frondSync::MachineDeviceKey(options.machineKey);
                frondSync::SyncLibrary library;
                std::string error;
                if (!library.Open(sync.Root(), error)) return {false, "sync", error};
                const auto assignment = library.FindAssignment(key);
                const auto chosen = options.profile.empty()
                    ? (assignment ? library.FindProfile(assignment->profileId) : std::nullopt)
                    : library.FindProfile(options.profile);
                if (!chosen) return {false, "sync", "Assign a sync profile to this device first."};
                frondSync::ProfileSyncLock lock;
                frondSync::SyncProfile profile;
                if (!lock.Acquire(library.Root(), chosen->id, error) ||
                    !profile.Open(library.ProfilePath(*chosen), error)) return {false, "sync", error};
                frondSync::InstallItem queued;
                if (!profile.QueueInstall(key, name, bytes, queued, error, "cab")) return {false, "install", error};
                return {true, "queued", "CAB queued for ActiveSync."};
            }
            if (auto* device = dynamic_cast<deviceEmulator::Soc*>(ctx.soc)) {
                if (device->PowerSleeping()) return {false, "asleep", "Windows Mobile is asleep."};
                std::string error;
                if (!device->InstallCab(std::filesystem::u8path(path), error)) return {false, "install", error};
                return {true, "installed", "CAB queued on Storage Card."};
            }
        }
        if (command == "install-copy" && !ctx.soc->InstallsToCard())
            return {false, "unsupported", "Install to SD is unavailable for this device."};
        if ((command == "install" || command == "install-copy") && ctx.soc->InstallsToCard()) {
            const auto result = frondNative::installToSdCard(*ctx.soc, ctx.sessionFolder, path, command == "install");
            return {result.ok, result.code, result.message};
        }
        // A board with no guest calls takes none of the commands that need them.
        if (!ctx.soc->GuestServicesSupported()) {
            if (msFilesCommand) return {false, "unsupported", "Browse the Memory Stick in the guest."};
            for (const char* needs : {"guest-ready", "launch-app", "delete-db", "install", "export", "export-db", "db-list",
                                      "guest-orientation"})
                if (command == needs) return {false, "unsupported", "This isn't available on this device yet."};
        }
        if (command == "hard-reset" && !ctx.soc->HardResetSupported())
            return {false, "unsupported", "Hard reset isn't available on this device yet."};
        if (frondNative::insertsCard(command)) frondNative::settleEject(*ctx.soc);
        if (command == "guest-ready") {
            if (!GuestDatabaseOps::Ready(*ctx.soc))
                return {false, "not-ready", "Palm OS has not reached a supported application boundary."};
            return {true, "guest-ready", "Palm OS can accept application commands."};
        }
        if (command == "replay-state")
            return {true, ctx.replay.Paused() ? "paused" : ctx.replay.Finished() ? "finished" : "running",
                    std::to_string(ctx.replay.LastEventMs())};
        if (command == "replay-snapshots") {
            std::string results;
            for (const auto& result : ctx.replay.SnapshotResults()) results += (results.empty() ? "" : ",") + result;
            return {true, "snapshots", results};
        }
        if (command == "input-replay") {
            InputReplay replacement; std::string error;
            if (!replacement.Load(path, ctx.soc, ctx.screenWidth, ctx.screenHeight, error)) return {false, "replay", error};
            ctx.replay = std::move(replacement); ctx.replayStartedAt = commands::replayClockUsec(ctx);
            return {true, "loaded", "Input replay loaded."};
        }
        if (command == "replay-continue") {
            if (!ctx.replay.Paused()) return {false, "not-paused", "The input replay isn't paused."};
            // Picks up at the pause's own time, however long it was held.
            ctx.replayStartedAt = commands::replayClockUsec(ctx) - ctx.replay.Continue() * 1000;
            return {true, "continued", "Input replay continued."};
        }
        if (command == "launch-app") {
            if (path.empty() || path.size() > 31) return {false, "argument", "Enter a Palm application database name (up to 31 bytes)."};
            const auto launched = GuestDatabaseOps::Launch(*ctx.soc, path);
            if (launched == GuestDatabaseOps::LaunchResult::notReady) return notReady(ctx);
            if (launched != GuestDatabaseOps::LaunchResult::launched)
                return {false, "launch", "Could not launch that application. Check its database name and wait for Palm OS to finish starting."};
            return {true, "launched", "Application launched."};
        }
        if (command == "delete-db") {
            if (path.empty() || path.size() > 31) return {false, "argument", "Enter a Palm database name (up to 31 bytes)."};
            const auto deleted = GuestDatabaseOps::Delete(*ctx.soc, path);
            if (!deleted) return notReady(ctx);
            switch (*deleted) {
                case DeleteDbResult::deleted: return {true, "deleted", "Database deleted."};
                case DeleteDbResult::missing: return {false, "missing", "There is no Palm database with that name."};
                case DeleteDbResult::rom: return {false, "rom", "That database is in ROM and can't be deleted."};
                case DeleteDbResult::running: return {false, "running", "That application is running. Switch to another one first."};
                case DeleteDbResult::open: return {false, "open", "That database is open. Close its application first."};
                default: return {false, "delete", "The database could not be deleted."};
            }
        }
        if (command == "device-state") return {true, "device", deviceProfile5(ctx.soc->GetDeviceType())->name};
        if (command == "geos-sync" || command == "geos-pccom-contacts" ||
            command == "geos-pccom-contacts-state" || command == "geos-pccom-contacts-cancel") {
            auto* machine = dynamic_cast<NokiaGeosSoc*>(ctx.soc);
            if (!machine || isNokiaE3g(machine->GetDeviceType()) != (command != "geos-sync"))
                return {false, "unsupported", "This Nokia cannot start this PC Suite export."};
            std::string exported, generation;
            if (command == "geos-pccom-contacts") {
                auto& manager = frondSync::SyncManager::Get();
                const auto key = manager.Options().machineKey;
                frondSync::SyncLibrary library;
                std::string error;
                if (key.empty() || !library.Open(manager.Root(), error))
                    return {false, "profile", "Choose a machine in Sync settings first."};
                const auto device = frondSync::MachineDeviceKey(key);
                const auto assignment = library.FindAssignment(device);
                if (!assignment) return {false, "profile", "Choose a profile in Sync Manager."};
                const auto chosen = library.FindProfile(assignment->profileId);
                frondSync::SyncProfile profile;
                if (!chosen || !profile.Open(library.ProfilePath(*chosen), error) ||
                    profile.GetPimAction(device, frondSync::PimKind::contacts) != frondSync::PimAction::synchronize)
                    return {false, "profile", "Enable Contacts in Sync settings first."};
                if (!machine->BeginContactExport(assignment->generation))
                    return {false, "busy", "The Nokia cable is already in use."};
                return {true, "pending", "Export Contacts by cable on the Nokia."};
            }
            if (command == "geos-pccom-contacts-cancel") {
                machine->CancelContactExport();
                return {false, "cancelled", "Contacts receive cancelled."};
            }
            if (command == "geos-pccom-contacts-state") {
                using State = NokiaGeosSoc::ExportState;
                const auto state = machine->TakeContactExport(exported, generation);
                if (state == State::pending) return {true, "pending", {}};
                if (state == State::failed) return {false, "incomplete", "Contacts export interrupted."};
            }
            auto next = std::chrono::steady_clock::time_point{};
            const auto result = frondNative::syncGeos(*machine, [&] {
                const auto now = std::chrono::steady_clock::now();
                if (now >= next) {
                    next = now + std::chrono::seconds(1);
                    event("file-progress", "");
                    syncChanged(ctx);
                    if (!channel.Flush()) return true;
                }
                return channel.CheckCancel(job) != DesktopChannel::Cancel::none || channel.QuitPending();
            }, std::move(exported), std::move(generation));
            return {result.ok(), result.ok() ? "sync" : frondDevice::ErrorCodeName(result.error.code),
                    result.ok() ? result.value.message : result.error.message};
        }
        if (command == "geos-pccom-state") {
            const auto* machine = dynamic_cast<NokiaGeosSoc*>(ctx.soc);
            if (!machine) return {false, "unsupported", "This device has no Nokia PC Link."};
            return {true, "pc-link", machine->PcComState()};
        }
        if (command == "geos-pccom-restore" || command == "geos-pccom-restore-state" ||
            command == "geos-pccom-restore-cancel") {
            auto* machine = dynamic_cast<NokiaGeosSoc*>(ctx.soc);
            if (!machine) return {false, "unsupported", "This device does not support live Nokia restore."};
            if (command == "geos-pccom-restore") {
                if (!frondPosix::IsAbsolutePath(path) || path.find(char(0)) != std::string::npos)
                    return {false, "argument", "Choose an absolute path for the backup ZIP."};
                const auto error = machine->StartManagedRestore(path);
                if (!error.empty()) return {false, "pc-link", error};
                return {true, "pending", "Start a cable restore in Backup/Restore on the Nokia."};
            }
            if (command == "geos-pccom-restore-cancel") machine->CancelManagedRestore();
            using State = NokiaGeosSoc::RestoreState;
            switch (machine->ManagedRestoreState()) {
                case State::pending: return {true, "pending", {}};
                case State::complete: return {true, "complete", "Nokia restore complete."};
                case State::failed: return {false, "restore", "Nokia restore failed. The earlier state was restored."};
                case State::cancelled: return {false, "cancelled", "Nokia restore cancelled. The earlier state was restored."};
                case State::rollbackFailed: return {false, "rollback", "The earlier state could not be restored. Reopen the last save."};
                case State::none: return {false, "pc-link", "No Nokia restore is in progress."};
            }
        }
        if (command == "geos-pccom-backup" || command == "geos-pccom-backup-state" ||
            command == "geos-pccom-backup-cancel") {
            auto* machine = dynamic_cast<NokiaGeosSoc*>(ctx.soc);
            if (!machine) return {false, "unsupported", "This device has no Nokia PC Link."};
            if (command == "geos-pccom-backup") {
                if (!frondPosix::IsAbsolutePath(path) || path.find(char(0)) != std::string::npos)
                    return {false, "argument", "Choose an absolute path for a new backup file."};
                const auto error = machine->StartManagedBackup(path);
                if (!error.empty()) return {false, "pc-link", error};
                return {true, "pending", "Start a cable backup in Backup/Restore on the Nokia."};
            }
            if (command == "geos-pccom-backup-cancel") machine->CancelManagedBackup();
            using State = NokiaGeosSoc::BackupState;
            switch (machine->ManagedBackupState()) {
                case State::pending: return {true, "pending", {}};
                case State::complete: return {true, "complete", "Nokia backup saved."};
                case State::failed: return {false, "write", "Could not save the Nokia backup ZIP."};
                case State::cancelled: return {false, "cancelled", "Nokia backup cancelled."};
                case State::none: return {false, "pc-link", "No Nokia backup is in progress."};
            }
        }
        if (command == "geos-pccom-share" || command == "geos-pccom-disconnect") {
            auto* machine = dynamic_cast<NokiaGeosSoc*>(ctx.soc);
            if (!machine) return {false, "unsupported", "This device has no Nokia PC Link."};
            if (command == "geos-pccom-disconnect") {
                if (!machine->DetachPcComShare()) return {false, "pc-link", "No Frond file share is connected."};
                return {true, "pc-link", "PC Link disconnected."};
            }
            if (path.empty()) return {false, "argument", "Choose a file to share."};
            const auto error = machine->StagePcComFiles({path}, false, true);
            if (!error.empty()) return {false, "pc-link", error};
            return {true, "pc-link", "File shared. Open File transfer and choose Cable on the Nokia."};
        }
        if (command == "geos-lid") {
            auto* machine = dynamic_cast<NokiaGeosSoc*>(ctx.soc);
            if (!machine) return {false, "unsupported", "This device has no Nokia 9110 lid."};
            if (path == "open") machine->SetLidOpen(true);
            else if (path == "closed") machine->SetLidOpen(false);
            else if (!path.empty()) return {false, "argument", "Use open or closed."};
            return {true, "geos-lid", machine->LidOpen() ? "open" : "closed"};
        }
        if (command == "rita-flip") {
            auto* rita = dynamic_cast<RitaSoc*>(ctx.soc);
            if (!rita) return {false, "unsupported", "This device has no Sony Ericsson flip."};
            if (path == "open") rita->SetFlip(RitaBoard::Flip::open);
            else if (path == "closed") rita->SetFlip(RitaBoard::Flip::closed);
            else if (!path.empty()) return {false, "argument", "Use open or closed."};
            return {true, "rita-flip", rita->Flip() == RitaBoard::Flip::closed ? "closed" : "open"};
        }
        if (command == "fold") {
            // A machine that folds shut, open or closed.
            if (!ctx.soc->Fold()) return {false, "unsupported", "This device doesn't fold."};
            if (path == "open" || path == "closed") {
                ctx.soc->SetFoldOpen(path == "open");
                return {true, "fold", path};
            }
            if (!path.empty()) return {false, "argument", "Use open or closed."};
            return {true, "fold", ctx.soc->Fold()->open ? "open" : "closed"};
        }
        if (command == "zaurus-update-state" || command == "zaurus-update-mode") {
            if (!deviceTypeIsZaurus5(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "This device has no update mode."};
            auto& spitz = *static_cast<SocPXA*>(ctx.soc);
            if (command == "zaurus-update-state")
                return {true, "zaurus-update", spitz.SpitzUpdateModeAvailable() ? "available" : "unavailable"};
            // The next reset starts Sharp's Maintenance Menu, as with OK held at power-on.
            if (!spitz.RequestSpitzUpdateMode())
                return {false, "unsupported", "This NAND has no update mode."};
            ctx.soc->Reset();
            return {true, "done", "Done."};
        }
        if (command == "zaurus-hardware" || command == "zaurus-lid" || command == "zaurus-battery-door") {
            if (!deviceTypeIsZaurus5(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "This device has no Zaurus hardware controls."};
            auto& spitz = *static_cast<SocPXA*>(ctx.soc);
            if (command == "zaurus-lid") {
                if (path != "open" && path != "closed" && path != "folded")
                    return {false, "argument", "Use open, closed or folded."};
                spitz.SetSpitzLid(path == "closed", path == "folded");
            }
            if (command == "zaurus-battery-door") {
                if (path != "locked" && path != "unlocked")
                    return {false, "argument", "Use locked or unlocked."};
                spitz.SetSpitzBatteryDoorLocked(path == "locked");
            }
            const char* lid = spitz.SpitzSwivelled() ? "folded" : spitz.SpitzLidClosed() ? "closed" : "open";
            SpitzPowerState power{};
            spitz.GetSpitzPower(power);
            return {true, "hardware", std::string(lid) + (power.batteryDoorLocked ? " locked" : " unlocked") +
                    (power.chargeLed ? " charging-led" : "") + (power.diskLed ? " disk-led" : "") +
                    " reset=" + std::to_string(spitz.ResetCount())};
        }
        if ((command == "treo-lid" || command == "swivel") && deviceTypeIsClieNx5(ctx.soc->GetDeviceType())) {
            auto& nx = *static_cast<SocPXA*>(ctx.soc);
            if (command == "treo-lid") {
                if (!path.empty() && path != "open" && path != "closed") return {false, "argument", "Use open or closed."};
                if (!path.empty()) nx.SetSpitzLid(path == "closed", nx.SpitzSwivelled());
                return {true, "treo-lid", nx.SpitzLidClosed() ? "closed" : "open"};
            }
            if (!path.empty() && path != "toggle" && path != "keyboard" && path != "tablet")
                return {false, "argument", "Use toggle, keyboard or tablet."};
            if (!path.empty())
                nx.SetSpitzLid(nx.SpitzLidClosed(), path == "toggle" ? !nx.SpitzSwivelled() : path == "tablet");
            return {true, "swivel", nx.SpitzSwivelled() ? "tablet" : "keyboard"};
        }
        if (command == "power-state") {
            return {true, "power", std::string(ctx.soc->PowerSleeping() ? "asleep" : "awake") +
                                       " wakes=" + std::to_string(ctx.soc->PowerWakes())};
        }
        if (command == "ipaq-battery-door") {
            if (ctx.soc->GetDeviceType() != deviceTypeH4350)
                return {false, "unsupported", "This device has no iPAQ battery door control."};
            auto& ipaq = *static_cast<SocPXA*>(ctx.soc);
            if (!path.empty()) {
                if (path != "open" && path != "closed")
                    return {false, "argument", "Use open or closed."};
                ipaq.SetH4350BatteryDoor(path == "open");
            }
            return {true, "battery-door", ipaq.H4350BatteryDoorOpen() ? "open" : "closed"};
        }
        const auto& caps = capabilities(ctx);
        if (command == "serial-mode" || command == "irda-mode") {
            if (auto* geos = dynamic_cast<NokiaGeosSoc*>(ctx.soc)) {
                const auto port = command == "serial-mode" ? DeviceHardware5::serial : DeviceHardware5::infrared;
                const auto result = frond::nokiaGeos::route(geos->GetDeviceType(), port, path, geos->PcComUses(port));
                if (result == frondConnection::Result::Busy)
                    return {false, "busy", "PC Link is using this port."};
                if (result != frondConnection::Result::Ready)
                    return {false, "unsupported", "This connection is unavailable on this port."};
            }
        }
        if (!caps.serial && command == "serial-mode")
            return {false, "unsupported", std::string("The ") + deviceProfile5(ctx.soc->GetDeviceType())->displayName + " has no serial port."};
        const bool palmWifi = deviceProfileHasPalmSdioWifi5(ctx.soc->GetDeviceType());
        if (!caps.network && command == "network-mode" && path != "disabled" &&
            !(path == "wireless" && (palmWifi || ctx.testPalmWifi)))
            return {false, "unsupported", "This device has no emulated network."};
        const bool ritaLinks = deviceProfile5(ctx.soc->GetDeviceType())->board == DeviceBoard5::rita;
        const auto device = ctx.soc->GetDeviceType();
        if (ritaLinks || deviceTypeIsNokiaCommunicator5(device)) {
            using Port = DeviceHardware5;
            if ((command == "serial-mode" && deviceTypeIsLinda5(device) && !frond::symbian::routed(device, Port::serial, path)) ||
                (command == "irda-mode" && !frond::symbian::routed(device, Port::infrared, path)) ||
                (command == "bluetooth-mode" && !frond::symbian::routed(device, Port::bluetooth, path)) ||
                (command == "usb-mode" && !frond::symbian::routed(device, Port::usb, path)))
                return {false, "unsupported", "This connection is unavailable on this phone."};
        }
        if (command == "pc-link-mode" || command == "pc-link-state") {
            if (auto* helen = dynamic_cast<HelenSoc*>(ctx.soc); helen && ctx.usb) {
                bool attached = false;
                if (command == "pc-link-mode") {
                    if (path != "off" && path != "cable" && path != "cable-if-off")
                        return {false, "argument", "Choose off, cable or cable-if-off."};
                    if (path == "off") ctx.usb->Stop();
                    else if (!ctx.usb->Host()) {
                        std::string why;
                        if (!ctx.usb->StartCable(helen, why)) return {false, "pc-link", why};
                        attached = path == "cable-if-off";
                    }
                }
                const auto* host = ctx.usb->Host();
                return {true, attached ? "attached" : "pc-link",
                        !host ? "off" : host->GetPhase() == UsbBusHost::Phase::running ? "connected" : "waiting"};
            }
            auto* rita = dynamic_cast<RitaSoc*>(ctx.soc);
            if (!rita) return {false, "unsupported", "This device has no mRouter PC link."};
            if (command == "pc-link-mode") {
                if (path != "off" && path != "cable" && path != "cable-if-off")
                    return {false, "argument", "Choose off, cable or cable-if-off."};
                const bool attach = path == "cable-if-off" && !rita->PcLink();
                std::string why;
                if (!rita->SetPcLink(path != "off", why)) return {false, "pc-link", why};
                if (attach) return {true, "attached", rita->PcLinkState()};
            }
            return {true, "pc-link", rita->PcLinkState()};
        }
        // Keep the Rita endpoints available for stock beaming tests.
        if(command=="bluetooth-state" || command=="bluetooth-mode") {
            if(!caps.bluetooth && !ritaLinks)
                return {false,"unsupported","This device has no Bluetooth radio."};
            auto* machine=ctx.soc;
            if(command=="bluetooth-mode") {
                if(path!="off" && (!frondPosix::IsAbsolutePath(path) || path.find(char(0))!=std::string::npos))
                    return {false,"argument","Use off or an absolute virtual controller Unix socket path."};
                if(!machine->SetBluetooth(path=="off"?std::string():path,ctx.bluetoothError))
                    return {false,"bluetooth",ctx.bluetoothError};
            }
            return {true,"bluetooth",machine->BluetoothState()};
        }
        if (command == "irda-stats") {
            if (!ctx.infrared || (!caps.infrared && !ritaLinks && !isNokiaGeosRunner(ctx.soc->GetDeviceType())))
                return {false,"unsupported","This device has no infrared endpoint."};
            if (ctx.infrared->PhoneMode() || ctx.infrared->PrinterMode() || ctx.infrared->SyncMode()) return {true,"infrared",ctx.infrared->PhoneStats()};
            auto* port=ctx.infrared->Port();
            const auto state=port?port->Mode():HostUartMode{};
            const auto c=ctx.infrared->GetCounters();
            return {true,"infrared", "rx="+std::to_string(c.received)+" tx="+std::to_string(c.sent)+
                " rx_drop="+std::to_string(ctx.infrared->DroppedReceive())+" tx_drop="+std::to_string(ctx.infrared->DroppedTransmit())+
                " pending="+std::to_string(ctx.infrared->PendingReceive())+" baud="+std::to_string(state.baud)+
                " rx_on="+std::to_string(state.receive)+" tx_on="+std::to_string(state.transmit)+
                " power="+std::to_string(port && port->PowerEnabled())+" sleeping="+std::to_string(port && port->Sleeping())};
        }
        if (command == "irda-state") return {true,"infrared",ctx.infrared ? ctx.infrared->Describe() : "off"};
        if (command == "printer") return {false,"unsupported","This device has no USB printer."};
        // Frond Printer on the serial port (serialprinter) or Printer via PC (wprt-printer): status, save ABSOLUTE_PATH (the held jobs) or clear.
        // The status line is the one the apps read for the other printers.
        if (command == "serialprinter" || command == "wprt-printer") {
            const bool viaPc = command == "wprt-printer";
            auto* printer = viaPc ? ctx.wprtPrinter : ctx.serialPrinter;
            const auto split=path.find(' ');
            const std::string action=path.substr(0,split), argument=split==std::string::npos?"":path.substr(split+1);
            if (action == "save") {
                if (!printer || !printer->HeldBytes())
                    return {false,command,printer ? "Nothing to save." : "The serial printer is off."};
                RawPrintFile output(argument);
                const bool ok=printer->Save(RawPrintFile::Output,&output) == RawPrintJob::State::published;
                return {ok,command,ok ? "Saved." : output.error};
            }
            if (action == "clear") {
                if (!printer) return {false,command,"The serial printer is off."};
                printer->Clear();
            } else if (action != "status" && !action.empty())
                return {false,"argument","Use status, save PATH or clear."};
            return {true,command,printer ? printer->Status() : "off waiting bytes=0 receiving=0 last=none idle=-1"};
        }
        if (command == "irprinter") {
            if (!ctx.infrared || !caps.infrared) return {false,"unsupported","This device has no infrared port."};
            const auto split=path.find(' ');
            std::string result;
            const bool ok=ctx.infrared->PrinterCommand(path.substr(0,split),split==std::string::npos?"":path.substr(split+1),result);
            return {ok,"irprinter",result};
        }
        if (command == "irda-mode") {
            const bool geosInfrared = isNokiaGeosRunner(ctx.soc->GetDeviceType());
            if (!caps.infrared && !ritaLinks && !geosInfrared)
                return {false,"unsupported","This device has no infrared port."};
            if (path == "printer" && (ritaLinks ||
                (geosInfrared && !deviceProfileInfraredPrinter5(*deviceProfile5(ctx.soc->GetDeviceType())))))
                return {false,"unsupported","Infrared printing is unavailable on this phone."};
            if (ctx.infrared && (path == "phone" || path == "printer")) psionIrLink.reset();
            if (ctx.infrared && path == "phone") {
                if (!caps.irPhone) return {false,"unsupported","This device has no infrared phone."};
                const bool ok=(ctx.soc->InfraredHostPort()?ctx.infrared->StartPhone(ctx.soc->InfraredHostPort(),ctx.infraredError):
                    ctx.infrared->StartPhone(static_cast<SocPXA*>(ctx.soc),ctx.infraredError));
                return {ok,"infrared",ok?ctx.infrared->Describe():ctx.infraredError};
            }
            if (ctx.infrared && path == "printer") {
                const bool ok=(ctx.soc->InfraredHostPort()?ctx.infrared->StartPrinter(ctx.soc->InfraredHostPort(),ctx.infraredError,0x3f,geosInfrared):
                    ctx.infrared->StartPrinter(static_cast<SocPXA*>(ctx.soc),ctx.infraredError));
                return {ok,"infrared",ok?ctx.infrared->Describe():ctx.infraredError};
            }
            if (ctx.infrared && path == "sync") {
                if (deviceProfileOs5(*deviceProfile5(ctx.soc->GetDeviceType())) != DeviceOs5::palmOs)
                    return {false,"unsupported","This device has no IR HotSync."};
                const bool ok=(ctx.soc->InfraredHostPort()?ctx.infrared->StartSync(ctx.soc->InfraredHostPort(),ctx.infraredError):
                    ctx.infrared->StartSync(static_cast<SocPXA*>(ctx.soc),ctx.infraredError));
                return {ok,"infrared",ok?ctx.infrared->Describe():ctx.infraredError};
            }
            HostSerial::Config config;
            if (!ctx.infrared || !HostSerial::Parse(path,config) || config.kind==HostSerial::Kind::syncManager) return {false,"argument","Use off, pty, tcp:PORT, unix:PATH, phone, printer or sync."};
            psionIrLink.reset();
            const bool ok=(ctx.soc->InfraredHostPort()?ctx.infrared->Start(ctx.soc->InfraredHostPort(),config,ctx.infraredError):
                ctx.infrared->Start(static_cast<SocPXA*>(ctx.soc),config,ctx.infraredError));
            return {ok,"infrared",ok?ctx.infrared->Describe():ctx.infraredError};
        }
        if (command == "sync-state") return {true, "sync", SyncState()};
        if (command == "sync-profile") {
            // The profile for the next HotSync; empty goes back to the handheld's assigned one.
            auto& manager = frondSync::SyncManager::Get();
            auto options = manager.Options();
            options.profile = path;
            manager.Configure(options);
            return {true, "sync", SyncState()};
        }
        if (command == "activesync-answer") {
            if (path != "set-up" && path != "guest") return {false, "argument", "Use set-up or guest."};
            if (!frondSync::SyncManager::Get().AnswerPartnership(path == "set-up"))
                return {false, "none", "No partnership question is open."};
            return {true, "sync", path == "set-up" ? "Setting up a partnership." : "Connecting as a guest."};
        }
        if (command == "winmo-apps") {
            auto* device = dynamic_cast<SocS3C2442*>(ctx.soc);
            auto* ipaq = dynamic_cast<SocIpaq210*>(ctx.soc);
            auto* x51v = X51v(ctx.soc);
            if ((!device && !ipaq && !x51v) || !ctx.usb)
                return {false, "unsupported", "Installed programs are unavailable for this device."};
            if (applicationListPending || (device && device->ActiveSyncRunning()) ||
                (ipaq && ipaq->ActiveSyncRunning()) || (x51v && x51v->ActiveSyncRunning()))
                return {false, "busy", "An ActiveSync connection is already open."};
            if (ctx.soc->PowerSleeping()) return {false, "asleep", "Windows Mobile is asleep."};
            applicationListCable = !ctx.usb->Host();
            std::string error;
            if (!ctx.usb->StartCable(ctx.soc, error)) return {false, "usb", error};
            applicationListUsbGeneration = ctx.usb->RouteGeneration();
            if (x51v) applicationList = x51v->StartActiveSync(true);
            else applicationList = ipaq ? ipaq->StartActiveSync(true) : device->StartActiveSync(true);
            applicationListPending = true;
            return {true, "pending", {}};
        }
        if (command == "activesync-start") {
            auto* device = dynamic_cast<SocS3C2442*>(ctx.soc);
            auto* ipaq210 = dynamic_cast<SocIpaq210*>(ctx.soc);
            auto* mde = dynamic_cast<deviceEmulator::Soc*>(ctx.soc);
            auto* x51v = X51v(ctx.soc);
            if (!mde && ((!device && !ipaq210 && !x51v) || !ctx.usb))
                return {false, "unsupported", "ActiveSync is unavailable for this device."};
            if ((device && device->ActiveSyncRunning()) ||
                (ipaq210 && ipaq210->ActiveSyncRunning()) || (x51v && x51v->ActiveSyncRunning()) ||
                frondSync::SyncManager::Get().Status().state == frondSync::SyncStatus::State::syncing)
                return {false, "busy", "An ActiveSync is already running."};
            // A trailing "ask": the frontend answers the partnership question; without it the device pairs.
            const bool ask = path == "ask" || (path.size() > 4 && path.compare(path.size() - 4, 4, " ask") == 0);
            const auto transport = ask ? path.substr(0, path.size() == 3 ? 0 : path.size() - 4) : path;
            {
                auto& manager = frondSync::SyncManager::Get();
                auto options = manager.Options();
                options.askPartnership = ask;
                manager.Configure(options);
            }
            if (mde) {
                if (!transport.empty()) return {false, "argument", "Choose the connection in machine settings."};
                if (mde->PowerSleeping()) return {false, "asleep", "Windows Mobile is asleep."};
                std::string error;
                if (!mde->Hardware().reconnectActiveSync(error)) return {false, "sync", error};
                return {true, "sync", "Starting ActiveSync."};
            }
            if (transport == "serial" || ((device || x51v) && transport.empty() && frondSync::ConfiguredActiveSyncUsesSerial())) {
                if ((!device && !x51v) || !ctx.serial || (!x51v && !ctx.serialPort))
                    return {false, "unsupported", "Serial ActiveSync is unavailable."};
                ctx.usb->Stop();
                ctx.serial->Stop();
                if (ctx.modem) ctx.modem->Stop();
                if (ctx.serialPrinter) ctx.serialPrinter->Stop();
                if (ctx.wprtPrinter) ctx.wprtPrinter->Stop();
                ctx.serialError.clear();
                if (!(x51v ? x51v->StartSerialActiveSync() : device->StartSerialActiveSync()))
                    return {false, "serial", "Couldn't attach the serial ActiveSync cable."};
                return {true, "sync", "Starting ActiveSync over serial."};
            }
            if (!transport.empty() && transport != "usb")
                return {false, "argument", device || x51v ? "Use usb or serial." : "Use usb."};
            ctx.usbError.clear();
            if (!ctx.usb->StartCable(ctx.soc, ctx.usbError)) return {false, "usb", ctx.usbError};
            if (x51v) x51v->StartActiveSync();
            else if (ipaq210) ipaq210->StartActiveSync();
            else device->StartActiveSync();
            return {true, "sync", "Starting ActiveSync over USB."};
        }
        if (command == "sync-start") {
            if (ctx.soc->GetDeviceType() == deviceTypeH4350)
                return {false, "unsupported", "Use a SynCE connection for the h4350."};
            if (UsbHostBridge::NetworkLink(ctx.soc)) return {false, "unsupported", "Use activesync-start on Windows Mobile."};
            // Puts the HotSync port on the sync manager (USB where the device has it, else serial)
            // unless one already is, then presses HotSync as the cradle button does.
            using Kind = HostSerial::Kind;
            const bool usbSync = ctx.usb && ctx.usb->GetConfig().kind == Kind::syncManager;
            const bool serialSync = ctx.serial && ctx.serial->GetConfig().kind == Kind::syncManager;
            cancelReplacedSyncPress(ctx);
            if (syncPressBridge) return {false, "busy", "A HotSync is already starting."};
            if (frondSync::SyncManager::Get().Status().state == frondSync::SyncStatus::State::syncing)
                return {false, "busy", "A HotSync is already running."};
            if (path == "network") {
                const auto& profile = *deviceProfile5(ctx.soc->GetDeviceType());
                if (!deviceProfileNetworkHotSync5(profile))
                    return {false, "unsupported", "Network HotSync is unavailable on this device."};
                if (profile.deviceType == deviceTypeTX &&
                    std::string_view(ctx.soc->networkSimulation.GetModeName()) != "wireless")
                    return {false, "network", "Choose Virtual Wi-Fi in Network first."};
                const auto result = dispatch(ctx, "launch-app", "HotSync", job);
                if (!result.ok) return result;
                frondSync::SyncManager::Get().SetNetworkEnabled(true);
                return {true, "network", "Tap Network HotSync on the device."};
            }
            if (!path.empty() && path != "local") return {false, "argument", "Use local or network."};
            // The cable and the HotSync button are on the cradle: out of it there is nothing to sync over.
            if (ctx.soc->CradleSupported() && !ctx.soc->CradleAttached())
                return {false, "cradle", "Put the device in the cradle first (Cradle attached), or use network HotSync."};
            if (path == "local") frondSync::SyncManager::Get().SetNetworkEnabled(false);
            // A replug now would bring the closing sync's device back up, and the press would still be lost.
            if (usbSync && guestClosingSync(ctx)) {
                queueSyncPress(ctx, true);
                return {true, "sync", "Starting a HotSync over USB."};
            }
            // A cable already plugged in and up is not replugged: the press goes in as the cradle button's does.
            if (usbSync && ctx.usb->Host() && ctx.usb->Host()->GetPhase() == UsbBusHost::Phase::running) {
                if (!ctx.soc->PressHotSync())
                    return {false, "unsupported", "This device has no HotSync button, or one is already being pressed."};
                return {true, "sync", "HotSync button pressed."};
            }
            const HostSerial::Config config{Kind::syncManager, 0, {}};
            const bool usbFree = caps.usb && ctx.usb && !UsbHostBridge::NetworkLink(ctx.soc) &&
                                 ctx.usb->GetConfig().kind == Kind::off;
            if (usbSync || (!serialSync && usbFree)) {
                ctx.usbError.clear();
                if (!ctx.usb->Start(ctx.soc, config, ctx.usbError)) return {false, "usb", ctx.usbError};
                // Presses once the device comes up after plugging in the cable for this sync, or after syncPressUsbWait.
                queueSyncPress(ctx, false);
                return {true, "sync", "Starting a HotSync over USB."};
            }
            if (!serialSync) {
                if (!caps.serial || !ctx.serial || ctx.serial->GetConfig().kind != Kind::off || (ctx.modem && ctx.modem->Active()) ||
                    (ctx.serialPrinter && ctx.serialPrinter->Active()) || (ctx.wprtPrinter && ctx.wprtPrinter->Active()))
                    return {false, "busy", "Serial and USB are in use. Set one of them to sync first."};
                ctx.serialError.clear();
                if (!(ctx.serialPort ? ctx.serial->Start(ctx.serialPort, config, ctx.serialError)
                                     : ctx.serial->Start(ctx.serialUart, config, ctx.serialError, ctx.serialRoute)))
                    return {false, "serial", ctx.serialError};
            }
            if (!ctx.soc->PressHotSync())
                return {false, "unsupported", "This device has no HotSync button, or one is already being pressed."};
            return {true, "sync", "HotSync button pressed."};
        }
        if (command == "hotsync") {
            if (ctx.soc->CradleSupported() && !ctx.soc->CradleAttached())
                return {false, "cradle", "Attach the cradle or USB cable first."};
            cancelReplacedSyncPress(ctx);
            if (syncPressBridge) return {false, "busy", "A HotSync is already starting."};
            if (guestClosingSync(ctx)) {
                queueSyncPress(ctx, true);
                return {true, "hotsync", "HotSync button pressed."};
            }
            if (!ctx.soc->PressHotSync())
                return {false, "unsupported", "This device has no HotSync button, or one is already being pressed."};
            return {true, "hotsync", "HotSync button pressed."};
        }
        if (command == "battery-state")
            return {true, "battery", ctx.soc->BatterySupported() ? ctx.soc->Battery().Describe() : "unavailable"};
        if (command == "battery") {
            if (!ctx.soc->BatterySupported()) return {false, "unsupported", "This device's battery can't be set yet."};
            BatteryPower battery;
            if (!BatteryPower::Parse(path, battery))
                return {false, "argument", "Use max, level N or host N (0-100), then charging or battery."};
            ctx.soc->SetBattery(battery);
            return {true, "battery", ctx.soc->Battery().Describe()};
        }
        if (command == "phone-state" || command == "phone-power" ||
            command == "phone-sim" || command == "phone-signal") {
            const auto phone = [&](auto* soc) -> Reply {
                bool ok = true;
                if (command == "phone-power") {
                    if constexpr (std::is_same_v<decltype(soc), RitaSoc*>) ok = false;
                    else ok = (path == "on" || path == "off") && soc->SetPhonePower(path == "on");
                }
                if (command == "phone-sim") ok = (path == "in" || path == "out") && soc->SetPhoneSim(path == "in");
                if (command == "phone-signal") {
                    unsigned signal = 32;
                    const auto parsed = std::from_chars(path.data(), path.data() + path.size(), signal);
                    ok = parsed.ec == std::errc{} && parsed.ptr == path.data() + path.size() && soc->SetPhoneSignal(signal);
                }
                if (!ok) return {false, "phone", "Phone setting unavailable."};
                return {true, "phone", soc->PhoneState()};
            };
            if (auto* rita = dynamic_cast<RitaSoc*>(ctx.soc)) return phone(rita);
            switch (ctx.soc->GetDeviceType()) {
                case deviceTypePalmTreo600: return phone(static_cast<SocTungstenT*>(ctx.soc));
                case deviceTypePalmTreo700p:
                case deviceTypePalmTreo755p:
                case deviceTypePalmCentro:
                case deviceTypePalmTreo680:
                case deviceTypeTreo650: return phone(static_cast<SocPXA*>(ctx.soc));
                default: return {false, "unavailable", "Phone controls are unavailable."};
            }
        }
        if (command == "hold-state")
            return {true, "hold", !ctx.soc->HoldSwitchSupported() ? "unavailable" :
                    ctx.soc->HoldSwitchOn() ? "on" : "off"};
        if (command == "hold") {
            if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
            if (!ctx.soc->SetHoldSwitch(path == "on"))
                return {false, "unsupported", "This device has no supported Hold switch."};
            return {true, "hold", ctx.soc->HoldSwitchOn() ? "on" : "off"};
        }
        if (command == "zaurus-remote-state" || command == "zaurus-remote" || command == "zaurus-remote-key") {
            if (!deviceTypeIsZaurus5(ctx.soc->GetDeviceType()))
                return {true, "zaurus-remote", "unavailable"};
            auto& spitz = *static_cast<SocPXA*>(ctx.soc);
            if (command == "zaurus-remote") {
                if (path != "in" && path != "out") return {false, "argument", "Use in or out."};
                spitz.SetSpitzRemote(path == "in");
            }
            if (command == "zaurus-remote-key") {
                const auto separator = path.find(' ');
                const auto action = separator == std::string::npos ? "" : path.substr(separator + 1);
                constexpr std::string_view keys[] = {"volume-down", "mute", "previous", "volume-up",
                                                     "next", "play", "stop"};
                const auto key = std::find(std::begin(keys), std::end(keys), path.substr(0, separator));
                if (key == std::end(keys) || (action != "down" && action != "up"))
                    return {false, "argument", "Use a CE-RH2 button followed by down or up."};
                if (!spitz.SetSpitzRemoteKey(SpitzRemoteKey(key - std::begin(keys) + 1), action == "down"))
                    return {false, "unsupported", "Plug in the CE-RH2 remote first."};
            }
            return {true, "zaurus-remote", spitz.SpitzRemoteInserted() ? "in" : "out"};
        }
        if (command == "headphones-state")
            return {true, "headphones", !ctx.soc->HeadphonesSupported() ? "unavailable" : ctx.soc->HeadphonesIn() ? "in" : "out"};
        if (command == "headphones" || command == "headphones-preference") {
            if (path != "in" && path != "out") return {false, "argument", "Use in or out."};
            if (command == "headphones-preference" && deviceTypeIsZaurus5(ctx.soc->GetDeviceType()) &&
                static_cast<SocPXA*>(ctx.soc)->SpitzRemoteInserted()) return {true, "headphones", "in"};
            if (!ctx.soc->HeadphonesSupported() || !ctx.soc->SetHeadphones(path == "in"))
                return {false, "unsupported", "This device has no headphone jack that can be set."};
            return {true, "headphones", ctx.soc->HeadphonesIn() ? "in" : "out"};
        }
        if (command == "voice-key") {
            // d holds the voice or record key down, u lets it go; queued like other keys.
            if (path != "d" && path != "u") return {false, "argument", "Use d or u."};
            if (!deviceProfileHasVoiceKey5(ctx.soc->GetDeviceType())) return {false, "unsupported", "This device has no voice key."};
            if (path == "d") ctx.soc->KeyDown(keyIdVoice); else ctx.soc->KeyUp(keyIdVoice);
            return {true, "voice-key", path == "d" ? "down" : "up"};
        }
        if (command == "cradle-button-state")
            return {true, "cradle-button", !ctx.soc->CradleButtonSupported() ? "unavailable" : ctx.soc->CradleButtonDown() ? "down" : "up"};
        if (command == "cradle-button") {
            if (path != "down" && path != "up") return {false, "argument", "Use down or up."};
            if (!ctx.soc->CradleButtonSupported() || !ctx.soc->SetCradleButton(path == "down"))
                return {false, "unsupported", "This device has no cradle button that can be pressed."};
            return {true, "cradle-button", ctx.soc->CradleButtonDown() ? "down" : "up"};
        }
        if (command == "cradle-setting")
            return {true, "cradle", !ctx.soc->CradleSupported() ? "unavailable" : ctx.soc->CradleSetting() ? "attached" : "detached"};
        if (command == "cradle-state")
            return {true, "cradle", !ctx.soc->CradleSupported() ? "unavailable" : ctx.soc->CradleAttached() ? "attached" : "detached"};
        if (command == "cradle") {
            if (path != "attached" && path != "detached") return {false, "argument", "Use attached or detached."};
            if (!ctx.soc->CradleSupported() || !ctx.soc->SetCradle(path == "attached"))
                return {false, "unsupported", "This device has no cradle that can be attached."};
            return {true, "cradle", ctx.soc->CradleAttached() ? "attached" : "detached"};
        }
        if (command == "gamepad-state") return {true, "gamepad", ctx.soc->GamepadState()};
        if (command == "gamepad") {
            if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
            if (!ctx.soc->GamepadSupported()) return {false, "unsupported", "This device takes no game controller."};
            if (!ctx.soc->AttachGamepad(path == "on"))
                return {false, "busy", "The connector is in use (serial, infrared or USB); turn that off first."};
            return {true, "gamepad", ctx.soc->GamepadState()};
        }
        if (command == "gamepad-key") {
            // NAME d|u, NAME one of up down left right a b x y home menu hold; queued like other keys.
            static const char* names[] = {"up", "down", "left", "right", "a", "b", "x", "y", "home", "menu", "hold"};
            const auto space = path.find(' ');
            const std::string name = path.substr(0, space), state = space == std::string::npos ? "" : path.substr(space + 1);
            const auto found = std::find(std::begin(names), std::end(names), name);
            if (found == std::end(names) || (state != "d" && state != "u")) return {false, "argument", "Use a pad button name followed by d or u."};
            if (!ctx.soc->GamepadAttached()) return {false, "detached", "The game controller isn't attached."};
            const auto key = KeyId(keyIdPadUp + (found - std::begin(names)));
            if (state == "d") ctx.soc->KeyDown(key); else ctx.soc->KeyUp(key);
            return {true, "gamepad", "Pad event queued."};
        }
        if (command == "keyboard-state") return {true,"keyboard",ctx.soc->KeyboardAttached()?"attached":"detached"};
        if (command == "keyboard-attach") {
            if (path!="on" && path!="off") return {false,"argument","Use on or off."};
            ctx.soc->AttachKeyboard(path=="on");
            if (ctx.soc->KeyboardAttached()!=(path=="on"))
                return {false,"infrared","Infrared peer owns this UART; turn it off before attaching the keyboard."};
            return {true,"keyboard",ctx.soc->KeyboardAttached()?"attached":"detached"};
        }
        if (command == "keyboard-key") {
            unsigned code; char state,extra;
            if (sscanf(path.c_str(),"%x %c %c",&code,&state,&extra)!=2 || !code || code>=128 || (state!='d' && state!='u'))
                return {false,"argument","Use a hexadecimal scan code followed by d or u."};
            return {ctx.soc->KeyboardKey(code,state=='d'),"keyboard","Keyboard event."};
        }
        if (command == "serial-state") return {true, "serial", SerialState(ctx)};
        if (command == "serial-mode") {
            // What holds the port now, put back if the new one won't start.
            enum class Held { none, serial, modem, printer, wprt } held = Held::none;
            HostSerial::Config heldConfig;
            if (ctx.wprtPrinter && ctx.wprtPrinter->Active()) held = Held::wprt;
            else if (ctx.serialPrinter && ctx.serialPrinter->Active()) held = Held::printer;
            else if (ctx.modem && ctx.modem->Active()) held = Held::modem;
            else if (ctx.serial && ctx.serial->GetConfig().kind != HostSerial::Kind::off) {
                held = Held::serial;
                heldConfig = ctx.serial->GetConfig();
            }
            auto restore = [&](const std::string& why) -> Reply {
                std::string ignored;
                bool back = true;
                if (held == Held::printer) back = ctx.serialPrinter->Start(ctx.serialPort, ignored);
                else if (held == Held::wprt) back = ctx.wprtPrinter->Start(ctx.serialPort, ignored);
                else if (held == Held::modem) back = ctx.modem->Start(ctx.serialPort, ignored);
                else if (held == Held::serial)
                    back = ctx.serialPort ? ctx.serial->Start(ctx.serialPort, heldConfig, ignored)
                                          : ctx.serial->Start(ctx.serialUart, heldConfig, ignored, ctx.serialRoute);
                ctx.serialError = why;
                if (held == Held::none || !back) return {false, "serial", why};
                return {false, "serial", why + (!why.empty() && why.back() == '.' ? " " : ". ") + "The serial port is as it was."};
            };
            if (path == "printer" || path == "plp-printer") {
                auto* printer = path == "printer" ? ctx.serialPrinter : ctx.wprtPrinter;
                if (!printer || !ctx.serial) return {false, "unsupported", "This serial port takes no printer."};
                if (path == "plp-printer" && printer->Active()) return {true, "serial", SerialState(ctx)};
                ctx.serial->Stop();
                if (ctx.modem) ctx.modem->Stop();
                ctx.serialError.clear();
                std::string error;
                if (ctx.serialPrinter) ctx.serialPrinter->Stop();
                if (ctx.wprtPrinter) ctx.wprtPrinter->Stop();
                if (!printer->Start(ctx.serialPort, error)) return restore(error);
                return {true, "serial", SerialState(ctx)};
            }
            if (path == "modem") {
                if (!caps.modem || !ctx.modem || !ctx.serial)
                    return {false, "unsupported", std::string("The ") + deviceProfile5(ctx.soc->GetDeviceType())->displayName + " has no modem."};
                ctx.serial->Stop();
                if (ctx.serialPrinter) ctx.serialPrinter->Stop();
                if (ctx.wprtPrinter) ctx.wprtPrinter->Stop();
                ctx.serialError.clear();
                std::string error;
                if (!ctx.modem->Start(ctx.serialPort, error)) return restore(error);
                return {true, "serial", SerialState(ctx)};
            }
            HostSerial::Config config;
            if (!ctx.serial || !HostSerial::Parse(path, config))
                return {false, "argument", ctx.serialPrinter && ctx.serialPort && caps.modem ? "Use off, pty, tcp:PORT, unix:PATH, sync, modem or printer." : caps.modem ? "Use off, pty, tcp:PORT, unix:PATH, sync or modem." : "Use off, pty, tcp:PORT, unix:PATH or sync."};
            if (deviceTypeIsSibo5(ctx.soc->GetDeviceType()) && config.kind == HostSerial::Kind::syncManager)
                return {false, "unsupported", "Use a serial endpoint with plptools for Remote Link."};
            if ((dynamic_cast<SocS3C2442*>(ctx.soc) || X51v(ctx.soc)) && config.kind == HostSerial::Kind::syncManager)
                return {false, "argument", "Use activesync-start serial."};
            if ((deviceTypeIsCorgi5(ctx.soc->GetDeviceType()) || deviceTypeIsPoodle5(ctx.soc->GetDeviceType())) &&
                config.kind == HostSerial::Kind::syncManager)
                return {false, "argument", "Use a PTY, TCP or Unix endpoint for the Zaurus serial port."};
            if (ctx.soc->GetDeviceType() == deviceTypeH4350 && config.kind == HostSerial::Kind::syncManager)
                return {false, "argument", "Use a PTY, TCP or Unix endpoint for the h4350's serial ActiveSync."};
            if (ctx.modem) ctx.modem->Stop();
            if (ctx.serialPrinter) ctx.serialPrinter->Stop();
            if (ctx.wprtPrinter) ctx.wprtPrinter->Stop();
            if (auto* device = dynamic_cast<SocS3C2442*>(ctx.soc)) device->StopSerialActiveSync();
            if (auto* x51v = X51v(ctx.soc)) x51v->StopSerialActiveSync();
            // A new endpoint detaches the old one first; queued bytes are dropped.
            ctx.serialError.clear();
            std::string error;
            if (!(ctx.serialPort ? ctx.serial->Start(ctx.serialPort, config, error)
                                : ctx.serial->Start(ctx.serialUart, config, error, ctx.serialRoute))) return restore(error);
            return {true, "serial", SerialState(ctx)};
        }
        if (command == "usb-state") return {true, "usb", UsbState(ctx)};
        if (command == "usb-mode") {
            if (auto* collie = dynamic_cast<JornadaSoc*>(ctx.soc); collie && collie->IsCollie() && ctx.usb) {
                ctx.usbError.clear();
                if (path == "off") ctx.usb->Stop();
                else {
                    if (path != "pc-link") return {false, "argument", "Use off or pc-link."};
                    if (const char* error = collie->PcLinkFirmwareError()) return {false, "unsupported", error};
                    if (!ctx.usb->StartZaurusNetworkProbe(jornadaUsbBackend(collie->Machine()), ctx.usbError))
                        return {false, "usb", ctx.usbError};
                }
                return {true, "usb", UsbState(ctx)};
            }
            const bool a300 = ctx.soc->GetDeviceType() == deviceTypeA300;
            if ((deviceTypeIsZaurusNand5(ctx.soc->GetDeviceType()) || a300) && ctx.usb) {
                auto* zaurus = static_cast<SocPXA*>(ctx.soc);
                ctx.usbError.clear();
                bool started = true;
                if (path == "off") ctx.usb->Stop();
                else if (path == "probe" || (!a300 && path == "storage-probe"))
                    started = ctx.usb->StartZaurusProbe(zaurus, path == "storage-probe", ctx.usbError);
                else if (path == "pc-link") started = ctx.usb->StartZaurusNetworkProbe(zaurus, ctx.usbError);
                else return {false, "argument", a300 ? "Use off, probe or pc-link."
                                                     : "Use off, probe, storage-probe or pc-link."};
                if (!started) return {false, "usb", ctx.usbError};
                return {true, "usb", UsbState(ctx)};
            }
            if (!caps.usb) return {false,"unsupported","USB is not supported on this device."};
            const auto maemoUsb = [&](auto* nokia) -> Reply {
                if (!ctx.usb || (path != "on" && path != "off"))
                    return {false, "argument", "Use on or off."};
                ctx.usbError.clear();
                if (path == "off") ctx.usb->Stop();
                else if (!nokia->AttachUsbStorage(*ctx.usb, ctx.usbError)) return {false, "usb", ctx.usbError};
                return {true, "usb", UsbState(ctx)};
            };
            if (auto* nokia = dynamic_cast<NokiaN900Soc*>(ctx.soc)) return maemoUsb(nokia);
            if (auto* nokia = dynamic_cast<NokiaN8x0Soc*>(ctx.soc)) return maemoUsb(nokia);
            if (auto* nokia = dynamic_cast<Nokia770Soc*>(ctx.soc)) return maemoUsb(nokia);
            if (auto* jornada = dynamic_cast<JornadaSoc*>(ctx.soc); jornada && !jornada->IsCollie()) {
                HostSerial::Config config;
                if (!ctx.usb || !HostSerial::Parse(path, config) || config.kind == HostSerial::Kind::syncManager)
                    return {false, "argument", "Use off, pty, tcp:PORT or unix:PATH."};
                ctx.usbError.clear();
                if (!ctx.usb->Start(jornadaUsbBackend(jornada->Machine()), config, ctx.usbError))
                    return {false, "usb", ctx.usbError};
                return {true, "usb", UsbState(ctx)};
            }
            HostSerial::Config config;
            const bool network = UsbHostBridge::NetworkLink(ctx.soc);
            const bool serialUsb = ctx.soc->GetDeviceType() == deviceTypeIpaq210 || X51v(ctx.soc);
            const bool valid = path == "on" ? network : HostSerial::Parse(path, config);
            if (!ctx.usb || !valid || (network && !serialUsb && config.kind != HostSerial::Kind::off) ||
                (network && config.kind == HostSerial::Kind::syncManager)) {
                return {false, "argument", serialUsb ? "Use on, off, pty, tcp:PORT or unix:PATH."
                    : network ? "Use on or off." : "Use off, pty, tcp:PORT, unix:PATH or sync."};
            }
            // A new endpoint unplugs the cable first; queued bytes are dropped.
            ctx.usbError.clear();
            const bool started = path == "on" ? ctx.usb->StartCable(ctx.soc, ctx.usbError)
                                              : ctx.usb->Start(ctx.soc, config, ctx.usbError);
            cancelReplacedSyncPress(ctx);
            if (!started) return {false, "usb", ctx.usbError};
            return {true, "usb", UsbState(ctx)};
        }
        if (command == "network-state" || command == "network-mode") {
            if (auto* geos = dynamic_cast<NokiaGeosSoc*>(ctx.soc)) {
                if (command == "network-mode") {
                    if (path == "disabled") geos->DisableCircuitData();
                    else if (path != "internet") return {false, "argument", "Unknown network mode."};
                    else if (!geos->EnableCircuitData())
                        return {false, "network", "Could not start the Nokia dial-up network."};
                }
                return {true, "network", geos->CircuitDataEnabled() ? "internet" : "disabled"};
            }
        }
        if (command == "wifi-lab") {
            if (!supportsWifiSecurity(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "Wi-Fi unavailable on this machine."};
            if (!frondNet::WifiLab::Current().Set(path))
                return {false, "argument", "Invalid Wi-Fi test condition."};
            return {true, "wifi-lab", path};
        }
        if (command == "wifi-fault") {
            const auto result = wifiFault(*ctx.soc, path);
            if (result == WifiTestResult::argument) return {false, "argument", "Unknown Wi-Fi test."};
            if (result == WifiTestResult::unavailable) return {false, "unsupported", "Wi-Fi test unavailable."};
            return {true, "wifi-fault", path};
        }
        if (command == "wifi-security" || command == "wifi-security-state") {
            if (!supportsWifiSecurity(ctx.soc->GetDeviceType()))
                return {false, "unsupported", "Wi-Fi security unavailable on this machine."};
            if (command == "wifi-security" && !setWifiSecurity(*ctx.soc, path))
                return {false, "argument", "Unknown Wi-Fi security mode."};
            return {true, "wifi-security", frondNet::WifiLab::Current().mode};
        }
        if (command == "hardware-lab") {
            if (!frondLab::SetBoard(*ctx.soc, ctx.serialUart && !ctx.serialPort, path))
                return {false, "argument", "Invalid or unavailable hardware test."};
            return {true, "hardware-lab", path};
        }
        if (command == "network-state") return {true, "network", ctx.soc->networkSimulation.GetModeName()};
        if (command == "network-mode") {
            if (!ctx.soc->networkSimulation.SetMode(path)) return {false, "argument", "Unknown network mode."};
            if (ctx.soc->wirelessDevice) ctx.soc->wirelessDevice->Poll();
            return {true, "network", ctx.soc->networkSimulation.GetModeName()};
        }
        if (command.rfind("ms-",0)==0) {
            auto* ms = ctx.soc->GetMemoryStick();
            if(!ms)return {false,"unsupported","This device has no Memory Stick slot."};
            if (msFilesCommand) {
                const GuestFiles::Cancel cancel = [this, job] { return cancelFiles(job); };
                GuestFiles::CheckCancel(cancel);
                if (!msCtrlrInserted(ms)) return {false, "empty", "Insert the Memory Stick before opening its files."};
                const bool writing = command == "ms-put" || command == "ms-mkdir" || command == "ms-delete" || command == "ms-rename";
                if (writing && msCtrlrReadOnly(ms)) return {false, "protected", "The Memory Stick is write protected."};
                std::string cardPath = path, other;
                if (command == "ms-get" || command == "ms-put" || command == "ms-rename") {
                    const auto split = path.find('\n');
                    if (split == std::string::npos || path.find('\n', split + 1) != std::string::npos)
                        return {false, "argument", "Two hexadecimal paths are required."};
                    cardPath.clear();
                    if (!decode(path.substr(0, split), other) || !decode(path.substr(split + 1), cardPath))
                        return {false, "argument", "Invalid file paths."};
                    if (command == "ms-rename") std::swap(cardPath, other);
                }
                GuestFiles::Path(cardPath, command == "ms-files");
                if (command == "ms-rename") GuestFiles::Name(other);
                if ((command == "ms-get" || command == "ms-put") && !frondPosix::IsAbsolutePath(other))
                    return {false, "argument", "An absolute host file path is required."};
                std::vector<uint8_t> contents;
                if (command == "ms-put") {
                    std::ifstream input(other, std::ios::binary | std::ios::ate);
                    const auto size = input ? input.tellg() : std::streampos(-1);
                    if (size < 0 || uint64_t(size) > GuestFiles::maxFileBytes)
                        return {false, "size", "Choose a readable host file up to 8 MB."};
                    contents.resize(size_t(size)); input.seekg(0);
                    if ((!contents.empty() && !input.read(reinterpret_cast<char*>(contents.data()), contents.size())) || input.peek() != std::char_traits<char>::eof())
                        return {false, "read", "Could not read the complete host file."};
                }
                if (!GuestDatabaseOps::Wake(*ctx.soc) || !GuestDatabaseOps::Ready(*ctx.soc)) return notReady(ctx);
                if (command == "ms-files") {
                    const auto listing = GuestFiles::List(*ctx.soc, cardPath, cancel);
                    std::string text = "space\t" + std::to_string(listing.used) + "\t" + std::to_string(listing.total) + "\n";
                    for (const auto& entry : listing.entries)
                        text += std::string(entry.directory ? "d\t" : "f\t") + std::to_string(entry.size) + "\t" + encode(entry.name) + "\n";
                    return {true, "files", text};
                }
                if (command == "ms-get") {
                    contents = GuestFiles::Get(*ctx.soc, cardPath, cancel);
                    writeAtomic(other, contents.data(), contents.size(), cancel);
                    return {true, "exported", "Card file exported."};
                }
                if (command == "ms-put") GuestFiles::Put(*ctx.soc, cardPath, contents, cancel);
                else if (command == "ms-mkdir") GuestFiles::Mkdir(*ctx.soc, cardPath, cancel);
                else if (command == "ms-delete") GuestFiles::Delete(*ctx.soc, cardPath, cancel);
                else if (command == "ms-rename") GuestFiles::Rename(*ctx.soc, cardPath, other, cancel);
                return {true, "changed", "Memory Stick updated."};
            }
            if(command=="ms-state")return {true,"card",!msCtrlrPresent(ms)?"none":msCtrlrInserted(ms)?"inserted":"ejected"};
            // "none", "classic MB" or "pro MiB".
            if(command=="ms-type")
                return {true,"type",!msCtrlrPresent(ms)?"none":(msCtrlrPro(ms)?"pro ":"classic ")+std::to_string(msCtrlrMegabytes(ms))};
            if(command=="ms-protection")return {true,"protection",msCtrlrReadOnly(ms)?"read-only":"writable"};
            if(command=="ms-create"||command=="ms-insert") {
                if(msCtrlrInserted(ms))return {false,"busy","Eject the current Memory Stick before replacing it."};
                std::vector<uint8_t> image;
                const auto device=ctx.soc->GetDeviceType();
                // Memory Stick Pro: 256, 512, 1024 or 1886 MiB, or a raw image of one of those sizes.
                if(command=="ms-create"&&frondMsPro::validCardMib(path.size()<=4&&!path.empty()&&path.find_first_not_of("0123456789")==std::string::npos?unsigned(std::stoul(path)):0u)){
                    const auto result=frondNative::createMsProCard(ms,ctx.sessionFolder,device,unsigned(std::stoul(path)),sdProgress(job));
                    if(!result.ok)return {false,result.code,result.message};
                    return {true,"inserted","Memory Stick inserted."};
                }
                if(command=="ms-insert"){
                    struct stat st{};
                    if(::stat(path.c_str(),&st)==0&&S_ISREG(st.st_mode)&&frondMsPro::mibOfBytes(uint64_t(st.st_size))){
                        const auto result=frondNative::loadMsProImage(ms,ctx.sessionFolder,device,path,sdProgress(job));
                        if(!result.ok)return {false,result.code,result.message};
                        return {true,"inserted","Memory Stick inserted."};
                    }
                }
                if(command=="ms-create") {
                    // Sizes in MB: 4, 8, 16, 32, 64 or 128, as the device's profile allows.
                    const bool digits=!path.empty()&&path.size()<=3&&path.find_first_not_of("0123456789")==std::string::npos;
                    const auto megabytes=digits?std::stoul(path):0ul;
                    const auto* geometry=frondMsGeometry::byMegabytes(megabytes);
                    if(!geometry||!deviceProfileMsSizeValid5(device,megabytes))
                        return {false,"size","Choose a classic Memory Stick from 4 to 128 MB."};
                    image = ritaLinks ? frondMs::formatted(*geometry) : frondMs::blank(*geometry);
                }else {
                    // The header names the geometry, so the size check comes before reading the image.
                    std::ifstream input(path,std::ios::binary|std::ios::ate);
                    const auto size=input?input.tellg():std::streampos(-1);
                    uint8_t header[frondMs::headerBytes];
                    const frondMsGeometry::Geometry* geometry=nullptr;
                    frondSdFile::Info info;
                    if(size>=std::streamoff(frondMs::headerBytes)){input.seekg(0);
                        if(input.read(reinterpret_cast<char*>(header),sizeof(header)))
                            geometry=frondMs::get32(header+8)==2?frondMs::v2Geometry(header,&info):frondMs::headerGeometry(header);}
                    const uint64_t expected=!geometry?0:frondMs::get32(header+8)==2?info.fileBytes():frondMs::fileBytes(*geometry);
                    if(!geometry||uint64_t(size)!=expected||!deviceProfileMsSizeValid5(device,geometry->megabytes))
                        return {false,"size","Use a Frond classic Memory Stick image from 4 to 128 MB."};
                    input.close();
                    if(!frondMs::readPhysical(path,image))return {false,"image","Use a valid Frond classic Memory Stick image."};
                }
                const bool wasPro=msCtrlrPro(ms);
                if(!msCtrlrAttach(ms,image))return {false,"image","Could not attach the Memory Stick image."};
                // A Pro stick it replaced leaves the card store.
                if(wasPro)frondNative::detachMsPro(nullptr);
                frondNative::msOpened({},0);
                return {true,"inserted","Memory Stick inserted."};
            }
            // Take-out leaves the ejected stick settled in the folder's card file for the frontend to
            // move; put-in inserts the one the frontend moved there. Put-in takes "IDENTITY [protected]".
            if(command=="ms-take-out"){
                frondNative::CardIdentity identity{};bool protect=false;
                const auto result=frondNative::takeOutMs(ctx.sessionFolder,ms,identity,protect);
                if(!result.ok)return {false,result.code,result.message};
                return {true,"taken-out",frondNative::takenOutReply(identity,protect)};
            }
            if(command=="ms-put-in"){
                frondNative::CardIdentity identity{};bool protect=false;
                if(!frondNative::parsePutIn(path,identity,protect))return {false,"argument","Use the card's 64-digit identity, then protected or writable."};
                const auto result=frondNative::putInMs(ctx.sessionFolder,ms,ctx.soc->GetDeviceType(),identity,protect);
                if(!result.ok)return {false,result.code,result.message};
                return {true,"inserted","Memory Stick inserted."};
            }
            if(command=="ms-eject"||command=="ms-reinsert") {
                if(!msCtrlrInsert(ms,command=="ms-reinsert"))return {false,"empty","No Memory Stick is available in that state."};
                if(command=="ms-eject")frondNative::noteEjected(*ctx.soc);
                return {true,command=="ms-eject"?"ejected":"inserted",command=="ms-eject"?"Memory Stick ejected. Its contents remain in this session.":"Memory Stick inserted."};
            }
            if(command=="ms-read-only") {
                if(path!="on"&&path!="off")return {false,"argument","Use on or off."};
                if(!msCtrlrProtect(ms,path=="on"))return {false,"busy","Eject the Memory Stick before changing write protection."};
                return {true,"protection",msCtrlrReadOnly(ms)?"read-only":"writable"};
            }
            if(command=="ms-export") {
                if(msCtrlrInserted(ms))return {false,"busy","Eject the Memory Stick before exporting its image."};
                // A Pro stick exports as a raw image of its sectors, like an SD card.
                if(msCtrlrPro(ms)){
                    const auto result=frondNative::exportSd(path,sdProgress(job));
                    if(!result.ok)return {false,result.code,result.message};
                    return {true,"exported","Memory Stick image exported."};
                }
                // A classic stick exports as a v2 .frondms, which Cards imports.
                std::vector<uint8_t> image;
                if(!msCtrlrExport(ms,image))return {false,"empty","This session has no Memory Stick."};
                const frondCardTool::Progress none;
                frondCardTool::Run run{none};
                const auto result=frondCardTool::writeMs(path,image,run);
                if(!result.ok)return {false,result.code,result.message};
                return {true,"exported","Memory Stick image exported."};
            }
            return {false,"command","Unknown Memory Stick command."};
        }
        if (command.rfind("sd-", 0) == 0) {
            auto* pxa = dynamic_cast<SocPXA*>(ctx.soc);
            const bool wifiInserted = pxa && pxa->PalmWifiInserted();
            if (command == "sd-wifi-insert") {
                if (!pxa || (!palmWifi && !ctx.testPalmWifi) || !pxa->SupportsPalmWifi())
                    return {false, "unsupported", "This device has no Palm Wi-Fi Card."};
                if (ctx.soc->SdInserted() || wifiInserted || !pxa->InsertPalmWifi())
                    return {false, "busy", "Eject the current SD card first."};
                return {true, "inserted", "Palm Wi-Fi Card inserted."};
            }
            if (command == "sd-wifi-eject" || (wifiInserted && command == "sd-eject")) {
                if (!wifiInserted) return {false, "empty", "No Palm Wi-Fi Card is inserted."};
                pxa->EjectPalmWifi();
                return {true, "ejected", "Palm Wi-Fi Card ejected."};
            }
            if (wifiInserted && command == "sd-state")
                return {true, "card", sdCardInitialized() ? "inserted wifi ejected" : "inserted wifi"};
            if (wifiInserted) return {false, "busy", "Eject the Palm Wi-Fi Card first."};
        }
        if (command == "sd-state") return {true, "card", !sdCardInitialized() ? "none" : ctx.soc->SdInserted() ? "inserted" : "ejected"};
        const auto cardDevice = ctx.soc->GetDeviceType();
        const bool ataCard = deviceTypeIsPsionThera5(cardDevice);
        const auto* cardProfile = deviceProfile5(cardDevice);
        const bool mmc = cardProfile && deviceProfileStorageSlot5(*cardProfile) == DeviceStorageSlot5::mmc;
        const std::string cardName = ataCard ? "PC Card" : mmc ? "MMC" : "SD card";
        if (ataCard &&
            (command == "sd-create" || command == "sd-insert" || command == "sd-reinsert" || command == "sd-put-in")) {
            const auto& machine = static_cast<SocRevo&>(*ctx.soc).Machine();
            if (machine.pcCardModemInserted()) return {false, "busy", "Eject the PC Card modem first."};
            if (machine.pcCardEthernetInserted()) return {false, "busy", "Eject the PC Card Ethernet card first."};
            if (machine.waveLanInserted()) return {false, "busy", "Eject the WaveLAN card first."};
        }
        if (command == "sd-create" || command == "sd-insert") {
            if (ctx.soc->SdInserted()) return {false, "busy", "Eject the current card before replacing it."};
            const auto device = ctx.soc->GetDeviceType();
            const auto progress = sdProgress(job);
            frondNative::SdResult result;
            if (command == "sd-create") {
                if (path.empty() || path.size() > 5 || path.find_first_not_of("0123456789") != std::string::npos)
                    return {false, "size", frondNative::sdCreateSizes(device)};
                result = frondNative::createSdCard(ctx.sessionFolder, device, unsigned(std::stoul(path)), progress);
            } else {
                struct stat st{};
                if (::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
                    ((!frondSd::validSize(uint64_t(st.st_size)) && !mmc && !ataCard) ||
                     !frondNative::sdImageFits(device, uint64_t(st.st_size))))
                    return {false, "size", frondNative::sdImageSizes(device)};
                result = frondNative::loadSdImage(ctx.sessionFolder, device, path, progress);
            }
            if (!result.ok) return {false, result.code, result.message};
            frondNative::slotCards().sdProtected = false;
            ctx.soc->SetSdWriteProtect(false);
            ctx.soc->SdInsert();
            if ((mmc || ataCard) && !ctx.soc->SdInserted())
                return {false, "card", "Could not insert the " + cardName + "."};
            return {true, "inserted", cardName + " inserted."};
        }
        if (command == "sd-take-out") {
            if (!sdCardInitialized()) return {false, "empty", "This session has no card."};
            if (ctx.soc->SdInserted()) return {false, "busy", "Eject the card before taking it out."};
            frondNative::CardIdentity identity{};
            const bool protect = frondNative::slotCards().sdProtected;
            const auto result = frondNative::takeOutFileCard(ctx.sessionFolder, frondMachine::kindSd, protect, identity);
            if (!result.ok) return {false, result.code, result.message};
            frondNative::slotCards().sdProtected = false;
            ctx.soc->SetSdWriteProtect(false);
            return {true, "taken-out", frondNative::takenOutReply(identity, protect)};
        }
        if (command == "sd-put-in") {
            frondNative::CardIdentity identity{};
            bool protect = false;
            bool ejected = false;
            if (!frondNative::parseSdPutIn(cardDevice, path, identity, protect, ejected))
                return {false, "argument", "Use the card's 64-digit identity, then protected or writable."};
            const auto result = frondNative::putInSd(ctx.sessionFolder, ctx.soc->GetDeviceType(), identity, protect);
            if (!result.ok) return {false, result.code, result.message};
            ctx.soc->SetSdWriteProtect(protect);
            if (ejected) return {true, "ejected", "SD card is ready to reinsert."};
            ctx.soc->SdInsert();
            return {true, "inserted", cardName + " inserted."};
        }
        if (command == "sd-eject") {
            if (!sdCardInitialized() || !ctx.soc->SdInserted()) return {false, "empty", "No card is inserted."};
            ctx.soc->SdEject();
            frondNative::noteEjected(*ctx.soc);
            return {true, "ejected", cardName + " ejected. Its contents remain in this session."};
        }
        if (command == "sd-reinsert") {
            if (!sdCardInitialized()) return {false, "empty", "This session has no card."};
            ctx.soc->SdInsert();
            return {true, "inserted", cardName + " inserted."};
        }
        if (command == "sd-export") {
            if (!sdCardInitialized()) return {false, "empty", "This session has no card."};
            if (ctx.soc->SdInserted()) return {false, "busy", "Eject the card before exporting its image."};
            const auto result = frondNative::exportSd(path, sdProgress(job));
            if (!result.ok) return {false, result.code, result.message};
            return {true, "exported", ataCard ? "PC Card image exported." : mmc ? "MMC image exported." : "SD image exported."};
        }
        if (command.rfind("sd2-", 0) == 0) return dispatchSecondSd(ctx, command, path, job);
        if (command == "save") {
            if (!frondNative::saveMachine(path, *ctx.soc, ctx.sessionPath, ctx.sessionFolder)) return {false, "save", "Could not save device state."};
            return {true, "saved", "Session saved."};
        }
        if (command == "install") {
            std::unique_ptr<uint8_t[]> data; size_t size;
            if (!util::ReadFile(path, data, size)) return {false, "read", "Could not read the application database."};
            const auto result = GuestDatabaseOps::InstallLater(*ctx.soc, size, data.get(), timestampUsec());
            switch (result) {
                case DB_INSTALL_RESULT_OK: return {true, "installed", "Application installed."};
                case DB_INSTALL_RESULT_NEEDS_RESET: return {true, "needs-reset", "Installed. Reset the Palm to finish installation."};
                case DB_INSTALL_RESULT_ERR_CORRUPT: return {false, "corrupt", "The Palm database is corrupt."};
                case DB_INSTALL_RESULT_ERR_OOM: return {false, "memory", "The Palm does not have enough memory."};
                case DB_INSTALL_RESULT_ERR_RUNNING: return {false, "running", "Leave this application on the Palm before replacing it."};
                case DB_INSTALL_RESULT_ERR_IS_OPEN: return {false, "open", "Close this application on the Palm before replacing it."};
                case DB_INSTALL_RESULT_ERR_COULD_NOT_OVERWRITE: return {false, "overwrite", "The existing database could not be replaced."};
                case DB_INSTALL_RESULT_ERR_NOT_SUPPORTED: return {false, "unsupported", "Installation is not supported by this firmware."};
                case DB_INSTALL_RESULT_ERR_NOT_CURRENTLY_POSSIBLE:
                    if (frondNative::guestAsleep(*ctx.soc)) return notReady(ctx);
                    return {false, "not-ready", "Wait for Palm OS to finish starting, then try again."};
                default: return {false, "install", "Application installation failed."};
            }
        }
        if (command == "export" || command == "export-db") {
            std::string destination=path, database;
            if(command=="export-db"){
                const auto split=path.find('\n');
                if(split==std::string::npos || split==0 || split+1==path.size() ||
                   path.size()-split-1>31 || path.find('\n',split+1)!=std::string::npos)
                    return {false,"argument","Choose an absolute ZIP path and one Palm database name."};
                destination=path.substr(0,split);database=path.substr(split+1);
            }
            std::vector<uint8_t> archive;
            if (!GuestDatabaseOps::Export(*ctx.soc, database, archive)) return notReady(ctx);
            writeAtomic(destination, archive.data(), archive.size());
            return {true, "exported", database.empty()?"RAM databases exported.":"Database exported."};
        }
        if (command == "db-list") {
            // One line per RAM database: type, creator and attributes in hex, then the hex name.
            if (!path.empty() && path != "wake") return {false, "argument", "db-list takes only wake."};
            DbMetadataList list;
            if (!GuestDatabaseOps::List(*ctx.soc, list, path == "wake")) return notReady(ctx);
            std::string text;
            for (const auto& db : list) {
                char fields[32];
                std::snprintf(fields, sizeof(fields), "%08x %08x %04x ", unsigned(db.type), unsigned(db.creator),
                              unsigned(db.attr & 0xffff));
                text += fields + encode(db.name) + "\n";
            }
            std::cout << "db-list: " << list.size() << " RAM databases" << std::endl;
            return {true, "databases", text};
        }
        if (command == "guest-orientation") {
            if (deviceTypeIsZaurusClamshell5(ctx.soc->GetDeviceType()))
                return {true, "orientation", ctx.soc->SpitzSwivelled() ? "portrait" : "landscape"};
            // The Zodiac's comes from how its display scans the frame out, which the OS sets with it, the rx5915's
            // from its display driver.
            const auto* profile = deviceProfile5(ctx.soc->GetDeviceType());
            if (ctx.soc->FrameQuarterTurn() || (profile && profile->portraitTurns)) {
                const char* orientation = guestOrientationName(ctx.soc->GuestOrientation());
                if (!*orientation) return {false, "unknown", "The screen orientation can't be read right now."};
                return {true, "orientation", orientation};
            }
            const auto device = ctx.soc->GetDeviceType();
            if (!deviceTypeIsPalmTxBoard5(device))
                return {false, "unsupported", "This device has no screen rotation."};
            const auto orientation = frondNative::palmOrientation(device, ctx.soc->GetCpu());
            if (orientation.empty()) return {false, "unknown", "The screen orientation can't be read right now."};
            return {true, "orientation", orientation};
        }
        if (command == "speed-state") {
            // Same figures as the desktop window title, plus audio underruns since start and the speed setting. The Zodiac
            // gives the instructions it really ran, then its whole speed line.
            char text[128];
            if (ctx.speedPending) {
                std::snprintf(text, sizeof(text), "- MIPS, limit - MIPS, 0%%, %llu underruns, %s",
                              static_cast<unsigned long long>(ctx.audioDriver.GetUnderrunCount()),
                              ctx.mainLoop.SpeedName().c_str());
                return {true, "speed", text};
            }
            // The rx1950 gives the clock its guest got against the clock it runs at.
            const bool clock = ctx.speedLimitHz != 0;
            const uint64_t ipsMax = clock ? ctx.speedLimitHz : ctx.mainLoop.GetCurrentIpsMax();
            const uint64_t ips = ctx.speedDetail.empty() && !clock ? ctx.mainLoop.GetCurrentIps() : ctx.speedIps;
            // The clock for the others; the Zodiac's figure is instructions a second.
            const char* unit = ctx.speedDetail.empty() || clock ? "MHz" : "MIPS";
            std::snprintf(text, sizeof(text), "%.2f %s, limit %.2f %s, %u%%, %llu underruns, %s",
                          ips / 1e6, unit, ipsMax / 1e6, unit, ipsMax ? unsigned(100 * ips / ipsMax) : 0u,
                          static_cast<unsigned long long>(ctx.audioDriver.GetUnderrunCount()),
                          ctx.mainLoop.SpeedName().c_str());
            if (!ctx.speedDetail.empty()) return {true, "speed", std::string(text) + "; " + ctx.speedDetail};
            return {true, "speed", text};
        }
        if (command == "speed") {
            if (path.empty()) return {true, "speed", ctx.mainLoop.SpeedName()};
            SpeedSetting5 speed;
            if (!SpeedSetting5::Parse(path, speed))
                return {false, "argument", "Use original, 1.5x, 2x, 3x, 4x, 8x or uncapped."};
            if (deviceTypeIsJornada5(ctx.soc->GetDeviceType()) && speed.kind != SpeedSetting5::Kind::original)
                return {false, "unsupported", "The HP Jornada 720, 728 and 820 use Original speed."};
            ctx.mainLoop.SetSpeed(speed, deviceProfileOriginalHz5(ctx.soc->GetDeviceType()));
            return {true, "speed", speed.Name()};
        }
        if (command == "microphone-epoch") return {true, "microphone", ctx.microphone ? std::to_string(ctx.microphone->Epoch()) : "0"};
        if (command == "microphone-state") return {true, "microphone", ctx.microphone ? ctx.microphone->State() : "off"};
        if (command == "microphone-mode") {
            if (!caps.microphone || !ctx.microphone)
                return {false, "unsupported", "This device has no emulated microphone."};
            if (path.rfind("on-return:", 0) == 0) {
                const auto number = path.substr(10);
                if (number.empty() || number.size() > 19 || number.find_first_not_of("0123456789") != std::string::npos)
                    return {false, "argument", "Invalid capture request."};
                if (!ctx.microphone->ArmOnForeground(std::stoull(number))) return {false, "expired", "Capture request expired."};
                return {true, "microphone", "pending"};
            }
            if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
            if (path == "off") ctx.microphone->Disarm();
            else if (!ctx.microphone->Arm()) return {false, "microphone", ctx.microphone->State()};
            return {true, "microphone", ctx.microphone->State()};
        }
        if (command == "camera-state") return {true, "camera", ctx.camera ? ctx.camera->State() : "pattern"};
        if (command == "camera-mode") {
            // pattern, picture:PATH, webcam:DEVICE (V4L2, Linux) or frames (a file the frontend writes).
            if (!ctx.camera || !deviceProfile5(ctx.soc->GetDeviceType())->frontend.camera)
                return {false, "unsupported", "This device has no camera."};
            auto& camera = *ctx.camera;
            bool ok = true;
            if (path == "pattern") camera.Pattern();
            else if (path.rfind("picture:", 0) == 0 && path.size() > 9 && path[8] == '/') ok = camera.Picture(path.substr(8));
            else if (path.rfind("webcam:", 0) == 0 && path.size() > 8 && path[7] == '/') ok = camera.Webcam(path.substr(7));
            else if (path == "frames") {
                ok = camera.Frames(ctx.sessionFolder);
                if (ok) return {true, "camera", camera.FramesPath()};
            }
            else return {false, "argument", "Use pattern, picture:PATH, webcam:DEVICE or frames."};
            if (!ok) return {false, "camera", camera.State()};
            return {true, "camera", camera.State()};
        }
        if (command == "window-id") {
            const auto id = ctx.windowId ? ctx.windowId() : std::string();
            if (id.empty()) return {false, "unsupported", "The window is not an X11 window."};
            return {true, "window", id};
        }
        if (command == "window-show") {
            // The window started with --window-hidden and the desktop couldn't embed it.
            if (!ctx.showWindow) return {false, "unsupported", "There is no window."};
            ctx.showWindow();
            return {true, "window", "shown"};
        }
        if (command == "window-layout") {
            const auto layout = ctx.windowLayout ? ctx.windowLayout() : std::string();
            if (layout.empty()) return {false, "unsupported", "There is no window."};
            return {true, "layout", layout};
        }
        if (command == "app-active") {
            if (path != "on" && path != "off") return {false, "invalid", "Use on or off."};
            if (ctx.setAppActive) ctx.setAppActive(path == "on");
            return {true, "app-active", path};
        }
        if (command == "rumble") {
            if (!ctx.setRumble) return {false, "unsupported", "There is no window to rumble."};
            if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
            ctx.setRumble(path == "on");
            return {true, "rumble", path};
        }
        if (command == "controller-map") {
            // KEY:BUTTON,... or none; entries the device can't use are dropped.
            if (!ctx.setControllerMap) return {false, "unsupported", "This device takes no game controller."};
            return {true, "controller-map", ctx.setControllerMap(path)};
        }
        if (command == "display") {
            // Queued for the SDL thread, which applies it once the app is in the foreground.
            if (!ctx.changeDisplay) return {false, "unsupported", "There is no window to change."};
            DisplayChange change;
            std::string error;
            const auto device = ctx.soc->GetDeviceType();
            const bool jogControls = deviceTypeIsClieTg5(device) || deviceTypeIsPsionEpoc5(device);
            const bool keyboard = deviceKeyboardChoice5(device);
            if (!parseDisplayChange(path, keyboard, jogControls, change, error))
                return {false, "argument", error};
            ctx.changeDisplay(change);
            return {true, "display", "queued"};
        }
        if (command == "sound-state") return {true, "sound", SoundState(ctx)};
        if (command == "sound-mode") {
            // Off mutes a playing device; on unmutes it, or starts it after --no-sound or audio-off.
            if (path != "on" && path != "off") return {false, "argument", "Use on or off."};
            ctx.audioDriver.SetMuted(path == "off");
            if (path == "on" && !sound) { ctx.audioDriver.Start(); sound = true; }
            const auto state = SoundState(ctx);
            std::cout << "sound: " << state << std::endl;
            return {true, "sound", state};
        }
        if (command == "reset" || command == "hard-reset") {
            closeCasio();
            if (auto* linda = dynamic_cast<LindaSoc*>(ctx.soc)) {
                if (command == "hard-reset") return {false, "unsupported", "Hard reset is unavailable."};
                if (!linda->Restart()) return {false, "reset", "Could not restart the phone. Check storage and retry."};
                return {true, "done", "Done."};
            }
            if (auto* rita = dynamic_cast<RitaSoc*>(ctx.soc)) {
                std::string error;
                if (!rita->Restart(command == "hard-reset", error)) return {false, "reset", error};
                return {true, "done", "Done."};
            }
        }
        if (command == "reset") {
            GuestDatabaseOps::SettleBeforeReset(*ctx.soc);
            ctx.soc->Reset();
        }
        else if (command == "hard-reset") ctx.soc->HardReset();
        else if (command == "rotate") {
            if (deviceTypeIsPsionEpoc5(ctx.soc->GetDeviceType())) return {false, "unsupported", "This Psion has a fixed screen orientation."};
            ctx.rotation = Rotation((int(ctx.rotation) + 1) % 4);
        }
        else if (command == "audio-on") { ctx.audioDriver.SetMuted(false); ctx.audioDriver.Start(); sound = true; }
        else if (command == "audio-off") { ctx.audioDriver.Pause(); sound = false; }
        else if (command == "quit") {
            if (auto* machine = dynamic_cast<NokiaGeosSoc*>(ctx.soc)) machine->CancelManagedRestore();
            if (ctx.microphone) ctx.microphone->Disarm();
            if (ctx.camera) ctx.camera->Disarm();
            quit = true;
        }
        else return {false, "command", "Unknown desktop command."};
        return {true, "done", "Done."};
    }
    DesktopChannel channel;
    std::weak_ptr<frondSync::ActiveSyncSession> applicationList;
    uint64_t applicationListUsbGeneration{0};
    bool applicationListPending{false}, applicationListCable{false};
    bool sound, quit{false}, saveFailed{false};
    std::string saveOnLoss;
    ZaurusPcLink zaurusPcLink;
    std::string pcLinkCloseRequest;
};
#endif
