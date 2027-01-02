#pragma once

#include "net/MRouterInstall.h"

namespace frondSync {

// The phone can remove the old version before it asks its last question.
struct PhoneInstallStatus {
    bool uncertain = false;

    void Answer(const frondNet::mRouterFiles::InstallQuestion& question,
                const frondNet::mRouterFiles::InstallAnswer& answer) {
        if (question.message == 2 && answer.yes) uncertain = true;
    }

    std::string Failure(const std::exception& e) {
        if (const auto* final = dynamic_cast<const frondNet::mRouterFiles::InstallStopped*>(&e))
            uncertain = final->began;
        if (uncertain)
            return "The install wasn't confirmed. The app or part of it may be on the phone, and an older version may be gone. Check the phone before trying again.";
        if (std::string(e.what()) == "The phone's install connection closed.")
            return "The phone's installer stopped. Restart the phone and try again.";
        return e.what();
    }
};

}  // namespace frondSync
