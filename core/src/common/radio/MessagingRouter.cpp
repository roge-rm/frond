#include "MessagingRouter.h"

#include <algorithm>
#include <utility>

namespace frondRadio {

std::string MessagingRouter::CanonicalNumber(std::string_view number) {
    if (number.empty()) return {};
    const bool international = number.front() == '+';
    if (international) number.remove_prefix(1);
    if (number.empty() || number.size() > 15 || number.front() == '0' ||
        number.find_first_not_of("0123456789") != number.npos) return {};
    if (!international && number.size() == 10) return "+1" + std::string(number);
    return "+" + std::string(number);
}

bool MessagingRouter::Configure(std::string_view number, MessagingCapabilities capabilities) {
    auto canonical = CanonicalNumber(number);
    if (canonical.empty()) return false;
    const std::lock_guard lock(mutex);
    routes[std::move(canonical)].capabilities = capabilities;
    return true;
}

MessagingRouter::Result MessagingRouter::Submit(std::string_view destination, MessageKind kind,
                                                std::vector<uint8_t> pdu) {
    const auto canonical = CanonicalNumber(destination);
    const std::lock_guard lock(mutex);
    const auto found = routes.find(canonical);
    if (found == routes.end()) return Result::UnknownNumber;
    auto& route = found->second;
    const bool enabled = kind == MessageKind::Sms ? route.capabilities.sms : route.capabilities.mms;
    if (!enabled || route.queue.size() >= 64 || pdu.size() < 12 || pdu.size() > 176 || pdu.front())
        return Result::Unavailable;
    route.queue.push_back({nextId++, kind, std::move(pdu)});
    return Result::Accepted;
}

std::optional<MessagingRouter::Delivery> MessagingRouter::Pending(std::string_view destination) const {
    const auto canonical = CanonicalNumber(destination);
    const std::lock_guard lock(mutex);
    const auto found = routes.find(canonical);
    if (found == routes.end() || found->second.queue.empty()) return {};
    const auto& route = found->second;
    const auto next = std::find_if(route.queue.begin(), route.queue.end(), [&](const Delivery& delivery) {
        return delivery.kind == MessageKind::Sms ? route.capabilities.sms : route.capabilities.mms;
    });
    return next == route.queue.end() ? std::nullopt : std::optional<Delivery>(*next);
}

bool MessagingRouter::Reject(std::string_view destination, uint64_t id) {
    // The in-memory router keeps no delivery history.
    return MessagingRouter::Acknowledge(destination, id);
}

bool MessagingRouter::Acknowledge(std::string_view destination, uint64_t id) {
    const auto canonical = CanonicalNumber(destination);
    const std::lock_guard lock(mutex);
    const auto found = routes.find(canonical);
    if (found == routes.end()) return false;
    auto& queue = found->second.queue;
    const auto delivery = std::find_if(queue.begin(), queue.end(), [&](const Delivery& entry) { return entry.id == id; });
    if (delivery == queue.end()) return false;
    queue.erase(delivery);
    return true;
}

}
