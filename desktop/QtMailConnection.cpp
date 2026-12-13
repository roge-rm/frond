#include "QtMailConnection.h"

#include <QDeadlineTimer>
#include <QSettings>

namespace {

using frondRadio::palmNet::MailAccount;
using frondRadio::palmNet::MailEndpoint;

constexpr int timeoutMs = 5000;
std::string imapPassword;
std::string smtpPassword;

MailEndpoint ReadEndpoint(QSettings& settings, const QString& key, int defaultPort, const std::string& password) {
    return {settings.value(key + "Host").toString().toStdString(),
            uint16_t(settings.value(key + "Port", defaultPort).toUInt()),
            settings.value(key + "StartTls", false).toBool(),
            settings.value(key + "Username").toString().toStdString(),
            password};
}

void SaveEndpoint(QSettings& settings, const QString& key, const MailEndpoint& endpoint) {
    settings.setValue(key + "Host", QString::fromStdString(endpoint.hostname));
    settings.setValue(key + "Port", endpoint.port);
    settings.setValue(key + "StartTls", endpoint.startTls);
    settings.setValue(key + "Username", QString::fromStdString(endpoint.username));
}

QString HostName(std::string_view value) {
    return QString::fromUtf8(value.data(), value.size());
}

}  // namespace

QtMailConnection::QtMailConnection(QSslConfiguration configuration) {
    configuration.setProtocol(QSsl::TlsV1_2OrLater);
    socket.setSslConfiguration(configuration);
    socket.setPeerVerifyMode(QSslSocket::VerifyPeer);
}

bool QtMailConnection::Connect(std::string_view hostname, uint16_t port) {
    socket.connectToHost(HostName(hostname), port);
    return socket.waitForConnected(timeoutMs);
}

bool QtMailConnection::StartTls(std::string_view hostname) {
    socket.setPeerVerifyName(HostName(hostname));
    socket.startClientEncryption();
    return socket.waitForEncrypted(timeoutMs);
}

bool QtMailConnection::Write(std::string_view bytes) {
    if (socket.write(bytes.data(), bytes.size()) != qint64(bytes.size())) return false;
    const QDeadlineTimer deadline(timeoutMs);
    while (socket.bytesToWrite() > 0)
        if (!socket.waitForBytesWritten(deadline.remainingTime())) return false;
    return true;
}

size_t QtMailConnection::Read(char* bytes, size_t limit) {
    if (!socket.bytesAvailable() && !socket.waitForReadyRead(timeoutMs)) return 0;
    const auto count = socket.read(bytes, limit);
    return count > 0 ? size_t(count) : 0;
}


MailAccount PalmNetMailAccountQt() {
    QSettings settings;
    settings.beginGroup("palmNetMail");
    return {ReadEndpoint(settings, "imap", 993, imapPassword), ReadEndpoint(settings, "smtp", 465, smtpPassword),
            settings.value("sender").toString().toStdString()};
}

void SetPalmNetMailAccountQt(const MailAccount& account) {
    QSettings settings;
    settings.beginGroup("palmNetMail");
    SaveEndpoint(settings, "imap", account.imap);
    SaveEndpoint(settings, "smtp", account.smtp);
    settings.setValue("sender", QString::fromStdString(account.sender));
    imapPassword = account.imap.password;
    smtpPassword = account.smtp.password;
}

QByteArray ProcessPalmNetMailQt(const QByteArray& packet, const MailAccount& account) {
    const auto result = frondRadio::palmNet::HandleMailRequest(
        std::string_view(packet.constData(), packet.size()), account, [] { return std::make_unique<QtMailConnection>(); });
    return QByteArray(reinterpret_cast<const char*>(result.data()), result.size());
}
