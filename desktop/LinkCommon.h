// Shared by the link hub, the windows and the tests: where the hub and its store live, the
// address rule for peers, and the connection choices a machine's peripheral pickers offer.
#pragma once
#include <QByteArray>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListView>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QString>
#include <QVector>

#include "device_profile5.h"
#include <algorithm>

namespace frondLink {

constexpr quint16 defaultPort = 5035;

// <runtime>/frond, mode 0700: the hub socket and the cores' link sockets. Empty if it can't be made.
inline QString runtimeFolder() {
    auto base = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (base.isEmpty()) base = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (base.isEmpty()) return {};
    const auto folder = base + "/frond";
    if (!QDir().mkpath(folder)) return {};
    QFile::setPermissions(folder, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    const QFileInfo info(folder);
    if (!info.isDir() || info.permissions() & (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                                                QFile::ReadOther | QFile::WriteOther | QFile::ExeOther)) return {};
    return folder;
}
// FROND_LINK_SOCKET picks another hub, as tests and a second hub on one desktop do.
inline QString hubSocketPath() {
    const auto custom = qEnvironmentVariable("FROND_LINK_SOCKET");
    if (!custom.isEmpty()) return custom;
    const auto folder = runtimeFolder();
    return folder.isEmpty() ? QString() : folder + "/link.sock";
}
// The core's IR socket for one window; the hub connects to it.
inline QString coreSocketPath(const QString& kind, const QString& tag) {
    const auto folder = runtimeFolder();
    return folder.isEmpty() ? QString() : folder + "/" + kind + "-" + tag + ".sock";
}
inline QString storeFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/frond/connections";
}

// Peers may only be on the local network: loopback, private, link-local and ULA addresses.
inline bool allowedPeer(const QHostAddress& address) {
    bool v4 = false;
    const quint32 a = address.toIPv4Address(&v4);
    if (v4) {
        return (a >> 24) == 127 || (a >> 24) == 10 || (a >> 20) == (172u << 4 | 1) || (a >> 16) == (192u << 8 | 168) ||
               (a >> 16) == (169u << 8 | 254);
    }
    if (address.protocol() != QAbstractSocket::IPv6Protocol) return false;
    const auto b = address.toIPv6Address();
    if (address.isLoopback()) return true;
    if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) return true;  // fe80::/10
    return (b[0] & 0xfe) == 0xfc;                             // fc00::/7
}

struct Choice {
    QString id, name;
};
// The paired connections by name, read from the hub's store. Only the hub writes it.
inline QVector<Choice> pairedConnections() {
    QVector<Choice> result;
    QFile file(storeFolder() + "/connections.json");
    if (!file.open(QIODevice::ReadOnly)) return result;
    const auto entries = QJsonDocument::fromJson(file.readAll()).object().value("entries").toArray();
    for (const auto& value : entries) {
        const auto entry = value.toObject();
        if (!entry.value("paired").toBool(true)) continue;
        result.push_back({entry.value("id").toString(), entry.value("name").toString()});
    }
    return result;
}
inline QString connectionName(const QString& id) {
    if (id == QLatin1String("local")) return QCoreApplication::translate("frondLink", "This computer");
    for (const auto& c : pairedConnections()) if (c.id == id) return c.name;
    return {};
}

