#include "PosixCompat.h"
#include "HostSerial.h"

#include <fcntl.h>
#include <unistd.h>
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#ifdef __linux__
#include <sys/eventfd.h>
#endif
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#ifndef _WIN32
#include "UnixListener.h"
#endif
#ifndef FROND_BYTE_LINK_ONLY
#include "pxa_UART.h"
#include "HostLinkConditions.h"
#include "../../common/HardwareLab.h"
#endif
#include "../../common/sync/SyncManager.h"
#include "../../common/sync/SyncStream.h"

// Tests only: runs on the worker after a host write, before the sent bytes leave the queue.
void (*hostSerialAfterWriteHook)() = nullptr;

namespace hostSerial {
// Queues shared by the emulator thread and the worker. Only the worker touches
// descriptors other than the eventfd; only the emulator thread touches the UART.
struct Shared {
    std::mutex mutex;
    std::condition_variable queueChanged;
    std::deque<uint8_t> rx, tx;  // host to guest, guest to host
    size_t rxPacketEnd{0};  // bytes through the end of a separate USB packet
    std::atomic<size_t> rxSize{0}, txSize{0};
    std::atomic<bool> connected{false}, stop{false};
    std::atomic<uint64_t> received{0}, sent{0}, rxDiscarded{0}, txDropped{0};
    uint64_t txGeneration{0};  // bumped under mutex whenever tx is cleared
    bool scopedReceive{false}; // immutable after worker start; legacy serial/USB unchanged
    bool drainOnDisconnect{false}; // keep queued input from the closing scoped peer
    bool receiveEnabled{false}; // mutex-protected, for scoped links only
    uint64_t receiveTag{0}, receiveGeneration{0};
    std::atomic<uint64_t> peerGeneration{0};
#ifndef _WIN32
    termios savedTty{};
    std::atomic<uint32_t> ttySettings{38400};
    std::atomic<int> ttyInputs{-1};
#endif
    int wake{-1};       // read end (the eventfd on Linux)
    int wakeWrite{-1};  // pipe write end; -1 where wake is an eventfd

    // Caller holds mutex. Bytes the worker copied out before this are not erased later.
    void ClearTx() {
        tx.clear();
        txSize = 0;
        ++txGeneration;
    }
    void ClearReceive() { // caller holds mutex
        rxDiscarded += rx.size();rx.clear();rxSize=0;rxPacketEnd=0;++receiveGeneration;
    }
    void Wake() {
        if (wake < 0) {
            queueChanged.notify_one();
            return;
        }
        const uint64_t one = 1;
        (void)!write(wakeWrite >= 0 ? wakeWrite : wake, &one, sizeof(one));
    }
    void Stop() {
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        Wake();
    }
    void Disconnect() {
        std::lock_guard lock(mutex);
        connected = false;
        ClearTx();
        if (scopedReceive) {
            if (!drainOnDisconnect) ClearReceive();
            ++peerGeneration;
        }
    }
};

}  // namespace hostSerial

