// The desktop USB printer row: status parsing, the row by capability, and the PDF layout.
#include <QtTest>
#include <QPrinter>
#include <QPushButton>
#include <QLabel>
#include <QComboBox>
#include <QRegularExpression>
#include <QTemporaryDir>
#include "FirmwareInput.h"
#include "PrintJob.h"
#include "PrintWprt.h"
#include "PrinterPanel.h"

class DesktopPrint : public QObject {
    Q_OBJECT
 private slots:
    void statusParsing() {
        auto s = frondPrint::parseStatus("attached collecting bytes=289 last=none idle=3500");
        QVERIFY(s.valid && s.attached);
        QCOMPARE(s.state, QString("collecting"));
        QCOMPARE(s.bytes, qint64(289));
        QCOMPARE(s.last, QString("none"));
        QCOMPARE(s.idleMs, qint64(3500));
        QVERIFY(s.error.isEmpty());
        QVERIFY(frondPrint::received(s));
        s = frondPrint::parseStatus("attached collecting bytes=289 last=none idle=2999");
        QVERIFY(!frondPrint::received(s));
        s = frondPrint::parseStatus("attached collecting bytes=0 last=published idle=-1");
        QCOMPARE(s.idleMs, qint64(-1));
        QVERIFY(!frondPrint::received(s));
        s = frondPrint::parseStatus("off idle bytes=0 last=none idle=-1");
        QVERIFY(s.valid && !s.attached);
        QVERIFY(!frondPrint::received(s));
        // A failed save puts the error text in front of the status.
        s = frondPrint::parseStatus("Could not write the file. attached collecting bytes=0 last=rejected idle=-1");
        QVERIFY(s.valid);
        QCOMPARE(s.error, QString("Could not write the file."));
        QCOMPARE(s.last, QString("rejected"));
        QVERIFY(!frondPrint::parseStatus("Use attach on|off.").valid);
        QVERIFY(!frondPrint::parseStatus("").valid);
    }
    void usbPortParsing() {
        auto s = frondPrint::parseUsbPort("wifi powered link=up ip=10.0.2.15 mac=02:00:00:00:00:01 tx=3 rx=4 dropped=0");
        QVERIFY(s.valid && s.powered && s.linkUp);
        QCOMPARE(s.ip, QString("10.0.2.15"));
        QCOMPARE(frondPrint::wifiReadout(s), QString("Connected, 10.0.2.15"));
        s = frondPrint::parseUsbPort("wifi powered link=up ip=none mac=02:00:00:00:00:01 tx=2 rx=2 dropped=0");
        QCOMPARE(frondPrint::wifiReadout(s), QString("Connected"));
        s = frondPrint::parseUsbPort("wifi powered link=down ip= mac=02:00:00:00:00:01 tx=0 rx=0 dropped=0");
        QVERIFY(s.valid && !s.linkUp);
        QCOMPARE(frondPrint::wifiReadout(s), QString("Not connected"));
        s = frondPrint::parseUsbPort("wifi unpowered link=down ip= mac=02:00:00:00:00:01 tx=0 rx=0 dropped=0");
        QCOMPARE(frondPrint::wifiReadout(s), QString("Waiting for the Dana"));
        s = frondPrint::parseUsbPort("printer attached collecting bytes=0 last=none idle=-1");
        QVERIFY(s.valid);
        QCOMPARE(s.port, QString("printer"));
        QVERIFY(frondPrint::wifiReadout(s).isEmpty());
        QVERIFY(frondPrint::parseUsbPort("off").valid);
        QVERIFY(!frondPrint::parseUsbPort("").valid);
        QVERIFY(!frondPrint::parseUsbPort("Use usb-port off|printer|wifi.").valid);
    }
    void rowByCapability() {
        QWidget parent;
        PrinterPanel panel(&parent);
        parent.show();
        int shown = 0;
        for (const auto& p : deviceProfiles5) {
            const auto caps = frondFirmware::capabilities(static_cast<frondFirmware::Device>(p.deviceType));
            panel.setSupported(caps.usbPrinter, caps.usbWifi);
            QCOMPARE(panel.isVisible(), caps.usbPrinter || caps.usbWifi);
            QCOMPARE(panel.isVisible(), deviceTypeIsDana5(p.deviceType));
            shown += panel.isVisible();
        }
        QCOMPARE(shown, 2);
        // The Wireless has the USB port row for Off and Printer only, and the module row; the Dana has no module row.
        auto* moduleRow = panel.findChild<QWidget*>("wifiModuleRow");
        for (const auto& p : deviceProfiles5) {
            const auto caps = frondFirmware::capabilities(static_cast<frondFirmware::Device>(p.deviceType));
            panel.setSupported(caps.usbPrinter, caps.usbWifi);
            panel.setModuleSupported(caps.builtInWifi);
            QCOMPARE(moduleRow->isVisible(), p.deviceType == deviceTypeDanaWireless);
            if (p.deviceType == deviceTypeDanaWireless) {
                QVERIFY(panel.isVisible());
                auto* port = panel.findChild<QComboBox*>("usbPortChoice");
                QStringList items;
                for (int i = 0; i < port->count(); i++) items << port->itemText(i);
                QCOMPARE(items, (QStringList{"Off", "Printer"}));
            }
        }
        // The Dana lists Off, Printer and Wi-Fi adapter; a device with only a printer has no Wi-Fi choice.
        auto* box = panel.findChild<QComboBox*>("usbPortChoice");
        panel.setSupported(true, true);
        QStringList choices;
        for (int i = 0; i < box->count(); i++) choices << box->itemText(i);
        QCOMPARE(choices, (QStringList{"Off", "Printer", "Wi-Fi adapter"}));
        // The box widens for the longest choice when the choices come after the first show.
        PrinterPanel fresh;
        fresh.setFixedWidth(260);
        fresh.show();
        QVERIFY(QTest::qWaitForWindowExposed(&fresh));
        fresh.setSupported(true, true);
        fresh.setPort("wifi");
        fresh.setLinkReadout("Connected, 10.0.2.15");
        QApplication::processEvents();
        auto* freshBox = fresh.findChild<QComboBox*>("usbPortChoice");
        QVERIFY(freshBox->width() >= freshBox->fontMetrics().horizontalAdvance("Wi-Fi adapter"));
        QVERIFY(freshBox->width() >= freshBox->sizeHint().width());
        panel.setSupported(true, false);
        QCOMPARE(box->count(), 2);
    }
    void infraredBanner() {
        // The IR printer's panel is only the received-job choices, and the status line is the USB printer's.
        PrinterPanel panel(nullptr, true);
        panel.show();
        QVERIFY(!panel.findChild<QComboBox*>("usbPortChoice")->isVisible());
        QVERIFY(!panel.findChild<QLabel*>("printerReadout")->isVisible());
        auto* label = panel.findChild<QLabel*>("irPrinterReceived");
        QVERIFY(label);
        QSignalSpy discard(&panel, &PrinterPanel::discardRequested);
        panel.showReceived(289, true);
        QVERIFY(panel.receivedShown());
        QCOMPARE(label->text(), QString("Print received (289 byte(s))"));
        QVERIFY(panel.findChild<QPushButton*>("irPrinterPdf")->isEnabled());
        // Named only when another printer could also have sent it.
        panel.setSource("infrared printer");
        QCOMPARE(label->text(), QString("Print received from the infrared printer (289 byte(s))"));
        panel.setSource({});
        QCOMPARE(label->text(), QString("Print received (289 byte(s))"));
        panel.findChild<QPushButton*>("irPrinterDiscard")->click();
        QCOMPARE(discard.count(), 1);
        auto s = frondPrint::parseStatus("attached receiving bytes=120 last=none idle=100");
        QVERIFY(s.valid && s.attached && !frondPrint::received(s));
        s = frondPrint::parseStatus("attached ready bytes=289 last=none idle=3100");
        QVERIFY(frondPrint::received(s));
        QVERIFY(!frondPrint::parseStatus("off off bytes=0 last=none idle=-1").attached);
        // The IR printer's line also counts a job still coming in.
        s = frondPrint::parseStatus("attached receiving bytes=289 receiving=40 last=none idle=50");
        QVERIFY(s.valid && s.bytes == 289 && s.receiving == 40 && s.last == "none" && s.idleMs == 50);
        s = frondPrint::parseStatus("off off bytes=0 receiving=0 last=none idle=-1");
        QVERIFY(s.valid && !s.attached && s.receiving == 0);
    }
    void moduleRow() {
        PrinterPanel panel;
        panel.setSupported(true, false);
        panel.setModuleSupported(true);
        panel.show();
        QSignalSpy chosen(&panel, &PrinterPanel::moduleChosen);
        auto* box = panel.findChild<QComboBox*>("wifiModuleChoice");
        auto* readout = panel.findChild<QLabel*>("wifiModuleReadout");
        QVERIFY(panel.moduleOn());
        panel.setModuleOn(false);
        QVERIFY(!panel.moduleOn());
        QCOMPARE(chosen.count(), 0);
        box->setCurrentIndex(box->findData(true));
        emit box->activated(box->currentIndex());
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(chosen.at(0).at(0).toBool(), true);
        panel.setModuleReadout("Connected");
        QCOMPARE(readout->text(), QString("Connected"));
        panel.setModuleSupported(false);
        QVERIFY(readout->text().isEmpty());
        QVERIFY(!panel.findChild<QWidget*>("wifiModuleRow")->isVisible());
    }
    void moduleReadouts() {
        QCOMPARE(frondPrint::moduleReadout("off", false), QString("Off"));
        QCOMPARE(frondPrint::moduleReadout("off", true), QString("Waiting for the Dana"));
        QCOMPARE(frondPrint::moduleReadout("powered link=up ip=10.0.2.15 mac=02:00:00:00:00:02 tx=3 rx=4 dropped=0", true),
                 QString("Connected, 10.0.2.15"));
        QCOMPARE(frondPrint::moduleReadout("powered link=down ip= mac=02:00:00:00:00:02 tx=0 rx=0 dropped=0", true), QString("Not connected"));
        QCOMPARE(frondPrint::moduleReadout("unpowered link=down ip= mac=02:00:00:00:00:02 tx=0 rx=0 dropped=0", true),
                 QString("Waiting for the Dana"));
    }
    void portChoice() {
        PrinterPanel panel;
        panel.setSupported(true, true);
        panel.show();
        QSignalSpy chosen(&panel, &PrinterPanel::portChosen);
        QCOMPARE(panel.port(), QString("off"));
        panel.setPort("wifi");
        QCOMPARE(chosen.count(), 0);
        QCOMPARE(panel.port(), QString("wifi"));
        QVERIFY(!panel.plugged());
        panel.setLinkReadout("Connected, 10.0.2.15");
        QCOMPARE(panel.findChild<QLabel*>("printerReadout")->text(), QString("Connected, 10.0.2.15"));
        // Refreshing the choices or setting the same port keeps the readout.
        panel.setSupported(true, true);
        panel.setPort("wifi");
        QCOMPARE(panel.findChild<QLabel*>("printerReadout")->text(), QString("Connected, 10.0.2.15"));
        // Printer keeps the Print received row working.
        panel.setPort("printer");
        QVERIFY(panel.plugged());
        QVERIFY(panel.findChild<QLabel*>("printerReadout")->text().isEmpty());
        panel.setReadout(true, 12);
        QVERIFY(panel.findChild<QLabel*>("printerReadout")->text().contains("12"));
        panel.showReceived(12, true);
        QVERIFY(panel.receivedShown());
        // A choice by the user emits the port.
        auto* box = panel.findChild<QComboBox*>("usbPortChoice");
        box->setCurrentIndex(box->findData("wifi"));
        emit box->activated(box->currentIndex());
        QCOMPARE(chosen.count(), 1);
        QCOMPARE(chosen.at(0).at(0).toString(), QString("wifi"));
        // A port the device lacks falls back to Off.
        panel.setSupported(true, false);
        QCOMPARE(panel.port(), QString("off"));
    }
    void panelChoices() {
        PrinterPanel panel;
        panel.setSupported(true, true);
        panel.show();
        QSignalSpy chosen(&panel, &PrinterPanel::portChosen);
        panel.setPort("printer");
        QCOMPARE(chosen.count(), 0);
        QVERIFY(!panel.receivedShown());
        panel.showReceived(289, true);
        QVERIFY(panel.receivedShown());
        QVERIFY(panel.findChild<QPushButton*>("printerPdf")->isEnabled());
        QVERIFY(panel.findChild<QLabel*>("printerNote")->isHidden());
        panel.showReceived(5, false);
        QVERIFY(!panel.findChild<QPushButton*>("printerPdf")->isEnabled());
        QVERIFY(!panel.findChild<QPushButton*>("printerPrint")->isEnabled());
        QVERIFY(panel.findChild<QPushButton*>("printerRaw")->isEnabled());
        QVERIFY(panel.findChild<QLabel*>("printerNote")->text().contains("Only the Generic printer profile can be shown as pages"));
        panel.hideReceived();
        QVERIFY(!panel.receivedShown());
    }
    void pdfPages() {
        // 70 lines, a form feed, one more line: pages of 66 and 4 lines, then 1.
        std::string job;
        for (int i = 0; i < 70; i++) job += "line " + std::to_string(i) + "\r\n";
        job += "\f";
        job += "last\r\n";
        const auto text = frond::renderPrintText(reinterpret_cast<const uint8_t*>(job.data()), job.size());
        QVERIFY(text.renderable);
        QCOMPARE(int(text.pages.size()), 3);
        QTemporaryDir dir;
        const auto path = dir.filePath("job.pdf");
        QPrinter printer(QPrinter::HighResolution);
        frondPrint::pdfOutput(&printer, path);
        QCOMPARE(frondPrint::drawPages(&printer, text), 3);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes = file.readAll();
        QVERIFY(bytes.startsWith("%PDF"));
        QCOMPARE(bytes.count("/Type /Page\n"), 3);
        // Letter paper, 8.5 x 11 in: 612 x 792 points on every page.
        static const QRegularExpression box(R"(/MediaBox \[\s*([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s+([-\d.]+)\s*\])");
        int boxes = 0;
        for (auto it = box.globalMatch(QString::fromLatin1(bytes)); it.hasNext(); boxes++) {
            const auto m = it.next();
            QCOMPARE(qRound(m.captured(3).toDouble() - m.captured(1).toDouble()), 612);
            QCOMPARE(qRound(m.captured(4).toDouble() - m.captured(2).toDouble()), 792);
        }
        QCOMPARE(boxes, 3);
    }
    void positionedPdf() {
        frond::PrintRun run;
        run.font = "Sans";
        run.text = "Revo print";
        run.xTwips = 1000;
        run.yTwips = 1200;
        run.widthTwips = 3000;
        run.alignment = frond::PrintAlignment::centre;
        frond::PrintText text;
        text.positionedPages = {{11900, 16840, {run}}, {12240, 15840, {run}}};
        QTemporaryDir dir;
        const auto path = dir.filePath("revo.pdf");
        QPrinter printer(QPrinter::HighResolution);
        frondPrint::pdfOutput(&printer, path);
        QCOMPARE(frondPrint::drawPages(&printer, text), 2);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes = file.readAll();
        QCOMPARE(bytes.count("/Type /Page\n"), 2);
        static const QRegularExpression box(R"(/MediaBox \[\s*0\s+0\s+([\d.]+)\s+([\d.]+)\s*\])");
        auto boxes = box.globalMatch(QString::fromLatin1(bytes));
        QVERIFY(boxes.hasNext());
        auto page = boxes.next();
        QCOMPARE(qRound(page.captured(1).toDouble()), 595);
        QCOMPARE(qRound(page.captured(2).toDouble()), 842);
        QVERIFY(boxes.hasNext());
        page = boxes.next();
        QCOMPARE(qRound(page.captured(1).toDouble()), 612);
        QCOMPARE(qRound(page.captured(2).toDouble()), 792);
    }
    void stockPsionPdf() {
        const auto spool = qEnvironmentVariable("FROND_REVO_WPRT_SPOOL");
        if (spool.isEmpty()) QSKIP("Set FROND_REVO_WPRT_SPOOL to a stock two-page Word job.");
        QFile input(spool);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const auto raw = input.readAll();
        const auto job = frond::renderWprtText(reinterpret_cast<const uint8_t*>(raw.constData()), size_t(raw.size()));
        QVERIFY2(job.renderable, job.reason.c_str());
        QCOMPARE(job.positionedPages.size(), size_t(2));
        QTemporaryDir dir;
        QFile pdf(dir.filePath("word.pdf"));
        QPrinter printer(QPrinter::HighResolution);
        frondPrint::pdfOutput(&printer, pdf.fileName());
        QCOMPARE(frondPrint::drawPages(&printer, job), 2);
        QVERIFY(pdf.open(QIODevice::ReadOnly));
        const auto output = pdf.readAll();
        QVERIFY(output.startsWith("%PDF"));
        QCOMPARE(output.count("/Type /Page\n"), 2);
    }
};
QTEST_MAIN(DesktopPrint)
#include "desktop-print.moc"
