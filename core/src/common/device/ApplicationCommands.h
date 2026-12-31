#ifndef FROND_APPLICATION_COMMANDS_H
#define FROND_APPLICATION_COMMANDS_H

#include <filesystem>
#include <fstream>

#include "RunningApplications.h"

namespace frondDevice {

struct ApplicationReply {
    bool ok;
    std::string code, message;
};

inline ApplicationReply applicationError(Error e) {
    switch (e.code) {
        case ErrorCode::alreadyExists: return {false, "alreadyExists", {}};
        case ErrorCode::locked: return {false, "locked", "The Security app is open."};
        case ErrorCode::busy: return {false, "busy", "The handheld is busy."};
        case ErrorCode::disconnected: return {false, "disconnected", "The handheld stopped."};
        case ErrorCode::unsupported: return {false, "unsupported", "Unavailable on this handheld."};
        case ErrorCode::cancelled: return {false, "cancelled", "Cancelled."};
        case ErrorCode::refused: return {false, "refused", "The handheld refused the change."};
        case ErrorCode::changed: return {false, "changed", "The selection changed. Read the list again."};
        case ErrorCode::notFound: return {false, "notFound", "Read the application list again."};
        case ErrorCode::incomplete: return {false, "incomplete", "Some databases were left on the handheld."};
        case ErrorCode::uncertain: return {false, "uncertain", "Check the handheld before trying again."};
        case ErrorCode::badData: return {false, "badData", "Choose a Palm database."};
        case ErrorCode::noSpace: return {false, "noSpace", "There is no room on the handheld."};
        default: return {false, "failed", "The application request failed."};
    }
}

inline ApplicationReply applicationCommand(Applications& api, const std::string& command, const std::string& argument) {
    const ApplicationReply invalid{false, "argument", "Invalid application request."};
    if (argument.find_first_of("\r\n\0", 0, 3) != std::string::npos) return invalid;
    if (command == "applications-list" && argument.empty()) {
        const auto result = api.List();
        if (!result.ok()) return applicationError(result.error);
        std::string text;
        auto append = [&](const std::string& name) {
            constexpr char hex[] = "0123456789abcdef";
            text += ' ';
            for (unsigned char c : name) {
                text += hex[c >> 4];
                text += hex[c & 15];
            }
        };
        for (const auto& app : result.value) {
            text += app.id.token + " ";
            if (app.launch) text += 'L';
            if (app.remove) text += 'R';
            if (app.replace) text += 'U';
            if (!app.launch && !app.remove && !app.replace) text += '-';
            append(app.name);
            for (const auto& related : app.related) append(related);
            text += '\n';
        }
        return {true, "applications", text};
    }
    if (command == "applications-launch" && !argument.empty()) {
        const auto error = api.Launch({argument});
        if (!error.ok()) return applicationError(error);
        return {true, "launched", "Application launched."};
    }
    const auto space = argument.find(' ');
    if (!space || space == std::string::npos) return invalid;
    ApplicationId id{argument.substr(0, space)};
    const auto rest = argument.substr(space + 1);
    if (command == "applications-remove" && rest == "confirmed") {
        const auto result = api.Remove(id, Applications::Removal::confirmed);
        if (!result.ok()) return applicationError(result.error);
        return {true, "removed", "Application removed."};
    }
    if (command == "applications-install" && !rest.empty()) {
        if (!api.Can().install) return applicationError({ErrorCode::unsupported});
        const auto file = std::filesystem::u8path(rest);
        std::error_code ec;
        const auto bad = applicationError({ErrorCode::badData});
        if (!file.is_absolute() || !std::filesystem::is_regular_file(std::filesystem::symlink_status(file, ec))) return bad;
        std::ifstream stream(file, std::ios::binary | std::ios::ate);
        const auto size = stream.tellg();
        if (size < 78 || size > (64 << 20)) return bad;
        Package package;
        package.data.resize(size_t(size));
        if (!stream.seekg(0).read(reinterpret_cast<char*>(package.data.data()), size) || stream.peek() != EOF)
            return bad;
        std::optional<ApplicationId> replacement;
        if (id.token != "-") replacement = id;
        const auto result = api.Install(package, replacement);
        if (result.error.code == ErrorCode::alreadyExists && result.value.existing)
            return {false, "alreadyExists", result.value.existing->token};
        if (!result.ok()) return applicationError(result.error);
        if (result.value.state == ApplicationInstall::State::started)
            return {true, "started", "Finish installing on the handheld."};
        if (result.value.needsReset) return {true, "needs-reset", "Reset the handheld to finish installing."};
        return {true, "installed", "Application installed."};
    }
    return invalid;
}

}  // namespace frondDevice

#endif
