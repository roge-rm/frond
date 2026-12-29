#pragma once

#include <QElapsedTimer>
#include <QDateTime>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include "Location.h"

class GpsdPosition : public QObject {
public:
    explicit GpsdPosition(QObject* parent = nullptr) : QObject(parent) {
        socket.setReadBufferSize(16384);
        connect(&socket, &QTcpSocket::connected, this, [this] {
            socket.write("?WATCH={\"enable\":true,\"json\":true};\n");
        });
        connect(&socket, &QTcpSocket::readyRead, this, [this] {
            while (socket.canReadLine()) {
                const auto line = socket.readLine();
                if (line.size() > 8192) { socket.abort(); break; }
                const auto report = QJsonDocument::fromJson(line).object();
                const auto type = report.value("class").toString();
                if (type == "VERSION") {
                    protocolSupported = report.value("proto_major").toInt() == 3;
                    if (!protocolSupported) socket.abort();
                } else if (protocolSupported && type == "TPV") {
                    readFix(report);
                }
            }
            if (socket.bytesAvailable() > 8192) socket.abort();
        });
        connect(&socket, &QTcpSocket::stateChanged, this, [this](QAbstractSocket::SocketState state) {
            if (state == QAbstractSocket::UnconnectedState) {
                position.clear();
                protocolSupported = false;
            }
        });
    }

    void poll(quint16 port = 2947) {
        if (socket.state() == QAbstractSocket::UnconnectedState &&
            (!retry.isValid() || retry.elapsed() >= 5000)) {
            retry.start();
            socket.connectToHost(QHostAddress::LocalHost, port);
        }
    }

    void stop() {
        socket.abort();
        retry.invalidate();
        position.clear();
        protocolSupported = false;
    }

    bool connected() const { return protocolSupported; }

    QString fix() const {
        return lastFix.isValid() && lastFix.elapsed() < lifetimeMs ? position : QString();
    }

    QString argument() const {
        return QString::fromStdString(frondLocation::argument(frondLocation::Source::Host, fix().toStdString()));
    }

private:
    void readFix(const QJsonObject& report) {
        if (report.value("mode").toInt() < 2) {
            position.clear();
            return;
        }
        const auto lat = report.value("lat"), lon = report.value("lon");
        // Some receivers report a TPV in several parts.
        if (!lat.isDouble() || !lon.isDouble()) return;
        // A receiver clock can be far off. Age each distinct sample from its first arrival.
        const auto stamp = report.value("time").toString();
        if ((report.contains("time") && !QDateTime::fromString(stamp, Qt::ISODateWithMs).isValid()) ||
            !frondLocation::remaining(lat.toDouble(), lon.toDouble(), 0, 0, lifetimeMs)) {
            position.clear();
            return;
        }
        if (stamp.isEmpty() || stamp != lastStamp) lastFix.start();
        lastStamp = stamp;
        position = QString::number(lat.toDouble(), 'f', 7) + "," + QString::number(lon.toDouble(), 'f', 7);
    }

    static constexpr int64_t lifetimeMs = 10000;
    QTcpSocket socket;
    QElapsedTimer retry, lastFix;
    QString position, lastStamp;
    bool protocolSupported = false;
};
