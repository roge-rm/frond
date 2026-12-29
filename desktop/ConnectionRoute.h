#pragma once

#include <QDir>
#include <QString>
#include "Connections.h"

namespace frondLink {

// Only the transport argument contains the socket path. Never display or log it.
template <class Socket>
QString connectionArgument(int device, DeviceHardware5 port, const QString& choice, Socket socket) {
    using namespace frondConnection;
    const auto route = Connections(device).route(port, choice.section(':', 0, 0).toStdString());
    if (route.result != Result::Ready || route.endpoint == Endpoint::Off) return QStringLiteral("off");
    if (route.endpoint == Endpoint::Peer) {
        const auto path = socket();
        if (path.isEmpty()) return QStringLiteral("off");
        return port == DeviceHardware5::bluetooth ? path : "unix:" + path;
    }
    if (port == DeviceHardware5::bluetooth)
        return choice.size() > 7 ? choice.mid(7) : QStringLiteral("off");
    if (port == DeviceHardware5::infrared && choice.startsWith("unix:") && !QDir::isAbsolutePath(choice.mid(5)))
        return QStringLiteral("off");
    return choice;
}

}
