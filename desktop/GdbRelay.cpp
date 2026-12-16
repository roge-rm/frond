#include "GdbRelay.h"

#include <QHostAddress>
#include <QNetworkInterface>
#include <QTimer>

GdbRelay::GdbRelay(QObject* parent) : QObject(parent) {
    connect(&server, &QTcpServer::newConnection, this, &GdbRelay::take);
}

GdbRelay::~GdbRelay() { stop(); }

bool GdbRelay::start(quint16 port, quint16 to, QString* error) {
    stop();
    corePort = to;
    if (server.listen(QHostAddress::Any, port)) return true;
    if (error) *error = server.errorString();
    return false;
}

void GdbRelay::stop() {
    server.close();
    close(false);
}

// Whether a packet has its "#xx" checksum in.
static bool wholePacket(const QByteArray& packet) {
    const qsizetype hash = packet.indexOf('#');
    return hash >= 0 && packet.size() >= hash + 3;
}

void GdbRelay::toCore(QByteArray bytes) {
    if (!answered) {
        if (wholePacket(sent)) {
            bytes.replace(sent, QByteArray());
        } else {
            // The first packet can come in more than one read: collect it up to its checksum.
            if (!sent.isEmpty()) sent += bytes;
            else if (bytes.contains('$')) sent = bytes.mid(bytes.indexOf('$'));
            if (wholePacket(sent)) sent.truncate(sent.indexOf('#') + 3);
        }
        if (bytes.isEmpty()) return;
    }
    core->write(bytes);
}

void GdbRelay::close(bool drain) {
    early.clear();
    sent.clear();
    answered = false;
    tries = 0;
    // Taken first, so the disconnect each close sends doesn't come back here.
    QTcpSocket* const gdb = peer;
    QTcpSocket* const target = core;
    peer = nullptr;
    core = nullptr;
    if (target) {
        target->disconnect(this);
        target->abort();
        target->deleteLater();
    }
    if (!gdb) return;
    gdb->disconnect(this);
    if (drain && gdb->state() == QAbstractSocket::ConnectedState) {
        // Closes once what's written has gone out.
        connect(gdb, &QTcpSocket::disconnected, gdb, &QObject::deleteLater);
        gdb->disconnectFromHost();
    } else {
        gdb->abort();
        gdb->deleteLater();
    }
}

void GdbRelay::take() {
    while (QTcpSocket* next = server.nextPendingConnection()) {
        // One gdb at a time; the core's gdb server takes no second one either.
        if (peer) {
            next->abort();
            next->deleteLater();
            continue;
        }
        peer = next;
        core = new QTcpSocket(this);
        tries = 0;
        connect(peer, &QTcpSocket::readyRead, this, [this] {
            if (!peer || !core) return;
            const QByteArray bytes = peer->readAll();
            if (core->state() == QAbstractSocket::ConnectedState) toCore(bytes);
            else early += bytes;
        });
        connect(core, &QTcpSocket::connected, this, [this] {
            if (!core) return;
            // gdb sends nothing new until a packet is acknowledged, so what came before the core was joined is the
            // same packet resent after gdb's timeout: pass on the last copy only, or the core answers each one.
            const qsizetype last = early.lastIndexOf('$');
            toCore(last > 0 ? early.mid(last) : early);
            early.clear();
        });
        connect(core, &QTcpSocket::readyRead, this, [this] {
            answered = true;
            sent.clear();
            if (peer && core) peer->write(core->readAll());
        });
        // Either side going ends both, after what the core sent last has reached gdb.
        connect(peer, &QTcpSocket::disconnected, this, [this] { close(false); });
        connect(core, &QTcpSocket::disconnected, this, [this] {
            if (peer && core) peer->write(core->readAll());
            close(true);
        });
        connect(core, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError e) {
            if (e == QAbstractSocket::RemoteHostClosedError) return;
            // Just after a launch the core may not be listening yet: try again for about 10 s.
            if (e == QAbstractSocket::ConnectionRefusedError && core && ++tries < 50) {
                QTimer::singleShot(200, this, [this, attempt = core.data()] {
                    if (core == attempt) core->connectToHost(QHostAddress::LocalHost, corePort);
                });
                return;
            }
            close(true);
        });
        core->connectToHost(QHostAddress::LocalHost, corePort);
    }
}

quint16 GdbRelay::freeLoopbackPort() {
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) return 0;
    const quint16 port = probe.serverPort();
    probe.close();
    return port;
}

QStringList GdbRelay::addresses() {
    QStringList out;
    for (const auto& address : QNetworkInterface::allAddresses()) {
        if (address.isLoopback() || address.isLinkLocal() ||
            (address.protocol() != QAbstractSocket::IPv4Protocol && address.protocol() != QAbstractSocket::IPv6Protocol))
            continue;
        out << address.toString();
    }
    return out;
}