namespace {
using hostSerial::Shared;

void closeFd(int& fd) {
    if (fd >= 0) close(fd);
    fd = -1;
}

#ifndef _WIN32
bool nonblocking(int fd) {
    const int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 &&
           fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

// Moves bytes between one descriptor and the queues. Returns false on EOF, hangup
// or error. A hangup while the receive queue is full ends the connection at once;
// bytes the host sent that are still unread in the kernel are lost.
bool pump(Shared& s, int fd, short revents, bool socket) {
    const bool hangup = revents & (POLLHUP | POLLERR | POLLRDHUP);
    if (revents & POLLIN || hangup) {
        uint8_t buffer[1024];
        uint64_t generation=0;
        if (s.scopedReceive) {std::lock_guard lock(s.mutex);generation=s.receiveGeneration;}
        const size_t space = HostSerial::queueBytes - std::min(HostSerial::queueBytes, s.rxSize.load());
        if (!space) {
            if (hangup) return false;
        } else {
            const ssize_t got = read(fd, buffer, std::min(space, sizeof(buffer)));
            if (got == 0) return false;
            if (got < 0 && errno != EAGAIN && errno != EINTR) return false;  // EIO: PTY hung up
            if (got > 0) {
                std::lock_guard lock(s.mutex);
                if (s.scopedReceive && (!s.receiveEnabled || generation!=s.receiveGeneration))
                    s.rxDiscarded += got;
                else {
                    s.rx.insert(s.rx.end(), buffer, buffer + got);
                    s.rxSize = s.rx.size();
                }
                // Publish the count after its queue/discard result is visible.
                s.received += got;
            }
        }
    }
    if (s.txSize.load() && !(s.drainOnDisconnect && hangup)) {
        uint8_t buffer[1024];
        size_t count;
        uint64_t generation;
        {
            std::lock_guard lock(s.mutex);
            count = std::min(s.tx.size(), sizeof(buffer));
            std::copy(s.tx.begin(), s.tx.begin() + count, buffer);
            generation = s.txGeneration;
        }
        const ssize_t done = socket ? send(fd, buffer, count, MSG_NOSIGNAL) : write(fd, buffer, count);
        if (done < 0 && errno != EAGAIN && errno != EINTR) return false;
        if (done > 0 && hostSerialAfterWriteHook) hostSerialAfterWriteHook();
        if (done > 0) {
            std::lock_guard lock(s.mutex);
            // A reset or load may have cleared the queue and the guest refilled it.
            if (generation == s.txGeneration) {
                s.tx.erase(s.tx.begin(), s.tx.begin() + std::min<size_t>(done, s.tx.size()));
                s.txSize = s.tx.size();
            }
            s.sent += done;
        }
    }
    return true;
}

// A PTY master reports POLLHUP from when the last slave descriptor closes until a
// program opens it again. It does not report the first open, so a new PTY counts
// as connected.
void ptyWorker(std::shared_ptr<Shared> s, int master) {
    bool hung = false;
    while (!s->stop) {
        pollfd fds[2] = {{s->wake, POLLIN, 0}, {master, 0, 0}};
        if (!hung) {
            if (s->rxSize < HostSerial::queueBytes) fds[1].events |= POLLIN;
            if (s->txSize) fds[1].events |= POLLOUT;
        }
        // POLLHUP stays raised while nobody has the slave open, so check for a new
        // open on a short timer instead of polling the master.
        if (poll(fds, hung ? 1 : 2, hung ? 50 : -1) < 0 && errno != EINTR) break;
        if (fds[0].revents & POLLIN) {
            uint64_t value;
            while (read(s->wake, &value, sizeof(value)) == ssize_t(sizeof(value))) {}
        }
        if (hung) {
            pollfd probe{master, POLLIN, 0};
            if (poll(&probe, 1, 0) >= 0 && !(probe.revents & POLLHUP)) {
                hung = false;
                s->connected = true;
            }
            continue;
        }
        if (fds[1].revents && !pump(*s, master, fds[1].revents, false)) {
            hung = true;
            tcflush(master, TCIFLUSH);  // what the old peer wrote is not for the next one
            s->Disconnect();
        }
    }
}

speed_t ttySpeed(uint32_t baud) {
    switch (baud) {
        case 1200: return B1200;
        case 2400: return B2400;
        case 4800: return B4800;
        case 9600: return B9600;
        case 19200: return B19200;
        case 38400: return B38400;
        case 57600: return B57600;
        case 115200: return B115200;
        default: return 0;
    }
}

void ttyWorker(std::shared_ptr<Shared> s, int fd) {
    constexpr uint32_t rtsOut = 1u << 31, dtrOut = 1u << 30;
    uint32_t previous = UINT32_MAX;
    while (!s->stop) {
        const uint32_t settings = s->ttySettings;
        if (settings != previous) {
            const auto speed = ttySpeed(settings & ~(rtsOut | dtrOut));
            termios raw = s->savedTty;
            cfmakeraw(&raw);
            raw.c_cflag |= CLOCAL | CREAD;
#ifdef CRTSCTS
            raw.c_cflag &= ~CRTSCTS;
#endif
            if (speed) {
                cfsetispeed(&raw, speed);
                cfsetospeed(&raw, speed);
            }
            tcsetattr(fd, TCSANOW, &raw);
            int set = (settings & rtsOut ? TIOCM_RTS : 0) | (settings & dtrOut ? TIOCM_DTR : 0);
            int clear = (TIOCM_RTS | TIOCM_DTR) & ~set;
            ioctl(fd, TIOCMBIS, &set);
            ioctl(fd, TIOCMBIC, &clear);
            previous = settings;
        }
        int lines = 0;
        if (!ioctl(fd, TIOCMGET, &lines)) {
            s->ttyInputs = (lines & TIOCM_CTS ? hostUartCts : 0) | (lines & TIOCM_DSR ? hostUartDsr : 0) |
                           (lines & TIOCM_RI ? hostUartRi : 0) | (lines & TIOCM_CAR ? hostUartDcd : 0);
        }
        pollfd fds[2] = {{s->wake, POLLIN, 0}, {fd, 0, 0}};
        if (s->rxSize < HostSerial::queueBytes) fds[1].events |= POLLIN;
        if (s->txSize) fds[1].events |= POLLOUT;
        if (poll(fds, 2, 20) < 0 && errno != EINTR) break;
        if (fds[0].revents & POLLIN) {
            uint64_t value;
            while (read(s->wake, &value, sizeof(value)) == ssize_t(sizeof(value))) {}
        }
        if (fds[1].revents && !pump(*s, fd, fds[1].revents, false)) break;
    }
    s->Disconnect();
    tcsetattr(fd, TCSANOW, &s->savedTty);
}

// TCP or Unix socket listener. One client at a time; a second client is accepted and closed at once.
void tcpWorker(std::shared_ptr<Shared> s, int listener) {
    int client = -1;
    while (!s->stop) {
        const bool draining = client < 0 && s->drainOnDisconnect && s->rxSize;
        pollfd fds[3] = {{s->wake, POLLIN, 0}, {draining ? -1 : listener, POLLIN, 0}, {client, 0, 0}};
        if (client >= 0) {
            fds[2].events = POLLRDHUP;  // peer close, seen even while not reading
            if (s->rxSize < HostSerial::queueBytes) fds[2].events |= POLLIN;
            if (s->txSize) fds[2].events |= POLLOUT;
        }
        if (poll(fds, client >= 0 ? 3 : 2, -1) < 0 && errno != EINTR) break;
        if (fds[0].revents & POLLIN) {
            uint64_t value;
            while (read(s->wake, &value, sizeof(value)) == ssize_t(sizeof(value))) {}
        }
        if (fds[1].revents & POLLIN) {
            const int accepted = accept(listener, nullptr, nullptr);
            if (accepted >= 0 && client < 0 && nonblocking(accepted)) {
                const int on = 1;
                setsockopt(accepted, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
                client = accepted;
                {
                    std::lock_guard lock(s->mutex);
                    s->ClearTx();
                    if (s->scopedReceive) {s->ClearReceive();++s->peerGeneration;}
                }
                s->connected = true;
            } else if (accepted >= 0) {
                close(accepted);
            }
        }
        if (client >= 0 && fds[2].revents && !pump(*s, client, fds[2].revents, true)) {
            closeFd(client);
            s->Disconnect();
        }
    }
    closeFd(client);
}
#endif

// The sync manager's side of the queues: it reads what the guest sent and queues its answers
// for the guest. A closed receive window drops answers as pump does.
class SharedStream final : public frondSync::SyncStream {
   public:
    explicit SharedStream(Shared& s) : s(s) {}
    long Read(uint8_t* out, size_t max, int timeoutMs) override {
        std::unique_lock lock(s.mutex);
        s.queueChanged.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return s.stop || !s.tx.empty(); });
        if (s.stop) return -1;
        const size_t n = std::min(max, s.tx.size());
        std::copy_n(s.tx.begin(), n, out);
        s.tx.erase(s.tx.begin(), s.tx.begin() + n);
        s.txSize = s.tx.size();
        s.sent += n;
        return long(n);
    }
    bool Write(const uint8_t* data, size_t size) override { return Queue(data, size, 0); }
    bool WriteWithHeader(const uint8_t* data, size_t size, size_t headerSize) override {
        return Queue(data, size, headerSize);
    }
    void Abort() override { s.Stop(); }

   private:
    bool Queue(const uint8_t* data, size_t size, size_t headerSize) {
        std::unique_lock lock(s.mutex);
        while (size) {
            const bool ready = s.queueChanged.wait_for(lock, std::chrono::milliseconds(10), [&] {
                const auto room = HostSerial::queueBytes - s.rx.size();
                return s.stop || (s.scopedReceive && !s.receiveEnabled) ||
                       (headerSize ? !s.rxPacketEnd && room >= headerSize : room != 0);
            });
            if (!ready) continue;
            if (s.stop) return false;
            if (s.scopedReceive && !s.receiveEnabled) {
                s.rxDiscarded += size;
                s.received += size;
                return true;
            }
            const size_t n = std::min(size, HostSerial::queueBytes - s.rx.size());
            if (headerSize) {
                s.rxPacketEnd = s.rx.size() + headerSize;
                headerSize = 0;
            }
            s.rx.insert(s.rx.end(), data, data + n);
            s.rxSize = s.rx.size();
            s.received += n;
            data += n;
            size -= n;
        }
        return true;
    }

    Shared& s;
};

void syncWorker(std::shared_ptr<Shared> s, frondSync::Transport transport) {
    SharedStream stream(*s);
    auto& manager = frondSync::SyncManager::Get();
    manager.EndpointOpened(transport);
    manager.Serve(stream, transport, s->stop);
    manager.EndpointClosed(transport);
}

std::thread startWorker(std::shared_ptr<Shared> shared, HostSerial::Kind kind, int fd, bool usb) {
    if (kind == HostSerial::Kind::syncManager)
        return std::thread(syncWorker, shared, usb ? frondSync::Transport::usb : frondSync::Transport::serial);
#ifndef _WIN32
    if (kind == HostSerial::Kind::pty) return std::thread(ptyWorker, shared, fd);
    if (kind == HostSerial::Kind::hostTty) return std::thread(ttyWorker, shared, fd);
    return std::thread(tcpWorker, shared, fd);
#else
    return {};
#endif
}
}  // namespace

