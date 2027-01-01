#include "DesktopClient.h"
#include "QtMailConnection.h"
#include <QBuffer>
#include <QDir>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QImage>
#include <QImageReader>
#include <QNetworkReply>
#include <QNetworkRequest>

DesktopClient::DesktopClient(QObject* parent) : QObject(parent) {
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, &DesktopClient::stalled);
    // A crash handler that takes the core dump (systemd-coredump, SteamOS) can hold the exit for seconds.
    lostConnection.setSingleShot(true); lostConnection.setInterval(5000);
    connect(&lostConnection, &QTimer::timeout, this, [this] {
        if (!expectingExit && running()) emit error(tr("The emulator control connection closed."));
    });
    connect(&server, &QLocalServer::newConnection, this, [this] {
        auto* connection = server.nextPendingConnection();
        if (socket) { connection->deleteLater(); return; }
        socket = connection;
        server.close();
        if (waitsBeforeLink && !ready) deadline.start(30000);
        connect(socket, &QLocalSocket::readyRead, this, [this, connection] {
            // Replies are handled from the event loop, never inside the socket's own signal, so a
            // slot may run a nested loop that frees the socket.
            if (socket == connection) QMetaObject::invokeMethod(this, [this, connection] { if (socket == connection) receive(); }, Qt::QueuedConnection);
        });
        connect(socket, &QLocalSocket::disconnected, this, [this, connection] {
            if (socket != connection) return;
            // A crashing core closes the socket just before it exits; give the exit a moment so
            // only the crash is reported.
            if (ready && !expectingExit && running()) lostConnection.start();
            ready = false;
        });
        QMetaObject::invokeMethod(this, [this, connection] { if (socket == connection) receive(); }, Qt::QueuedConnection);
    });
    connect(&process, &QProcess::readyReadStandardOutput, this, [this] {
        emit diagnostic(QString::fromLocal8Bit(process.readAllStandardOutput()));
    });
    connect(&process, &QProcess::readyReadStandardError, this, [this] {
        emit diagnostic(QString::fromLocal8Bit(process.readAllStandardError()));
    });
    connect(&process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) { fail(process.errorString()); emit finished(); }
    });
    connect(&process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus status) {
        if (!expectingExit && (status == QProcess::CrashExit || code != 0))
            emit error(tr("The emulator stopped unexpectedly. The emulator log has the details."));
        else if (!expectingExit) emit error(tr("The emulator stopped."));
        deadline.stop(); lostConnection.stop(); ready = false; pending.clear(); backgroundId = 0;
        if (socket) { socket->disconnect(this); socket->deleteLater(); socket = nullptr; }
        if (auto* fetch = palmNetFetch.data()) {
            palmNetFetch.clear();
            fetch->abort();
        }
        palmNetReplies.clear();
        server.close(); directory.reset();
        emit finished();
    });
}
DesktopClient::~DesktopClient() {
    // Only our child process is stopped; an interrupted save keeps the previous file.
    server.disconnect(this); deadline.disconnect(this); lostConnection.disconnect(this);
    if (socket) socket->disconnect(this);
    process.disconnect(this);
    if (auto* fetch = palmNetFetch.data()) {
        palmNetFetch.clear();
        fetch->abort();
    }
    if (running()) { process.kill(); process.waitForFinished(3000); }
}
bool DesktopClient::start(const QString& core, const QStringList& arguments, const QProcessEnvironment& environment) {
    if (running()) return false;
    if (socket) { socket->disconnect(this); socket->deleteLater(); socket = nullptr; }
    lostConnection.stop();
    server.close(); input.clear(); pending.clear(); backgroundId = 0; ready = false; expectingExit = false;
    directory = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/frond-XXXXXX");
    if (!directory->isValid()) { emit error(tr("Could not create the private control directory.")); return false; }
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(directory->path() + "/control")) { emit error(server.errorString()); return false; }
    process.setProcessEnvironment(environment);
    process.setProgram(core);
    process.setArguments(arguments + QStringList{"--desktop-socket", server.fullServerName()});
    if (!waitsBeforeLink) deadline.start(30000);
    process.start();
    return true;
}
bool DesktopClient::request(const QString& command, const QString& argument) {
    if (!available() || !socket) return false;
    pending = command;
    if (command == "quit") expectingExit = true;
    pendingId = ++serial;
    const auto line = QByteArray::number(pendingId) + '\t' + command.toUtf8() + '\t' + argument.toUtf8().toHex() + '\n';
    if (line.size() > 32768 || socket->write(line) != line.size()) {
        pending.clear(); emit error(tr("Could not send the emulator command.")); return false;
    }
    deadline.start(command == "magiccap-sync" ? 3600000 : 120000);
    return true;
}
bool DesktopClient::requestBackground(const QString& command, const QString& argument) {
    if (!available() || !socket || backgroundId) return false;
    backgroundId = ++serial;
    backgroundCommand = command;
    const auto line = QByteArray::number(backgroundId) + '\t' + command.toUtf8() + '\t' + argument.toUtf8().toHex() + '\n';
    if (line.size() > 32768 || socket->write(line) != line.size()) { backgroundId = 0; return false; }
    return true;
}
bool DesktopClient::cancelFiles() {
    if (!socket || (!pending.startsWith("pc-files-") && !pending.startsWith("newton-dock-") && !QStringList({"sd-create", "sd-insert", "sd-export", "sd2-create", "sd2-insert", "sd2-export", "ms-create", "ms-insert", "ms-export", "psion-sync", "phone-sync", "geos-sync", "geos-pccom-contacts-state", "phone-backup", "phone-restore", "install", "psion-backup", "psion-restore", "psion-put", "psion-get"}).contains(pending))) return false;
    const auto line = QByteArray("0\tcancel-files\t") + QByteArray::number(pendingId).toHex() + '\n';
    return socket->write(line) == line.size();
}
bool DesktopClient::answerMatch(const QString& id, const QString& choice) {
    if (!socket) return false;
    const auto line = QByteArray("0\tjob-answer\t") + ("match " + id + ' ' + choice).toUtf8().toHex() + '\n';
    return socket->write(line) == line.size();
}
bool DesktopClient::answerJob(const QString& answer) {
    if (!socket || pending.isEmpty()) return false;
    const auto line = QByteArray("0\tjob-answer\t") + (QByteArray::number(pendingId) + ' ' + answer.toUtf8()).toHex() + '\n';
    return socket->write(line) == line.size();
}
void DesktopClient::receive() {
    if (!socket) return;
    input += socket->readAll();
    if (input.size() > 1024 * 1024) return fail(tr("The emulator sent an oversized control response."));
    while (input.contains('\n')) {
        const auto at = input.indexOf('\n');
        const auto fields = input.first(at).split('\t');
        input.remove(0, at + 1);
        if (fields.size() != 4) return fail(tr("The emulator sent an invalid control response."));
        if (fields[0] == "0" && fields[1] == "event") {
            // An event name from a newer core is skipped; a known one that is malformed or out of order fails.
            static const QList<QByteArray> knownEvents{"ready", "close", "shortcut", "pointer-press", "slider", "microphone", "camera", "serial", "usb",
                                                       "infrared", "bluetooth", "dana-view", "card", "rumble", "sd-progress", "file-progress", "job-progress", "job-question", "attention", "sync", "sync-match",
                                                       "winmo-apps", "winmo-apps-error", "controller", "treo-lid", "geos-lid", "fold", "rita-flip", "newton-card", "palm-net-fetch", "palm-net-mail"};
            if (!knownEvents.contains(fields[2])) continue;
            if (fields[2] == "ready" && !ready) { ready = true; deadline.stop(); emit started(); }
            else if (fields[2] == "close" && ready) emit closeRequested();
            else if (fields[2] == "palm-net-fetch" && ready && QByteArray::fromHex(fields[3]).toHex() == fields[3])
                fetchPalmNet(QByteArray::fromHex(fields[3]));
            else if (fields[2] == "palm-net-mail" && ready && QByteArray::fromHex(fields[3]).toHex() == fields[3])
                fetchPalmNetMail(QByteArray::fromHex(fields[3]));
            else if (fields[2] == "pointer-press" && ready) {
                const auto time = QByteArray::fromHex(fields[3]);
                bool ok = false;
                const auto value = time.toUInt(&ok);
                if (ok && time == QByteArray::number(value) && time.toHex() == fields[3])
                    emit pointerPressed(value);
                else return fail(tr("The emulator sent an invalid control event."));
            }
            else if (fields[2] == "shortcut" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit shortcut(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "slider" && ready) {
                const auto state = QByteArray::fromHex(fields[3]);
                if ((state != "open" && state != "closed") || state.toHex() != fields[3])
                    return fail(tr("The emulator sent an invalid control event."));
                emit sliderState(state == "open");
            }
            else if (fields[2] == "microphone" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit microphoneState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "camera" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit cameraState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "serial" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit serialState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "usb" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit usbState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "sync-match" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3]) {
                if (!pending.isEmpty()) deadline.start(3600000);
                emit syncMatch(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            }
            else if (fields[2] == "sync" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit syncState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if ((fields[2] == "winmo-apps" || fields[2] == "winmo-apps-error") && ready &&
                     fields[3].size() % 2 == 0 && QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit installedPrograms(fields[2] == "winmo-apps", QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "infrared" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit infraredState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "bluetooth" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit bluetoothState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "dana-view" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit danaViewState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "card" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit cardState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            // A game controller plugged in or the last one taken out; it can come before ready.
            else if (fields[2] == "controller" && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit controllerState(QString::fromUtf8(QByteArray::fromHex(fields[3])) == "on");
            else if (fields[2] == "newton-card" && ready && QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit newtonCardState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if ((fields[2] == "treo-lid" || fields[2] == "geos-lid" || fields[2] == "fold" || fields[2] == "rita-flip") && ready) {
                const auto state = QByteArray::fromHex(fields[3]);
                if ((state != "open" && state != "closed") || state.toHex() != fields[3])
                    return fail(tr("The emulator sent an invalid control event."));
                if (fields[2] == "rita-flip") emit ritaFlipState(QString::fromUtf8(state));
                else emit treoLidState(QString::fromUtf8(state));
            }
            else if (fields[2] == "rumble" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit rumbleState(QString::fromUtf8(QByteArray::fromHex(fields[3])) == "on");
            else if (fields[2] == "attention" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3])
                emit attentionState(QString::fromUtf8(QByteArray::fromHex(fields[3])));
            else if (fields[2] == "file-progress" && ready && fields[3].isEmpty()) {
                if (pending.startsWith("pc-files-") || pending.startsWith("phone-") || pending == "install") deadline.start();
            }
            else if ((fields[2] == "job-progress" || fields[2] == "job-question") && ready && !pending.isEmpty() &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3]) {
                const auto text = QString::fromUtf8(QByteArray::fromHex(fields[3]));
                if (fields[2] == "job-progress") emit jobProgress(text);
                else emit jobQuestion(text);
            }
            else if (fields[2] == "sd-progress" && ready && fields[3].size() % 2 == 0 &&
                     QByteArray::fromHex(fields[3]).toHex() == fields[3]) {
                const auto parts = QString::fromUtf8(QByteArray::fromHex(fields[3])).split(' ');
                bool doneOk = false, totalOk = false;
                const auto done = parts.value(0).toLongLong(&doneOk), total = parts.value(1).toLongLong(&totalOk);
                if (parts.size() != 2 || !doneOk || !totalOk || done < 0 || total < done)
                    return fail(tr("The emulator sent an unexpected event."));
                // A long card job is still working; give it a fresh deadline.
                if (!pending.isEmpty()) deadline.start();
                emit sdProgress(done, total);
            }
            else return fail(tr("The emulator sent an unexpected event."));
            continue;
        }
        if (palmNetReplies.erase(fields[0].toULongLong())) continue;
        if (backgroundId && fields[0] == QByteArray::number(backgroundId) && (fields[1] == "ok" || fields[1] == "error") &&
            fields[3].size() % 2 == 0 && QByteArray::fromHex(fields[3]).toHex() == fields[3]) {
            const auto command = backgroundCommand;
            backgroundId = 0;
            emit backgroundResult(command, fields[1] == "ok", QString::fromUtf8(QByteArray::fromHex(fields[3])));
            continue;
        }
        if (pending.isEmpty() || fields[0] != QByteArray::number(pendingId) ||
            (fields[1] != "ok" && fields[1] != "error") || fields[3].size() % 2)
            return fail(tr("The emulator sent an unexpected command response."));
        const auto decoded = QByteArray::fromHex(fields[3]);
        if (decoded.toHex() != fields[3]) return fail(tr("The emulator sent invalid response text."));
        const auto command = pending;
        pending.clear(); deadline.stop();
        if (command == "quit") { ready = false; deadline.start(10000); }
        emit result(command, fields[1] == "ok", QString::fromUtf8(fields[2]), QString::fromUtf8(decoded));
    }
}
void DesktopClient::fetchPalmNet(const QByteArray& message) {
    constexpr qsizetype maxPage = 1024 * 1024;
    const auto fields = message.split('\n');
    if (fields.size() != 5 || !fields[0].toULongLong()) return;
    const auto& id = fields[0];
    const auto url = QUrl::fromEncoded(fields[4], QUrl::StrictMode);
    const bool post = fields[2] == "POST";
    const bool image = fields[2] == "IMAGE";
    const qsizetype maxDownload = image ? 256 * 1024 : maxPage;
    const auto form = QByteArray::fromHex(fields[3]);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() ||
        (url.scheme() != "http" && url.scheme() != "https") ||
        (!post && !image && fields[2] != "GET") || form.toHex() != fields[3]) {
        replyPalmNet(id, nullptr, {}, image);
        return;
    }

    if (auto* previous = palmNetFetch.data()) {
        palmNetFetch.clear();
        previous->abort();
    }
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         image ? QNetworkRequest::SameOriginRedirectPolicy
                               : QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setMaximumRedirectsAllowed(5);
    request.setTransferTimeout(image ? 1800 : 10000);
    if (post) request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    auto* reply = post ? palmNetAccess.post(request, form) : palmNetAccess.get(request);
    palmNetFetch = reply;
    reply->setReadBufferSize(maxDownload + 1);
    auto body = std::make_shared<QByteArray>();
    const auto read = [reply, body, maxDownload] {
        body->append(reply->read(maxDownload + 1 - body->size()));
        if (body->size() > maxDownload && reply->isRunning()) reply->abort();
    };
    connect(reply, &QNetworkReply::readyRead, this, read);
    connect(reply, &QNetworkReply::finished, this, [this, id, reply, body, read, image, maxDownload] {
        reply->deleteLater();
        if (palmNetFetch != reply) return;
        palmNetFetch.clear();
        read();
        replyPalmNet(id, body->size() <= maxDownload ? reply : nullptr, *body, image);
    });
    QTimer::singleShot(image ? 2000 : 12000, reply, [reply] { if (reply->isRunning()) reply->abort(); });
}

static QByteArray palmNetPixels(const QByteArray& data) {
    QBuffer source;
    source.setData(data);
    if (!source.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&source);
    const auto dimensions = reader.size();
    if (!dimensions.isValid() || qint64(dimensions.width()) * dimensions.height() > 8 * 1024 * 1024)
        return {};
    if (dimensions.width() > 152 || dimensions.height() > 120)
        reader.setScaledSize(dimensions.scaled(152, 120, Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
    const auto image = reader.read().convertToFormat(QImage::Format_RGBA8888);
    if (image.isNull() || image.width() > 152 || image.height() > 120) return {};
    const char header[]{0, char(image.width()), 0, char(image.height())};
    QByteArray pixels(header, sizeof(header));
    for (int row = 0; row < image.height(); ++row)
        pixels.append(reinterpret_cast<const char*>(image.constScanLine(row)), image.width() * 4);
    return pixels;
}

void DesktopClient::replyPalmNet(const QByteArray& id, QNetworkReply* reply, const QByteArray& body, bool image) {
    if (!socket || !ready || !directory) return;
    QByteArray argument = id + "\nerror";
    std::unique_ptr<QTemporaryFile> responseFile;
    if (reply && reply->error() == QNetworkReply::NoError) {
        const auto mime = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray().split(';').first().trimmed().toLower();
        QByteArray kind;
        QByteArray content = body;
        if (image) {
            content = palmNetPixels(body);
            if (!content.isEmpty()) kind = "image";
        } else if (mime == "application/cml") {
            kind = "cml";
        } else if (mime == "text/plain") {
            kind = "text";
        } else if (mime.isEmpty() || mime == "text/html" || mime == "application/xhtml+xml") {
            kind = "html";
        }
        if (!kind.isEmpty()) {
            auto page = std::make_unique<QTemporaryFile>(directory->filePath("palm-net-XXXXXX"));
            if (page->open() && page->write(content) == content.size() && page->flush()) {
                page->close();
                argument = id + '\n' + kind + '\n' + reply->url().toEncoded() + '\n' + page->fileName().toUtf8();
                responseFile = std::move(page);
            }
        }
    }
    sendPalmNetReply("palm-net-response", argument, std::move(responseFile));
}

void DesktopClient::fetchPalmNetMail(const QByteArray& message) {
    const auto separator = message.indexOf('\n');
    if (separator <= 0 || !socket || !directory) return;
    const auto id = message.first(separator);
    if (!id.toULongLong()) return;
    const auto encoded = message.sliced(separator + 1);
    const auto packet = QByteArray::fromHex(encoded);
    if (packet.isEmpty() || packet.toHex() != encoded) {
        sendPalmNetReply("palm-net-mail-response", id + "\nerror");
        return;
    }

    const QPointer<QLocalSocket> connection(socket);
    auto* result = new QFutureWatcher<QByteArray>(this);
    connect(result, &QFutureWatcher<QByteArray>::finished, this, [this, result, connection, id] {
        result->deleteLater();
        if (!connection || connection != socket || !ready || !directory) return;
        QByteArray reply;
        try {
            reply = result->result();
        } catch (...) {
            sendPalmNetReply("palm-net-mail-response", id + "\nerror");
            return;
        }
        auto argument = id + "\nerror";
        std::unique_ptr<QTemporaryFile> responseFile;
        if (!reply.isEmpty()) {
            auto page = std::make_unique<QTemporaryFile>(directory->filePath("palm-net-mail-XXXXXX"));
            if (page->open() && page->write(reply) == reply.size() && page->flush()) {
                page->close();
                argument = id + '\n' + page->fileName().toUtf8();
                responseFile = std::move(page);
            }
        }
        sendPalmNetReply("palm-net-mail-response", argument, std::move(responseFile));
    });
    result->setFuture(QtConcurrent::run([packet, account = PalmNetMailAccountQt()] {
        return ProcessPalmNetMailQt(packet, account);
    }));
}

void DesktopClient::sendPalmNetReply(const QByteArray& command, const QByteArray& argument,
                                     std::unique_ptr<QTemporaryFile> content) {
    if (!socket || !ready) return;
    const auto id = ++serial;
    const auto line = QByteArray::number(id) + '\t' + command + '\t' + argument.toHex() + '\n';
    if (socket->write(line) == line.size()) palmNetReplies.emplace(id, std::move(content));
}

void DesktopClient::fail(const QString& message) {
    ready = false; deadline.stop();
    emit error(message);
    emit stalled();
}
void DesktopClient::forceStop() { expectingExit = true; if (running()) process.kill(); }
