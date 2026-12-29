#pragma once
// The Dana's USB printer in the desktop app: the core's status line, when a job counts as
// received, and drawing PrintText pages on a printer or PDF.
#include <QString>
#include <QtGlobal>
#include "Printing.h"

class QPrinter;

namespace frondPrint {

// "[error text ]attached|off STATE bytes=N [receiving=R ]last=LAST idle=MS"; valid is false for anything
// else. R, the bytes of a job still coming in, is only on the IR printer's line.
struct Status {
    bool valid{false}, attached{false};
    QString state, last, error;
    qint64 bytes{0}, receiving{0}, idleMs{-1};
};
Status parseStatus(const QString& message);
QString jobChangeNotice(const Ledger& job, int64_t snapshot, bool completed);

// "off", "printer STATUS" or "wifi powered|unpowered link=up|down ip=ADDRESS ..." from usb-port-state.
struct UsbPort {
    bool valid{false}, powered{false}, linkUp{false};
    QString port, ip;
};
UsbPort parseUsbPort(const QString& message);
// The Wi-Fi adapter's line in the Connections panel.
QString wifiReadout(const UsbPort& state);
// The Dana Wireless's built-in module, from wifi-module-state: "off" while its radio is off, or the same fields
// without the leading word, "unpowered" while the Dana hasn't powered it.
QString moduleReadout(const QString& state, bool radioOn);

// A job counts as received when bytes have come in and then stopped for this long.
inline bool received(const Status& s) { return s.valid && ready(s.attached, s.bytes, s.idleMs); }

// One PrintText page per paper page, in a monospaced font sized so 80 columns by 66 lines fit
// the page. Returns the number of pages drawn, 0 if the printer couldn't be painted on.
int drawPages(QPrinter* printer, const frond::PrintText& text);
// Sets the printer to write a PDF to path on Letter paper, the paper PrintBoy and the Dana's printers use.
void pdfOutput(QPrinter* printer, const QString& path);

}  // namespace frondPrint
