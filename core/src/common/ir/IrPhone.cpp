#include "IrPhone.h"

namespace frondIr {

using frondModem::HayesModem;

namespace {
constexpr char request[] = "CLIENT", reply[] = "CLIENTSERVER";
constexpr size_t requestSize = sizeof(request) - 1, replySize = sizeof(reply) - 1;
}  // namespace

IrPhone::IrPhone(frondModem::ModemLine& line) : IrPhone(line, Options{}) {}

namespace {
// The phone dials its data number whatever the guest gives, an empty number included.
HayesModem::Options PhoneModem(HayesModem::Options options) {
    options.dialWithoutNumber = true;
    return options;
}
}  // namespace

IrPhone::IrPhone(frondModem::ModemLine& line, Options options)
    : modem(line, PhoneModem(options.modem)),
      direct(options.direct),
      lmp(lap),
      lap(lmp, options.lap),
      ias(lmp),
      comm(lmp, ias, *this, options.lap.nickname) {}

std::string IrPhone::Describe() const {
    if (route == Route::Direct) return "phone direct";
    switch (modem.GetState()) {
        case HayesModem::State::Dialling: return "phone dialling";
        case HayesModem::State::Online:
        case HayesModem::State::OnlineCommand: return "phone online " + std::to_string(modem.LineSpeed());
        default: return lap.Connected() ? "phone linked" : "phone idle";
    }
}

void IrPhone::Service(uint64_t now) {
    if (route == Route::Direct) {
        direct->Service(now);
        if (!direct->Carrier(now)) EndDirect();
    }
    modem.Service(now);
    lap.Service(now);
}

bool IrPhone::CallDropped(const std::string& saved) {
    // Checked on a scratch modem, so bad text is refused now rather than at the next open.
    struct NoLine : frondModem::ModemLine {
        void Answer(uint64_t) override {}
        void HangUp() override {}
        void FromModem(const uint8_t*, size_t, uint64_t) override {}
        size_t ToModem(uint8_t*, size_t, uint64_t) override { return 0; }
        bool Carrier(uint64_t) const override { return false; }
    } none;
    HayesModem check(none);
    droppedCall.clear();
    if (!check.LineDropped(saved, 0)) return false;
    droppedCall = saved;
    return true;
}

// The phone's modem is on while the guest has the IrCOMM port open; closing it ends the call.
void IrPhone::ResetRoute() {
    route = direct ? Route::Undecided : Route::Modem;
    matched = replied = 0;
    afterDirect = inFrame = false;
}

// A direct session over (DTR dropped, or the server gave up): the next CLIENT starts a new one.
// Leftover PPP framing is skipped until then, and anything else still goes to the modem.
void IrPhone::EndDirect() {
    direct->HangUp();
    ResetRoute();
    afterDirect = true;
}

void IrPhone::Opened(uint64_t now) {
    ResetRoute();
    cdDropped = !droppedCall.empty() && modem.LineDropped(droppedCall, now);
    droppedCall.clear();
    if (!cdDropped) modem.SetPower(true, now);
}

uint8_t IrPhone::OpenedDeltas(uint64_t now) {
    const bool dropped = cdDropped;
    cdDropped = false;
    return dropped ? uint8_t(cd >> 4) : 0;
}

void IrPhone::Closed(uint64_t now) {
    if (route == Route::Direct) direct->HangUp();
    ResetRoute();
    modem.SetPower(false, now);
}

void IrPhone::FromGuest(const uint8_t* data, size_t size, uint64_t now) {
    if (route == Route::Direct && !direct->Carrier(now)) EndDirect();
    if (route == Route::Undecided) {
        size_t i = 0;
        if (afterDirect) {
            // Between 0x7e flags is PPP from the session that ended.
            while (i < size && matched == 0 && (inFrame || data[i] == 0x7e)) {
                if (data[i] == 0x7e) inFrame = !inFrame;
                ++i;
            }
            if (i == size) return;
            afterDirect = false;
        }
        while (i < size && matched < requestSize && data[i] == uint8_t(request[matched])) ++i, ++matched;
        if (matched == requestSize) {
            // A null-modem client: the line answers now, as a cable has no dialling.
            route = Route::Direct;
            direct->Answer(now);
        } else if (i < size) {
            // Not CLIENT: what was held back and the rest are for the modem.
            route = Route::Modem;
            modem.Write(reinterpret_cast<const uint8_t*>(request), matched, now);
        }
        data += i;
        size -= i;
        if (!size) return;
    }
    if (route == Route::Direct) direct->FromModem(data, size, now);
    else modem.Write(data, size, now);
}

size_t IrPhone::ToGuest(uint8_t* data, size_t max, uint64_t now) {
    if (route == Route::Direct) {
        size_t n = 0;
        while (n < max && replied < replySize) data[n++] = uint8_t(reply[replied++]);
        // CLIENTSERVER goes in an SDU of its own, before the server's first PPP bytes.
        if (n) return n;
        direct->Service(now);
        return n + direct->ToModem(data + n, max - n, now);
    }
    modem.Service(now);
    return modem.Read(data, max);
}

void IrPhone::GuestLines(bool dtr, bool rts, uint64_t now) {
    // DTR dropping ends a direct link as it would hang up a cable's far end.
    if (route == Route::Direct && !dtr) {
        EndDirect();
    }
    modem.SetDTR(dtr, now);
}

uint8_t IrPhone::Lines(uint64_t now) {
    // A null-modem cable carries the far end's DTR to CD: up while the far end keeps the link.
    if (route == Route::Direct) return cts | dsr | (direct->Carrier(now) ? cd : 0);
    const auto state = modem.GetState();
    const bool carrier = state == HayesModem::State::Online || state == HayesModem::State::OnlineCommand;
    return cts | dsr | (carrier ? cd : 0);
}

}  // namespace frondIr
