#ifndef FROND_GUEST_TRIALS_H
#define FROND_GUEST_TRIALS_H

#include <algorithm>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "Commands.h"
#include "guest_tools/GuestJobs.h"
#include "guest_tools/ToolText.h"

// The socket commands for repeatable runs of the guest: checkpoints held in memory, holding the guest, input at exact
// cycles and running without host waits. The machine does the work through SoC. On the emulation thread.
class GuestTrials {
   public:
    using Reply = frondTools::Profiler::Reply;

    // Nothing for a command that isn't one of these.
    std::optional<Reply> command(commands::Context& ctx, const std::string& name, const std::string& argument) {
        if (name.rfind("checkpoint-", 0) == 0) return checkpoint(ctx, name.substr(11), argument);
        if (name == "guest-hold" || name == "guest-run") {
            ctx.guestHeld = name == "guest-hold";
            return Reply{true, name, time(ctx)};
        }
        if (name.rfind("input-at", 0) == 0 || name == "input-state" || name == "input-drop") {
            auto* input = ctx.soc->TimedInput();
            if (!input) return Reply{false, "unsupported", "Timed input is unavailable for this machine."};
            if (name == "input-state") return input->state(argument);
            if (name == "input-drop") input->drop();
            else if (const auto error = arm(ctx, *input, argument); !error.empty()) return Reply{false, "argument", error};
            return input->state({});
        }
        if (name == "host-wait") {
            if (!argument.empty() && argument != "on" && argument != "off") return Reply{false, "argument", "Use on or off."};
            if (argument == "off" && !ctx.mainLoop.EmulatedTime()) return Reply{false, "unsupported", "Start Frond with --emulated-time."};
            if (!argument.empty()) ctx.mainLoop.SetHostWait(argument == "on");
            return Reply{true, name, ctx.mainLoop.HostWait() ? "on" : "off"};
        }
        return {};
    }

   private:
    static constexpr size_t maxCheckpoints = 8;
    struct Checkpoint {
        std::string name, about;
        std::shared_ptr<const void> state;
    };
    std::vector<Checkpoint> checkpoints;

    static std::string time(commands::Context& ctx) {
        auto* profiler = ctx.soc->GuestProfiler();
        return (profiler ? "cycle=" + std::to_string(profiler->cycles()) + ' ' : std::string()) +
               "ns=" + std::to_string(ctx.soc->GetTime()) + " held=" + (ctx.guestHeld ? "1" : "0");
    }

    static std::string arm(commands::Context& ctx, frondTools::TimedInput& input, const std::string& argument) {
        frondTools::TimedInput::Start start;
        std::string file, error;
        if (!input.parse(argument, start, file, error)) return error;
        InputReplay replay;
        std::vector<frondTools::TimedInput::Event> events;
        if (replay.Load(file, ctx.soc, ctx.screenWidth, ctx.screenHeight, error) && replay.Timed(*ctx.soc, events, error))
            input.arm(start, std::move(events), error);
        return error;
    }

    Reply checkpoint(commands::Context& ctx, const std::string& action, const std::string& argument) {
        const auto code = "checkpoint-" + action;
        if (!ctx.soc->CheckpointsSupported()) return {false, "unsupported", "Checkpoints are unavailable for this machine."};
        if (action == "list") {
            std::string lines;
            for (const auto& each : checkpoints) lines += each.name + ' ' + each.about + '\n';
            return {true, code, lines};
        }
        std::istringstream words(argument);
        std::string name, error;
        bool hold = false, keepCard = false;
        words >> name;
        for (std::string word; words >> word;) {
            if (word == "hold" && action != "drop") hold = true;
            else if (word == "card=keep" && action == "restore") keepCard = true;
            else return {false, "argument", "Unknown setting " + word + '.'};
        }
        if (name.empty() || name.size() > frondTools::Profiler::maxName ||
            !std::all_of(name.begin(), name.end(), [](char c) { return c > ' ' && c < 0x7f; }))
            return {false, "argument", "Name the checkpoint."};
        const auto found = std::find_if(checkpoints.begin(), checkpoints.end(), [&](const auto& each) { return each.name == name; });
        if (action == "take") {
            if (!ctx.replay.Finished()) return {false, "busy", "Wait for the input replay to finish."};
            if (found == checkpoints.end() && checkpoints.size() >= maxCheckpoints) return {false, "limit", "Drop a checkpoint first."};
            auto state = ctx.soc->TakeCheckpoint(error);
            if (!state) return {false, "busy", error};
            if (hold) ctx.guestHeld = true;
            auto about = time(ctx);
            about.resize(about.rfind(" held="));
            // Taking a name again replaces it.
            if (found != checkpoints.end()) *found = {name, about, std::move(state)};
            else checkpoints.push_back({name, about, std::move(state)});
            return {true, code, "name=" + name + ' ' + time(ctx)};
        }
        if (action != "restore" && action != "drop") return {false, "unsupported", "Unknown checkpoint command."};
        if (found == checkpoints.end()) return {false, "unknown-checkpoint", "There is no checkpoint " + name + '.'};
        if (action == "drop") {
            checkpoints.erase(found);
            return {true, code, "name=" + name};
        }
        if (!ctx.soc->RestoreCheckpoint(found->state.get(), keepCard, error)) return {false, "busy", error};
        // A replay by host slices belongs to the run that was left.
        if (!ctx.replay.Finished()) ctx.replay = InputReplay();
        if (hold) ctx.guestHeld = true;
        auto text = "name=" + name + ' ' + time(ctx) + " card=" + (keepCard ? "kept" : "restored");
        if (auto* profiler = ctx.soc->GuestProfiler()) {
            profiler->log(code + ' ' + name);
            text += " event=" + std::to_string(profiler->nextEventNumber() - 1);
        }
        if (auto* jobs = ctx.soc->GuestJobs(); jobs && jobs->current()) text += " job=" + std::to_string(jobs->current());
        return {true, code, text};
    }
};

#endif
