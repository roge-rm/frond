#include "GdbRelay.h"

#include <QHostAddress>
#include <QNetworkInterface>

GdbRelay::GdbRelay(QObject* parent) : QObject(parent) {
    connect(&server, &QTcpServer::newConnection, this, &GdbRelay::take);
}

bool GdbRelay::start(quint16 port, quint16 to, QString* error) {
    stop();
    corePort = to;
    if (server.listen(QHostAddress::Any, port)) return true;
    if (error) *error = server.errorString();
    return false;
}

void GdbRelay::stop() {
    server.close();
    close();
}

void GdbRelay::close() {
    early.clear();
    // Taken first, so the disconnect each abort sends doesn't come back here.
    QTcpSocket* const gdb = peer;
    QTcpSocket* const target = core;
    peer = nullptr;
    core = nullptr;
    for (QTcpSocket* socket : {gdb, target}) {
        if (!socket) continue;
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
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
        connect(peer, &QTcpSocket::readyRead, this, [this] {
            if (!peer || !core) return;
            const QByteArray bytes = peer->readAll();
            if (core->state() == QAbstractSocket::ConnectedState) core->write(bytes);
            else early += bytes;
        });
        connect(core, &QTcpSocket::connected, this, [this] {
            if (!core) return;
            core->write(early);
            early.clear();
        });
        connect(core, &QTcpSocket::readyRead, this, [this] {
            if (peer && core) peer->write(core->readAll());
        });
        // Either side going ends both, after what the core sent last has reached gdb.
        connect(peer, &QTcpSocket::disconnected, this, &GdbRelay::close);
        connect(core, &QTcpSocket::disconnected, this, [this] {
            if (peer && core) peer->write(core->readAll());
            if (peer) peer->flush();
            close();
        });
        connect(core, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError e) {
            if (e != QAbstractSocket::RemoteHostClosedError) close();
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
