#include "PrintJob.h"
#include <algorithm>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QPageSize>
#include <QPainter>
#include <QObject>
#include <QPrinter>
#include <QRegularExpression>

namespace frondPrint {

QString jobChangeNotice(const Ledger& job, int64_t snapshot, bool completed) {
    if (job.canFinish(snapshot)) return {};
    if (!job.bytes) return completed ? QString() : QObject::tr("The print job is no longer available.");
    return completed ? QObject::tr("More data arrived. The updated job is still waiting.")
                     : QObject::tr("The print job changed. Choose the action again.");
}

Status parseStatus(const QString& message) {
    static const QRegularExpression pattern(R"((attached|off) (\S+) bytes=(\d+)(?: receiving=(\d+))? last=(\S+) idle=(-?\d+)\s*$)");
    Status s;
    const auto m = pattern.match(message);
    if (!m.hasMatch()) return s;
    s.valid = true;
    s.attached = m.captured(1) == "attached";
    s.state = m.captured(2);
    s.bytes = m.captured(3).toLongLong();
    s.receiving = m.captured(4).toLongLong();
    s.last = m.captured(5);
    s.idleMs = m.captured(6).toLongLong();
    s.error = message.left(m.capturedStart()).trimmed();
    return s;
}

UsbPort parseUsbPort(const QString& message) {
    UsbPort s;
    const auto words = message.split(' ', Qt::SkipEmptyParts);
    if (words.isEmpty()) return s;
    s.port = words[0];
    if (s.port != "off" && s.port != "printer" && s.port != "wifi") return s;
    s.valid = true;
    if (s.port != "wifi") return s;
    s.powered = words.size() > 1 && words[1] == "powered";
    for (const auto& word : words) {
        if (word == "link=up") s.linkUp = true;
        else if (word.startsWith("ip=")) s.ip = word.mid(3);
    }
    // The core says ip=none until the guest has sent from its address.
    if (s.ip == "none") s.ip.clear();
    return s;
}

QString wifiReadout(const UsbPort& state) {
    if (!state.valid || state.port != "wifi") return {};
    if (state.linkUp) return QObject::tr("Connected") + (state.ip.isEmpty() ? QString() : ", " + state.ip);
    return state.powered ? QObject::tr("Not connected") : QObject::tr("Waiting for the Dana");
}

QString moduleReadout(const QString& state, bool radioOn) {
    if (!radioOn) return QObject::tr("Off");
    if (state.trimmed() == "off") return QObject::tr("Waiting for the Dana");
    return wifiReadout(parseUsbPort("wifi " + state));
}

void pdfOutput(QPrinter* printer, const QString& path) {
    printer->setOutputFormat(QPrinter::PdfFormat);
    printer->setOutputFileName(path);
    printer->setPageSize(QPageSize(QPageSize::Letter));
    printer->setPageOrientation(QPageLayout::Portrait);
}

static void setPaper(QPrinter* printer, const frond::PositionedPrintPage& page) {
    if (printer->outputFormat() == QPrinter::PdfFormat)
        printer->setPageSize(QPageSize(QSizeF(page.widthTwips / 20.0, page.heightTwips / 20.0), QPageSize::Point));
}

static int drawPositionedPages(QPrinter* printer, const std::vector<frond::PositionedPrintPage>& pages) {
    setPaper(printer, pages.front());
    QPainter painter(printer);
    if (!painter.isActive()) return 0;
    int drawn = 0;
    for (const auto& page : pages) {
        if (drawn) {
            setPaper(printer, page);
            if (!printer->newPage()) break;
        }
        const auto area = printer->pageLayout().paintRectPixels(printer->resolution());
        const double scale = std::min(double(area.width()) / page.widthTwips, double(area.height()) / page.heightTwips);
        painter.save();
        // A QPrinter painter already starts at the printable area's top left.
        painter.translate((area.width() - page.widthTwips * scale) / 2, (area.height() - page.heightTwips * scale) / 2);
        painter.scale(scale, scale);
        painter.setClipRect(QRectF(0, 0, page.widthTwips, page.heightTwips));
        for (const auto& run : page.runs) {
            QFont font(QString::fromStdString(run.font));
            font.setPixelSize(run.fontTwips);
            font.setBold(run.bold);
            font.setItalic(run.italic);
            font.setUnderline(run.underline);
            font.setStrikeOut(run.strikeout);
            const auto text = QString::fromStdString(run.text);
            const double advance = QFontMetricsF(font, printer).horizontalAdvance(text);
            double x = run.xTwips;
            if (run.alignment == frond::PrintAlignment::centre) x += (run.widthTwips - advance) / 2;
            if (run.alignment == frond::PrintAlignment::right) x += run.widthTwips - advance;
            painter.save();
            if (run.clip) {
                const auto& clip = *run.clip;
                painter.setClipRect(QRectF(QPointF(clip.leftTwips, clip.topTwips),
                                           QPointF(clip.rightTwips, clip.bottomTwips)), Qt::IntersectClip);
            }
            painter.setFont(font);
            painter.setPen(QColor::fromRgb(run.rgb));
            painter.drawText(QPointF(x, run.yTwips), text);
            painter.restore();
        }
        painter.restore();
        ++drawn;
    }
    return drawn;
}

int drawPages(QPrinter* printer, const frond::PrintText& text) {
    if (!text.renderable) return 0;
    if (!text.positionedPages.empty()) return drawPositionedPages(printer, text.positionedPages);
    QPainter painter;
    if (!painter.begin(printer)) return 0;
    const auto area = printer->pageLayout().paintRectPixels(printer->resolution());
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPixelSize(100);
    const QFontMetricsF probe(font, printer);
    const double columnsWidth = probe.horizontalAdvance(QString(frond::kPrintColumns, QLatin1Char('0')));
    const double linesHeight = probe.lineSpacing() * frond::kPrintLinesPerPage;
    const double scale = std::min(area.width() / std::max(1.0, columnsWidth), area.height() / std::max(1.0, linesHeight));
    font.setPixelSize(std::max(1, int(100 * scale)));
    painter.setFont(font);
    const QFontMetricsF metrics(font, printer);
    int drawn = 0;
    for (const auto& page : text.pages) {
        if (drawn > 0 && !printer->newPage()) break;
        double y = area.top() + metrics.ascent();
        for (const auto& line : page) {
            painter.drawText(QPointF(area.left(), y), QString::fromUtf8(line.data(), int(line.size())));
            y += metrics.lineSpacing();
        }
        drawn++;
    }
    painter.end();
    return drawn;
}

}  // namespace frondPrint