#ifndef FROND_BYTE_LINK_ONLY
static_assert(hostUartCts == PXA_UART_CTS && hostUartDsr == PXA_UART_DSR && hostUartRi == PXA_UART_RI &&
              hostUartDcd == PXA_UART_DCD && hostUartNone == UART_CHAR_NONE);
namespace {
class PxaHostUartPort final : public HostUartPort {
   public:
    void Overrun() { pxaUartReceiveOverrun(uart); }
    explicit PxaHostUartPort(PxaUart* uart) : uart(uart) {}
    bool Attach(Read read, Write write, Active active, Detached detached, void* context) override {
        return pxaUartAttachExternal(uart, read, write, active, nullptr, detached, context);
    }
    void Detach() override { pxaUartDetachExternal(uart); }
    bool SetInputs(uint8_t asserted) override { return pxaUartSetModemInputs(uart, asserted); }
    bool WantsInput() const override { return pxaUartHostReceiveReady(uart); }
    bool ReceiverEnabled() const override { return pxaUartReceiverEnabled(uart); }
    uint32_t DisableCount() const override { return pxaUartDisableCount(uart); }
    void Kick() override { pxaUartKick(uart); }
    HostUartMode Mode() const override {
        const auto state = pxaUartIrState(uart);
        return {state.baud, uint32_t(state.lcr & 0x3f), state.receive, state.transmit};
    }

