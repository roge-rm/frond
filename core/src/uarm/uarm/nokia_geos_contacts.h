#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace frond::nokiaGeos {

struct ContactField {
    std::string type, label, value;
};

using ContactRecord = std::vector<ContactField>;

inline std::optional<std::vector<ContactRecord>> parseContactExport(std::string_view text) {
    if (text.find('\0') != text.npos) return std::nullopt;
    if (!text.empty() && text.back() == '\x1a') text.remove_suffix(1);
    const auto line = [&]() -> std::optional<std::string_view> {
        if (text.empty()) return std::nullopt;
        const auto end = text.find_first_of("\r\n");
        const auto result = text.substr(0, end);
        if (end == text.npos) text = {};
        else {
            const bool crlf = text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n';
            text.remove_prefix(end + 1 + crlf);
        }
        return result;
    };
    const auto fieldText = [&](std::string_view marker, std::string& value) {
        bool haveLine = false;
        while (const auto part = line()) {
            if (*part == marker) return true;
            if (*part == "[RECORD]" || *part == "[RECORD-END]" || *part == "[FIELD]" ||
                *part == "[FIELD-NAME]" || *part == "[FIELD-DATA]" || *part == "[FIELD-END]") return false;
            if (haveLine) value += '\n';
            value += *part;
            haveLine = true;
        }
        return false;
    };

    std::vector<ContactRecord> records;
    while (const auto start = line()) {
        if (start->empty()) continue;
        if (*start != "[RECORD]") return std::nullopt;
        ContactRecord record;
        auto tag = line();
        while (tag == "[FIELD]") {
            ContactField field;
            const auto type = line();
            if (!type || type->empty() || type->front() == '[') return std::nullopt;
            field.type = *type;
            const auto labelTag = line();
            if (labelTag == "[FIELD-NAME]") {
                if (!fieldText("[FIELD-DATA]", field.label)) return std::nullopt;
            } else if (labelTag != "[FIELD-DATA]") return std::nullopt;
            if (!fieldText("[FIELD-END]", field.value)) return std::nullopt;
            record.push_back(std::move(field));
            tag = line();
        }
        if (tag != "[RECORD-END]") return std::nullopt;
        records.push_back(std::move(record));
    }
    return records;
}

}
