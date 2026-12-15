#pragma once
#include <QByteArray>
#include <QPointer>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>

// Allow gdb over the network: the core's gdb server listens on loopback only, so this takes gdb on a port of every
// address and joins it to the core's port, one gdb at a time. Bytes pass both ways unchanged, but for gdb's resends
// of its first packet while a core just started hasn't answered. The core closes its side when gdb detaches, which ends gdb's connection here too, and the next gdb can connect.
class GdbRelay : public QObject {
    Q_OBJECT
 public:
    explicit GdbRelay(QObject* parent = nullptr);
    // Ends any gdb first, while the members its sockets' signals reach are still there.
    ~GdbRelay() override;
    // Listens for gdb on port and relays to 127.0.0.1:corePort. False with the reason in error when the port is taken.
    bool start(quint16 port, quint16 corePort, QString* error = nullptr);
    void stop();
    bool listening() const { return server.isListening(); }
    // Whether a gdb is joined to the core now.
    bool connected() const { return peer != nullptr; }
    // A loopback port nothing listens on just now, for the core's --gdb; 0 when there's none.
    static quint16 freeLoopbackPort();
    // This computer's addresses gdb can reach it on, loopback left out.
    static QStringList addresses();

 private:
    void take();
    // Ends both sides; drain lets gdb have what was written to it first.
    void close(bool drain);
    QTcpServer server;
    QPointer<QTcpSocket> peer, core;
    quint16 corePort = 0;
    // Connection attempts to the core's port for this gdb.
    int tries = 0;
    // gdb's bytes from before the core's port answered.
    QByteArray early;
    // gdb resends a packet the core hasn't acknowledged after its 2 s timeout, and a core just started can take
    // longer: until the core first answers, copies of the packet passed on (sent) are dropped.
    QByteArray sent;
    bool answered = false;
    void toCore(QByteArray bytes);
};