   private:
    PxaUart* uart;
};
}  // namespace

struct HostSerial::Impl {
    Config config;
    HostUartPort* uart{nullptr};
    std::unique_ptr<PxaHostUartPort> pxaPort;
    HostLinkConditions conditions;
    bool offline{};
    SerialHostRoute route{};
    bool restart{}, window{};
    std::string error;
    uint64_t receiveTag{};
    std::shared_ptr<Shared> shared;
    std::thread worker;
    int fd{-1};  // PTY master or listener, owned by the worker while it runs
    ino_t socketInode{0};  // Unix socket file made by openEndpoint
    std::string endpoint;
    bool attached{false};
    int lastInputs{-1};
    bool ctsOpen{true};
    uint32_t disableCount{0};
    uint64_t consumed{0};         // bytes taken from rx by the guest or dropped
    uint64_t receivedAtService{0};  // shared->received at the previous Service

    static uint_fast16_t Read(void* context) {
        auto& self = *static_cast<Impl*>(context);
        if (!self.shared) return UART_CHAR_NONE;
        auto& s = *self.shared;
        // The peer honours RTS, like a host port with hardware flow control.
        if (!s.rxSize.load(std::memory_order_relaxed) || !self.uart->WantsInput())
            return UART_CHAR_NONE;
        auto& lab = frondLab::Current();
        if (!lab.serialOnline || self.offline || !self.conditions.Ready(lab.nowNs, lab.serialDelayMs))
            return UART_CHAR_NONE;
        uint8_t byte;
        size_t left;
        {
            std::lock_guard lock(s.mutex);
            if (s.rx.empty()) return UART_CHAR_NONE;
            byte = s.rx.front();
            s.rx.pop_front();
            left = s.rxSize = s.rx.size();
            ++self.consumed;
        }
        if (left == queueBytes / 2) s.Wake();
        self.conditions.waiting = false;
        if (lab.serialOverrun && self.pxaPort) {
            lab.serialOverrun = false;
            self.pxaPort->Overrun();
            ++s.rxDiscarded;
            return UART_CHAR_NONE;
        }
        if (HostLinkConditions::Lose(self.conditions.rx, lab.serialLoss)) {
            ++s.rxDiscarded;
            return UART_CHAR_NONE;
        }
        return byte;
    }
    static void Write(uint_fast16_t chr, void* context) {
        auto& self = *static_cast<Impl*>(context);
        auto* shared = self.shared.get();
        if (!shared) return;
        auto& s = *shared;
        const auto& lab = frondLab::Current();
        if (!lab.serialOnline || self.offline || HostLinkConditions::Lose(self.conditions.tx, lab.serialLoss)) {
            ++s.txDropped;
            return;
        }
        bool wasEmpty = false;
        if (s.connected) {
            std::lock_guard lock(s.mutex);
            if (s.tx.size() < queueBytes) {
                wasEmpty = s.tx.empty();
                s.tx.push_back(uint8_t(chr));
                s.txSize = s.tx.size();
            } else {
                ++s.txDropped;
            }
        } else {
            ++s.txDropped;  // no peer on the line
        }
        if (wasEmpty) s.Wake();
    }
    static bool Active(void* context) {
        const auto* shared = static_cast<Impl*>(context)->shared.get();
        return shared && shared->rxSize.load(std::memory_order_relaxed) != 0;
    }
    void CloseEndpoint() {
        if (!shared) return;
        shared->Stop();
        if(worker.joinable())worker.join();
        closeFd(fd);closeFd(shared->wake);closeFd(shared->wakeWrite);shared.reset();
#ifndef _WIN32
        if(config.kind==Kind::unixSocket)frondUnix::Remove(config.path,socketInode);
#endif
        socketInode=0;window=false;lastInputs=-1;endpoint.clear();
    }
    static void Replaced(void* context) {
        auto& self=*static_cast<Impl*>(context);
        self.uart->SetInputs(0);
        self.CloseEndpoint();self.restart=true;
    }
    static void ModeChanged(void* context) {
        auto& self=*static_cast<Impl*>(context);
        if(!self.shared || self.route.paused(self.route.context))return;
        const bool enabled=self.route.enabled(self.route.context) && self.uart->ReceiverEnabled();
        const auto state=self.uart->Mode();
        const uint64_t tag=(uint64_t(state.baud)<<16)|state.format;
        auto& s=*self.shared;
        std::lock_guard lock(s.mutex);
        if(self.window!=enabled || (enabled && tag!=self.receiveTag)) {
            s.receiveEnabled=enabled;s.receiveTag=tag;s.ClearReceive();s.ClearTx();
            self.window=enabled;self.receiveTag=tag;
        }
        if(!enabled && self.lastInputs!=0 && self.uart->SetInputs(0)) self.lastInputs=0;
    }
    static void Detached(void* context) {
        auto& self = *static_cast<Impl*>(context);
        self.attached = false;
        self.lastInputs = -1;
        if (self.shared) self.DropQueues();
    }
    void DropQueues() {
        conditions = {};
        DropReceived(SIZE_MAX);
        std::lock_guard lock(shared->mutex);
        shared->ClearTx();
    }
    // Drops up to count bytes from the front of the receive queue.
    void DropReceived(size_t count) {
        bool wasFull;
        {
            std::lock_guard lock(shared->mutex);
            wasFull = shared->rx.size() >= queueBytes / 2;
            count = std::min(count, shared->rx.size());
            shared->rx.erase(shared->rx.begin(), shared->rx.begin() + count);
            shared->rxSize = shared->rx.size();
            shared->rxDiscarded += count;
            consumed += count;
        }
        if (wasFull && count) shared->Wake();
    }
};

