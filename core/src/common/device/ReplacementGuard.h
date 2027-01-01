#ifndef FROND_REPLACEMENT_GUARD_H
#define FROND_REPLACEMENT_GUARD_H

#include <cstdint>

namespace frondDevice {

// One installer invocation. A new install has no confirmed database (id zero).
class ReplacementGuard {
    uint16_t card;
    uint32_t id;
    bool requested{};

   public:
    bool refused{}, deleted{};

    ReplacementGuard(uint16_t card, uint32_t id) : card(card), id(id) {}
    bool Permit(uint16_t targetCard, uint32_t targetId) {
        if (requested || !id || card != targetCard || id != targetId) refused = true;
        requested = true;
        return !refused;
    }
};

}  // namespace frondDevice

#endif
