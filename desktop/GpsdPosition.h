#pragma once

#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpSocket>
#include <cmath>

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

    void poll() {
        if (socket.state() == QAbstractSocket::UnconnectedState &&
            (!retry.isValid() || retry.elapsed() >= 5000)) {
            retry.start();
            socket.connectToHost(QHostAddress::LocalHost, 2947);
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
        return lastFix.isValid() && lastFix.elapsed() < 10000 ? position : QString();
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
        if (!std::isfinite(lat.toDouble()) || !std::isfinite(lon.toDouble()) ||
            std::abs(lat.toDouble()) > 90 || std::abs(lon.toDouble()) > 180) return;
        position = QString::number(lat.toDouble(), 'f', 7) + "," + QString::number(lon.toDouble(), 'f', 7);
        lastFix.start();
    }

    QTcpSocket socket;
    QElapsedTimer retry, lastFix;
    QString position;
    bool protocolSupported = false;
};