#endif

bool HostSerial::Parse(const std::string& text, Config& config, bool allowHostTty) {
    if (allowHostTty && text.rfind("host:", 0) == 0) {
        if (text.size() < 7 || text[5] != '/' || text.find('\0') != std::string::npos) return false;
        config = {Kind::hostTty, 0, text.substr(5)};
        return true;
    }
    if (text == "off") {
        config = {};
        return true;
    }
    if (text == "pty") {
        config = {Kind::pty, 0, {}};
        return true;
    }
    if (text == "sync") {
        config = {Kind::syncManager, 0, {}};
        return true;
    }
    if (text.rfind("unix:", 0) == 0) {
        if (text.size() < 6 || text.find('\0') != std::string::npos) return false;
        config = {Kind::unixSocket, 0, text.substr(5)};
        return true;
    }
    if (text.rfind("tcp:", 0) != 0 || text.size() < 5 || text.size() > 9) return false;
    unsigned port = 0;
    for (size_t i = 4; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        port = port * 10 + unsigned(text[i] - '0');
    }
    if (port > 65535) return false;
    config = {Kind::tcp, uint16_t(port), {}};
    return true;
}

std::string HostSerial::Format(const Config& config) {
    switch (config.kind) {
        case Kind::pty:
            return "pty";
        case Kind::tcp:
            return "tcp:" + std::to_string(config.port);
        case Kind::unixSocket:
            return "unix:" + config.path;
        case Kind::syncManager:
            return "sync";
        case Kind::hostTty:
            return "host:" + config.path;
        default:
            return "off";
    }
}

#ifndef FROND_BYTE_LINK_ONLY
HostSerial::HostSerial() : impl(std::make_unique<Impl>()) {}
HostSerial::~HostSerial() { Stop(); }
#endif

namespace {
#ifdef _WIN32
bool openHostEndpoint(const HostSerial::Config&, Shared&, int&, std::string&, uint16_t&, ino_t&, std::string& error) {
    error = "Host serial isn't available on Windows yet.";
    return false;
}
#else
// Opens a PTY master, a 127.0.0.1 listener or a Unix socket listener and the worker's eventfd.
bool openHostEndpoint(const HostSerial::Config& config, Shared& shared, int& fd, std::string& endpoint,
                  uint16_t& port, ino_t& inode, std::string& error) {
#ifdef __linux__
    shared.wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    shared.wakeWrite = -1;
    if (shared.wake < 0) {
#else
    if (!frondPosix::WakePipe(shared.wake, shared.wakeWrite)) {
#endif
        error = std::string("wake: ") + strerror(errno);
        return false;
    }
    fd = -1;
    port = config.port;
    inode = 0;
    if (config.kind == HostSerial::Kind::hostTty) {
        fd = open(config.path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0 || tcgetattr(fd, &shared.savedTty) != 0) {
            error = std::string("Could not open serial tty: ") + strerror(errno);
            closeFd(fd);
            closeFd(shared.wake); closeFd(shared.wakeWrite);
            return false;
        }
        endpoint = config.path;
        shared.connected = true;
    } else if (config.kind == HostSerial::Kind::unixSocket) {
        fd = frondUnix::Listen(config.path, error, inode);
        if (fd < 0) {
            closeFd(shared.wake);closeFd(shared.wakeWrite);
            return false;
        }
        endpoint = config.path;
    } else if (config.kind == HostSerial::Kind::pty) {
        fd = posix_openpt(O_RDWR | O_NOCTTY);
        const char* name = fd >= 0 && grantpt(fd) == 0 && unlockpt(fd) == 0 ? ptsname(fd) : nullptr;
        termios raw{};
        if (!name || !nonblocking(fd) || tcgetattr(fd, &raw) != 0) {
            error = std::string("Could not open a PTY: ") + strerror(errno);
            closeFd(fd);
            closeFd(shared.wake);closeFd(shared.wakeWrite);
            return false;
        }
        cfmakeraw(&raw);
        tcsetattr(fd, TCSANOW, &raw);
        endpoint = name;
        shared.connected = true;
    } else {
        fd = frondPosix::Socket(AF_INET, SOCK_STREAM | frondPosix::kNonblock | frondPosix::kCloexec, 0);
        const int on = 1;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(config.port);
        socklen_t length = sizeof(address);
        if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) != 0 ||
            bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || listen(fd, 1) != 0 ||
            getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            error = "Could not listen on 127.0.0.1:" + std::to_string(config.port) + ": " + strerror(errno);
            closeFd(fd);
            closeFd(shared.wake);closeFd(shared.wakeWrite);
            return false;
        }
        port = ntohs(address.sin_port);
        endpoint = "127.0.0.1:" + std::to_string(port);
    }
    return true;
}
#endif

