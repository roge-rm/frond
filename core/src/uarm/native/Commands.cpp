#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

#include "BoardLab.h"
#include "Commands.h"
#include "WifiSecurity.h"
#include "Be300Soc.h"
#include "GuestExport.h"
#include "SerialPrinter.h"
#include "GuestDatabaseOps.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "CPEndian.h"
#include "Cli.h"
#include "FileUtil.h"
#include "SoC.h"
#include "RawPrintFile.h"
#include "pxa270_OHCI.h"
#include "soc_Sibo.h"
#include "clie_nx_cf.h"
#include "soc_Ipaq210.h"
#include "soc_PXA.h"
#include "app_launcher.h"
#include "db_backup.h"
#include "db_installer.h"
#include "db_list.h"
#include "md5.h"
#include "nand.h"
#include "sdcard.h"
#include "device_profile5.h"
#include "session/session_file5.h"
#include "MachineSession.h"
#include "MagicCapSoc.h"
#include "magiccap/CardPackage.h"
#include "CardSwap.h"
#include "CardInstall.h"
#include "syscall_dispatch.h"
#include "cputil.h"

using namespace std;

namespace {
    Rotation rotate(Rotation rotation) {
        switch (rotation) {
            case Rotation::portrait_0:
                return Rotation::landscape_90;

            case Rotation::landscape_90:
                return Rotation::portrait_180;

            case Rotation::portrait_180:
                return Rotation::landscape_270;

            default:
                return Rotation::portrait_0;
        }
    }

    void CmdMagicCapCard(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() < 2 || args.size() > 3 || (args[1] != "1" && args[1] != "2"))
            return env.PrintUsage();
        auto* board = dynamic_cast<MagicCapSoc*>(static_cast<commands::Context*>(context)->soc);
        if (!board) {
            cout << "Magic Cap card commands require a Magic Cap machine." << endl;
            return;
        }

