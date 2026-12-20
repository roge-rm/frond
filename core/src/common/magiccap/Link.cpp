#include "Link.h"

#include <algorithm>
#include <utility>

namespace MagicCap {
namespace {
constexpr char signOnBytes[] = "FRND";
}

void Link::reset() { *this = Link{}; }

bool Link::canBegin() const {
    return ready() && phase == Phase::idle && !reply && sending == request.size() + requestBody.size();
}

void Link::start(Operation selected) {
    operation = selected;
    sending = receiving = 0;
    building = {};
    phase = Phase::header;
}

void Link::finish(bool ok) {
    if (!ok) building = {};
    building.ok = ok;
    reply.emplace(std::move(building));
    phase = Phase::idle;
}

bool Link::begin(Operation selected, uint8_t argument) {
    if (!canBegin()) return false;

    switch (selected) {
        case Operation::ping:
            request = {'P', 'I', 'N', 'G'};
            prefix = {'P', 'O', 'N', 'G'};
            break;
        case Operation::list:
            if (argument > secondSlot) return false;
            request = {'L', 'S', 'T', uint8_t('0' + argument)};
            prefix = {'L', 'S', 'T', 0};
            break;
        case Operation::install:
            if (argument == 0 || argument == 255) return false;
            request = {'C', 'P', 'Y', argument};
            prefix = {'C', 'P', 'Y', 0};
            break;
        case Operation::remove:
            if (argument == 0 || argument == 255) return false;
            request = {'D', 'E', 'L', argument};
            prefix = {'D', 'E', 'L', 0};
            break;
        case Operation::backup:
            request = {'B', 'A', 'K', '2'};
            prefix = {'B', 'A', 'K', 0};
            break;
        case Operation::restore:
            if (argument == 0 || argument == 255) return false;
            request = {'R', 'S', 'T', argument};
            prefix = {'R', 'S', 'T', 0};
            break;
        case Operation::readPim:
        case Operation::writePim: return false;
    }

    requestBody.clear();
    start(selected);
    return true;
}

bool Link::beginReadPim(PimCollection collection, uint16_t position) {
    if (!canBegin() || (position == 0) != (collection == PimCollection::identity))
        return false;

    switch (collection) {
        case PimCollection::identity:
        case PimCollection::memos: pimExpectedFields = 2; break;
        case PimCollection::contacts: pimExpectedFields = 4; break;
        case PimCollection::calendar:
        case PimCollection::tasks: pimExpectedFields = 5; break;
        default: return false;
    }
    const auto selector = static_cast<uint8_t>(collection);
    request = {'P', selector, uint8_t(position >> 8), uint8_t(position)};
    prefix = {'P', char(selector), 0, 0};
    pimBytesRead = 0;
    requestBody.clear();
    start(Operation::readPim);
    return true;
}

bool Link::beginWritePimTitle(PimCollection collection, uint32_t id, std::u16string_view title) {
    if (title.empty() || title.size() > 1021 ||
        std::any_of(title.begin(), title.end(), [](char16_t ch) { return ch >= 0xd800 && ch <= 0xdfff; }))
        return false;

    return beginPimEdit(collection, id, title);
}

bool Link::beginWriteDatebook(PimCollection collection, uint32_t id, const DatebookFields& fields) {
    if (!canBegin() || (collection != PimCollection::calendar && collection != PimCollection::tasks) ||
        fields.title.empty() || fields.startDate < 0 || fields.endDate < 0 || fields.endDate != fields.deadline ||
        (collection == PimCollection::calendar && fields.checked))
        return false;

    const auto validText = [](std::u16string_view text) {
        return text.size() <= 1005 && std::none_of(text.begin(), text.end(), [](char16_t ch) {
            return ch >= 0xd800 && ch <= 0xdfff;
        });
    };
    if (!validText(fields.title) || !validText(fields.place) || !validText(fields.notes) ||
        fields.title.size() + fields.place.size() + fields.notes.size() > 1005)
        return false;

    const int selector = collection == PimCollection::calendar ? 'e' : 't';
    requestBody.clear();
    const auto word = [&](uint32_t value) {
        requestBody.insert(requestBody.end(), {uint8_t(value >> 24), uint8_t(value >> 16),
                                               uint8_t(value >> 8), uint8_t(value)});
    };
    word(id);
    word(fields.startDate);
    word(fields.endDate);
    word(fields.deadline);
    word(fields.startTime);
    word(fields.endTime);
    word((fields.specificTime ? 1 : 0) | (fields.checked ? 2 : 0));
    for (const auto* text : {&fields.title, &fields.place, &fields.notes}) {
        requestBody.push_back(uint8_t(text->size() >> 8));
        requestBody.push_back(uint8_t(text->size()));
        for (char16_t ch : *text) {
            requestBody.push_back(uint8_t(ch >> 8));
            requestBody.push_back(uint8_t(ch));
        }
    }
    const auto length = requestBody.size();
    request = {'U', uint8_t(selector), uint8_t(length >> 8), uint8_t(length)};
    prefix = {'U', char(selector), 0, 0};
    pimExpectedFields = 1;
    pimBytesRead = 0;
    start(Operation::writePim);
    return true;
}

bool Link::beginRemovePim(PimCollection collection, uint32_t id) {
    return id != 0 && beginPimEdit(collection, id, {});
}

bool Link::beginPimEdit(PimCollection collection, uint32_t id, std::u16string_view title) {
    if (!canBegin()) return false;
    switch (collection) {
        case PimCollection::contacts:
        case PimCollection::calendar:
        case PimCollection::tasks:
        case PimCollection::memos: break;
        default: return false;
    }
    const auto selector = static_cast<uint8_t>(collection);
    const auto length = 6 + 2 * title.size();
    request = {'U', selector, uint8_t(length >> 8), uint8_t(length)};
    requestBody = {uint8_t(id >> 24), uint8_t(id >> 16), uint8_t(id >> 8), uint8_t(id),
                   uint8_t(title.size() >> 8), uint8_t(title.size())};
    requestBody.reserve(length);
    for (const auto ch : title) {
        requestBody.push_back(uint8_t(ch >> 8));
        requestBody.push_back(uint8_t(ch));
    }
    prefix = {'U', char(selector), 0, 0};
    pimExpectedFields = 1;
    pimBytesRead = 0;
    start(Operation::writePim);
    return true;
}

bool Link::nextByte(uint8_t& byte) {
    if (sending == request.size() + requestBody.size()) return false;
    byte = sending < request.size() ? request[sending] : requestBody[sending - request.size()];
    ++sending;
    return true;
}

void Link::receive(uint8_t byte) {
    if (!ready()) {
        if (byte == signOnBytes[signOn])
            ++signOn;
        else
            signOn = byte == signOnBytes[0];
        return;
    }

    const bool pim = operation == Operation::readPim || operation == Operation::writePim;
    switch (phase) {
        case Phase::idle: break;
        case Phase::header: {
            const unsigned length =
                pim ? 2 : operation == Operation::ping ? 4 : 3;
            if (byte != prefix[receiving]) {
                finish(false);
            } else if (++receiving == length) {
                if (operation == Operation::ping)
                    finish(true);
                else
                    phase = pim ? Phase::pimStatus : Phase::count;
            }
            break;
        }
        case Phase::count:
            if (operation != Operation::list) {
                finish(byte == 0);
            } else if (byte == 255) {
                finish(false);
            } else if (byte == 0) {
                finish(true);
            } else {
                namesLeft = byte;
                phase = Phase::nameLength;
            }
            break;
        case Phase::nameLength:
            nameBytesLeft = byte;
            building.names.emplace_back();
            if (!nameBytesLeft && --namesLeft == 0)
                finish(true);
            else
                phase = nameBytesLeft ? Phase::nameBytes : Phase::nameLength;
            break;
        case Phase::nameBytes:
            building.names.back().push_back(char(byte));
            if (--nameBytesLeft == 0) {
                if (--namesLeft == 0)
                    finish(true);
                else
                    phase = Phase::nameLength;
            }
            break;
        case Phase::pimStatus:
            if (byte > 1 || (byte == 1 && (request[1] == 'D' || operation == Operation::writePim))) {
                finish(false);
            } else {
                building.endOfCollection = byte == 1;
                phase = Phase::pimCount;
            }
            break;
        case Phase::pimCount:
            if (building.endOfCollection) {
                finish(byte == 0);
            } else if (byte != pimExpectedFields) {
                finish(false);
            } else {
                pimFieldsLeft = byte;
                phase = Phase::pimLengthHigh;
            }
            break;
        case Phase::pimLengthHigh:
            pimSize = unsigned(byte) << 8;
            phase = Phase::pimLengthLow;
            break;
        case Phase::pimLengthLow:
            pimSize |= byte;
            pimBytesRead += pimSize;
            if (pimBytesRead > 8192 + 32 || (operation == Operation::writePim && pimSize != 4)) {
                finish(false);
            } else {
                building.fields.emplace_back();
                if (pimSize != 0) {
                    building.fields.back().reserve(pimSize);
                    phase = Phase::pimBytes;
                } else if (--pimFieldsLeft == 0) {
                    finish(true);
                } else {
                    phase = Phase::pimLengthHigh;
                }
            }
            break;
        case Phase::pimBytes:
            building.fields.back().push_back(byte);
            if (--pimSize == 0) {
                if (--pimFieldsLeft == 0)
                    finish(true);
                else
                    phase = Phase::pimLengthHigh;
            }
            break;
    }
}

std::optional<Link::Reply> Link::takeReply() {
    return std::exchange(reply, std::nullopt);
}

}  // namespace MagicCap