bool openEndpoint(const HostSerial::Config& config, Shared& shared, int& fd, std::string& endpoint,
                  uint16_t& port, ino_t& inode, std::string& error) {
    if (config.kind != HostSerial::Kind::syncManager)
        return openHostEndpoint(config, shared, fd, endpoint, port, inode, error);
    fd = -1;
    port = 0;
    inode = 0;
    endpoint = "sync manager";
    shared.connected = true;
    return true;
}
}  // namespace

#ifndef FROND_BYTE_LINK_ONLY
bool HostSerial::Start(PxaUart* uart, const Config& config, std::string& error, SerialHostRoute route) {
    if (config.kind == Kind::off || !uart) return Start(static_cast<HostUartPort*>(nullptr), config, error, route);
    auto port = std::make_unique<PxaHostUartPort>(uart);
    if (!Start(port.get(), config, error, route)) return false;
    impl->pxaPort = std::move(port);
    return true;
}

bool HostSerial::Start(HostUartPort* uart, const Config& config, std::string& error, SerialHostRoute route) {
    Stop();impl->error.clear();
    if (config.kind == Kind::off) return true;
    if (!uart) {
        error = "This device has no serial port.";
        return false;
    }
    impl->route=route;
    if(route.context) {
        SerialHostHooks hooks{impl.get(),Impl::Read,Impl::Write,Impl::Active,Impl::Replaced,Impl::ModeChanged};
        if(!route.setHooks || !route.enabled || !route.paused || !route.available || !route.setHooks(route.context,&hooks)) {
            impl->route={};error="Serial UART is busy; detach the infrared accessory first.";return false;
        }
    }
    auto shared = std::make_shared<Shared>();
    shared->scopedReceive=route.context!=nullptr;
    int fd = -1;
    std::string endpoint;
    uint16_t port = 0;
    ino_t inode = 0;
    if (!openEndpoint(config, *shared, fd, endpoint, port, inode, error)) {
        if(route.context)route.setHooks(route.context,nullptr);
        impl->route={};return false;
    }
    impl->config = {config.kind, port, config.path};
    impl->socketInode = inode;
    impl->uart = uart;
    impl->shared = shared;
    impl->fd = fd;
    impl->endpoint = endpoint;
    impl->attached = route.context!=nullptr;
    impl->restart=false;impl->window=false;
    impl->lastInputs = -1;
    impl->ctsOpen = true;
    impl->conditions = {};
    impl->offline = false;
    impl->consumed = impl->receivedAtService = 0;
    impl->worker = startWorker(shared, config.kind, fd, false);
    return true;
}

void HostSerial::Stop() {
    if(impl->route.context) {
        impl->route.setHooks(impl->route.context,nullptr);
        impl->uart->SetInputs(0);
    } else if(impl->shared && impl->attached) impl->uart->Detach();
    impl->CloseEndpoint();
    impl->route={};impl->restart=false;impl->uart=nullptr;impl->pxaPort.reset();impl->attached=false;
    impl->config={};impl->endpoint.clear();impl->error.clear();
}

