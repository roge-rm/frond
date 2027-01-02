#pragma once

#include "radio/SimLock.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace frond::nokiaGeos {

class Sim {
    struct Contact {
        std::string first, second;
        bool empty() const { return first.empty() && second.empty(); }
    };

    std::array<Contact, 20> slots{};
    using Lock = frondRadio::SimLock;
    Lock security;
    bool configured = false;

    unsigned used() const {
        return std::count_if(slots.begin(), slots.end(), [](const auto& item) { return !item.empty(); });
    }

public:
    bool isLocked() const { return security.CardState() != Lock::State::Ready; }
    Lock::State cardState() const { return security.CardState(); }
    unsigned tries() const {
        return cardState() == Lock::State::PukNeeded ? security.PukTries(0) : security.PinTries(0);
    }
    void unlock(std::string_view code, std::string_view newPin) {
        if (cardState() == Lock::State::PinNeeded) security.Enter(0, code);
        else if (cardState() == Lock::State::PukNeeded) security.Unblock(0, code, newPin);
    }
    bool changed() const { return configured || used(); }
    void powerCycle() { security.Reset(); }

    template <class Archive> void stateFields(Archive& a, bool legacy = false) {
        if (legacy) {
            std::string code;
            bool request = false, locked = false;
            a.DoString(code, 8).DoBool(request).DoBool(locked);
            security = {};
            a.Require((!locked || request) &&
                      security.Change(0, frondRadio::VirtualSim::pin, code) == Lock::Result::Ok &&
                      security.Enable(request, code) == Lock::Result::Ok, "GEOS SIM PIN");
            if (locked) security.Reset();
            configured = request || code != frondRadio::VirtualSim::pin;
        } else {
            a.DoBool(configured);
            a.Require(security.Archive(a), "GEOS SIM security");
        }
        for (auto& item : slots)
            a.DoString(item.first, 30).DoString(item.second, 30)
                .Require(item.first.find('\0') == item.first.npos && item.second.find('\0') == item.second.npos,
                         "GEOS SIM contact");
    }

    template <class Reply>
    void answer(bool fbus, unsigned id, const uint8_t* data, size_t size, Reply reply,
                const std::vector<std::string>& book = {}) {
        size_t pos = 0;
        auto field = [&](std::string& text) {
            if (pos >= size) return false;
            const unsigned count = data[pos++];
            if (count > 30 || count > size - pos) return false;
            text.assign(reinterpret_cast<const char*>(data + pos), count);
            pos += count;
            return text.find('\0') == text.npos;
        };
        const auto state = security.CardState();
        const bool locked = isLocked();
        const bool needsPuk = state == Lock::State::PukNeeded;
        auto update = [&](Lock next, Lock::Result result, std::vector<uint8_t> fields) {
            fields[0] = result == Lock::Result::Ok ? 1 : 2;
            if (!reply(id + 1, fields)) return;
            security = next;
            configured = true;
            if (!needsPuk && security.CardState() == Lock::State::PukNeeded) reply(12040, {});
        };
        if (id == 13001 && !size) {
            const uint8_t status = state == Lock::State::Blocked ? 0x22 : needsPuk ? 3 : locked ? 2 : 1;
            if (reply(13002, {1, status, 0, 0, 0, 0, 0, 0}) && locked && status != 0x22)
                reply(needsPuk ? 12040 : 12030, {});
        } else if ((id == 12001 || id == 12070) && size && data[0] == 3) {
            ++pos;
            std::string oldCode, next;
            if (!field(oldCode) || ((fbus || id == 12070) && !field(next)) || pos != size ||
                (id == 12001 && !next.empty())) return;
            auto card = security;
            const auto result = locked ? Lock::Result::Wrong :
                id == 12001 ? card.Enter(0, oldCode) : card.Change(0, oldCode, next);
            update(card, result, {0, 3});
        } else if (id == 12060 && !size) {
            reply(12062, {1, uint8_t(security.Enabled())});
        } else if (id == 12041 && needsPuk) {
            std::string puk, next;
            if (!field(puk) || !field(next) || pos != size) return;
            auto card = security;
            const auto result = card.Unblock(0, puk, next);
            update(card, result, {0});
        } else if (id == 12061 || id == 12031) {
            std::string pin;
            if (id == 12061) {
                if (!size || data[0] > 1) return;
                ++pos;
            }
            if (!field(pin) || pos != size) return;
            auto card = security;
            if (id == 12031) {
                const auto result = card.Enter(0, pin);
                update(card, result, {0});
            } else {
                const auto result = locked ? Lock::Result::Wrong : card.Enable(data[0], pin);
                update(card, result, {0, uint8_t(card.Enabled())});
            }
        } else if (!fbus && id == 6017 && !size) {
            reply(6018, {uint8_t(locked ? 0x22 : 1), 0, uint8_t(book.empty() ? 0 : slots.size()),
                         0, uint8_t(locked ? 0 : book.size())});
        } else if (!fbus && id == 6013 && size == 3 && data[0] == 1 && !data[1]) {
            const unsigned slot = data[2];
            if (!slot || slot > slots.size()) return;
            if (locked || slot > book.size()) {
                reply(6014, {1, 0, uint8_t(slot), uint8_t(locked ? 0x22 : 9), 0, 0});
                return;
            }
            // The E3G cover stores only a number. Use it for the label too.
            const auto& number = book[slot - 1];
            std::vector<uint8_t> fields{1, 0, uint8_t(slot), 1};
            for (unsigned i = 0; i < 2; ++i) {
                fields.push_back(number.size());
                fields.insert(fields.end(), number.begin(), number.end());
            }
            reply(6014, fields);
        } else if (fbus && id == 6101 && !size) {
            reply(6102, {uint8_t(locked ? 0x22 : 1), 0, uint8_t(slots.size()), 0, uint8_t(locked ? 0 : used()), 0, 0, 0});
        } else if (fbus && (id == 6111 || id == 6121) && size >= 2) {
            const unsigned slot = data[0] * 256u + data[1];
            if (!slot || slot > slots.size()) return;
            auto& item = slots[slot - 1];
            if (id == 6121) {
                Contact next;
                pos = 2;
                if (!field(next.first) || !field(next.second) || pos != size) return;
                if (reply(6122, {uint8_t(locked ? 0x22 : 1), 0, uint8_t(slot)}) && !locked) item = next;
            } else if (size == 2) {
                std::vector<uint8_t> fields{uint8_t(locked ? 0x22 : 1), 0, uint8_t(slot)};
                for (const auto* text : {&item.first, &item.second}) {
                    fields.push_back(locked ? 0 : text->size());
                    if (!locked) fields.insert(fields.end(), text->begin(), text->end());
                }
                reply(6112, fields);
            }
        }
    }
};

}  // namespace frond::nokiaGeos