// Puts the connections into a picker after its local choices: a separator, This computer, then
// the paired ones by name, with item data link:local and link:<id>. 'current' is kept as
// "Unknown connection" if it names one that's gone. Bluetooth has no This computer: machines on
// one desktop share This Frond's radio.
inline void addConnectionChoices(QComboBox* combo, const QString& current, bool thisComputer = true) {
    for (int i = combo->count() - 1; i >= 0; --i)
        if (combo->itemData(i).toString().startsWith("link:") || combo->itemText(i).isEmpty()) combo->removeItem(i);
    const auto paired = pairedConnections();
    const bool unknown = current.startsWith("link:") &&
                         std::none_of(paired.begin(), paired.end(), [&](const Choice& c) { return "link:" + c.id == current; }) &&
                         !(thisComputer && current == QLatin1String("link:local"));
    if (!thisComputer && paired.isEmpty() && !unknown) return;
    combo->insertSeparator(combo->count());
    if (thisComputer) combo->addItem(QCoreApplication::translate("frondLink", "This computer"), "link:local");
    for (const auto& c : paired) combo->addItem(c.name, "link:" + c.id);
    if (current.startsWith("link:") && combo->findData(current) < 0)
        combo->addItem(QCoreApplication::translate("frondLink", "Unknown connection"), current);
}
// Shows the Modem choice (data "modem") after Wait for a peer and Sync Manager on a serial picker only when the
// device has a modem.
inline void setModemChoice(QComboBox* combo, bool present) {
    const int at = combo->findData("modem");
    if (!present && at >= 0) combo->removeItem(at);
    if (present && at < 0) combo->insertItem(std::max(combo->findData("sync"), std::max(0, combo->findData("tcp"))) + 1, QCoreApplication::translate("frondLink", "Modem"), "modem");
}
// Shows Printer (data "printer", the core's serial printer) before Printer via PC.
inline void setPrinterChoice(QComboBox* combo, bool present) {
    const int at = combo->findData("printer");
    if (!present && at >= 0) combo->removeItem(at);
    if (present && at < 0) {
        const int pc = combo->findData("plp-printer");
        combo->insertItem(pc >= 0 ? pc : std::max({combo->findData("modem"), combo->findData("sync"), std::max(0, combo->findData("tcp"))}) + 1,
                          QCoreApplication::translate("frondLink", "Printer"), "printer");
    }
}
inline void setPcPrinterChoice(QComboBox* combo, bool present) {
    const int at = combo->findData("plp-printer");
    if (!present && at >= 0) combo->removeItem(at);
    if (present && at < 0)
        combo->insertItem(std::max({combo->findData("printer"), combo->findData("modem")}) + 1,
                          QCoreApplication::translate("frondLink", "Printer via PC"), "plp-printer");
}
// Shows Direct PPP (data "ppp") after Modem on a serial picker, for the 68k Palms.
inline void setPppChoice(QComboBox* combo, bool present) {
    const int at = combo->findData("ppp");
    if (!present && at >= 0) combo->removeItem(at);
    if (present && at < 0)
        combo->insertItem(std::max({combo->findData("modem"), combo->findData("sync"), std::max(0, combo->findData("tcp"))}) + 1,
                          QCoreApplication::translate("frondLink", "Direct PPP"), "ppp");
}
// Shows Palm Portable Keyboard (data "keyboard") after Modem on a serial picker when shown, greyed with
// reason as its tooltip unless the device's port takes the keyboard.
inline void setKeyboardChoice(QComboBox* combo, bool shown, bool enabled, const QString& reason = {}) {
    int at = combo->findData("keyboard");
    if (!shown && at >= 0) combo->removeItem(at);
    if (!shown) return;
    if (at < 0) {
        at = std::max({combo->findData("ppp"), combo->findData("modem"), combo->findData("sync"), std::max(0, combo->findData("tcp"))}) + 1;
        combo->insertItem(at, QCoreApplication::translate("frondLink", "Palm Portable Keyboard"), "keyboard");
    }
    if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
        if (auto* item = model->item(at)) {
            const QString name = QCoreApplication::translate("frondLink", "Palm Portable Keyboard");
            item->setEnabled(enabled);
            item->setToolTip(enabled ? QString() : reason);
            item->setText(enabled || reason.isEmpty() ? name : name + QStringLiteral(" (%1)").arg(reason));
        }
}
inline QString localTalkTitle() {
    return QCoreApplication::translate("frondLink", "LocalTalk over UDP");
}
inline QString localTalkReason(const DeviceProfile5& profile) {
    if (!deviceProfileRuns5(profile, DeviceHardware5::localTalk))
        return QCoreApplication::translate("frondLink", "LocalTalk over UDP is unavailable on this Newton.");
#ifdef Q_OS_WIN
    return QCoreApplication::translate("frondLink", "LocalTalk over UDP is unavailable on Windows.");
#else
    return {};
#endif
}
inline void setLocalTalkChoice(QComboBox* combo, const DeviceProfile5& profile) {
    int at = combo->findData("localtalk");
    if (!deviceProfileHas5(profile, DeviceHardware5::localTalk)) {
        if (at >= 0) combo->removeItem(at);
        return;
    }
    if (at < 0) {
        at = std::max(0, combo->findData("tcp")) + 1;
        combo->insertItem(at, localTalkTitle(), "localtalk");
    }
    const auto reason = localTalkReason(profile);
    if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
        if (auto* item = model->item(at)) {
            item->setEnabled(reason.isEmpty());
            item->setToolTip(reason);
            item->setText(reason.isEmpty() ? localTalkTitle() : localTalkTitle() + QStringLiteral(" (%1)").arg(reason));
        }
    if (!reason.isEmpty() && combo->currentIndex() == at)
        combo->setCurrentIndex(combo->findData("off"));
}
inline void setInfraredPrinterChoice(QComboBox* combo, bool enabled, const QString& unavailable = {}) {
    const int at = combo->findData("printer");
    if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
        if (auto* item = model->item(at)) {
            const auto reason = QCoreApplication::translate("frondLink", "Infrared printing is unavailable on this Newton.");
            item->setEnabled(enabled);
            item->setToolTip(enabled ? QString() : (unavailable.isEmpty() ? reason : unavailable));
            if (!enabled && combo->currentIndex() == at) combo->setCurrentIndex(combo->findData("off"));
        }
}
inline void showEndpointChoice(QComboBox* combo, const char* mode, bool enabled) {
    const int row = combo->findData(mode);
    if (row < 0) return;
    if (!enabled && combo->currentIndex() == row) combo->setCurrentIndex(combo->findData("off"));
    if (auto* view = qobject_cast<QListView*>(combo->view())) view->setRowHidden(row, !enabled);
    if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
        if (auto* item = model->item(row)) item->setEnabled(enabled);
}