void HostSerial::Service() {
    if(impl->route.context) {
        if(impl->route.paused(impl->route.context))return;
        if(impl->restart && !impl->route.available(impl->route.context)) {
            Stop();impl->error="Restored accessory owns the serial UART.";return;
        }
        if(impl->restart) {
            auto shared=std::make_shared<Shared>();shared->scopedReceive=true;
            uint16_t port=0;std::string error;
            if(!openEndpoint(impl->config,*shared,impl->fd,impl->endpoint,port,impl->socketInode,error)) {
                Stop();impl->error=error;return;
            }
            impl->shared=shared;impl->restart=false;
            impl->worker=startWorker(shared,impl->config.kind,impl->fd,false);
        }
        Impl::ModeChanged(impl.get());
        if(!impl->route.enabled(impl->route.context))return;
    }
    auto* s = impl->shared.get();
    if (!s) return;
    if (!impl->attached) {
        if (!impl->uart->Attach(Impl::Read, Impl::Write, Impl::Active, Impl::Detached, impl.get()))
            return;  // busy, frozen or in loopback; try again next time
        impl->attached = true;
        impl->lastInputs = -1;
        impl->disableCount = impl->uart->DisableCount();
        impl->receivedAtService = s->received;
    }
    const auto& lab = frondLab::Current();
    if (!lab.serialOnline || impl->offline) {
        impl->DropQueues();
        impl->offline = !lab.serialOnline;
    }
    // A closed port has no receiver: bytes from the host are lost, as on a wire.
    // After a close and reopen since the last call, drop the bytes that were
    // already waiting then; later ones may have come after the reopen.
    const auto disabled = impl->uart->DisableCount();
    const uint64_t waiting = impl->receivedAtService;
    impl->receivedAtService = s->received;
    if (!impl->route.context && !impl->uart->ReceiverEnabled())
        impl->DropReceived(SIZE_MAX);
    else if (!impl->route.context && disabled != impl->disableCount && waiting > impl->consumed)
        impl->DropReceived(size_t(waiting - impl->consumed));
    impl->disableCount = disabled;
    const size_t pending = s->txSize;
    if (pending >= queueBytes / 2) impl->ctsOpen = false;
    if (pending <= queueBytes / 4) impl->ctsOpen = true;
    int lines = hostUartDsr | hostUartDcd | hostUartCts;
#ifndef _WIN32
    if (impl->config.kind == Kind::hostTty) {
        const auto mode = impl->uart->Mode();
        const uint32_t baud = ttySpeed(mode.baud) ? mode.baud : 38400;
        const uint32_t settings = baud | (impl->uart->Rts() ? 1u << 31 : 0) | (impl->uart->Dtr() ? 1u << 30 : 0);
        if (s->ttySettings.exchange(settings) != settings) s->Wake();
        if (const auto physical = s->ttyInputs.load(); physical >= 0) lines = physical;
    }
#endif
    if (!s->rxSize || !lab.serialDelayMs || !impl->uart->ReceiverEnabled()) impl->conditions.waiting = false;
    if (!impl->ctsOpen || !lab.serialCts) lines &= ~hostUartCts;
    if (impl->offline) lines = 0;
    const int inputs = s->connected ? lines : 0;
    if (inputs != impl->lastInputs && impl->uart->SetInputs(uint8_t(inputs)))
        impl->lastInputs = inputs;
    if (s->rxSize) impl->uart->Kick();
}

HostSerial::Config HostSerial::GetConfig() const { return impl->config; }
bool HostSerial::Attached() const { return impl->attached; }
bool HostSerial::Connected() const { return impl->shared && impl->shared->connected; }
std::string HostSerial::Endpoint() const { return impl->endpoint; }

std::string HostSerial::Describe() const {
    if (impl->config.kind == Kind::hostTty) {
        if (impl->restart) return "host suspended";
        if (impl->shared) return Connected() ? "host connected" : "host waiting";
    }
    if (!impl->shared) return impl->restart ? Format(impl->config)+" suspended" :
        impl->error.empty()?"off":"off error: "+impl->error;
    if (impl->config.kind == Kind::syncManager) return "sync " + frondSync::SyncManager::Get().Status().Describe();
    const auto kind = impl->config.kind;
    const char* name = kind == Kind::pty ? "pty " : kind == Kind::unixSocket ? "unix " : "tcp ";
    return std::string(name) +
           impl->endpoint +
           (Connected() ? " connected" : " waiting");
}

HostSerial::Counters HostSerial::GetCounters() const {
    if (!impl->shared) return {};
    auto& s = *impl->shared;
    return {s.received, s.sent, s.rxDiscarded, s.txDropped};
}
size_t HostSerial::PendingReceive() const { return impl->shared ? impl->shared->rxSize.load() : 0; }
size_t HostSerial::PendingSend() const { return impl->shared ? impl->shared->txSize.load() : 0; }

#endif

struct HostByteLink::Impl {
    HostSerial::Config config;
    std::shared_ptr<Shared> shared;
    std::thread worker;
    int fd{-1};
    ino_t socketInode{0};
    std::string endpoint;
};

HostByteLink::HostByteLink() : impl(std::make_unique<Impl>()) {}
HostByteLink::~HostByteLink() { Close(); }

bool HostByteLink::Open(const HostSerial::Config& config, std::string& error, bool scopedReceive,
                        DisconnectInput disconnectInput) {
    Close();
    if (config.kind == HostSerial::Kind::off) return true;
    auto shared = std::make_shared<Shared>();
    shared->scopedReceive=scopedReceive;
    shared->drainOnDisconnect = scopedReceive && disconnectInput == DisconnectInput::drain;
    int fd = -1;
    std::string endpoint;
    uint16_t port = 0;
    ino_t inode = 0;
    if (!openEndpoint(config, *shared, fd, endpoint, port, inode, error)) return false;
    impl->config = {config.kind, port, config.path};
    impl->socketInode = inode;
    impl->shared = shared;
    impl->fd = fd;
    impl->endpoint = endpoint;
    impl->worker = startWorker(shared, config.kind, fd, true);
    return true;
}

