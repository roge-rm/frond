#include "MagicCapLinkSession.h"

#include <utility>

#include "magiccap_machine.h"

namespace MagicCap {

LinkSession::LinkSession(SonyMachine& machine) : machine(machine) {}

LinkSession::~LinkSession() { detach(); }

bool LinkSession::attach(std::string& error) {
    if (attached) {
        error.clear();
        return true;
    }
    link.reset();
    auto& wire = machine.magicBusSerialPort();
    attached = wire.Attach(
        [](void* context) -> uint_fast16_t {
            uint8_t byte{};
            return static_cast<LinkSession*>(context)->link.nextByte(byte) ? byte : hostUartNone;
        },
        [](uint_fast16_t byte, void* context) {
            static_cast<LinkSession*>(context)->link.receive(byte);
        },
        nullptr, [](void* context) { static_cast<LinkSession*>(context)->attached = false; }, this);
    if (!attached) {
        error = "The Magic Bus serial port is already in use or unavailable.";
        return false;
    }
    if (!wire.SetInputs(hostUartCts | hostUartDsr | hostUartDcd)) {
        detach();
        error = "The Magic Bus serial port did not accept its host inputs.";
        return false;
    }
    error.clear();
    return true;
}

void LinkSession::detach() {
    if (attached) machine.magicBusSerialPort().Detach();
    attached = false;
    link.reset();
}

bool LinkSession::request(Link::Operation operation, uint8_t argument, Link::Reply& reply,
                          std::string& error) {
    if (!ready()) {
        error = "Open Frond Link on the Magic Cap device first.";
        return false;
    }

    error.clear();
    reply = {};
    const bool mutating = operation != Link::Operation::ping && operation != Link::Operation::list;
    std::vector<uint8_t> checkpoint;
    if (mutating && !machine.saveState(checkpoint, error)) return false;
    const auto previousLink = link;
    if (!link.begin(operation, argument)) {
        error = "Invalid Magic Cap link request.";
        return false;
    }

    if (!waitForReply(mutating, previousLink, checkpoint, reply, error)) return false;
    if (operation == Link::Operation::restore) machine.setSyncCheckpoint({});
    return true;
}

bool LinkSession::readIdentity(std::string& id, std::vector<uint8_t>& owner, std::string& error) {
    if (!ready()) {
        error = "Open Frond Link on the Magic Cap device first.";
        return false;
    }
    if (!link.beginReadPim(Link::PimCollection::identity, 0)) {
        error = "Invalid Magic Cap identity request.";
        return false;
    }

    Link::Reply reply;
    error.clear();
    if (!waitForReply(false, {}, {}, reply, error)) return false;
    if (reply.fields.size() != 2 || reply.fields[0].size() % 2 != 0) {
        error = "Magic Cap returned an invalid owner name.";
        return false;
    }

    // Astro's emulated hardware serial number is unset. Assign the unit ID
    // once and carry it in the live session alongside the guest's owner card.
    id = machine.syncIdentity();
    owner = std::move(reply.fields[0]);
    return true;
}

bool LinkSession::syncProfile(const frondSync::SyncOptions& options, frondSync::PimSyncCounts& counts,
                              std::string& error) {
    std::string communicator;
    std::vector<uint8_t> owner, checkpoint;
    if (!readIdentity(communicator, owner, error) || !machine.saveState(checkpoint, error))
        return false;
    const auto previousLink = link;
    const auto exchange = [&](const std::function<bool(Link&)>& prepare, Link::Reply& reply,
                              std::string& reason) {
        reason.clear();
        if (!prepare(link)) {
            reason = "Invalid Magic Cap sync request.";
            return false;
        }
        return waitForReply(false, {}, {}, reply, reason);
    };
    auto stamp = machine.syncCheckpoint();
    if (frondSync::SyncMagicCap(options, communicator, owner, exchange, counts, error, stamp)) {
        machine.setSyncCheckpoint(std::move(stamp));
        return true;
    }
    std::string reason;
    detach();
    if (!machine.loadState(checkpoint.data(), checkpoint.size(), reason)) {
        error += " The previous state could not be restored. " + reason;
        return false;
    }
    if (attach(reason)) link = previousLink;
    else error += " " + reason;
    return false;
}

bool LinkSession::waitForReply(bool mutating, const Link& previousLink,
                               const std::vector<uint8_t>& checkpoint, Link::Reply& reply,
                               std::string& error) {
    // Wait for at most 16 guest seconds, including time in LPSTOP.
    uint64_t clocks = 0;
    const uint64_t limit = uint64_t(machine.clockHz()) * 16;
    while (attached && clocks < limit) {
        const auto step = machine.step(512);
        if (auto result = link.takeReply()) {
            if (result->ok) {
                reply = std::move(*result);
                error.clear();
                return true;
            }
            error = "Magic Cap rejected the command.";
            return false;
        }
        if (!step.cycles || step.result == M68k32::StepResult::halted ||
            step.result == M68k32::StepResult::debugStop) {
            error = "The Magic Cap device stopped while running the command.";
            break;
        }
        clocks += step.cycles;
    }
    if (error.empty()) error = "The Magic Cap link did not reply.";
    if (mutating) {
        std::string reason;
        if (!machine.loadState(checkpoint.data(), checkpoint.size(), reason)) {
            error += " The previous state could not be restored. " + reason;
            detach();
            return false;
        }
        if (attach(reason)) link = previousLink;
        else error += " " + reason;
    } else {
        // A late reply must not be interpreted as the answer to a new command.
        detach();
    }
    return false;
}

}  // namespace MagicCap
