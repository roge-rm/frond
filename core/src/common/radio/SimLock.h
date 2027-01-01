#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "radio/VirtualSim.h"

namespace frondRadio {

// The virtual SIM's two PINs with their PUKs and how many tries are left.
class SimLock {
public:
    enum class State : uint8_t { Ready, PinNeeded, PukNeeded, Blocked };
    enum class Result : uint8_t { Ok, Wrong, NoTries };
    static constexpr uint8_t pinTries = 3, pukTries = 10;

    // Whether the card asks for its PIN when the phone starts. Off on a new card.
    bool Enabled() const { return enabled; }
    State CardState() const {
        if (!codes[0].puk) return State::Blocked;
        if (!codes[0].pin) return State::PukNeeded;
        return enabled && !entered ? State::PinNeeded : State::Ready;
    }
    uint8_t PinTries(unsigned pin) const { return codes[pin].pin; }
    uint8_t PukTries(unsigned pin) const { return codes[pin].puk; }
    // The card loses its power.
    void Reset() { entered = false; }

    Result Enter(unsigned pin, std::string_view code) {
        const auto result = Check(codes[pin], code);
        if (result == Result::Ok && pin == 0) entered = true;
        return result;
    }
    Result Enable(bool on, std::string_view code) {
        const auto result = Enter(0, code);
        if (result == Result::Ok) enabled = on;
        return result;
    }
    Result Change(unsigned pin, std::string_view old, std::string_view next) {
        if (!Valid(next)) return Result::Wrong;
        const auto result = Enter(pin, old);
        if (result == Result::Ok) Store(codes[pin], next);
        return result;
    }
    Result Unblock(unsigned pin, std::string_view puk, std::string_view next) {
        auto& code = codes[pin];
        if (!code.puk) return Result::NoTries;
        if (!Valid(next)) return Result::Wrong;
        if (puk != VirtualSim::puk) return --code.puk ? Result::Wrong : Result::NoTries;
        code.pin = pinTries;
        code.puk = pukTries;
        Store(code, next);
        if (pin == 0) entered = true;
        return Result::Ok;
    }

    template <typename A> bool Archive(A& a) {
        a.DoBool(enabled).DoBool(entered);
        for (auto& code : codes) {
            a.DoBuffer(code.digits.data(), code.digits.size()).Do8(code.pin).Do8(code.puk);
            if (!Valid(Text(code)) || code.pin > pinTries || code.puk > pukTries) return false;
        }
        return true;
    }

private:
    struct Code {
        std::array<char, 8> digits{};  // Ends with 0 when shorter.
        uint8_t pin = pinTries, puk = pukTries;
    };
    static std::string_view Text(const Code& code) {
        const std::string_view all(code.digits.data(), code.digits.size());
        return all.substr(0, all.find('\0'));
    }
    static bool Valid(std::string_view code) {
        return code.size() >= 4 && code.size() <= 8 && code.find_first_not_of("0123456789") == code.npos;
    }
    static void Store(Code& code, std::string_view text) {
        code.digits = {};
        for (size_t i = 0; i < text.size(); ++i) code.digits[i] = text[i];
    }
    static Result Check(Code& code, std::string_view text) {
        if (!code.pin) return Result::NoTries;
        if (text != Text(code)) return --code.pin ? Result::Wrong : Result::NoTries;
        code.pin = pinTries;
        return Result::Ok;
    }
    static Code New(std::string_view pin) {
        Code code;
        Store(code, pin);
        return code;
    }
    std::array<Code, 2> codes{New(VirtualSim::pin), New(VirtualSim::pin2)};
    bool enabled = false;
    bool entered = false;
};

}