void HostByteLink::SetReceiveWindow(bool enabled,uint64_t tag) {
    auto* s=impl->shared.get();if (!s || !s->scopedReceive) return;
    {
        std::lock_guard lock(s->mutex);
        if (s->receiveEnabled==enabled && (!enabled || s->receiveTag==tag)) return;
        s->receiveEnabled=enabled;s->receiveTag=tag;s->ClearReceive();
    }
    s->Wake();
}

void HostByteLink::Close() {
    if (!impl->shared) return;
    impl->shared->Stop();
    if (impl->worker.joinable()) impl->worker.join();
    closeFd(impl->fd);
    closeFd(impl->shared->wake);
    closeFd(impl->shared->wakeWrite);
    impl->shared.reset();
#ifndef _WIN32
    if (impl->config.kind == HostSerial::Kind::unixSocket) frondUnix::Remove(impl->config.path, impl->socketInode);
#endif
    impl->socketInode = 0;
    impl->config = {};
    impl->endpoint.clear();
}

bool HostByteLink::IsOpen() const { return bool(impl->shared); }
bool HostByteLink::Connected() const { return impl->shared && impl->shared->connected; }
HostSerial::Config HostByteLink::GetConfig() const { return impl->config; }
std::string HostByteLink::Endpoint() const { return impl->endpoint; }

size_t HostByteLink::Receive(uint8_t* out, size_t max) {
    return ReceiveForPeer(out, max, UINT64_MAX);
}

size_t HostByteLink::ReceiveForPeer(uint8_t* out, size_t max, uint64_t generation) {
    auto* s = impl->shared.get();
    if (!s || !s->rxSize.load(std::memory_order_relaxed)) return 0;
    size_t count, left;
    {
        std::lock_guard lock(s->mutex);
        const auto peer = s->peerGeneration.load();
        const bool draining = s->drainOnDisconnect && !s->connected && peer == generation + 1;
        if (generation != UINT64_MAX && peer != generation && !draining) return 0;
        count = std::min(max, s->rx.size());
        if (s->rxPacketEnd) {
            count = std::min(count, s->rxPacketEnd);
            s->rxPacketEnd -= count;
        }
        std::copy(s->rx.begin(), s->rx.begin() + count, out);
        s->rx.erase(s->rx.begin(), s->rx.begin() + count);
        left = s->rxSize = s->rx.size();
    }
    // The worker stopped reading the host while the queue was full.
    if (count && ((s->drainOnDisconnect && left == 0) ||
        (left + count >= HostSerial::queueBytes / 2 && left < HostSerial::queueBytes / 2))) s->Wake();
    return count;
}

size_t HostByteLink::SendSpace() const {
    auto* s = impl->shared.get();
    if (!s || !s->connected) return 0;
    return HostSerial::queueBytes - std::min(HostSerial::queueBytes, s->txSize.load());
}

size_t HostByteLink::Send(const uint8_t* data, size_t size) {
    return SendForPeer(data,size,UINT64_MAX);
}
uint64_t HostByteLink::PeerGeneration() const {return impl->shared?impl->shared->peerGeneration.load():0;}
bool HostByteLink::PeerActive(uint64_t generation, bool includeDraining) const {
    auto* s = impl->shared.get();
    if (!s) return false;
    std::lock_guard lock(s->mutex);
    const auto peer = s->peerGeneration.load();
    if (s->connected) return peer == generation;
    return includeDraining && s->drainOnDisconnect && peer == generation + 1 && !s->rx.empty();
}
size_t HostByteLink::SendForPeer(const uint8_t* data, size_t size,uint64_t generation) {
    auto* s = impl->shared.get();
    if (!s || !s->connected) return 0;
    bool wasEmpty;
    size_t count;
    {
        std::lock_guard lock(s->mutex);
        if (!s->connected || (generation!=UINT64_MAX && generation!=s->peerGeneration)) return 0;
        count = std::min(size, HostSerial::queueBytes - std::min(HostSerial::queueBytes, s->tx.size()));
        wasEmpty = s->tx.empty();
        s->tx.insert(s->tx.end(), data, data + count);
        s->txSize = s->tx.size();
    }
    if (wasEmpty && count) s->Wake();
    return count;
}

void HostByteLink::Clear() {
    auto* s = impl->shared.get();
    if (!s) return;
    bool wasFull;
    {
        std::lock_guard lock(s->mutex);
        wasFull = s->rx.size() >= HostSerial::queueBytes / 2;
        s->rxDiscarded += s->rx.size();
        s->rx.clear();
        s->rxSize = 0;
        s->rxPacketEnd = 0;
        s->ClearTx();
    }
    if (wasFull || s->drainOnDisconnect) s->Wake();
}

size_t HostByteLink::PendingReceive() const { return impl->shared ? impl->shared->rxSize.load() : 0; }
size_t HostByteLink::PendingSend() const { return impl->shared ? impl->shared->txSize.load() : 0; }
HostSerial::Counters HostByteLink::GetCounters() const {
    if (!impl->shared) return {};
    auto& s = *impl->shared;
    return {s.received, s.sent, s.rxDiscarded, s.txDropped};
}