        const unsigned slot = args[1] == "1" ? 0 : 1;
        if (args[0] == "eject" && args.size() == 2) {
            cout << (board->machine.removeCard(slot) ? "Card ejected." : "No card in that slot.") << endl;
            return;
        }
        if (args.size() != 3) return env.PrintUsage();
        if (args[0] == "export") {
            vector<uint8_t> bytes;
            if (!board->machine.copyCard(slot, bytes)) {
                cout << "No card in that slot." << endl;
                return;
            }
            error_code pathError;
            if (filesystem::exists(args[2], pathError) || pathError) {
                cout << "Choose a new card image path." << endl;
                return;
            }
            cout << (frondSession::writeAtomicFrond(args[2], bytes.data(), bytes.size())
                         ? "Card exported." : "Could not export the card.") << endl;
            return;
        }
        if (args[0] != "insert" && args[0] != "package") return env.PrintUsage();
        unique_ptr<uint8_t[]> input;
        size_t length{};
        if (!util::ReadFile(args[2], input, length) || !length || length > MagicCap::MemoryCard::maxBytes) {
            cout << "Could not read the card or package." << endl;
            return;
        }
        vector<uint8_t> bytes(input.get(), input.get() + length);
        if (args[0] == "package") {
            vector<uint8_t> image;
            if (!MagicCap::WrapPackage(bytes, image)) {
                cout << "This file is not a supported Magic Cap package." << endl;
                return;
            }
            bytes = std::move(image);
        }
        cout << (board->machine.insertCard(slot, make_shared<RamCardBacking>(std::move(bytes)),
                                          MagicCap::MemoryCard::Kind::sram)
                     ? "Card inserted." : "The slot is occupied or the SRAM image has an invalid size.") << endl;
    }

    void CmdMagicCapLink(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.empty() || args.size() > 2) return env.PrintUsage();
        auto* board = dynamic_cast<MagicCapSoc*>(static_cast<commands::Context*>(context)->soc);
        if (!board) {
            cout << "Frond Link requires a Magic Cap machine." << endl;
            return;
        }
        if (args.size() == 1 && args[0] == "disconnect") {
            board->link.detach();
            cout << "Frond Link disconnected." << endl;
            return;
        }
        if (args.size() == 1 && args[0] == "connect") {
            string error;
            if (!board->link.attach(error)) cout << error << endl;
            else cout << "Open Frond Link on the Magic Cap device." << endl;
            return;
        }

        if (args.size() == 1 && args[0] == "sync") {
            auto& manager = frondSync::SyncManager::Get();
            frondSync::PimSyncCounts counts;
            string error;
            if (!board->link.syncProfile(manager.Options(), counts, error)) {
                cout << "Magic Cap sync failed. " << error << endl;
                return;
            }
            cout << "Magic Cap sync passed. " << counts.downloaded << " downloaded, "
                 << counts.uploaded << " uploaded, " << counts.deleted << " deleted, "
                 << counts.conflicts << " conflicts." << endl;
            return;
        }
        if (args.size() == 1 && args[0] == "identity") {
            string id, error;
            vector<uint8_t> owner;
            if (!board->link.readIdentity(id, owner, error)) {
                cout << error << endl;
                return;
            }
            constexpr char digits[] = "0123456789abcdef";
            cout << "Magic Cap communicator " << id << endl;
            cout << "Magic Cap owner (UTF-16BE hex) ";
            for (auto byte : owner) cout << digits[byte >> 4] << digits[byte & 15];
            cout << endl;
            return;
        }

        using Operation = MagicCap::Link::Operation;
        Operation operation;
        if (args[0] == "ping") operation = Operation::ping;
        else if (args[0] == "list") operation = Operation::list;
        else if (args[0] == "install") operation = Operation::install;
        else if (args[0] == "delete") operation = Operation::remove;
        else if (args[0] == "backup") operation = Operation::backup;
        else if (args[0] == "restore") operation = Operation::restore;
        else return env.PrintUsage();

        if (board->GetDeviceType() == deviceTypeMotorolaEnvoy &&
            (operation == Operation::remove || operation == Operation::restore)) {
            cout << "This operation is unavailable on the Envoy." << endl;
            return;
        }

        const bool needsNumber = operation == Operation::list || operation == Operation::install ||
                                 operation == Operation::remove || operation == Operation::restore;
        if (needsNumber != (args.size() == 2)) return env.PrintUsage();
        unsigned argument{};
        if (needsNumber) {
            const auto& text = args[1];
            const auto result = from_chars(text.data(), text.data() + text.size(), argument);
            if (result.ec != errc{} || result.ptr != text.data() + text.size() ||
                (operation == Operation::list ? argument > 2 : argument == 0 || argument > 254))
                return env.PrintUsage();
        }

        MagicCap::Link::Reply reply;
        string error;
        if (!board->link.request(operation, uint8_t(argument), reply, error)) {
            cout << error << endl;
            return;
        }
        board->SetFramebufferDirty();
        if (operation == Operation::list) {
            cout << "Magic Cap packages: " << reply.names.size() << endl;
            for (size_t i = 0; i < reply.names.size(); ++i)
                cout << i + 1 << ' ' << reply.names[i] << endl;
        } else if (operation == Operation::restore) {
            cout << "Magic Cap accepted the restore. Check the device for the result." << endl;
        } else {
            cout << "Magic Cap " << args[0] << " passed." << endl;
        }
    }

    void CmdSetMips(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        uint32_t mips;
        istringstream s(args[0]);

        s >> mips;

        if (s.fail() || !s.eof()) {
            cout << "invalid argument" << endl;
            return;
        }

        auto& mainLoop = static_cast<commands::Context*>(context)->mainLoop;
        mainLoop.SetFixedMips(mips);
    }

    void CmdSpeed(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() > 1) return env.PrintUsage();
        auto& ctx = *static_cast<commands::Context*>(context);
        if (args.empty()) {
            cout << "speed: " << ctx.mainLoop.SpeedName() << endl;
            return;
        }
        SpeedSetting5 speed;
        if (!SpeedSetting5::Parse(args[0], speed)) {
            cout << "usage: speed " << SpeedSetting5::Choices() << endl;
            return;
        }
        ctx.mainLoop.SetSpeed(speed, deviceProfileOriginalHz5(ctx.soc->GetDeviceType()));
        cout << "speed: " << speed.Name() << endl;
    }

    void CmdEnableAudio(vector<string> args, cli::CommandEnvironment& env, void* context) {
        static_cast<commands::Context*>(context)->audioDriver.Start();
    }

    void CmdWifiSecurity(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto& soc = *static_cast<commands::Context*>(context)->soc;
        if (!supportsWifiSecurity(soc.GetDeviceType())) {
            cout << "Wi-Fi security unavailable on this machine." << endl;
            return;
        }
        if (args.size() > 1 || (!args.empty() && !setWifiSecurity(soc, args.front())))
            return env.PrintUsage();
        cout << "wifi-security: " << frondNet::WifiLab::Current().mode << endl;
    }

    void CmdWifiLab(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto& soc = *static_cast<commands::Context*>(context)->soc;
        if (!supportsWifiSecurity(soc.GetDeviceType()) || args.size() != 1 ||
            !frondNet::WifiLab::Current().Set(args.front())) return env.PrintUsage();
        cout << "wifi-lab: " << args.front() << endl;
    }

    void CmdWifiFault(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto& soc = *static_cast<commands::Context*>(context)->soc;
        if (args.size() != 1) return env.PrintUsage();
        const auto result = wifiFault(soc, args.front());
        if (result == WifiTestResult::argument) return env.PrintUsage();
        if (result == WifiTestResult::unavailable) cout << "Wi-Fi test unavailable." << endl;
    }

    void CmdHardwareLab(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto& ctx = *static_cast<commands::Context*>(context);
        if (args.size() != 1 || !frondLab::SetBoard(*ctx.soc, ctx.serialUart && !ctx.serialPort, args.front()))
            return env.PrintUsage();
        cout << "hardware-lab: " << args.front() << endl;
    }

    void CmdNetworkMode(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto& soc = *static_cast<commands::Context*>(context)->soc;
        const auto* profile = deviceProfile5(soc.GetDeviceType());
        if (!profile || !profile->capabilities.wifiOnlyNetwork) {
            cout << "This device has no built-in Virtual Wi-Fi." << endl;
            return;
        }
        if (args.size() > 1 || (args.size() == 1 && args[0] != "disabled" && args[0] != "wireless"))
            return env.PrintUsage();
        if (!args.empty()) soc.networkSimulation.SetMode(args[0]);
        cout << "network: " << soc.networkSimulation.GetModeName() << endl;
    }

    void CmdDisableAudio(vector<string> args, cli::CommandEnvironment& env, void* context) {
        static_cast<commands::Context*>(context)->audioDriver.Pause();
    }

    // On a Memory Stick device the card store holds the stick, so the SD commands refuse.
    bool refuseColdMmcChange(SoC& soc) {
        const auto device = soc.GetDeviceType();
        if (device != deviceTypeNokia9110 && device != deviceTypeNokia9110i) return false;
        cout << "Nokia 9110 MMC is attached when the emulator starts." << endl;
        return true;
    }

    bool refuseSd(void* context) {
        auto& soc = *static_cast<commands::Context*>(context)->soc;
        if (refuseColdMmcChange(soc)) return true;
        if (!soc.GetMemoryStick()) return false;
        cout << "This device has no SD slot." << endl;
        return true;
    }

    void CmdUnmount(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (refuseSd(context)) return;
        if (!sdCardInitialized()) {
            cout << "no sd card mounted" << endl;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->soc->SdEject();
        sdCardReset();
        frondNative::slotCards().sdProtected = false;
        frondSdCandidate::releaseUnused();
    }

    void CmdMount(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (refuseSd(context)) return;
        if (sdCardInitialized()) {
            cout << "sd card already mounted" << endl;
            return;
        }

        const bool protect = args.size() == 2 && args[1] == "protected";
        if (args.size() != 1 && !protect) return env.PrintUsage();

        auto ctx = reinterpret_cast<commands::Context*>(context);
        const auto loaded = frondNative::loadSdImage(ctx->sessionFolder, ctx->soc->GetDeviceType(), args[0]);
        if (!loaded.ok) {
            cout << (loaded.code == "read" ? "failed to read " + args[0] : loaded.message) << endl;
            return;
        }
        if (protect) frondNative::slotCards().sdProtected = true;
        ctx->soc->SetSdWriteProtect(frondNative::slotCards().sdProtected);
        ctx->soc->SdInsert();
    }

    // The same card moves as the control socket's sd-take-out, sd-put-in, ms-take-out and ms-put-in.
    MemoryStickController* memoryStick(commands::Context* ctx) {
        return ctx->soc->GetMemoryStick();
    }

    void CmdTakeOut(vector<string> args, cli::CommandEnvironment& env, void* context, bool stick) {
        if (!args.empty()) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        if (!stick && refuseColdMmcChange(*ctx->soc)) return;
        auto* ms = memoryStick(ctx);
        frondNative::CardIdentity identity{};
        bool protect = false;
        frondNative::SdResult result;
        if (stick) {
            result = frondNative::takeOutMs(ctx->sessionFolder, ms, identity, protect);
        } else if (ms) {
            result = frondSdCandidate::fail("unsupported", "This device has no SD slot.");
        } else if (ctx->soc->SdInserted()) {
            result = frondSdCandidate::fail("busy", "Eject the card before taking it out.");
        } else {
            protect = frondNative::slotCards().sdProtected;
            result = frondNative::takeOutFileCard(ctx->sessionFolder, frondMachine::kindSd, protect, identity);
            if (result.ok) frondNative::slotCards().sdProtected = false;
        }
        cout << (result.ok ? frondNative::takenOutReply(identity, protect) : result.message) << endl;
    }

    void CmdPutIn(vector<string> args, cli::CommandEnvironment& env, void* context, bool stick) {
        frondNative::CardIdentity identity{};
        bool protect = false;
        if (args.empty() || args.size() > 2 ||
            !frondNative::parsePutIn(args.size() == 2 ? args[0] + " " + args[1] : args[0], identity, protect))
            return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        auto* ms = memoryStick(ctx);
        const auto device = ctx->soc->GetDeviceType();
        if (!stick && refuseColdMmcChange(*ctx->soc)) return;
        frondNative::SdResult result;
        if (stick) {
            result = frondNative::putInMs(ctx->sessionFolder, ms, device, identity, protect);
        } else if (ms) {
            result = frondSdCandidate::fail("unsupported", "This device has no SD slot.");
        } else {
            result = frondNative::putInSd(ctx->sessionFolder, device, identity, protect);
            if (result.ok) ctx->soc->SetSdWriteProtect(protect), ctx->soc->SdInsert();
        }
        if (!result.ok) cout << result.message << endl;
    }

    // The second SD slot's card, the Zodiac's, in sdCardStore(1).
    void CmdSd2TakeOut(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!args.empty()) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        frondNative::CardIdentity identity{};
        const bool protect = frondNative::slotCards().sd2Protected;
        frondNative::SdResult result;
        if (!ctx->soc->HasSecondSdSlot()) {
            result = frondSdCandidate::fail("unsupported", "This device has no second SD slot.");
        } else if (ctx->soc->Sd2Inserted()) {
            result = frondSdCandidate::fail("busy", "Eject the card before taking it out.");
        } else {
            result = frondNative::takeOutFileCard(ctx->sessionFolder, frondMachine::kindSd2, protect, identity);
            if (result.ok) {
                frondNative::slotCards().sd2Protected = false;
                ctx->soc->SetSd2WriteProtect(false);
            }
        }
        cout << (result.ok ? frondNative::takenOutReply(identity, protect) : result.message) << endl;
    }

    void CmdSd2PutIn(vector<string> args, cli::CommandEnvironment& env, void* context) {
        frondNative::CardIdentity identity{};
        bool protect = false;
        if (args.empty() || args.size() > 2 ||
            !frondNative::parsePutIn(args.size() == 2 ? args[0] + " " + args[1] : args[0], identity, protect))
            return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        frondNative::SdResult result;
        if (!ctx->soc->HasSecondSdSlot()) {
            result = frondSdCandidate::fail("unsupported", "This device has no second SD slot.");
        } else {
            result = frondNative::putInSd2(ctx->sessionFolder, ctx->soc->GetDeviceType(), identity, protect);
            if (result.ok) {
                ctx->soc->SetSd2WriteProtect(protect);
                if (!ctx->soc->Sd2Insert()) result = frondSdCandidate::fail("size", "The second slot can't take this card.");
            }
        }
        if (!result.ok) cout << result.message << endl;
    }

    void CmdSdTakeOut(vector<string> args, cli::CommandEnvironment& env, void* context) { CmdTakeOut(args, env, context, false); }
    void CmdMsTakeOut(vector<string> args, cli::CommandEnvironment& env, void* context) { CmdTakeOut(args, env, context, true); }
    void CmdSdPutIn(vector<string> args, cli::CommandEnvironment& env, void* context) { CmdPutIn(args, env, context, false); }
    void CmdMsPutIn(vector<string> args, cli::CommandEnvironment& env, void* context) { CmdPutIn(args, env, context, true); }

    void CmdBatteryState(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!args.empty()) return env.PrintUsage();
        auto* soc = static_cast<commands::Context*>(context)->soc;
        cout << "battery: " << (soc->BatterySupported() ? soc->Battery().Describe() : "unavailable") << endl;
    }

    void CmdBattery(vector<string> args, cli::CommandEnvironment& env, void* context) {
        string spec;
        for (const auto& word : args) spec += word + ' ';
        BatteryPower battery;
        if (!BatteryPower::Parse(spec, battery)) return env.PrintUsage();
        auto* soc = static_cast<commands::Context*>(context)->soc;
        cout << "battery: " << (soc->SetBattery(battery) ? soc->Battery().Describe() : "unavailable") << endl;
    }

    void CmdUsbPower(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() > 1 || (!args.empty() && args[0] != "in" && args[0] != "out"))
            return env.PrintUsage();
        auto* soc = static_cast<commands::Context*>(context)->soc;
        auto* ipaq = dynamic_cast<SocIpaq210*>(soc);
        if (!ipaq) {
            cout << "usb power: unavailable" << endl;
            return;
        }
        if (!args.empty()) ipaq->SetUsbCable(args[0] == "in");
        cout << "usb power: " << (ipaq->UsbCableAttached() ? "in" : "out") << endl;
    }

    void CmdIpaqUsbHost(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto* ipaq = dynamic_cast<SocIpaq210*>(static_cast<commands::Context*>(context)->soc);
        if (!ipaq) {
            cout << "iPAQ USB host: unavailable" << endl;
            return;
        }
        if (args.size() <= 1) {
            if (!args.empty() && !ipaq->SetUsbDock(args[0])) {
                cout << "iPAQ USB host: could not attach device" << endl;
                return;
            }
            cout << "iPAQ USB host: " << ipaq->UsbDockState() << endl;
        } else if (ipaq->UsbHostIoPaused()) {
            cout << "iPAQ USB host: paused" << endl;
        } else if (args[0] == "save" && args.size() == 2) {
            RawPrintFile output(args[1]);
            const bool saved = ipaq->UsbDock().FinishPrint(RawPrintFile::Output, &output);
            cout << "iPAQ USB host: " << (saved ? "saved" : output.error.empty() ? "no print job" : output.error) << endl;
        } else {
            const auto parse = [](const string& arg, int low, int high, int& value) {
                const auto end = arg.data() + arg.size();
                const auto result = from_chars(arg.data(), end, value);
                return result.ec == errc{} && result.ptr == end && value >= low && value <= high;
            };
            int first, second, third;
            bool queued = false;
            if (args[0] == "key" && args.size() == 3 && parse(args[1], 0, 255, first) &&
                parse(args[2], 0, 101, second)) {
                queued = ipaq->UsbDock().Keyboard(first, second);
            } else if (args[0] == "move" && args.size() == 4 && parse(args[1], 0, 7, first) &&
                       parse(args[2], -127, 127, second) && parse(args[3], -127, 127, third)) {
                queued = ipaq->UsbDock().Mouse(first, second, third);
            } else return env.PrintUsage();
            cout << "iPAQ USB host: " << (queued ? "queued" : "device not ready") << endl;
        }
    }

    void CasioCard(const string& command, const vector<string>& args, cli::CommandEnvironment& env, void* context) {
        if (args.size() > 1) return env.PrintUsage();
        auto* casio = dynamic_cast<Be300Soc*>(static_cast<commands::Context*>(context)->soc);
        string result = "unavailable";
        if (casio) casio->CardCommand(command, args.empty() ? "" : args[0], result);
        cout << "cf " << command.substr(3) << ": " << result << endl;
    }

    void CmdCfCamera(vector<string> args, cli::CommandEnvironment& env, void* context) {
        CasioCard("cf-camera",args,env,context);
    }

    void CmdCfModem(vector<string> args, cli::CommandEnvironment& env, void* context) {
        CasioCard("cf-modem",args,env,context);
    }

    void CmdCfNetwork(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (dynamic_cast<Be300Soc*>(static_cast<commands::Context*>(context)->soc))
            return CasioCard("cf-network",args,env,context);
        using Network = SocIpaq210::CfNetwork;
        if (args.size() > 1) return env.PrintUsage();
        auto* soc = static_cast<commands::Context*>(context)->soc;
        if (auto* pxa = dynamic_cast<SocPXA*>(soc); pxa && pxa->ClieCf()) {
            auto& slot = *pxa->ClieCf();
            if (!args.empty() && args[0] != "wifi" && args[0] != "off") return env.PrintUsage();
            if (!args.empty() && args[0] == "off") slot.EjectWifi();
            if (!args.empty() && args[0] == "wifi" && !slot.InsertWifi()) {
                cout << "cf network: the CF slot is in use" << endl;
                return;
            }
            cout << "cf network: " << slot.WifiState() << endl;
            return;
        }
        auto* ipaq = dynamic_cast<SocIpaq210*>(soc);
        if (!ipaq) {
            cout << "cf network: unavailable" << endl;
            return;
        }
        if (!args.empty()) {
            const auto network = args[0] == "off"      ? optional<Network>(Network::off)
                                 : args[0] == "ne2000" ? optional<Network>(Network::ne2000)
                                 : args[0] == "ethernet" ? optional<Network>(Network::ethernet)
                                                         : nullopt;
            if (!network) return env.PrintUsage();
            if (!ipaq->SetCfNetwork(*network)) {
                cout << "cf network: the CF slot is in use" << endl;
                return;
            }
        }
        cout << "cf network: " << ipaq->CfNetworkState() << endl;
    }

    void CmdIpaqWifi(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() > 1 || (!args.empty() && args[0] != "on" && args[0] != "off"))
            return env.PrintUsage();
        auto* soc = static_cast<commands::Context*>(context)->soc;
        if (soc->GetDeviceType() != deviceTypeIpaq210) {
            cout << "iPAQ Wi-Fi: unavailable" << endl;
            return;
        }
        auto& network = soc->networkSimulation;
        if (!args.empty()) network.SetMode(args[0] == "on" ? "wireless" : "disabled");
        cout << "iPAQ Wi-Fi: " << (network.GetMode() == NetworkSimulation::wireless ? "on" : "off") << endl;
    }

    void CmdCfCard(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() > 1 || (!args.empty() && args[0] != "in" && args[0] != "out")) return env.PrintUsage();
        auto* soc = static_cast<commands::Context*>(context)->soc;
        if (!soc->HasCompactFlashSlot()) {
            cout << "cf card: unavailable" << endl;
            return;
        }
        if (!args.empty() && args[0] == "out") soc->EjectCompactFlash();
        if (!args.empty() && args[0] == "in" && !soc->CompactFlashInserted() &&
            !soc->InsertCompactFlash(frondNative::slotCards().cfProtected)) {
            cout << "cf card: no card image to insert" << endl;
            return;
        }
        cout << "cf card: " << (soc->CompactFlashInserted() ? "in" : "out") << endl;
    }

    void CmdSlider(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto* ctx = static_cast<commands::Context*>(context);
        if (args.size() != 1 || (args[0] != "open" && args[0] != "closed")) return env.PrintUsage();
        if (!deviceTypeHasSlider5(ctx->soc->GetDeviceType()) || !ctx->changeDisplay) {
            cout << "slider: unavailable" << endl;
            return;
        }
        DisplayChange change;
        change.keyboard = args[0] == "open";
        ctx->changeDisplay(change);
        cout << "slider: " << args[0] << endl;
    }

    void CmdTosaJacket(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto* soc = static_cast<commands::Context*>(context)->soc;
        if (soc->GetDeviceType() != deviceTypeTosa) {
            cout << "tosa jacket: unavailable" << endl;
            return;
        }
        auto& tosa = static_cast<SocPXA&>(*soc);
        if (!args.empty()) {
            if (args.size() != 1 || (args[0] != "on" && args[0] != "off")) return env.PrintUsage();
            tosa.SetTosaJacketAttached(args[0] == "on");
        }
        cout << "tosa jacket: " << (tosa.TosaJacketAttached() ? "on" : "off") << endl;
    }

    void CmdPowerState(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!args.empty()) return env.PrintUsage();
        auto* soc = static_cast<commands::Context*>(context)->soc;
        cout << "power: " << (soc->PowerSleeping() ? "asleep" : "awake") << " wakes=" << soc->PowerWakes() << endl;
    }

    void CmdSerialPrinter(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto* printer = static_cast<commands::Context*>(context)->serialPrinter;
        if (!printer) {
            cout << "serialprinter: unavailable" << endl;
            return;
        }
        if (args.size() == 2 && args[0] == "save") {
            if (!printer->HeldBytes()) {
                cout << "serialprinter: nothing to save" << endl;
                return;
            }
            RawPrintFile output(args[1]);
            const bool saved = printer->Save(RawPrintFile::Output, &output) == RawPrintJob::State::published;
            cout << "serialprinter: " << (saved ? "saved" : output.error) << endl;
            return;
        }
        if (args.size() == 1 && args[0] == "clear") printer->Clear();
        else if (!args.empty() && (args.size() != 1 || args[0] != "status")) return env.PrintUsage();
        cout << "serialprinter: " << printer->Status() << endl;
    }

    void CmdSiboSsdDoor(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1 || (args[0] != "open" && args[0] != "closed")) return env.PrintUsage();
        auto* soc = dynamic_cast<SocSibo*>(static_cast<commands::Context*>(context)->soc);
        if (!soc) cout << "sibo-ssd-door: unavailable" << endl;
        else {
            soc->SetSsdDoor(args[0] == "open");
            cout << "sibo-ssd-door: " << args[0] << endl;
        }
    }

    void CmdSiboSsd(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto* ctx = static_cast<commands::Context*>(context);
        auto* soc = dynamic_cast<SocSibo*>(ctx->soc);
        if (!soc) {
            cout << "sibo-ssd: unavailable" << endl;
            return;
        }
        if (args.empty()) {
            cout << "sibo-ssd-door: " << (soc->SsdDoorOpen() ? "open" : "closed") << endl;
            for (unsigned slot = 0; slot < 2; ++slot) {
                cout << char('A' + slot) << ": ";
                if (const auto* card = soc->GetSsd(slot))
                    cout << card->name() << " (" << sibo::ssdTypeName(card->type()) << ' ' << card->kib() << " KiB)";
                else
                    cout << "empty";
                cout << endl;
            }
            return;
        }
        if (args.size() < 2) return env.PrintUsage();
        if (ctx->sessionFolder.empty()) {
            cout << "sibo-ssd: open a machine folder or use --work-folder" << endl;
            return;
        }
        const auto folder = std::filesystem::path(ctx->sessionFolder) / "cards";
        const auto cardFile = [&](const string& name) -> std::filesystem::path {
            if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\\r\n") != string::npos)
                return {};
            if (name == "A" || name == "a") return folder / "sibo-a.frondssd";
            if (name == "B" || name == "b") return folder / "sibo-b.frondssd";
            return folder / (name + ".frondssd");
        };
        string error;
        bool ok = false;
        if (args[0] == "insert" || args[0] == "eject") {
            const bool insert = args[0] == "insert";
            const bool slotB = args[1] == "B" || args[1] == "b";
            if ((!slotB && args[1] != "A" && args[1] != "a") || args.size() > (insert ? 3u : 2u))
                return env.PrintUsage();
            const auto file = cardFile(args.size() == 3 ? args[2] : args[1]);
            if (file.empty()) return env.PrintUsage();
            ok = insert ? soc->InsertSsd(slotB, file, error) : soc->EjectSsd(slotB, error);
        } else if (args.size() == 4 && (args[0] == "create" || args[0] == "import")) {
            const auto file = cardFile(args[1]);
            if (file.empty()) return env.PrintUsage();
            auto type = sibo::SsdType::ram;
            if (args[2] == "flash1") type = sibo::SsdType::flash1;
            else if (args[2] == "flash2") type = sibo::SsdType::flash2;
            else if (args[2] == "rom" && args[0] == "import") type = sibo::SsdType::rom;
            else if (args[2] != "ram") return env.PrintUsage();

            if (args[0] == "create") {
                unsigned kib{};
                const auto& size = args[3];
                const auto result = std::from_chars(size.data(), size.data() + size.size(), kib);
                if (result.ec != std::errc{} || result.ptr != size.data() + size.size()) return env.PrintUsage();
                ok = sibo::Ssd::create(file, type, kib, error);
            } else {
                ok = sibo::Ssd::import(file, args[3], type, error);
            }
        } else {
            return env.PrintUsage();
        }
        cout << "sibo-ssd: " << (ok ? "ok" : error) << endl;
    }

    void CmdHoldState(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (!args.empty()) return env.PrintUsage();
        auto *soc = reinterpret_cast<commands::Context*>(context)->soc;
        cout << "hold: " << (!soc->HoldSwitchSupported() ? "unavailable" :
                            soc->HoldSwitchOn() ? "on" : "off") << endl;
    }
    void CmdHold(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1 || (args[0] != "on" && args[0] != "off")) return env.PrintUsage();
        auto *soc = reinterpret_cast<commands::Context*>(context)->soc;
        if (!soc->SetHoldSwitch(args[0] == "on")) cout << "Hold is unavailable for this device" << endl;
        else cout << "hold: " << (soc->HoldSwitchOn() ? "on" : "off") << endl;
    }

    // Headphones in the jack, the cradle's HotSync button and the cradle (the Zodiac).
    void CmdHeadphones(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() > 1 || (args.size() == 1 && args[0] != "in" && args[0] != "out")) return env.PrintUsage();
        auto *soc = reinterpret_cast<commands::Context*>(context)->soc;
        if (!soc->HeadphonesSupported() || (args.size() == 1 && !soc->SetHeadphones(args[0] == "in")))
            cout << "headphones: unavailable" << endl;
        else cout << "headphones: " << (soc->HeadphonesIn() ? "in" : "out") << endl;
    }
    // The board's sound to a raw file (pcm-capture PATH), or the capture stopped with its summary.
    void CmdPcmCapture(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();
        auto *soc = reinterpret_cast<commands::Context*>(context)->soc;
        const bool off = args[0] == "off";
        const string summary = off ? soc->PcmCaptureSummary() : string();
        if (!soc->SetPcmCapture(off ? string() : args[0])) cout << "pcm-capture: unavailable" << endl;
        else cout << "pcm-capture: " << (off ? "off " + summary : string("on")) << endl;
    }

    // A sine tone as the microphone, for checks without a capture device: mic-tone HZ, or off.
    struct MicTone {
        double hz{0}, phase{0};
        uint64_t pulled{0};
        AudioInputSource source{this, [](void *p, AudioInputRoute, uint32_t n, uint32_t d) -> int16_t {
            auto &t = *static_cast<MicTone *>(p);
            if (!n || !d) return 0;
            ++t.pulled;
            t.phase += t.hz * d / n;
            t.phase -= std::floor(t.phase);
            return int16_t(std::lround(8192 * std::sin(2 * 3.141592653589793 * t.phase)));
        }, nullptr, nullptr};
    } micTone;
    void CmdMicTone(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();
        auto *soc = reinterpret_cast<commands::Context*>(context)->soc;
        if (args[0] == "off") {
            soc->SetMicrophoneSource(nullptr);
            cout << "mic-tone: off, " << micTone.pulled << " samples pulled" << endl;
            return;
        }
        micTone.hz = atof(args[0].c_str());
        micTone.pulled = 0;
        if (micTone.hz <= 0) return env.PrintUsage();
        soc->SetMicrophoneSource(&micTone.source);
        const auto demand = soc->MicrophoneDemand();
        cout << "mic-tone: " << micTone.hz << " Hz, guest " << (demand.active ? "recording" : "not recording") << endl;
    }

    void CmdCradleButton(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() > 1 || (args.size() == 1 && args[0] != "down" && args[0] != "up")) return env.PrintUsage();
        auto *soc = reinterpret_cast<commands::Context*>(context)->soc;
        if (!soc->CradleButtonSupported() || (args.size() == 1 && !soc->SetCradleButton(args[0] == "down")))
            cout << "cradle-button: unavailable" << endl;
        else cout << "cradle-button: " << (soc->CradleButtonDown() ? "down" : "up") << endl;
    }

    void CmdCradle(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() > 1 || (args.size() == 1 && args[0] != "attached" && args[0] != "detached")) return env.PrintUsage();
        auto *soc = reinterpret_cast<commands::Context*>(context)->soc;
        if (!soc->CradleSupported() || (args.size() == 1 && !soc->SetCradle(args[0] == "attached")))
            cout << "cradle: unavailable" << endl;
        else cout << "cradle: " << (soc->CradleAttached() ? "attached" : "detached") << endl;
    }

    void CmdReset(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto ctx = reinterpret_cast<commands::Context*>(context);

        if (ctx->stopMotor) ctx->stopMotor();
        ctx->soc->Reset();
    }

    void CmdResetNoExtensions(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto ctx = reinterpret_cast<commands::Context*>(context);

        if (ctx->stopMotor) ctx->stopMotor();
        ctx->soc->JamKey(keyIdUp, 2000);
        ctx->soc->Reset();
    }

    void CmdResetHard(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto* soc = reinterpret_cast<commands::Context*>(context)->soc;
        if (!soc->HardResetSupported()) {
            cout << "not available on this device" << endl;
            return;
        }
        auto* ctx = reinterpret_cast<commands::Context*>(context);
        if (ctx->stopMotor) ctx->stopMotor();
        soc->HardReset();
    }

    void CmdRotate(vector<string> args, cli::CommandEnvironment& env, void* context) {
        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->rotation = rotate(ctx->rotation);
    }

    void CmdSaveSession(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1 && args.size() != 2) return env.PrintUsage();

        auto ctx = reinterpret_cast<commands::Context*>(context);

        if (ctx->stopMotor) ctx->stopMotor();
        if (!frondNative::saveMachine(args[0], *ctx->soc, ctx->sessionPath, ctx->sessionFolder)) {
            cout << "failed to save session" << endl;
            return;
        }
        cout << "wrote session to " << args[0] << endl;

        if (args.size() == 2 && !refuseSd(context) && sdCardInitialized()) {
            if (!frondNative::exportSd(args[1]).ok) {
                cout << "failed to write SD image to " << args[1] << endl;
            } else {
                cout << "wrote SD image to " << args[1] << endl;
            }
        }
    }

    void CmdSaveSd(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();
        if (refuseSd(context)) return;

        if (!sdCardInitialized()) {
            cout << "no SD card mounted" << endl;
            return;
        }

        if (!frondNative::exportSd(args[0]).ok) {
            cout << "failed to write SD image to " << args[0] << endl;
        } else {
            cout << "wrote SD image to " << args[0] << endl;
        }
    }

    void CmdSaveCf(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();
        auto* soc = static_cast<commands::Context*>(context)->soc;
        if (!soc->HasCompactFlashSlot() || !sdCardStore(1).initialized()) {
            cout << "no CF card image" << endl;
            return;
        }
        if (!frondNative::exportSd(args[0], {}, 1).ok) {
            cout << "failed to write CF image to " << args[0] << endl;
        } else {
            cout << "wrote CF image to " << args[0] << endl;
        }
    }

    void CmdDumpMMU(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 0) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);

        ctx->soc->DumpMMU();
    }

    void CmdOsVersion(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 0) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();
        if (!sd) {
            cout << "not available on this device" << endl;
            return;
        }

        if (!syscallDispatchM68kSupport(sd)) {
            cout << "m68k syscalls not supported" << endl;
            return;
        }

        if (frondNative::guestAsleep(*ctx->soc)) {
            cout << "OS version failed: the Palm is asleep" << endl;
            return;
        }
        try {
            GuestExport guest(*ctx->soc);
            if (!guest.Ready()) {
                cout << "Palm OS is not ready for the OS version" << endl;
                return;
            }
            char version[32];
            const uint32_t ptr = syscall68k_SysGetOsVersionString(sd, SC_EXECUTE_FULL);
            if (!ptr || !syscallDispatch_strncpy_toHost(sd, version, ptr, sizeof(version)))
                throw std::runtime_error("could not read OS version");
            version[sizeof(version) - 1] = '\0';
            // The read-only checkpoint reclaims the version string on TG50.
            if (!deviceTypeIsClieTg5(ctx->soc->GetDeviceType()) &&
                syscall68k_MemPtrFree(sd, SC_EXECUTE_PURE, ptr) != 0)
                throw std::runtime_error("could not free OS version string");
            guest.Finish();
            cout << version << endl;
        } catch (const std::exception& error) {
            cout << "OS version failed: " << error.what() << "; guest restored" << endl;
        }
    }

    void CmdSetAutoOff(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();

        uint32_t timeout;
        if (!(istringstream(args[0]) >> timeout) || timeout > 0xffff) {
            cout << "invalid timeout" << endl;
            return env.PrintUsage();
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        if (deviceTypeIsClieTg5(ctx->soc->GetDeviceType())) {
            cout << "set-auto-off is not supported on this device" << endl;
            return;
        }
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();
        if (!sd) {
            cout << "not available on this device" << endl;
            return;
        }

        if (!syscallDispatchM68kSupport(sd)) {
            cout << "m68k syscalls not supported" << endl;
            return;
        }

        if (!GuestDatabaseOps::Wake(*ctx->soc)) {
            cout << "set-auto-off failed: the Palm is asleep" << endl;
            return;
        }
        if (!syscallDispatchPrepare(sd)) {
            cout << "Palm OS is not ready for set-auto-off" << endl;
            return;
        }

        // The 68k trap goes through PACE to the OS's own SysSetAutoOffTime. The ARM call by
        // table offset read a bad address on the T|X and reset it. The second call returns what
        // the first left in place, which the no-sleep patch holds at 0.
        try {
            ReadOnlyGuest transaction(*ctx->soc);
            syscall68k_SysSetAutoOffTime(sd, SC_EXECUTE_FULL, timeout);
            const uint16_t now = syscall68k_SysSetAutoOffTime(sd, SC_EXECUTE_FULL, timeout);
            transaction.Commit();
            if (now == timeout)
                cout << "auto-off set to " << timeout << " s" << endl;
            else if (now == 0)
                cout << "auto-off stays off: this firmware's no-sleep patch holds it" << endl;
            else
                cout << "auto-off is " << now << " s" << endl;
        } catch (const std::exception& error) {
            cout << "set-auto-off failed: " << error.what() << "; guest restored" << endl;
        }
    }

    void CmdInstall(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();
        if (auto* c = reinterpret_cast<commands::Context*>(context); c->soc->InstallsToCard()) {
            const auto result = frondNative::installToSdCard(*c->soc, c->sessionFolder, args[0]);
            cout << "install: " << (result.ok ? "" : result.code + ", ") << result.message << endl;
            return;
        }
        if (!reinterpret_cast<commands::Context*>(context)->soc->GuestServicesSupported()) {
            cout << "not available on this device" << endl;
            return;
        }

        size_t len;
        unique_ptr<uint8_t[]> data;
        if (!util::ReadFile(args[0], data, len)) {
            cout << "unable to read " << args[0] << endl;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);

        int result;
        try { result = GuestDatabaseOps::Install(*ctx->soc, len, data.get()); }
        catch (const std::exception& error) { cout << "installation failed: " << error.what() << endl; return; }

        switch (result) {
            case DB_INSTALL_RESULT_NEEDS_RESET:
                cout << "installation successful, needs reset" << endl;
                break;

            case DB_INSTALL_RESULT_OK:
                cout << "installation successful" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_CORRUPT:
                cout << "database corrupt" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_OOM:
                cout << "out of memory" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_RUNNING:
            case DB_INSTALL_RESULT_ERR_IS_OPEN:
                cout << "database is open and cannot be deleted" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_COULD_NOT_OVERWRITE:
                cout << "unable to overwrite db" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_NOT_SUPPORTED:
                cout << "db installation not supported on this ROM" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_NOT_CURRENTLY_POSSIBLE:
                if (frondNative::guestAsleep(*ctx->soc))
                    cout << "installation failed: the Palm is asleep" << endl;
                else
                    cout << "db installation not currently possible" << endl;
                break;

            case DB_INSTALL_RESULT_ERR_UNKNOWN:
                cout << "unknown error during installation" << endl;
                break;
        }
    }

    void CmdDbList(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 0) return env.PrintUsage();
        auto ctx = reinterpret_cast<commands::Context*>(context);
        SyscallDispatch* sd = ctx->soc->GetSyscallDispatch();
        if (!sd) {
            cout << "not available on this device" << endl;
            return;
        }

        if (frondNative::guestAsleep(*ctx->soc)) {
            cout << "database list failed: the Palm is asleep" << endl;
            return;
        }
        DbMetadataList metadataList;
        std::unique_ptr<GuestExport> guest;
        try {
            guest = std::make_unique<GuestExport>(*ctx->soc);
            if (!guest->Ready() || !dbListGet(sd, metadataList)) {
                cout << "Palm OS is not ready for the database list" << endl;
                return;
            }
            guest->Finish();
        } catch (const std::exception& error) {
            cout << "database list failed: " << error.what() << "; guest restored" << endl;
            return;
        }

        for (const auto& meta : metadataList) {
            union {
                uint32_t numeric;
                char text[5];
            } type, creator;

            type.text[4] = creator.text[4] = '\0';
            type.numeric = be32toh(meta.type);
            creator.numeric = be32toh(meta.creator);

            printf("ID 0x%08x cardNo %u index %u %s %s %s %s\n", meta.localID, meta.cardNo,
                   meta.index, meta.isRom ? "ROM" : "ram", type.text, creator.text, meta.name);
        }
    }

    void CmdDbExport(vector<string> args, cli::CommandEnvironment& env, void* context, int type) {
        if (args.size() != 1) return env.PrintUsage();
        if (!reinterpret_cast<commands::Context*>(context)->soc->GuestServicesSupported()) {
            cout << "not available on this device" << endl;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        try {
            std::vector<uint8_t> archive;
            if (!GuestDatabaseOps::Export(*ctx->soc, "", archive, type)) {
                if (frondNative::guestAsleep(*ctx->soc))
                    cout << "export failed: the Palm is asleep" << endl;
                else
                    cout << "Palm OS is not ready for database export; try again" << endl;
                return;
            }
            if (util::WriteFile(args[0], archive.data(), archive.size()))
                cout << "export written to " << args[0] << endl;
            else
                cout << "failed to write export to " << args[0] << endl;
        } catch (const std::exception& error) {
            cout << "export FAILED: " << error.what() << "; guest restored" << endl;
        }
    }

    void CmdDbExportAll(vector<string> args, cli::CommandEnvironment& env, void* context) {
        CmdDbExport(args, env, context, DbBackup::BACKUP_TYPE_EVERYTHING);
    }

    void CmdDbExportRamRom(vector<string> args, cli::CommandEnvironment& env, void* context) {
        CmdDbExport(args, env, context, DbBackup::BACKUP_TYPE_RAM_ROM);
    }

    void CmdDbExportRam(vector<string> args, cli::CommandEnvironment& env, void* context) {
        CmdDbExport(args, env, context, DbBackup::BACKUP_TYPE_RAM);
    }

    void CmdLaunch(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();
        if (!reinterpret_cast<commands::Context*>(context)->soc->GuestServicesSupported()) {
            cout << "not available on this device" << endl;
            return;
        }

        auto ctx = reinterpret_cast<commands::Context*>(context);
        try {
            const auto result = GuestDatabaseOps::Launch(*ctx->soc, args[0]);
            if (result == GuestDatabaseOps::LaunchResult::notReady && frondNative::guestAsleep(*ctx->soc))
                cout << "application could not be launched: the Palm is asleep" << endl;
            else if (result != GuestDatabaseOps::LaunchResult::launched)
                cout << "application could not be launched at this time" << endl;
        } catch (const std::exception& error) { cout << "launch failed: " << error.what() << endl; }
    }

    void CmdSaveNand(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();
        auto* ctx = static_cast<commands::Context*>(context);
        auto* chip = ctx->soc->GetNand();
        if (!chip || !nandRawBytes(chip)) {
            cout << "this device has no NAND image" << endl;
            return;
        }
        if (const char* refusal = nandRawImageRefusal(chip)) {
            cout << refusal << endl;
            return;
        }
        // The raw image, main then spare bytes of each page, as --nand takes it.
        std::ofstream out(args[0], std::ios::binary | std::ios::trunc);
        std::vector<uint8_t> page(nandPageBytes(chip));
        const uint64_t pages = nandRawBytes(chip) / page.size();
        bool ok = bool(out);
        for (uint64_t p = 0; ok && p < pages; ++p)
            ok = nandReadRawPage(chip, uint32_t(p), page.data()) &&
                 bool(out.write(reinterpret_cast<const char*>(page.data()), std::streamsize(page.size())));
        out.close();
        if (ok && out)
            cout << "NAND image saved" << endl;
        else
            cout << "failed to save NAND image" << endl;
    }

    void CmdInputReplay(vector<string> args, cli::CommandEnvironment& env, void* context) {
        if (args.size() != 1) return env.PrintUsage();
        auto* ctx = static_cast<commands::Context*>(context);
        InputReplay replacement;
        string error;
        if (!replacement.Load(args[0], ctx->soc, ctx->screenWidth, ctx->screenHeight, error)) {
            cout << error << endl;
            return;
        }
        ctx->replay = std::move(replacement);
        ctx->replayStartedAt = replayClockUsec(*ctx);
        cout << "input replay loaded" << endl;
    }

    const vector<cli::Command> commandList(
        {{.name = "set-mips",
          .usage = "set-mips <mips>",
          .description = "Set a fixed core clock in MHz.",
          .cmd = CmdSetMips},
         {.name = "speed",
          .usage = "speed [original|1.5x|2x|3x|4x|8x|uncapped]",
          .description = "Show or set the speed: the device's own clock, that clock times a multiplier, or uncapped.",
          .cmd = CmdSpeed},
         {.name = "input-replay",
          .usage = "input-replay <file>",
          .description = "Load pen/key/snapshot events relative to now.",
          .cmd = CmdInputReplay},
         {.name = "wifi-security", .usage = "wifi-security [open|wep|wpa|wpa2|mixed]",
          .description = "Show or set Virtual Wi-Fi security.", .cmd = CmdWifiSecurity},
         {.name = "wifi-security-state", .usage = "wifi-security-state",
          .description = "Show Virtual Wi-Fi security.", .cmd = [](vector<string> args, cli::CommandEnvironment& env, void* context) {
              if (!args.empty()) return env.PrintUsage();
              CmdWifiSecurity({}, env, context);
          }},
         {.name = "wifi-lab", .usage = "wifi-lab signal|loss|online|ap|sleep|trace|rekey|latency|kbps=NUMBER",
          .description = "Change a simulated Wi-Fi condition.", .cmd = CmdWifiLab},
         {.name = "wifi-fault", .usage = "wifi-fault rekey|command|tx-done|data",
          .description = "Rekey or drop the next T|X command reply, transmit interrupt or data frame.", .cmd = CmdWifiFault},
         {.name = "hardware-lab", .usage = "hardware-lab NAME=VALUE",
          .description = "Set a driver test condition for this run.", .cmd = CmdHardwareLab},
         {.name = "network-mode", .usage = "network-mode [disabled|wireless]",
          .description = "Show or set the Virtual Wi-Fi mode.", .cmd = CmdNetworkMode},
         {.name = "save-nand",
          .usage = "save-nand <new NAND image>",
          .description = "Export the current raw NAND, including spare bytes.",
          .cmd = CmdSaveNand},
         {.name = "battery-state", .description = "Show the machine's battery setting.", .cmd = CmdBatteryState},
         {.name = "battery", .usage = "battery <max|level N|host N> [charging|battery]", .description = "Set the machine's battery and external power.", .cmd = CmdBattery},
         {.name = "cf-camera", .usage = "cf-camera [in|out]", .description = "Show, insert or eject the CF camera.", .cmd = CmdCfCamera},
         {.name = "cf-modem", .usage = "cf-modem [in|out]", .description = "Show, insert or eject the CF modem.", .cmd = CmdCfModem},
         {.name = "cf-network",
          .usage = "cf-network [off|ne2000|ethernet|wifi]",
          .description = "Show or set the network card in the iPAQ 210 or CLIE NX73V and NX80V CF slot.",
          .cmd = CmdCfNetwork},
         {.name = "ipaq-wifi",
          .usage = "ipaq-wifi [off|on]",
          .description = "Show or set the virtual Wi-Fi access point for the iPAQ 210.",
          .cmd = CmdIpaqWifi},
         {.name = "ipaq-usb-host",
          .usage = "ipaq-usb-host [off|keyboard|mouse|printer|image|key MODIFIERS USAGE|move BUTTONS DX DY|save PATH]",
          .description = "Manage the iPAQ 210 dock's USB device, enter HID reports or save raw print output.",
          .cmd = CmdIpaqUsbHost},
         {.name = "tosa-jacket",
          .usage = "tosa-jacket [on|off]",
          .description = "Show or set the SL-6000L expansion jacket.",
          .cmd = CmdTosaJacket},
         {.name = "slider",
          .usage = "slider open|closed",
          .description = "Move the Tungsten T, T2, T3 or Zire 71 slider.",
          .cmd = CmdSlider},
         {.name = "cf-card", .usage = "cf-card [in|out]", .description = "Show, insert or eject the CF card.", .cmd = CmdCfCard},
         {.name = "save-cf", .usage = "save-cf <card image>", .description = "Save the CF card.", .cmd = CmdSaveCf},
         {.name = "usb-power", .usage = "usb-power [in|out]", .description = "Show or set USB power on the iPAQ 210.", .cmd = CmdUsbPower},
         {.name = "power-state", .description = "Show standby and the wake count.", .cmd = CmdPowerState},
         {.name = "serialprinter", .usage = "serialprinter [status|clear|save <absolute path>]",
          .description = "Show, clear or save the raw serial printer output.", .cmd = CmdSerialPrinter},
         {.name = "sibo-ssd", .usage = "sibo-ssd [insert <A|B> [name] | eject <A|B> | create <name> <ram|flash1|flash2> <KiB> | import <name> <ram|flash1|flash2|rom> <image>]",
          .description = "Manage SIBO SSDs in the machine's cards folder.", .cmd = CmdSiboSsd},
         {.name = "sibo-ssd-door", .usage = "sibo-ssd-door <open|closed>", .description = "Open or close the SIBO SSD door.", .cmd = CmdSiboSsdDoor},
         {.name = "hold-state", .description = "Show the Hold switch.", .cmd = CmdHoldState},
         {.name = "hold", .usage = "hold <on|off>", .description = "Set the Hold switch.", .cmd = CmdHold},
         {.name = "headphones", .usage = "headphones [in|out]", .description = "Show or set the headphones in the jack.", .cmd = CmdHeadphones},
         {.name = "pcm-capture", .usage = "pcm-capture PATH|off", .description = "Write the board's sound to a raw 44100 Hz stereo file, or stop and summarise.", .cmd = CmdPcmCapture},
         {.name = "mic-tone", .usage = "mic-tone HZ|off", .description = "Use a sine tone as the microphone.", .cmd = CmdMicTone},
         {.name = "cradle-button", .usage = "cradle-button [down|up]", .description = "Show, hold down or let go the cradle's HotSync button.", .cmd = CmdCradleButton},
         {.name = "cradle", .usage = "cradle [attached|detached]", .description = "Show, attach or detach the cradle.", .cmd = CmdCradle},
         {.name = "audio-on", .description = "Enable audio.", .cmd = CmdEnableAudio},
         {.name = "audio-off", .description = "Disable audio.", .cmd = CmdDisableAudio},
         {.name = "unmount", .description = "Unmount SD card.", .cmd = CmdUnmount},
         {.name = "mount",
          .usage = "mount <image> [protected]",
          .description = "Mount an SD card image.",
          .cmd = CmdMount},
         {.name = "sd-take-out",
          .description = "Leave the ejected SD card in the machine folder's card file and empty the slot.",
          .cmd = CmdSdTakeOut},
         {.name = "sd-put-in",
          .usage = "sd-put-in <identity> [protected|writable]",
          .description = "Insert the SD card file in the machine folder.",
          .cmd = CmdSdPutIn},
         {.name = "sd2-take-out",
          .description = "Leave the ejected second SD card in the machine folder's sd2.frondsd and empty the slot.",
          .cmd = CmdSd2TakeOut},
         {.name = "sd2-put-in",
          .usage = "sd2-put-in <identity> [protected|writable]",
          .description = "Insert the second SD card file in the machine folder.",
          .cmd = CmdSd2PutIn},
         {.name = "ms-take-out",
          .description = "Leave the ejected Memory Stick in the machine folder's card file and empty the slot.",
          .cmd = CmdMsTakeOut},
         {.name = "ms-put-in",
          .usage = "ms-put-in <identity> [protected|writable]",
          .description = "Insert the Memory Stick file in the machine folder.",
          .cmd = CmdMsPutIn},
         {.name = "magiccap-card",
          .usage = "magiccap-card insert|package|export <1|2> <file> or eject <1|2>",
          .description = "Manage the Magic Cap SRAM cards.",
          .cmd = CmdMagicCapCard},
         {.name = "magiccap-link",
          .usage = "magiccap-link connect|disconnect|ping|identity|sync|backup or list <0|1|2> or install|delete|restore <index>",
          .description = "Send a command to Frond Link on a Magic Cap machine.",
          .cmd = CmdMagicCapLink},
         {.name = "reset", .description = "Reset Pilot.", .cmd = CmdReset},
         {.name = "reset-no-ext",
          .description = "Reset Pilot w/o loading extensions.",
          .cmd = CmdResetNoExtensions},
         {.name = "reset-hard", .description = "Hard reset Pilot.", .cmd = CmdResetHard},
         {.name = "rotate", .description = "Rotate 90° CCW", .cmd = CmdRotate},
         {.name = "save-session",
          .usage = "save-session <session file> [card image]",
          .description = "Save session.",
          .cmd = CmdSaveSession},
         {.name = "save-sd",
          .usage = "save-sd <card image>",
          .description = "Save SD card.",
          .cmd = CmdSaveSd},
         {.name = "dump-mmu", .description = "Dump MMU mappings.", .cmd = CmdDumpMMU},
         {.name = "os-version", .description = "Retrieve OS version. ", .cmd = CmdOsVersion},
         {.name = "set-auto-off",
          .usage = "set-auto-off <timeout>",
          .description = "Set the auto-off time in seconds until the next reset, 0 for never.",
          .cmd = CmdSetAutoOff},
         {.name = "install",
          .usage = "install <database>",
          .description = "Install database.",
          .cmd = CmdInstall},
         {.name = "db-list", .description = "List databases.", .cmd = CmdDbList},
         {.name = "db-export-all",
          .usage = "db-export-all <file>",
          .description = "Export all databases.",
          .cmd = CmdDbExportAll},
         {.name = "db-export-rom",
          .usage = "db-export-rom <file>",
          .description = "Export RAM and ROM databases (excluding PACE cache).",
          .cmd = CmdDbExportRamRom},
         {.name = "db-export",
          .usage = "db-export <file>",
          .description = "Export all RAM databases (excluding PACE cache).",
          .cmd = CmdDbExportRam},
         {.name = "launch",
          .usage = "launch <name>",
          .description = "Launch app",
          .cmd = CmdLaunch}});
}  // namespace

void commands::Register() { cli::AddCommands(commandList); }
