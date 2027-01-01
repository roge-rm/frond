#pragma once
#include <map>
#include <memory>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QTemporaryFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>

class DesktopClient : public QObject {
    Q_OBJECT
 public:
    explicit DesktopClient(QObject* parent = nullptr);
    ~DesktopClient();
    bool start(const QString& core, const QStringList& arguments,
               const QProcessEnvironment& environment = QProcessEnvironment(QProcessEnvironment::InheritFromParent));
    // For the next start: the core may wait without limit (for gdb) before it connects the control link, so the
    // 30 s start deadline counts from the connection instead of the launch.
    void setWaitsBeforeLink(bool waits) { waitsBeforeLink = waits; }
    bool request(const QString& command, const QString& argument = {});
    // A read-only query that doesn't take the request slot: available() and the pending command are
    // untouched, and the answer comes as backgroundResult. Sent only when the slot is free and no other
    // background query is out.
    bool requestBackground(const QString& command, const QString& argument = {});
    bool backgroundOut() const { return backgroundId != 0; }
    bool cancelFiles();
    void cancelContactsPoll() {
        if (pending == "geos-pccom-contacts-state") cancelFiles();
    }
    bool answerMatch(const QString& id, const QString& choice);
    // The answer to a jobQuestion.
    bool answerJob(const QString& answer);
    bool running() const { return process.state() != QProcess::NotRunning; }
    bool available() const { return ready && pending.isEmpty(); }
    void forceStop();
 signals:
    void started();
    void finished();
    void result(const QString& command, bool ok, const QString& code, const QString& message);
    void backgroundResult(const QString& command, bool ok, const QString& message);
    void error(const QString& message);
    void closeRequested();
    void pointerPressed(quint32 time);
    void shortcut(const QString& name);  // a key pressed over the Palm that the app owns
    void sliderState(bool open);
    void jobProgress(const QString& text);
    void syncMatch(const QString& question);
    // A running job waits for an answer: the kind, then the text and items in hex, a line each.
    void jobQuestion(const QString& question);
    void newtonCardState(const QString& state);
    void ritaFlipState(const QString& state);
    void treoLidState(const QString& state);  // a Treo lid or a folding machine moved, pushed by the core
    void microphoneState(const QString& state);
    void cameraState(const QString& state);
    void serialState(const QString& state);  // pushed by the core on a change
    void usbState(const QString& state);
    void syncState(const QString& state);
    void installedPrograms(bool ok, const QString& message);
    void infraredState(const QString& state);
    void bluetoothState(const QString& state);
    // The Zodiac's rumble is on and no game controller plays it.
    void rumbleState(bool on);
    // A game controller is plugged in (true) or none is (false), as the core sees them.
    void controllerState(bool connected);
    // The guest's LED and vibrate motor, "led=green vibrate=1" (AttentionState.h). The core draws the LED in
    // the button bar, so nothing has to act on it.
    void attentionState(const QString& state);
    void sdProgress(qint64 done, qint64 total);  // SD create, import and export
    void danaViewState(const QString& state);
    void cardState(const QString& state);  // a card put in while the machine was off went in
    void stalled();
    void diagnostic(const QString& text);
 private:
    void receive();
    void fetchPalmNet(const QByteArray& request);
    void fetchPalmNetMail(const QByteArray& request);
    void sendPalmNetReply(const QByteArray& command, const QByteArray& argument,
                          std::unique_ptr<QTemporaryFile> content = {});
    void replyPalmNet(const QByteArray& id, QNetworkReply* reply, const QByteArray& body, bool image);
    void fail(const QString& message);
    QProcess process;
    QLocalServer server;
    QLocalSocket* socket{nullptr};
    std::unique_ptr<QTemporaryDir> directory;
    QTimer deadline;
    bool waitsBeforeLink = false;
    QTimer lostConnection;  // the socket closed while the core still runs
    QByteArray input;
    QString pending;
    quint64 serial{0}, pendingId{0}, backgroundId{0};
    QNetworkAccessManager palmNetAccess;
    QPointer<QNetworkReply> palmNetFetch;
    std::map<quint64, std::unique_ptr<QTemporaryFile>> palmNetReplies;
    QString backgroundCommand;
    bool ready{false}, expectingExit{false};
};