// The same for Mobile phone (data "phone") on an infrared picker, for devices with an infrared phone.
// unchecked greys it with the reason as its tooltip, for a device whose infrared dial-up isn't checked.
inline void setPhoneChoice(QComboBox* combo, bool present, bool unchecked = false, bool pcLink = false) {
    const int oldUnavailable = combo->findData("phone-unavailable");
    if (!pcLink && oldUnavailable >= 0) combo->removeItem(oldUnavailable);
    int at = combo->findData("phone");
    if (!present && at >= 0) combo->removeItem(at);
    if (present && at < 0) {
        at = std::max(0, combo->findData("tcp")) + 1;
        combo->insertItem(at, QCoreApplication::translate("frondLink", "Mobile phone"), "phone");
    }
    if (!present) return;
    if (auto* items = qobject_cast<QStandardItemModel*>(combo->model())) {
        auto* item = items->item(at);
        const QString phone = QCoreApplication::translate("frondLink", "Mobile phone");
        const QString reason = QString::fromLatin1(deviceHardwareReason5);
        if (pcLink && oldUnavailable < 0) {
            combo->insertItem(at + 1, phone + QStringLiteral(" (%1)").arg(reason), "phone-unavailable");
            items->item(at + 1)->setEnabled(false);
            items->item(at + 1)->setToolTip(reason);
        }
        item->setEnabled(!unchecked || pcLink);
        item->setToolTip(unchecked && !pcLink ? reason : QString());
        item->setText(pcLink ? QCoreApplication::translate("frondLink", "PC Link") :
                      unchecked ? phone + QStringLiteral(" (%1)").arg(reason) : phone);
    }
}
// A link: setting whose connection is gone acts as Off.
inline bool knownLink(const QString& value) {
    if (!value.startsWith("link:")) return false;
    const auto id = value.mid(5);
    return id == QLatin1String("local") || !connectionName(id).isEmpty();
}

// One JSON object per line on the hub socket.
inline QByteArray encodeLine(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

}  // namespace frondLink
