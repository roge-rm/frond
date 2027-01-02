#include "Camera.h"
#include "Peripherals.h"
#include "ConnectionRoute.h"
#include "HostBattery.h"
#include "HostSensors.h"
#include "GpsdPosition.h"
#include <QFutureWatcher>
#include <QtConcurrent>
#include "DimText.h"
#include "MainWindow.h"
#include "MessagingWindow.h"
#include "InstallerRunner.h"
#include "DanaViewControls.h"
#include "LicencesDialog.h"
#include "FirmwareInput.h"
#include "NokiaGeosMmcImage.h"
#include "CardFilesWindow.h"
#include "Dialogs.h"
#include "FirmwareStore.h"
#include "AudioQualification.h"
#include "ConnectionsWindow.h"
#include "LinkCommon.h"
#include "CardsWindow.h"
#include "SyncWindow.h"
#include "ZaurusPcLinkDialog.h"
#include "RunningRules.h"
#include "RunningPanels.h"
#include <QCursor>
#include <QCoreApplication>
#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QJsonDocument>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QAction>
#include "ControlsEditor.h"
#include "SettingsFile.h"
#include "MachineBackup.h"
#include <QInputDialog>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QSaveFile>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QApplication>
#include <QShortcut>
#include <QGuiApplication>
#include <QScreen>
#include <QWindow>
#include <QScrollArea>
#include <QSpinBox>
#include <QSlider>
#include <QSignalBlocker>
#include <QScopeGuard>
#include "WindowScale.h"
#include "Webcams.h"
#include <QStandardItemModel>
#include <QHBoxLayout>
#include <QLabel>
#include <QListView>
#include <QLineEdit>
#include <QInputDialog>
#include <QMenuBar>
#include <QMessageBox>
#include <QJsonArray>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QStandardPaths>
#include "ApplicationFile.h"
#include <QStatusBar>
#include <QTimer>
#include <QSaveFile>
#include <QtPrintSupport/QPrintDialog>
#include <QtPrintSupport/QPrinter>
#include <QVBoxLayout>
#include "Confirm.h"
#include "LinkedCards.h"
#include <functional>

// The Camera list, read again each time it opens so a webcam plugged in later shows up.
class CameraBox : public QComboBox {
public:
    using QComboBox::QComboBox;
    std::function<void()> beforePopup;
    void showPopup() override {
        if (beforePopup) beforePopup();
        QComboBox::showPopup();
    }
};

// frond-68k sits beside the ARM core: out/frond-68k in a build tree, frond-68k-core when installed.
// A read-only text dialog that scrolls, for help too long for a message box.
static void showScrollableText(QWidget* parent, const QString& title, const QString& text) {
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    auto* layout = new QVBoxLayout(&dialog);
    auto* view = new QPlainTextEdit(&dialog);
    view->setReadOnly(true);
    view->setPlainText(text);
    layout->addWidget(view);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(640, 480);
    dialog.exec();
}

static QString siblingCore68k(const QString& core) {
    if (core.isEmpty()) return {};
    const QFileInfo info(core);
    const auto name = info.fileName();
    // A .exe suffix stays at the end: frond.exe gives frond-68k.exe.
    const auto suffix = name.endsWith(QLatin1String(".exe")) ? QStringLiteral(".exe") : QString();
    const auto base = name.left(name.size() - suffix.size());
    const auto sibling = base == QLatin1String("frond-core") ? QStringLiteral("frond-68k-core") : base + QStringLiteral("-68k") + suffix;
    return info.absolutePath() + '/' + sibling;
}

static QString locationCommand(frondLocation::Receiver receiver) {
    return QString::fromLatin1(frondLocation::command(receiver));
}

static QString manualFix(const QStringList& coordinates) {
    return QString::fromStdString(frondLocation::argument(frondLocation::Source::Manual,
                                                        coordinates.join(',').toStdString()));
}

static bool confirmApplication(QWidget* parent, const QString& title, const QString& question) {
    QMessageBox box(QMessageBox::Question, title, {}, QMessageBox::Yes | QMessageBox::No, parent);
    box.setTextFormat(Qt::PlainText);
    box.setText(question);
    box.setDefaultButton(QMessageBox::No);
    return box.exec() == QMessageBox::Yes;
}

MainWindow::MainWindow(const QString& core, const QString& core68k)
    : core(core), core68k(core68k.isEmpty() ? siblingCore68k(core) : core68k) {
    frondCards::defaultCore() = core;
    setMidiPortsCore(core);
    setControllerCore(core);
    setWindowTitle(tr("Frond"));
    resize(620, 650);
    restoreGeometry(settings.value("windowGeometry").toByteArray());
    auto* outer = new QWidget(this);
    auto* outerLayout = new QVBoxLayout(outer);
    home = new QWidget(outer);
    home->setObjectName("home");
    auto* homeLayout = new QVBoxLayout(home);
    homeLayout->setContentsMargins(0, 0, 0, 0);
    auto* title = new QLabel(tr("Machines"), home);
    auto titleFont = title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.4); titleFont.setBold(true);
    title->setFont(titleFont);
    homeLayout->addWidget(title);
    sessionList = new QListWidget(home);
    sessionList->setObjectName("sessionList");
    sessionList->setContextMenuPolicy(Qt::CustomContextMenu);
    sessionList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sessionList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    sessionList->setMinimumHeight(260);
    homeLayout->addWidget(sessionList, 1);
    // The first step sits under the heading, where the list will be.
    emptyBox = new QWidget(home);
    auto* emptyLayout = new QVBoxLayout(emptyBox);
    emptyLayout->setContentsMargins(0, 0, 0, 0);
    emptyNote = new QLabel(tr("No machines yet. Add one to get started."), emptyBox);
    emptyNote->setObjectName("emptyNote");
    emptyNote->setWordWrap(true);
    emptyLayout->addWidget(emptyNote);
    auto* emptyAdd = new QPushButton(tr("Add machine"), emptyBox);
    emptyAdd->setObjectName("addDeviceEmpty");
    emptyLayout->addWidget(emptyAdd, 0, Qt::AlignLeft);
    emptyLayout->addStretch(1);
    connect(emptyAdd, &QPushButton::clicked, this, &MainWindow::addDevice);
    homeLayout->addWidget(emptyBox, 1);
    auto* homeButtons = new QHBoxLayout;
    addButton = new QPushButton(tr("Add machine"), home);
    addButton->setObjectName("addDevice");
    startButton = new QPushButton(tr("Start"), home);
    startButton->setObjectName("start"); startButton->setDefault(true);
    homeButtons->addWidget(addButton); homeButtons->addStretch(); homeButtons->addWidget(startButton);
    homeLayout->addLayout(homeButtons);
    outerLayout->addWidget(home, 1);
    connect(addButton, &QPushButton::clicked, this, &MainWindow::addDevice);
    connect(startButton, &QPushButton::clicked, this, &MainWindow::start);
    connect(sessionList, &QListWidget::itemActivated, this, [this] { start(); });
    connect(sessionList, &QListWidget::currentItemChanged, this, [this] { updateRowColours(); refresh(); });
    // Keys on the list: Delete and F2 act on the selected machine, Ctrl+N adds one.
    auto listKey = [this](const QKeySequence& keys, auto action) {
        auto* shortcut = new QShortcut(keys, sessionList);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, action] {
            const auto path = sessionFile();
            if (!path.isEmpty()) QTimer::singleShot(0, this, [this, path, action] { action(path); });
        });
    };
    listKey(QKeySequence(Qt::Key_Delete), [this](const QString& path) { deleteSession(path); });
    listKey(QKeySequence(Qt::Key_F2), [this](const QString& path) { if (!infoFor(path).old) renameSession(path); });
    auto* newMachine = new QShortcut(QKeySequence(QKeySequence::New), sessionList);
    newMachine->setContext(Qt::WidgetShortcut);
    connect(newMachine, &QShortcut::activated, this, [this] { addDevice(); });
    connect(sessionList, &QWidget::customContextMenuRequested, this, [this](const QPoint& at) {
        if (auto* item = sessionList->itemAt(at)) {
            sessionList->setCurrentItem(item);
            std::unique_ptr<QMenu> menu(rowMenu(item->data(Qt::UserRole).toString(), this));
            menu->exec(sessionList->viewport()->mapToGlobal(at));
        }
    });
    // The running controls sit in four panels under the bar. The ones the bar or the Machine menu
    // already offers are made here, hidden, so each has one handler.
    // Running: a strip for the hidden bar over the Palm and its panel side by side.
    runArea = new QWidget(outer);
    runArea->setObjectName("runArea");
    auto* runLayout = new QVBoxLayout(runArea);
    runLayout->setContentsMargins(0, 0, 0, 0); runLayout->setSpacing(0);
    barHandle = new BarHandle(runArea);
    runLayout->addWidget(barHandle);
    auto* body = bodyLayout = new QHBoxLayout;
    body->setSpacing(0);
    palmHolder = new PalmHolder(runArea);
    palmHolder->hide();
    panels = new PanelHost(runArea);
    body->addWidget(palmHolder, 1);
    body->addWidget(panels);
    runLayout->addLayout(body, 1);
    outerLayout->addWidget(runArea, 1);
    runArea->hide();
    barHandle->hide();
    connect(barHandle, &BarHandle::clicked, this, [this] { setBarShown(true); });
    runArea->installEventFilter(this);
    overlayTimer = new QTimer(this);
    overlayTimer->setSingleShot(true);
    overlayTimer->setInterval(runningRules::fullScreenHideMs);
    connect(overlayTimer, &QTimer::timeout, this, [this] {
        if (!barFloats()) return;
        if (runningRules::barStaysInFullScreen(runningBar->underMouse(), QApplication::activePopupWidget() != nullptr,
                                               fullScreenOn && panels->current() >= 0))
            overlayTimer->start();
        else showOverlayBar(false);
    });
    // The pointer over the Palm only reaches the core, so the top edge (in a window, the handle) is watched here.
    edgeTimer = new QTimer(this);
    edgeTimer->setInterval(15);
    connect(edgeTimer, &QTimer::timeout, this, [this] {
        if (!barFloats() || overlayBarShown || !edgeReveals()) { edgeTimer->stop(); return; }
        const bool reveal = fullScreenOn
            ? runningRules::revealBar(QCursor::pos(), QRect(runArea->mapToGlobal(QPoint(0, 0)), runArea->size()))
            : barHandle->isVisible() && QRect(barHandle->mapToGlobal(QPoint(0, 0)), barHandle->size()).contains(QCursor::pos());
        if (reveal) {
            showOverlayBar(true);
            overlayTimer->start();
        }
    });
    drivers = new QWidget(this);
    drivers->hide();
    auto* root = drivers;
    auto* appsLayout = panels->addPage(tr("Applications"));
    auto* cardLayout = panels->addPage(tr("Storage"));
    storageLayout = cardLayout;
    auto* displayLayout = panels->addPage(tr("Settings"));
    auto* connectionsLayout = panels->addPage(tr("Connections"));
    settingsDialog = new SettingsDialog(this);
    autosaveTimer = new QTimer(this);
    autosaveTimer->setObjectName("autosaveTimer");
    auto* interval = settingsDialog->autosave;
    interval->setCurrentIndex(std::max(0, interval->findData(settings.value("autosaveMinutes", 0).toInt())));
    const auto schedule = [this, interval] {
        autosaveTimer->stop();
        const int minutes = interval->currentData().toInt();
        if (minutes && client.running()) autosaveTimer->start(minutes * 60000);
    };
    connect(interval, &QComboBox::currentIndexChanged, this, [this, interval, schedule] {
        settings.setValue("autosaveMinutes", interval->currentData());
        schedule();
    });
    connect(&client, &DesktopClient::started, this, schedule);
    connect(&client, &DesktopClient::finished, this, [this] {
        autosaveTimer->stop();
        autosaving = false;
    });
    connect(autosaveTimer, &QTimer::timeout, this, [this] {
        if (!client.available() || busy || stopping || autosaving || sessionPath.isEmpty() ||
            syncRunning || !nokiaLinkJob.isEmpty() || exchangeStage != ExchangeStage::None || cardMove.stage != CardMove::None ||
            !startCards.isEmpty() || internalJob.active || palmBackup.active || deleteApp.active ||
            QApplication::activeModalWidget() || QApplication::activePopupWidget()) return;
        autosaving = true;
        savingPath = sessionPath;
        if (!send("save", sessionPath)) {
            autosaving = false;
            savingPath.clear();
        }
    });
    settingsDialog->resume->setChecked(settings.value("resume", true).toBool());
    connect(settingsDialog->resume, &QCheckBox::toggled, this, [this](bool enabled) { settings.setValue("resume", enabled); });
    settingsDialog->allowUnsupportedRoms->setChecked(settings.value("allowUnsupportedRoms", false).toBool());
    settingsDialog->palmClipboard->setChecked(settings.value("palmClipboard", false).toBool());
    connect(settingsDialog->palmClipboard, &QCheckBox::toggled, this, [this](bool enabled) {
        settings.setValue("palmClipboard", enabled);
    });
    settingsDialog->txClipboard->setChecked(settings.value("txClipboard", false).toBool());
    settingsDialog->h4350Clipboard->setChecked(settings.value("h4350Clipboard", false).toBool());
    settingsDialog->aximX51vClipboard->setChecked(settings.value("aximX51vClipboard", false).toBool());
    settingsDialog->ipaq210Clipboard->setChecked(settings.value("ipaq210Clipboard", false).toBool());
    connect(settingsDialog->txClipboard, &QCheckBox::toggled, this, [this](bool enabled) {
        settings.setValue("txClipboard", enabled);
    });
    connect(settingsDialog->h4350Clipboard, &QCheckBox::toggled, this, [this](bool enabled) {
        settings.setValue("h4350Clipboard", enabled);
    });
    connect(settingsDialog->aximX51vClipboard, &QCheckBox::toggled, this, [this](bool enabled) {
        settings.setValue("aximX51vClipboard", enabled);
    });
    connect(settingsDialog->ipaq210Clipboard, &QCheckBox::toggled, this, [this](bool enabled) {
        settings.setValue("ipaq210Clipboard", enabled);
    });
    settingsDialog->touchControls->setCurrentIndex(std::max(0, settingsDialog->touchControls->findData(appTouchControls())));
    connect(settingsDialog->touchControls, &QComboBox::currentIndexChanged, this, [this] {
        settings.setValue("touchControls", settingsDialog->touchControls->currentData().toString());
        applyTouchControls();
    });
    connect(settingsDialog->allowUnsupportedRoms, &QCheckBox::toggled, this, [this](bool enabled) { settings.setValue("allowUnsupportedRoms", enabled); });
    settingsDialog->gdbServer->setChecked(settings.value("gdbServer", false).toBool());
    settingsDialog->gdbPort->setValue(settings.value("gdbPort", 2159).toInt());
    connect(settingsDialog->gdbServer, &QCheckBox::toggled, this, [this](bool enabled) { settings.setValue("gdbServer", enabled); });
    connect(settingsDialog->gdbPort, qOverload<int>(&QSpinBox::valueChanged), this, [this](int port) { settings.setValue("gdbPort", port); });
    settingsDialog->gdbNetwork->setChecked(settings.value("gdbNetwork", false).toBool());
    connect(settingsDialog->gdbNetwork, &QCheckBox::toggled, this, [this](bool enabled) { settings.setValue("gdbNetwork", enabled); });
    auto button = [&](const QString& text, const char* name, bool plain = false) {
        auto* b = new QPushButton(text, root);
        b->setObjectName(name);
        if (!plain) runningButtons << b;
        return b;
    };
    appsPanel = new AppsPanel(root);
    appsLayout->addWidget(appsPanel, 1);
    newtonApps = new QWidget(this);
    newtonStorage = new QWidget(this);
    const auto addNewtonRows = [&](QWidget* widget, QVBoxLayout* page,
                                  std::initializer_list<std::pair<QString, QString>> entries) {
        auto* layout = new QVBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        for (const auto& [label, action] : entries) {
            auto* row = new QPushButton(label, widget);
            row->setObjectName("newton-" + action);
            row->setProperty("newtonAction", action);
            layout->addWidget(row);
            if (action == "files") {
                auto* files = new QMenu(row);
                files->addAction(tr("Export Notes…"), this, [this] { newtonDock("notes"); });
                files->addAction(tr("Export Names…"), this, [this] { newtonDock("names"); });
                files->addAction(tr("Export Dates…"), this, [this] { newtonDock("dates"); });
                row->setMenu(files);
            } else if (action != "launch" && action != "remove") {
                connect(row, &QPushButton::clicked, this, [this, action] { newtonDock(action); });
            }
        }
        page->addWidget(widget);
        widget->hide();
    };
    addNewtonRows(newtonApps, appsLayout, {{tr("Install…"), "install"},
                                          {tr("List installed packages"), "applications"},
                                          {tr("Launch"), "launch"},
                                          {tr("Delete"), "remove"}});
    addNewtonRows(newtonStorage, cardLayout, {{tr("Files…"), "files"},
                                             {tr("Back up…"), "backup"},
                                             {tr("Restore…"), "restore"}});
    for (unsigned index = 0; index < 2; ++index) {
        auto* card = new QPushButton(tr("PC Card"), root);
        auto* menu = new QMenu(card);
        menu->setToolTipsVisible(true);
        card->setMenu(menu);
        cardLayout->addWidget(card);
        newtonCards[index] = card;
        connect(menu, &QMenu::aboutToShow, this, [this, menu, index] { newtonCardMenu(menu, index + 1); });
    }
    const auto pendingNewton = [&](const QString& title, const QString& reason) {
        auto* row = new QPushButton(title, root);
        row->setEnabled(false);
        row->setToolTip(reason);
        connectionsLayout->addWidget(row);
        return row;
    };
    newtonRadio = pendingNewton(tr("ARDIS radio"), tr("The ARDIS radio is unavailable on this Newton."));
    newtonTelephone = pendingNewton(tr("Telephone"), tr("The telephone is unavailable on this Newton."));
    newtonTvRemote = pendingNewton(tr("TV remote"), tr("TV remote infrared is unavailable on this Newton."));

    magicCapApps = new QWidget(root);
    auto* magicApps = new QVBoxLayout(magicCapApps);
    magicCapStorage = new QWidget(root);
    auto* magicStorage = new QVBoxLayout(magicCapStorage);
    auto magicAction = [this, root](QVBoxLayout* layout, const QString& label, const QString& command,
                                    std::function<QString()> argument = {}) {
        auto* action = new QPushButton(label, root);
        action->setObjectName(command);
        layout->addWidget(action);
        connect(action, &QPushButton::clicked, this, [this, command, argument] {
            const auto value = argument ? argument() : QString();
            if (!argument || !value.isEmpty()) send(command, value);
        });
    };
    auto choose = [this](const QString& title, const QString& filter) {
        return [this, title, filter] { return QFileDialog::getOpenFileName(this, title, {}, filter); };
    };
    magicAction(magicApps, tr("Insert Frond Link package…"), "magiccap-helper",
                choose(tr("Choose your Frond Link package"), tr("All files (*)")));
    magicCapNote = new QLabel(tr("The rest needs the Frond Link package."), root);
    magicApps->addWidget(magicCapNote);
    magicAction(magicApps, tr("Connect Frond Link"), "magiccap-connect");
    magicAction(magicApps, tr("Disconnect Frond Link"), "magiccap-disconnect");
    magicAction(magicApps, tr("List installed packages"), "magiccap-apps");
    magicCapInstalled = new QListWidget(magicCapApps);
    magicApps->addWidget(magicCapInstalled);
    auto selected = [this](QListWidget* list, bool confirm) {
        return [this, list, confirm] {
            if (!list->currentItem()) return QString();
            if (confirm && QMessageBox::question(this, tr("Delete package"),
                    tr("Delete %1?").arg(list->currentItem()->text())) != QMessageBox::Yes) return QString();
            return QString::number(list->currentRow() + 1);
        };
    };
    magicAction(magicApps, tr("Delete selected package"), "magiccap-delete", selected(magicCapInstalled, true));
    magicAction(magicApps, tr("Insert package card…"), "magiccap-stage",
                choose(tr("Choose Magic Cap package"), tr("All files (*)")));
    magicAction(magicApps, tr("List card packages"), "magiccap-card-apps");
    magicCapCardApps = new QListWidget(magicCapApps);
    magicApps->addWidget(magicCapCardApps);
    magicAction(magicApps, tr("Install selected package"), "magiccap-install", selected(magicCapCardApps, false));
    magicAction(magicStorage, tr("Insert SRAM image…"), "magiccap-backup-card",
                choose(tr("Choose SRAM card"), tr("Card images (*.img);;All files (*)")));
    for (int slot : {1, 2}) {
        magicAction(magicStorage, tr("Export card %1…").arg(slot), QString("magiccap-export-card%1").arg(slot),
                    [this, slot] {
            return QFileDialog::getSaveFileName(this, tr("Export card %1").arg(slot), {}, tr("Card images (*.img)"));
        });
        magicAction(magicStorage, tr("Eject card %1…").arg(slot), "magiccap-eject", [this, slot] {
            if (!confirmVerb(this, tr("Eject card %1?").arg(slot),
                             tr("This discards the mounted copy. Export it first to keep it."), tr("Eject"))) return QString();
            return QString("%1 discard").arg(slot);
        });
    }
    magicAction(magicStorage, tr("Back up…"), "magiccap-backup", [this] {
        return QFileDialog::getSaveFileName(this, tr("Save Magic Cap backup"), {}, tr("Card images (*.img)"));
    });
    magicAction(magicStorage, tr("List card packages"), "magiccap-card-apps");
    appsLayout->addWidget(magicCapApps, 1);
    cardLayout->addWidget(magicCapStorage);
    connect(appsPanel, &AppsPanel::installRequested, this, [this] {
        if (frondFirmware::isZaurus(currentDevice())) {
            installFiles(QFileDialog::getOpenFileNames(this, tr("Queue IPK packages"), {}, tr("Qtopia packages (*.ipk)")));
            return;
        }
        if (frondFirmware::psionLink(currentDevice())) {
            installFiles(QFileDialog::getOpenFileNames(this, tr("Install application"), {}, tr("EPOC installers (*.sis);;All files (*)")));
            return;
        }
        if (runningRules::phoneLink(currentDevice())) {
            installFiles(QFileDialog::getOpenFileNames(this, tr("Install application"), {}, tr("Symbian installers (*.sis);;All files (*)")));
            return;
        }
        if (frondFirmware::isMde(currentDevice()) || int(currentDevice()) == deviceTypeAximX51v) {
            const auto path = QFileDialog::getOpenFileName(this, tr("Install application"), {}, tr("Windows CE programs (*.cab)"));
            if (!path.isEmpty()) installFiles({path});
            return;
        }
        const auto paths = frondFirmware::installsToCard(currentDevice())
            ? QFileDialog::getOpenFileNames(this, tr("Copy to the SD card"), {}, tr("Windows CE programs (*.cab);;All files (*)"))
            : QFileDialog::getOpenFileNames(this, tr("Install application"), {}, tr("Palm databases (*.prc *.pdb);;All files (*)"));
        installFiles(paths);
    });
    connect(appsPanel, &AppsPanel::refreshInstalledPrograms, this, [this] {
        if (send("winmo-apps")) appsPanel->loadingInstalledPrograms();
    });
    connect(&client, &DesktopClient::installedPrograms, appsPanel, &AppsPanel::showInstalledPrograms);
    connect(appsPanel, &AppsPanel::otherRequested, this, &MainWindow::otherDatabase);
    connect(appsPanel, &AppsPanel::launchRequested, this, [this](const QString& name) { send("launch-app", name); });
    connect(appsPanel, &AppsPanel::exportAllRequested, this, [this] {
        const auto path = outputFile(tr("Export RAM databases"), tr("ZIP archives (*.zip)"), "Palm databases.zip");
        if (!path.isEmpty()) send("export", path);
    });
    connect(appsPanel, &AppsPanel::exportRequested, this, [this](const QString& name) { exportDatabase(name); });
    connect(appsPanel, &AppsPanel::deleteRequested, this, &MainWindow::deleteApplication);

    // The buttons shown depend on the card's state; refresh() picks them.
    storageHeading = new QLabel(tr("SD card"), root);
    storageHeading->setObjectName("storageHeading");
    cardLayout->addWidget(storageHeading);
    siboStorage = new QWidget(root);
    auto* ssdLayout = new QVBoxLayout(siboStorage);
    ssdLayout->setContentsMargins(0, 0, 0, 0);
    siboDoor = new QPushButton(siboStorage);
    siboSlotA = new QPushButton(siboStorage);
    siboSlotB = new QPushButton(siboStorage);
    ssdLayout->addWidget(siboDoor);
    ssdLayout->addWidget(siboSlotA);
    ssdLayout->addWidget(siboSlotB);
    auto* newSsd = new QPushButton(tr("New SSD…"), siboStorage);
    ssdLayout->addWidget(newSsd);
    cardLayout->addWidget(siboStorage);
    connect(siboDoor, &QPushButton::clicked, this, [this] {
        if (siboSsd.isEmpty()) send("sibo-ssd-state");
        else send("sibo-ssd-door", siboSsd.first() == "open" ? "closed" : "open");
    });
    auto slotClicked = [this](int slot) {
        const auto letter = slot ? QStringLiteral("B") : QStringLiteral("A");
        if (!siboSsd.value(slot + 1).isEmpty()) {
            send("sibo-ssd-eject", letter);
            return;
        }
        QStringList names = siboSsd.mid(3);
        names.removeAll(siboSsd.value(1));
        names.removeAll(siboSsd.value(2));
        names.sort(Qt::CaseInsensitive);
        if (names.isEmpty()) return;
        bool accepted = false;
        const auto name = QInputDialog::getItem(this, tr("Insert SSD"), tr("SSD"), names, 0, false, &accepted);
        if (accepted) send("sibo-ssd-insert", letter + ' ' + name);
    };
    connect(siboSlotA, &QPushButton::clicked, this, [slotClicked] { slotClicked(0); });
    connect(siboSlotB, &QPushButton::clicked, this, [slotClicked] { slotClicked(1); });
    connect(newSsd, &QPushButton::clicked, this, [this] {
        bool accepted = false;
        const QStringList types{tr("RAM"), tr("Flash I"), tr("Flash II")};
        const auto type = QInputDialog::getItem(this, tr("New SSD"), tr("Type"), types, 0, false, &accepted);
        if (!accepted) return;
        const int index = types.indexOf(type);
        const QStringList capacities[] = {{"128", "512", "1024", "2048"}, {"128", "256", "512", "1024", "2048"},
                                          {"1024", "2048", "4096", "8192"}};
        auto sizes = capacities[index];
        for (auto& size : sizes) size += tr(" KiB");
        const auto size = QInputDialog::getItem(this, tr("New SSD"), tr("Size"), sizes, 0, false, &accepted);
        if (!accepted) return;
        const auto name = QInputDialog::getText(this, tr("New SSD"), tr("Name"), QLineEdit::Normal, {}, &accepted).trimmed();
        const QStringList ids{"ram", "flash1", "flash2"};
        if (accepted && !name.isEmpty()) send("sibo-ssd-create", ids[index] + ':' + size.section(' ', 0, 0) + ' ' + name);
    });
    printerPanel = new PrinterPanel(root);
    connectionsLayout->addWidget(printerPanel);
    auto* faxButton = new QPushButton(tr("3Fax pages"), root);
    siboFax = faxButton;
    connectionsLayout->addWidget(faxButton);
    connect(faxButton, &QPushButton::clicked, this, [this] { showMessages({}, true); });
    connect(printerPanel, &PrinterPanel::portChosen, this, [this](const QString& port) {
        const bool printer = port == "printer";
        usbPrint.stage = printer ? PrinterStage::Attach : PrinterStage::None;
        if (!(printer ? send("printer", "attach on") : send("usb-port", port))) {
            usbPrint.stage = PrinterStage::None;
            printerPanel->setPort(runningPreferences.usbPort);
            notify(tr("Wait a moment and try again."));
            return;
        }
        runningPreferences.usbPort = port;
        printerPanel->setLinkReadout(port == "wifi" ? frondPrint::wifiReadout({true, false, false, "wifi", {}}) : QString());
        savePeripherals();
    });
    connect(printerPanel, &PrinterPanel::moduleChosen, this, [this](bool on) {
        if (!send("network-mode", on ? "wireless" : "disabled")) {
            printerPanel->setModuleOn(runningPreferences.wifiModule);
            notify(tr("Wait a moment and try again."));
            return;
        }
        runningPreferences.wifiModule = on;
        printerPanel->setModuleReadout(frondPrint::moduleReadout("off", on));
        savePeripherals();
    });
    usbPrint = PrintSource{frondPrint::command(frondPrint::Source::Usb), printerPanel};
    // The infrared printer has only the received-job choices; its mode is the Infrared beaming picker.
    irPrint = PrintSource{frondPrint::command(frondPrint::Source::Infrared), new PrinterPanel(root, true)};
    connectionsLayout->addWidget(irPrint.panel);
    pcPrint = PrintSource{frondPrint::command(frondPrint::Source::ViaPc), new PrinterPanel(root, true)};
    pcPrint.panel->setObjectName("pcPrinterPanel");
    for (auto* widget : pcPrint.panel->findChildren<QWidget*>())
        if (widget->objectName().startsWith("irPrinter")) widget->setObjectName("pc" + widget->objectName().mid(2));
    pcPrint.panel->setRawOnlyNote(tr("This Printer via PC job can be saved as raw data"));
    pcPrint.panel->hide();
    connectionsLayout->addWidget(pcPrint.panel);
    serialPrint = PrintSource{frondPrint::command(frondPrint::Source::Serial), new PrinterPanel(root, true)};
    serialPrint.panel->setObjectName("serialPrinterPanel");
    for (auto* widget : serialPrint.panel->findChildren<QWidget*>())
        if (widget->objectName().startsWith("irPrinter")) widget->setObjectName("serial" + widget->objectName().mid(2));
    serialPrint.panel->hide();
    connectionsLayout->addWidget(serialPrint.panel);
    for (auto* source : {&usbPrint, &irPrint, &pcPrint, &serialPrint}) {
        auto* panel = source->panel;
        connect(panel, &PrinterPanel::pdfRequested, this, [this, source] { printerSavePdf(*source); });
        connect(panel, &PrinterPanel::printRequested, this, [this, source] { printerPrint(*source); });
        connect(panel, &PrinterPanel::rawRequested, this, [this, source] { printerSaveRaw(*source); });
        connect(panel, &PrinterPanel::discardRequested, this, [this, source] {
            printerClearHeld(*source);
            if (source == &usbPrint && !printerPanel->plugged()) return;
            if (source == &irPrint && runningPreferences.infrared != "printer") return;
            source->stage = PrinterStage::Discard;
            if (!send(source->command, "clear")) source->stage = PrinterStage::None;
        });
    }
    // Springboard slot on the Visors: the same rows in the same order as Android's Storage sheet.
    springboardPanel = new QWidget(root);
    springboardPanel->setObjectName("springboardPanel");
    springboardPanel->hide();
    auto* sbLayout = new QVBoxLayout(springboardPanel);
    sbLayout->setContentsMargins(0, 0, 0, 0);
    sbLayout->addWidget(new QLabel(tr("Springboard"), springboardPanel));
    struct SpringboardView {
        QString state;            // none, inserted or ejected; empty until read
        qulonglong mmc[2]{};      // MiniJam MMC sizes, valid when miniJam
        bool miniJam{false};
        bool gps{false}, gpsHost{false};
        QString manualPosition, sentFix;
        bool retryFix = false;
    };
    auto sb = std::make_shared<SpringboardView>();
    const auto sbButton = [this](const QString& text, const char* name) {
        auto* b = new QPushButton(text, springboardPanel);
        b->setObjectName(name);
        b->hide();
        return b;
    };
    auto* sbAttach = sbButton(tr("Attach image…"), "springboardAttach");
    auto* sbReplace = sbButton(tr("Replace image…"), "springboardReplace");
    auto* sbEject = sbButton(tr("Eject"), "springboardEject");
    auto* sbInsert = sbButton(tr("Reinsert"), "springboardInsert");
    auto* sbExport = sbButton(tr("Export image…"), "springboardExport");
    for (auto* row : {sbAttach, sbReplace, sbEject, sbInsert, sbExport}) sbLayout->addWidget(row);
    QPushButton* mmcInsert[2]; QPushButton* mmcEject[2]; QPushButton* mmcExport[2];
    for (int i = 0; i < 2; ++i) {
        const QString slot = i ? "B" : "A";
        mmcInsert[i] = sbButton(tr("Insert MMC %1…").arg(slot), i ? "miniJamInsertB" : "miniJamInsertA");
        mmcEject[i] = sbButton(tr("Eject MMC %1").arg(slot), i ? "miniJamEjectB" : "miniJamEjectA");
        mmcExport[i] = sbButton(tr("Export MMC %1…").arg(slot), i ? "miniJamExportB" : "miniJamExportA");
        for (auto* row : {mmcInsert[i], mmcEject[i], mmcExport[i]}) sbLayout->addWidget(row);
        connect(mmcInsert[i], &QPushButton::clicked, this, [this, slot] {
            const auto image = QFileDialog::getOpenFileName(this, tr("Insert MMC %1").arg(slot), runningMachineDir(),
                                                         tr("MMC image (*.img *.bin);;All files (*)"));
            if (!image.isEmpty()) send("springboard-mmc-mount", slot + " " + image);
        });
        connect(mmcEject[i], &QPushButton::clicked, this, [this, slot] {
            if (confirmVerb(this, tr("Eject MMC %1?").arg(slot), tr("This discards the mounted copy. Export it first to keep it."), tr("Eject")))
                send("springboard-mmc-discard", slot);
        });
        connect(mmcExport[i], &QPushButton::clicked, this, [this, slot] {
            const auto path = QDir(runningMachineDir()).filePath("minijam-" + slot + ".img");
            const auto image = QFileDialog::getSaveFileName(this, tr("Export MMC %1").arg(slot), path,
                                                         tr("MMC image (*.img)"));
            if (!image.isEmpty()) send("springboard-mmc-export", slot + " " + image);
        });
    }
    auto* gpsHeading = new QLabel(tr("GPS"), springboardPanel);
    auto* gpsHost = new QRadioButton(tr("Computer location"), springboardPanel);
    gpsHost->setObjectName("springboardHostGps");
    auto* gpsHostState = new QLabel(springboardPanel);
    gpsHostState->setObjectName("springboardHostGpsState");
    auto* gpsManual = new QRadioButton(tr("Manual position…"), springboardPanel);
    gpsManual->setObjectName("springboardManualGps");
    auto* gpsManualState = new QLabel(springboardPanel);
    for (QWidget* row : std::initializer_list<QWidget*>{gpsHeading, gpsHost, gpsHostState, gpsManual, gpsManualState}) {
        row->hide();
        sbLayout->addWidget(row);
    }
    storageLayout->addWidget(springboardPanel);
    auto* gpsd = new GpsdPosition(this);
    const auto showSpringboard = [=] {
        const bool known = !sb->state.isEmpty();
        const bool inserted = sb->state == "inserted", ejected = sb->state == "ejected";
        sbAttach->setVisible(known && !ejected);
        sbAttach->setEnabled(sb->state == "none");
        sbReplace->setVisible(ejected);
        sbEject->setVisible(inserted);
        sbInsert->setVisible(ejected);
        sbExport->setVisible(inserted || ejected);
        for (int i = 0; i < 2; ++i) {
            const bool fitted = sb->miniJam && sb->mmc[i] > 0;
            mmcInsert[i]->setVisible(sb->miniJam && !fitted && inserted);
            mmcEject[i]->setVisible(fitted && inserted);
            mmcExport[i]->setVisible(fitted);
        }
        const bool gps = sb->gps && inserted;
        for (QWidget* row : std::initializer_list<QWidget*>{gpsHeading, gpsHost, gpsManual}) row->setVisible(gps);
        {
            const QSignalBlocker hostBlock(gpsHost), manualBlock(gpsManual);
            gpsHost->setChecked(sb->gpsHost);
            gpsManual->setChecked(!sb->gpsHost);
        }
        const auto fix = gpsd->fix();
        gpsHostState->setText(!sb->retryFix && !fix.isEmpty() && fix == sb->sentFix ? tr("Using computer location")
                              : gpsd->connected() ? tr("Waiting for computer location") : tr("Computer location is off"));
        gpsHostState->setVisible(gps && sb->gpsHost);
        gpsManualState->setText(QString(sb->manualPosition).replace(',', ", "));
        gpsManualState->setVisible(gps && !sb->gpsHost && !sb->manualPosition.isEmpty());
    };
    const auto chooseSpringboardImage = [this] {
        return QFileDialog::getOpenFileName(this, tr("Attach Springboard image"), runningMachineDir(),
                                            tr("Springboard image (*.rom *.img *.bin);;All files (*)"));
    };
    connect(sbAttach, &QPushButton::clicked, this, [this, chooseSpringboardImage] {
        if (const auto image = chooseSpringboardImage(); !image.isEmpty()) send("springboard-attach", image);
    });
    connect(sbReplace, &QPushButton::clicked, this, [this, chooseSpringboardImage] {
        const auto image = chooseSpringboardImage();
        if (image.isEmpty()) return;
        if (confirmVerb(this, tr("Replace the Springboard module?"),
                tr("This discards the ejected module and its mounted MMC images. Export them first to keep them."), tr("Replace")))
            send("springboard-replace", image);
    });
    connect(sbEject, &QPushButton::clicked, this, [this] { send("springboard-eject"); });
    connect(sbInsert, &QPushButton::clicked, this, [this] { send("springboard-insert"); });
    connect(sbExport, &QPushButton::clicked, this, [this] {
        const auto image = QFileDialog::getSaveFileName(this, tr("Export Springboard image"),
                                                       QDir::home().filePath("springboard.img"),
                                                       tr("Springboard image (*.img)"));
        if (!image.isEmpty()) send("springboard-export", image);
    });
    connect(gpsManual, &QRadioButton::clicked, this, [this, sb, showSpringboard] {
        bool accepted = false;
        const auto position = QInputDialog::getText(this, tr("Manual position"),
                tr("Latitude, longitude"), QLineEdit::Normal, sb->manualPosition, &accepted);
        if (accepted) {
            auto coordinates = position.split(',');
            for (auto& coordinate : coordinates) coordinate = coordinate.trimmed();
            const auto argument = manualFix(coordinates);
            if (argument.isEmpty()) failure(tr("Enter latitude, longitude as decimal degrees."));
            else send(locationCommand(frondLocation::Receiver::Springboard), argument);
        }
        showSpringboard();
    });
    connect(gpsHost, &QRadioButton::clicked, this, [this] { send(locationCommand(frondLocation::Receiver::Springboard), "host"); });
    // Polls the slot once a second while a Visor runs: the slot, MMC and GPS state in turn while
    // Storage is open, else only the GPS state, and passes new host fixes on.
    auto* sbTimer = new QTimer(this);
    sbTimer->setInterval(1000);
    connect(&client, &DesktopClient::started, this, [this, sbTimer, sb] {
        *sb = {};
        const auto type = int(currentDevice());
        if (deviceTypeIsLego5(type) || deviceTypeIsVzVisor5(type)) {
            sbTimer->start();
            client.requestBackground("springboard-state");
        }
    });
    connect(&client, &DesktopClient::finished, this, [sbTimer, gpsd, sb, showSpringboard] {
        sbTimer->stop();
        gpsd->stop();
        *sb = {};
        showSpringboard();
    });
    connect(sbTimer, &QTimer::timeout, this, [this, gpsd, sb, showSpringboard] {
        if (stopping) { gpsd->stop(); return; }
        if (sb->gpsHost) {
            gpsd->poll();
            const auto fix = gpsd->fix();
            if ((sb->retryFix || fix != sb->sentFix) && client.requestBackground("springboard-host-fix", fix)) {
                sb->retryFix = false;
                sb->sentFix = fix;
                showSpringboard();
                return;
            }
        }
        if (busy) return;
        if (panels->current() == 1) client.requestBackground("springboard-state");
        else client.requestBackground("springboard-location-state");
        showSpringboard();
    });
    connect(&client, &DesktopClient::backgroundResult, this,
            [this, sb, gpsd, showSpringboard](const QString& command, bool ok, const QString& message) {
        if (command == "springboard-state") {
            if (ok) sb->state = message;
            client.requestBackground("springboard-mmc-state");
        } else if (command == "springboard-mmc-state") {
            const auto fields = message.split(' ');
            sb->miniJam = ok && fields.size() >= 4;
            if (sb->miniJam) {
                sb->mmc[0] = fields[1].toULongLong();
                sb->mmc[1] = fields[3].toULongLong();
            }
            client.requestBackground("springboard-location-state");
        } else if (command == "springboard-location-state") {
            sb->gps = ok;
            const auto separator = message.indexOf(' ');
            sb->gpsHost = ok && separator >= 0;
            if (ok) sb->manualPosition = sb->gpsHost ? message.mid(separator + 1) : message;
            if (sb->gpsHost && message.startsWith("fix ") && sb->sentFix.isEmpty())
                sb->retryFix = true;
            if (!sb->gpsHost) {
                gpsd->stop();
                sb->sentFix.clear();
            }
        } else if (command == "springboard-host-fix" && !ok) {
            sb->gpsHost = false;
            sb->retryFix = true;
            gpsd->stop();
        } else {
            return;
        }
        showSpringboard();
    });
    connect(&client, &DesktopClient::result, this,
            [this, sb, gpsd, showSpringboard](const QString& command, bool ok, const QString& code, const QString& message) {
        if (!ok || !command.startsWith("springboard-")) return;
        if (command == locationCommand(frondLocation::Receiver::Springboard)) {
            sb->gpsHost = code == "host";
            sb->sentFix.clear();
            if (!sb->gpsHost) gpsd->stop();
        } else if (command == "springboard-state") {
            sb->state = message;
        } else if (command == "springboard-attach" || command == "springboard-replace" || command == "springboard-insert") {
            sb->state = "inserted";
        } else if (command == "springboard-eject") {
            sb->state = "ejected";
            sb->gpsHost = false;
            sb->sentFix.clear();
            gpsd->stop();
        }
        showSpringboard();
        client.requestBackground("springboard-state");
    });
    // A switch between apps waiting for the background slot goes once it's free.
    connect(&client, &DesktopClient::backgroundResult, this, [this] { QTimer::singleShot(0, this, [this] { sendAppActive(); sendVoiceKey(); sendPartnershipAnswer(); }); });
    connect(&client, &DesktopClient::backgroundResult, this, [this](const QString& command, bool ok, const QString& message) {
        if (auto* box = maemoSwitchFor(command)) {
            if (ok && !stopping) {
                box->setProperty("maemoStateKnown", true);
                box->setChecked(message == "on");
                refresh();
            }
            return;
        }
        if (command == "ipaq-usb-host" || command == "maemo-usb-host") {
            if (ok && !stopping && ipaqUsbHostState != message) {
                ipaqUsbHostState = message;
                refresh();
            }
            return;
        }
        if (command == locationCommand(frondLocation::Receiver::BuiltIn)) {
            if (ok && !stopping && message != locationSource + ' ' + locationPosition) showLocation(message);
            return;
        }
        if (command == "speed-state" && runningPreferences.showMips) {
            palmHolder->setMips(ok ? message : QString());
            const auto figure = ok ? runningRules::speedFigure(message) : QString();
            if (figure != speedText) { speedText = figure; if (!embedded) updateBarMachine(); }
        }
        if (command == "voice-key") {
            if (ok) voiceSent = message == "down"; else voiceWanted = voiceSent = false;
        }
        if (command == "gamepad-state" && ok) gamepadReply(message);
        if (command == "phone-state" && ok) phoneReply(message);
        if (command == "activesync-answer" && !ok) log->appendPlainText(command + ": " + message);
        if (command == "cradle-setting") showCradle(ok ? message : QString());
        if (command == "tosa-jacket-state" && ok) { tosaJacketState = message; refresh(); }
        if (command == "jacket-cf-state" && ok) { tosaJacketCfState = message; refresh(); }
        if (command == "zaurus-hardware" && ok) showZaurusHardware(message);
        if (command == "psion-case" && ok) showPsionCase(message);
        if ((command == "treo-lid" || command == "geos-lid" || command == "fold") && ok) showTreoLid(message);
        if (command == "rita-flip" && ok) showRitaFlip(message);
        if (command == "ipaq-battery-door" && ok) {
            h4350BatteryDoorState = message;
            if (batteryKnown) batteryTimer->start(60000);
            refresh();
        }
        if (command == "zaurus-update-state") {
            zaurusUpdateState = ok ? message : QStringLiteral("unavailable");
            refresh();
        }
        if (command == "zaurus-remote-state" && zaurusRemoteState.isEmpty()) {
            zaurusRemoteState = ok ? message : QStringLiteral("unavailable");
            refresh();
        }
        if (command == "battery-state" || command == "battery") {
            if (command == "battery" && !ok) { batterySent.clear(); failure(message); return; }
            if (!ok) return;
            batteryKnown = true;
            const auto state = frondControl::MachineControl::batteryState(message.toStdString());
            batterySupported = state.supported;
            batteryChargingSupported = state.charging;
            batteryTimer->start(60000);
            showBattery();
            if (runningPreferences.batteryMode == "host") readHostBattery();
            else applyBattery();
            refresh();
        }
    });
    mipsTimer = new QTimer(this);
    mipsTimer->setInterval(1000);
    connect(mipsTimer, &QTimer::timeout, this, [this] { pollMips(); });
    printerTimer = new QTimer(this);
    connect(printerTimer, &QTimer::timeout, this, [this] {
        printerPoll();
        pollGamepad();
        pollMaemoSwitches();
        pollPhone();
        sendPartnershipAnswer();
        if (frondFirmware::isTosa(runningDevice) && client.available() && !stopping) {
            if (tosaJacketState.isEmpty()) client.requestBackground("tosa-jacket-state");
            else if (tosaJacketCfState.isEmpty()) client.requestBackground("jacket-cf-state");
        } else if (frondFirmware::isZaurus(runningDevice) && client.available() && !stopping)
            client.requestBackground(zaurusRemoteState.isEmpty() ? "zaurus-remote-state"
                                     : zaurusUpdateState.isEmpty() ? "zaurus-update-state" : "zaurus-hardware");
        const auto host = frondPeripheral::Peripherals(int(runningDevice)).usbHost({}, {}, false);
        if (host && !frondFirmware::isZaurus(runningDevice) && client.available() && !stopping &&
            (ipaqUsbHostState.isEmpty() || ipaqUsbHostState.startsWith("printer ")))
            client.requestBackground(QString::fromLatin1(host.command));
    });
    printerTimer->start(1000);
    phoneGroup = new QGroupBox(tr("Phone"), root);
    phoneGroup->setObjectName("phoneControls");
    auto* phoneLayout = new QFormLayout(phoneGroup);
    phonePower = new QCheckBox(tr("Radio on"), phoneGroup);
    phonePower->setObjectName("phonePower");
    phoneSim = new QCheckBox(tr("SIM inserted"), phoneGroup);
    phoneSim->setObjectName("phoneSim");
    phoneSignal = new QSlider(Qt::Horizontal, phoneGroup);
    phoneSignal->setObjectName("phoneSignal");
    phoneSignal->setRange(0, 31);
    phoneSignal->setTracking(false);
    phoneSignalValue = new QLabel(phoneGroup);
    phoneSignalValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto* signalRow = new QHBoxLayout;
    signalRow->addWidget(phoneSignal, 1);
    signalRow->addWidget(phoneSignalValue);
    phoneLayout->addRow(phonePower);
    phoneLayout->addRow(phoneSim);
    phoneLayout->addRow(tr("Signal"), signalRow);
    connectionsLayout->addWidget(phoneGroup);
    connect(phonePower, &QCheckBox::clicked, this, &MainWindow::changePhonePower);
    connect(phoneSim, &QCheckBox::clicked, this, [this](bool inserted) {
        if (!send("phone-sim", inserted ? "in" : "out")) refresh();
    });
    connect(phoneSignal, &QSlider::valueChanged, this, [this](int value) {
        if (!send("phone-signal", QString::number(value))) refresh();
    });
    connect(phoneSignal, &QSlider::sliderMoved, this, [this](int value) {
        phoneSignalValue->setText(QString::number(value));
    });
    danaPending = new QLabel(root);
    danaPending->setObjectName("danaPendingPeripherals"); danaPending->setEnabled(false); connectionsLayout->addWidget(danaPending);
    auto* cliePending = cliePendingRow(root, "cliePendingConnections");
    connectionsLayout->addWidget(cliePending);
    waveLanCard = new QCheckBox(tr("WaveLAN Wi-Fi"), root);
    waveLanCard->setObjectName("waveLanCard");
    connectionsLayout->addWidget(waveLanCard);
    connect(waveLanCard, &QCheckBox::clicked, this, [this](bool inserted) {
        const auto command = cardChange("wavelan", inserted);
        if (command.isEmpty() || !send(command, inserted ? "on" : "off")) refresh();
    });
    netPadConnections = new QWidget(root);
    netPadConnections->setObjectName("netPadPendingConnections");
    auto* netPadConnectionLayout = new QVBoxLayout(netPadConnections);
    netPadConnectionLayout->setContentsMargins(0, 0, 0, 0);
    netPadGsmCard = new QCheckBox(tr("GSM/GPRS"), netPadConnections);
    netPadGsmCard->setObjectName("netPadGsmCard");
    netPadConnectionLayout->addWidget(netPadGsmCard);
    connect(netPadGsmCard, &QCheckBox::clicked, this, [this](bool inserted) {
        const auto command = cardChange("gsm", inserted);
        if (command.isEmpty() || !send(command, inserted ? "on" : "off")) refresh();
    });
    auto* fastIrDock = new QLabel(greyedTitle(tr("Fast IR dock"), frondFirmware::imageReason()), netPadConnections);
    fastIrDock->setToolTip(tr("The stock ROM supports only SIR for the dock."));
    fastIrDock->setEnabled(false);
    netPadConnectionLayout->addWidget(fastIrDock);
    connectionsLayout->addWidget(netPadConnections);
    // One row: the card in the slot (opens the picker), its state when the buttons don't say it
    // (Ejected, or why there's no button) and the card's buttons. A linked card held elsewhere
    // shows where it is, and Insert once it is free.
    auto* cardRow = new QVBoxLayout;
    cardPick = button(tr("No card"), "cardPick", true);
    sdStatus = new QLabel(tr("Not known"), root);
    sdStatus->setObjectName("sdState");
    cardRow->addWidget(cardPick);
    cardRow->addWidget(sdStatus);
    sdReinsert = button(tr("Insert"), "sdInsert", true);
    sdExchange = button(tr("Files…"), "sdExchange", true);
    sdEject = button(tr("Eject"), "sdEject", true);
    sdExport = button(tr("Export image"), "sdExport", true);
    sdRetry = button(tr("Try again"), "sdRetry", true);
    sdUnlink = button(tr("Unlink"), "sdUnlink", true);
    sdImport = button(tr("Import image…"), "sdImport", true);
    for (auto* b : {sdImport, sdReinsert, sdExchange, sdEject, sdExport, sdRetry, sdUnlink}) cardRow->addWidget(b);
    cardLayout->addLayout(cardRow);
    palmWifiCard = button(tr("Insert Palm Wi-Fi Card"), "palmWifiCard", true);
    cardLayout->addWidget(palmWifiCard);
    connect(palmWifiCard, &QPushButton::clicked, this, [this] {
        send(palmWifiInserted ? "sd-wifi-eject" : "sd-wifi-insert");
    });
    auto* linkedRow = new QHBoxLayout;
    linkedState = new QLabel(root);
    linkedState->setObjectName("linkedState");
    linkedInsert = button(tr("Insert"), "linkedInsert", true);
    linkedRow->addWidget(linkedState); linkedRow->addWidget(linkedInsert); linkedRow->addStretch();
    cardLayout->addLayout(linkedRow);
    cardReadOnly = new QCheckBox(tr("Write protected"), root);
    cardReadOnly->setObjectName("cardReadOnly");
    cardLayout->addWidget(cardReadOnly);
    zaurusSdFamilyRow = new QWidget(root);
    auto* sdFamilyLayout = new QHBoxLayout(zaurusSdFamilyRow);
    sdFamilyLayout->setContentsMargins(0, 0, 0, 0);
    auto* sdFamilyLabel = new QLabel(tr("Card type"), zaurusSdFamilyRow);
    zaurusSdFamily = new QComboBox(zaurusSdFamilyRow);
    zaurusSdFamily->setObjectName("zaurusSdFamily");
    zaurusSdFamily->addItem(tr("SD"), "sd");
    zaurusSdFamily->addItem(tr("MMC"), "mmc");
    zaurusSdFamily->setCurrentIndex(-1);
    sdFamilyLabel->setBuddy(zaurusSdFamily);
    sdFamilyLayout->addWidget(sdFamilyLabel);
    sdFamilyLayout->addWidget(zaurusSdFamily, 1);
    cardLayout->addWidget(zaurusSdFamilyRow);
    connect(zaurusSdFamily, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        if (!send("zaurus-sd-family", zaurusSdFamily->itemData(index).toString()))
            zaurusSdFamily->setCurrentIndex(zaurusSdFamily->findData(zaurusSdFamilyState));
    });
    // The second SD slot of a two-slot machine: the same row, under Card 2.
    storage2Heading = new QLabel(tr("Card 2"), root);
    storage2Heading->setObjectName("storage2Heading");
    cardLayout->addWidget(storage2Heading);
    auto* card2Row = new QVBoxLayout;
    card2Pick = button(tr("No card"), "card2Pick", true);
    sd2Status = new QLabel(tr("Not known"), root);
    sd2Status->setObjectName("sd2State");
    card2Row->addWidget(card2Pick);
    card2Row->addWidget(sd2Status);
    sd2Reinsert = button(tr("Insert"), "sd2Insert", true);
    sd2Exchange = button(tr("Files…"), "sd2Exchange", true);
    sd2Eject = button(tr("Eject"), "sd2Eject", true);
    sd2Export = button(tr("Export image"), "sd2Export", true);
    sd2Retry = button(tr("Try again"), "sd2Retry", true);
    sd2Unlink = button(tr("Unlink"), "sd2Unlink", true);
    sd2Import = button(tr("Import image…"), "sd2Import", true);
    for (auto* b : {sd2Import, sd2Reinsert, sd2Exchange, sd2Eject, sd2Export, sd2Retry, sd2Unlink}) card2Row->addWidget(b);
    cardLayout->addLayout(card2Row);
    auto* linked2Row = new QHBoxLayout;
    linked2State = new QLabel(root);
    linked2State->setObjectName("linked2State");
    linked2Insert = button(tr("Insert"), "linked2Insert", true);
    linked2Row->addWidget(linked2State); linked2Row->addWidget(linked2Insert); linked2Row->addStretch();
    cardLayout->addLayout(linked2Row);
    card2ReadOnly = new QCheckBox(tr("Write protected"), root);
    card2ReadOnly->setObjectName("card2ReadOnly");
    cardLayout->addWidget(card2ReadOnly);
    connect(card2ReadOnly, &QCheckBox::clicked, this, [this](bool on) { send("sd2-read-only", on ? "on" : "off"); });
    for (int n : {0, 1}) {
        connect(n ? card2Pick : cardPick, &QPushButton::clicked, this, [this, n] { pickCard(n); });
        connect(n ? sd2Import : sdImport, &QPushButton::clicked, this, [this, n] { importIntoSlot(n); });
        connect(n ? linked2Insert : linkedInsert, &QPushButton::clicked, this, [this, n] {
            if (busy || cardMove.stage != CardMove::None || exchangeStage != ExchangeStage::None) return;
            const auto slot = frondCards::readSlot(runningMachineDir(), n);
            if (slot.link.isEmpty() || present(n)) return;
            cardSlot = n;
            changeCard(slot.link);
        });
        connect(n ? sd2Eject : sdEject, &QPushButton::clicked, this, [this, n] {
            if (confirmEject(frondFirmware::isZaurus(runningDevice))) send(cardCommand("eject", n));
        });
        connect(n ? sd2Reinsert : sdReinsert, &QPushButton::clicked, this, [this, n] { send(cardCommand("reinsert", n)); });
        connect(n ? sd2Exchange : sdExchange, &QPushButton::clicked, this, [this, n] { beginExchange(n); });
        connect(n ? sd2Retry : sdRetry, &QPushButton::clicked, this, [this, n] { send(cardCommand("state", n)); });
        // Takes this slot off its card's links and leaves the other machines' links.
        connect(n ? sd2Unlink : sdUnlink, &QPushButton::clicked, this, [this, n] {
            if (busy || cardMove.stage != CardMove::None || exchangeStage != ExchangeStage::None) return;
            const auto id = frondCards::readSlot(runningMachineDir(), n).link;
            if (id.isEmpty()) return;
            const auto mine = frondCards::slotKey(runningMachineDir(), n);
            QStringList keep;
            for (const auto& m : frondCards::machineSlots(sessionFolder(), runningMachineDir()))
                if (m.slot.link == id && frondCards::slotKey(m.dir, m.n) != mine) keep << frondCards::slotKey(m.dir, m.n);
            const auto error = frondCards::setLinks(sessionFolder(), id, keep, runningMachineDir());
            if (!error.isEmpty()) failure(tr("Couldn't unlink the card"), error);
            refresh();
        });
    }
    connect(sd2Export, &QPushButton::clicked, this, [this] {
        const bool m68k = frondFirmware::runs68k(runningDevice);
        const auto file = outputFile(tr("Export image"), m68k ? tr("Frond SD cards (*.frondsd)") : tr("SD images (*.img)"),
                                     m68k ? "SD card 2.frondsd" : "SD card 2.img");
        if (file.isEmpty()) return;
        if (!m68k) { send("sd2-export", file); return; }
        if (const auto problem = frondDanaCards::exportProblem(file); !problem.isEmpty()) return failure(problem);
        send("sd2-export", frondCards::quotePath(file));
    });
    connect(sdExport, &QPushButton::clicked, this, [this] {
        // frond-68k exports a card file, which it won't write over.
        if (frondFirmware::runs68k(runningDevice)) {
            const auto file = outputFile(tr("Export image"), memoryStick() ? tr("Memory Stick images (*.frondms)") : tr("Frond SD cards (*.frondsd)"),
                                         memoryStick() ? "Memory Stick.frondms" : "SD card.frondsd");
            if (file.isEmpty()) return;
            if (const auto problem = frondDanaCards::exportProblem(file); !problem.isEmpty()) return failure(problem);
            send(cardCommand("export", 0), frondCards::quotePath(file));
            return;
        }
        // A Memory Stick Pro exports as a raw image; ask the core which kind is in the slot.
        if (memoryStick()) { msExportPending = true; send("ms-type"); return; }
        const bool pcCard = deviceTypeIsPsionThera5(int(runningDevice));
        const bool mmc = deviceProfileStorageSlot5(frondFirmware::profile(runningDevice)) == DeviceStorageSlot5::mmc;
        const auto file = outputFile(tr("Export image"), pcCard || mmc ? tr("Disk images (*.img)") : tr("SD images (*.img)"),
                                     pcCard ? "PC Card.img" : mmc ? "MMC.img" : "SD card.img");
        if (!file.isEmpty()) send(cardCommand("export", 0), file);
    });

    zaurusCfPanel = new QWidget(root);
    zaurusCfPanel->setObjectName("cfPanel");
    auto* cfLayout = new QVBoxLayout(zaurusCfPanel);
    cfLayout->setContentsMargins(0, 0, 0, 0);
    cfHeading = new QLabel(tr("CompactFlash"), zaurusCfPanel);
    cfLayout->addWidget(cfHeading);
    geofoxModem = new QPushButton(tr("Insert PC Card modem"), zaurusCfPanel);
    geofoxModem->setObjectName("geofoxModem");
    cfLayout->addWidget(geofoxModem);
    connect(geofoxModem, &QPushButton::clicked, this, [this] {
        send("geofox-modem", geofoxModemState == "modem" ? "off" : "modem");
    });
    hpCfAdapter = new QCheckBox(tr("Use PC Card adapter"), zaurusCfPanel);
    hpCfAdapter->setObjectName("hpCfAdapter");
    hpCfSocketRow = hpCfAdapter;
    cfLayout->addWidget(hpCfAdapter);
    connect(hpCfAdapter, &QCheckBox::clicked, this,
            [this](bool on) { if (!send("hp-cf-socket", on ? "pc-card" : "cf")) refresh(); });
    zaurusCfState = new QLabel(zaurusCfPanel);
    zaurusCfState->setObjectName("cfState");
    cfLayout->addWidget(zaurusCfState);
    auto casioButton = [&](const char* name, const char* id) {
        auto* row = button(QString(), id, true);
        cfLayout->addWidget(row);
        connect(row, &QPushButton::clicked, this, [this, name] {
            const bool insert = cardChange(name, false).isEmpty();
            const auto command = cardChange(name, insert);
            if (command.isEmpty()) return;
            const bool lan = command == "cf-network";
            send(command, insert ? (lan ? "ne2000" : "in") : (lan ? "off" : "out"));
        });
        return row;
    };
    casioLan = casioButton("ethernet", "casioLan");
    casioCamera = casioButton("camera", "casioCamera");
    casioModem = casioButton("modem", "casioModem");
    zaurusEthernet = button(tr("Insert Billionton BIL-10BT Ethernet"), "zaurusEthernet", true);
    zaurusWifi = button(tr("Insert D-Link DCF-660W Wi-Fi"), "zaurusWifi", true);
    zaurusCfReconnect = button(tr("Reconnect CF network card"), "zaurusCfReconnect", true);
    zaurusCfNetworkEject = button(tr("Eject network card"), "zaurusCfNetworkEject", true);
    for (auto* row : {zaurusEthernet, zaurusWifi, zaurusCfReconnect, zaurusCfNetworkEject})
        cfLayout->addWidget(row);
    connect(zaurusEthernet, &QPushButton::clicked, this, [this] {
        send(cfNetworkCommand(), frondFirmware::isIpaq210(runningDevice) ? "ne2000" : "ethernet");
    });
    connect(zaurusWifi, &QPushButton::clicked, this, [this] { send(cfNetworkCommand(), "wifi"); });
    connect(zaurusCfReconnect, &QPushButton::clicked, this, [this] { send(cfNetworkCommand(), zaurusCfNetwork); });
    connect(zaurusCfNetworkEject, &QPushButton::clicked, this, [this] { send(cfNetworkCommand(), "off"); });
    cfCreate = button(tr("New card…"), "cfCreate", true);
    zaurusCfAttach = button(tr("Import image…"), "cfAttach", true);
    zaurusCfReinsert = button(tr("Insert"), "cfReinsert", true);
    zaurusCfEject = button(tr("Eject"), "cfEject", true);
    zaurusCfFiles = button(tr("Files…"), "cfFiles", true);
    zaurusCfExport = button(tr("Export image…"), "cfExport", true);
    zaurusCfRetry = button(tr("Try again"), "cfRetry", true);
    zaurusCfProtect = new QCheckBox(tr("Write protected"), zaurusCfPanel);
    zaurusCfProtect->setObjectName("cfProtect");
    for (auto* row : {cfCreate, zaurusCfAttach, zaurusCfReinsert, zaurusCfEject, zaurusCfFiles, zaurusCfExport, zaurusCfRetry})
        cfLayout->addWidget(row);
    cfLayout->addWidget(zaurusCfProtect);
    cardLayout->addWidget(zaurusCfPanel);
    connect(cfCreate, &QPushButton::clicked, this, [this] {
        const QList<int> mibs{32, 64, 128, 256, 512, 1024, 1886};
        QStringList sizes;
        for (const auto mib : mibs) sizes << frondCards::sizeLabel(mib);
        bool accepted = false;
        const auto chosen = QInputDialog::getItem(this, frondFirmware::isGeofox(runningDevice) ? tr("New PC Card") : tr("New CompactFlash card"), tr("Size"), sizes, 0, false, &accepted);
        const auto size = QString::number(mibs.value(int(sizes.indexOf(chosen))));
        if (!accepted || !client.available() || zaurusCfInserted) return;
        if (zaurusCfPresent && QMessageBox::question(this, frondFirmware::isGeofox(runningDevice) ? tr("Replace the PC Card?") : tr("Replace the CompactFlash card?"),
                tr("The current card image will be replaced."), QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
                != QMessageBox::Yes) return;
        send("cf-create", size);
    });
    connect(zaurusCfAttach, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, frondFirmware::isGeofox(runningDevice) ? tr("Import PC Card image") : tr("Import CompactFlash image"), {}, tr("Disk images (*.img);;All files (*)"));
        if (path.isEmpty() || !client.available() || zaurusCfInserted) return;
        if (zaurusCfPresent && QMessageBox::question(this, frondFirmware::isGeofox(runningDevice) ? tr("Replace the PC Card?") : tr("Replace the CompactFlash card?"),
                tr("Export the current image first to keep its files."),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        send("cf-insert", path);
    });
    connect(zaurusCfReinsert, &QPushButton::clicked, this, [this] {
        if (int(runningDevice) != deviceTypeCasioBe300) send("cf-reinsert");
        else if (!cardChange("storage", true).isEmpty()) send("cf-card", "in");
    });
    connect(zaurusCfEject, &QPushButton::clicked, this, [this] {
        if (!confirmEject(frondFirmware::isZaurus(runningDevice))) return;
        if (int(runningDevice) != deviceTypeCasioBe300) send("cf-eject");
        else if (!cardChange("storage", false).isEmpty()) send("cf-card", "out");
    });
    connect(zaurusCfFiles, &QPushButton::clicked, this, [this] { beginExchange(compactFlashSlot); });
    connect(zaurusCfExport, &QPushButton::clicked, this, [this] {
        const bool geofox = frondFirmware::isGeofox(runningDevice);
        const auto path = outputFile(geofox ? tr("Export PC Card image") : tr("Export CF image"),
                                     tr("Disk images (*.img)"), geofox ? "PC Card.img" : "CF card.img");
        if (!path.isEmpty()) send("cf-export", path);
    });
    connect(zaurusCfRetry, &QPushButton::clicked, this, [this] {
        if (frondFirmware::isGeofox(runningDevice) && geofoxModemState.isEmpty()) {
            send("geofox-modem-state");
            return;
        }
        if (int(runningDevice) == deviceTypeCasioBe300) { send("cf-network"); return; }
        const bool networkSlot = frondFirmware::hasCfNetworkSlot(runningDevice);
        send(networkSlot && zaurusCfNetwork.isEmpty() ? cfNetworkCommand() : "cf-state");
    });
    connect(zaurusCfProtect, &QCheckBox::clicked, this, [this](bool enabled) { send("cf-protect", enabled ? "on" : "off"); });

    tosaJacketPanel = new QWidget(root);
    auto* jacketLayout = new QVBoxLayout(tosaJacketPanel);
    jacketLayout->setContentsMargins(0, 0, 0, 0);
    jacketLayout->addWidget(new QLabel(tr("Expansion jacket"), tosaJacketPanel));
    tosaJacketToggle = new QCheckBox(tr("Attached"), tosaJacketPanel);
    jacketLayout->addWidget(tosaJacketToggle);
    tosaJacketImport = new QPushButton(tr("Import jacket CF image…"), tosaJacketPanel);
    tosaJacketEject = new QPushButton(tr("Eject jacket card"), tosaJacketPanel);
    tosaJacketReinsert = new QPushButton(tr("Reinsert jacket card"), tosaJacketPanel);
    tosaJacketExport = new QPushButton(tr("Export jacket CF image…"), tosaJacketPanel);
    for (auto* button : {tosaJacketImport, tosaJacketEject, tosaJacketReinsert, tosaJacketExport})
        jacketLayout->addWidget(button);
    cardLayout->addWidget(tosaJacketPanel);
    connect(tosaJacketToggle, &QCheckBox::clicked, this, [this](bool attached) {
        if (attached || tosaJacketCfState != "inserted" || confirmEject(true))
            send("tosa-jacket", attached ? "on" : "off");
        refresh();
    });
    connect(tosaJacketImport, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, tr("Import jacket CF image"), {}, tr("Disk images (*.img);;All files (*)"));
        if (path.isEmpty()) return;
        if (tosaJacketCfState == "ejected" && QMessageBox::question(this, tr("Replace the jacket card?"),
            tr("Export the current CF image first to keep its files."), QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes) return;
        send("jacket-cf-insert", path);
    });
    connect(tosaJacketEject, &QPushButton::clicked, this, [this] {
        if (confirmEject(true)) send("jacket-cf-eject");
    });
    connect(tosaJacketReinsert, &QPushButton::clicked, this, [this] { send("jacket-cf-reinsert"); });
    connect(tosaJacketExport, &QPushButton::clicked, this, [this] {
        const auto path = outputFile(tr("Export jacket CF image"), tr("Disk images (*.img)"), "Jacket CF.img");
        if (!path.isEmpty()) send("jacket-cf-export", path);
    });

    zaurusUsbDrivePanel = new QWidget(root);
    auto* usbDriveLayout = new QVBoxLayout(zaurusUsbDrivePanel);
    usbDriveLayout->setContentsMargins(0, 0, 0, 0);
    usbDriveLayout->addWidget(new QLabel(tr("USB flash drive"), zaurusUsbDrivePanel));
    zaurusUsbDriveState = new QLabel(zaurusUsbDrivePanel);
    usbDriveLayout->addWidget(zaurusUsbDriveState);
    zaurusUsbDriveInsert = button(tr("Insert image…"), "zaurusUsbDriveInsert", true);
    zaurusUsbDriveEject = button(tr("Eject USB drive"), "zaurusUsbDriveEject", true);
    zaurusUsbDriveRetry = button(tr("Try again"), "zaurusUsbDriveRetry", true);
    for (auto* row : {zaurusUsbDriveInsert, zaurusUsbDriveEject, zaurusUsbDriveRetry}) usbDriveLayout->addWidget(row);
    cardLayout->addWidget(zaurusUsbDrivePanel);
    connect(zaurusUsbDriveInsert, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, tr("Insert a USB flash drive image"), {},
                                                       tr("Disk images (*.img);;All files (*)"));
        if (!path.isEmpty()) changeUsbHost("drive", path);
    });
    connect(zaurusUsbDriveEject, &QPushButton::clicked, this, [this] { changeUsbHost("off"); });
    connect(zaurusUsbDriveRetry, &QPushButton::clicked, this, [this] { send("zaurus-usb-host"); });

    ipaqUsbHostPanel = new QWidget(root);
    auto* dockLayout = new QFormLayout(ipaqUsbHostPanel);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    ipaqUsbHost = new QComboBox(ipaqUsbHostPanel);
    ipaqUsbHost->addItem(tr("Off"), "off");
    ipaqUsbHost->addItem(tr("USB flash drive"), "drive");
    ipaqUsbHost->addItem(tr("Keyboard"), "keyboard");
    ipaqUsbHost->addItem(tr("Mouse"), "mouse");
    ipaqUsbHost->addItem(tr("Printer"), "printer");
    dockLayout->addRow(tr("USB dock"), ipaqUsbHost);
    ipaqUsbHost->setObjectName("guestUsbHost");
    ipaqUsbHostImage = button(tr("Insert flash drive image…"), "ipaqUsbHostImage", true);
    ipaqUsbHostSave = button(tr("Save print output…"), "ipaqUsbHostSave", true);
    dockLayout->addRow(ipaqUsbHostImage);
    dockLayout->addRow(ipaqUsbHostSave);
    connectionsLayout->addWidget(ipaqUsbHostPanel);
    connect(ipaqUsbHost, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        const auto choice = ipaqUsbHost->itemData(index).toString();
        const auto current = ipaqUsbHostState.section(' ', 0, 0);
        ipaqUsbHost->setCurrentIndex(ipaqUsbHost->findData(current));
        if (choice == current) return;
        if (choice == "drive") ipaqUsbHostImage->click();
        else changeUsbHost(choice);
    });
    connect(ipaqUsbHostImage, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, tr("Insert a USB flash drive image"), {},
                                                       tr("Disk images (*.img);;All files (*)"));
        if (!path.isEmpty()) changeUsbHost("drive", path);
    });
    connect(ipaqUsbHostSave, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, tr("Save print output"), "print.prn",
                                                       tr("Print output (*.prn);;All files (*)"), nullptr,
                                                       QFileDialog::DontConfirmOverwrite);
        if (QFileInfo::exists(path)) return failure(tr("Choose a new file name for the print output."));
        if (!path.isEmpty()) send("ipaq-usb-print", path);
    });

    portableExport = button(tr("Export portable folder…"), "portableExport", true);
    cardLayout->addWidget(portableExport);
    connect(portableExport, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, tr("New portable folder"), QString(), tr("Portable folder (*)"), nullptr,
                                                       QFileDialog::DontConfirmOverwrite);
        if (!path.isEmpty()) send("export-portable", path);
    });
    auto* cardsButton = new QPushButton(tr("Cards…"), root);
    cardsButton->setObjectName("openCards");
    cardLayout->addWidget(cardsButton);
    // Internal: the RAM databases of every running machine, in the same Files… as a card.
    internalHeading = new QLabel(tr("Internal"), root);
    internalHeading->setObjectName("internalHeading");
    cardLayout->addSpacing(12);
    cardLayout->addWidget(internalHeading);
    internalButton = button(tr("Files…"), "internalFiles", true);
    cardLayout->addWidget(internalButton);
    // A Psion's C: drive backs up to a host folder over the PLP link and restores from one.
    psionBackupButton = button(tr("Back up…"), "psionBackup", true);
    psionRestoreButton = button(tr("Restore…"), "psionRestore", true);
    cardLayout->addWidget(psionBackupButton);
    cardLayout->addWidget(psionRestoreButton);
    connect(psionBackupButton, &QPushButton::clicked, this, [this] { runningRules::phoneLink(runningDevice) ? phoneBackup(false) : psionBackup(false); });
    connect(psionRestoreButton, &QPushButton::clicked, this, [this] { runningRules::phoneLink(runningDevice) ? phoneBackup(true) : psionBackup(true); });
    // A Palm's RAM databases back up to a new folder of PRC and PDB files and restore from one.
    palmBackupButton = button(tr("Back up…"), "palmBackup", true);
    palmRestoreButton = button(tr("Restore…"), "palmRestore", true);
    cardLayout->addWidget(palmBackupButton);
    cardLayout->addWidget(palmRestoreButton);
    connect(palmBackupButton, &QPushButton::clicked, this, [this] { palmBackupStart(false); });
    connect(palmRestoreButton, &QPushButton::clicked, this, [this] { palmBackupStart(true); });
    auto* corgiStorage = new QWidget(root);
    corgiStorage->setObjectName("corgiStorage");
    auto* corgiStorageLayout = new QVBoxLayout(corgiStorage);
    corgiStorageLayout->setContentsMargins(0, 0, 0, 0);
    auto* corgiCamera = new QPushButton(tr("CF camera"), corgiStorage);
    corgiCamera->setEnabled(false);
    corgiCamera->setToolTip(tr("The CE-AG06 camera card is unavailable."));
    corgiStorageLayout->addWidget(corgiCamera);
    auto* intellisync = new QPushButton(tr("Intellisync"), corgiStorage);
    intellisync->setEnabled(false);
    intellisync->setToolTip(tr("Contacts and calendar sync are unavailable."));
    corgiStorageLayout->addWidget(intellisync);
    cardLayout->addWidget(corgiStorage);
    zaurusPcLink = new ZaurusPcLinkDialog(client, this);
    cardLayout->addStretch();
    connect(internalButton, &QPushButton::clicked, this, &MainWindow::openInternal);
    connect(cardsButton, &QPushButton::clicked, this, [this] { showCards(); });
    connect(cardReadOnly, &QCheckBox::clicked, this, [this](bool on) { send(cardCommand("read-only", 0), on ? "on" : "off"); });

    danaControls = new DanaViewControls(root);
    connect(danaControls, &DanaViewControls::changed, this, [this] { danaView.choose(danaControls->values()); });
    connect(&danaView, &DanaViewController::changed, this, [this] { danaControls->setValues(danaView.values()); refresh(); });
    connect(&danaView, &DanaViewController::error, this, [this](const QString& message) { failure(message); });
    danaView.save = [this](const frondDana::Preferences& view) {
        auto prefs = runningPreferences;
        prefs.danaView = view;
        const auto error = frondSessions::writePreferences(sessionPath, prefs);
        if (error.isEmpty()) runningPreferences = prefs;
        return error;
    };

    // Android's groups, in its order. Each is a titled box with one grid.
    auto settingsGroup = [&](const QString& title, QGridLayout** into) {
        auto* box = new QGroupBox(title, root);
        *into = new QGridLayout(box);
        (*into)->setHorizontalSpacing(12);
        displayLayout->addWidget(box);
        return box;
    };
    QGridLayout *displayGrid, *audioGrid, *controllerGrid, *batteryGrid, *speedGrid, *keysGrid;
    settingsGroup(tr("Display"), &displayGrid);
    settingsGroup(tr("Audio"), &audioGrid);
    controllerGroup = settingsGroup(tr("Game controller"), &controllerGrid);
    settingsGroup(tr("Battery"), &batteryGrid);
    settingsGroup(tr("Speed"), &speedGrid);
    keysGroup = settingsGroup(tr("Keys"), &keysGrid);
    keysGroup->hide();
    auto* grid = new QGridLayout;  // the Connections panel
    connectionsLayout->addLayout(grid);
    // Sync settings and the standard rows come first; the device's own dock and card rows follow them.
    for (auto* w : {static_cast<QWidget*>(danaPending), static_cast<QWidget*>(cliePending), static_cast<QWidget*>(waveLanCard),
                    static_cast<QWidget*>(netPadConnections), static_cast<QWidget*>(ipaqUsbHostPanel)}) {
        connectionsLayout->removeWidget(w);
        connectionsLayout->addWidget(w);
    }
    grid->setHorizontalSpacing(12);
    displayGrid->addWidget(danaControls, 1, 0, 1, 3);
    auto label = [&](const QString& text, int row, QGridLayout* into = nullptr) {
        auto* l = new QLabel(text, root);
        if (into) into->addWidget(l, row, 0);
        return l;
    };
    // The control with its port field below it, so both fit the panel's width.
    auto stack = [](QWidget* control, QWidget* port) {
        auto* v = new QVBoxLayout;
        v->setContentsMargins(0, 0, 0, 0); v->setSpacing(4);
        v->addWidget(control); v->addWidget(port);
        return v;
    };
    hpPcCardRow = new QWidget(root);
    auto* hpPcCardLayout = new QVBoxLayout(hpPcCardRow);
    hpPcCardLayout->setContentsMargins(0, 0, 0, 0);
    hpPcModem = new QCheckBox(tr("PC Card modem"), hpPcCardRow);
    hpPcModem->setObjectName("hpPcModem");
    hpPcCardLayout->addWidget(hpPcModem);
    // Windows CE needs Microsoft's Ethernet files in \Windows for this card (doc/using-frond.md).
    hpPcEthernet = new QCheckBox(tr("PC Card Ethernet"), hpPcCardRow);
    hpPcEthernet->setObjectName("hpPcEthernet");
    hpPcCardLayout->addWidget(hpPcEthernet);
    connectionsLayout->addWidget(hpPcCardRow);
    connect(hpPcModem, &QCheckBox::clicked, this,
            [this](bool on) { if (!send("hp-pc-card", on ? "modem" : "off")) refresh(); });
    connect(hpPcEthernet, &QCheckBox::clicked, this,
            [this](bool on) { if (!send("hp-pc-card", on ? "ethernet" : "off")) refresh(); });
    cfModem = new QCheckBox(tr("CompactFlash modem"), root);
    cfModem->setObjectName("cfModem");
    connectionsLayout->addWidget(cfModem);
    connect(cfModem, &QCheckBox::clicked, this, [this](bool on) {
        const auto command = cardChange("modem", on);
        if (command.isEmpty() || !send(command, on ? "in" : "out")) refresh();
    });
    psionPcModem = new QCheckBox(tr("PC Card modem"), root);
    psionPcModem->setObjectName("psionPcModem");
    connectionsLayout->addWidget(psionPcModem);
    connect(psionPcModem, &QCheckBox::clicked, this, [this](bool on) {
        const auto command = cardChange("modem", on);
        if (command.isEmpty() || !send(command, on ? "modem" : "off")) refresh();
    });
    netBookEthernet = new QCheckBox(tr("PC Card Ethernet"), root);
    netBookEthernet->setObjectName("netBookEthernet");
    connectionsLayout->addWidget(netBookEthernet);
    connect(netBookEthernet, &QCheckBox::clicked, this, [this](bool on) {
        const auto command = cardChange("ethernet", on);
        if (command.isEmpty() || !send(command, on ? "ethernet" : "off")) refresh();
    });
    // One row per device: label, control, and the port beside it. Readout rows hide while empty.
    soundToggle = new QCheckBox(tr("Sound"), root);
    soundToggle->setObjectName("sound");
    audioGrid->addWidget(soundToggle, 0, 0, 1, 3);
    headphonesToggle = new QCheckBox(tr("Headphones in"), root);
    headphonesToggle->setObjectName("headphonesIn");
    audioGrid->addWidget(headphonesToggle, 1, 0, 1, 3);
    connect(headphonesToggle, &QCheckBox::clicked, this, [this](bool in) {
        const auto audio = frondAudio::HostAudio(int(runningDevice));
        if (!audio.headphones || !send(audio.jack(false), in ? "in" : "out")) refresh();
    });
    zaurusRemoteToggle = new QCheckBox(tr("CE-RH2 remote in"), root);
    zaurusRemoteToggle->setObjectName("zaurusRemote");
    audioGrid->addWidget(zaurusRemoteToggle, 2, 0, 1, 3);
    connect(zaurusRemoteToggle, &QCheckBox::clicked, this, [this](bool in) {
        if (!send("zaurus-remote", in ? "in" : "out")) refresh();
    });
    zaurusRemoteKeys = new QWidget(root);
    auto* remoteLayout = new QGridLayout(zaurusRemoteKeys);
    remoteLayout->setContentsMargins(0, 0, 0, 0);
    audioGrid->addWidget(zaurusRemoteKeys, 3, 0, 1, 3);
    const QPair<QString, QString> remoteKeys[] = {
        {"play", tr("Play / pause")}, {"stop", tr("Stop")},
        {"previous", tr("Previous")}, {"next", tr("Next")},
        {"volume-down", tr("Volume down")}, {"volume-up", tr("Volume up")},
        {"mute", tr("Mute")},
    };
    zaurusRemoteRelease = new QTimer(this);
    zaurusRemoteRelease->setSingleShot(true);
    connect(zaurusRemoteRelease, &QTimer::timeout, this, [this] {
        if (client.running() && !sendControl(frondControl::Action::Remote, false, zaurusRemoteKey)) {
            if (!zaurusRemoteKey.isEmpty()) zaurusRemoteRelease->start(100);
            return;
        }
        zaurusRemoteKey.clear();
        refresh();
    });
    int remoteIndex = 0;
    for (const auto& item : remoteKeys) {
        auto* control = new QPushButton(item.second, zaurusRemoteKeys);
        remoteLayout->addWidget(control, remoteIndex / 2, remoteIndex % 2);
        ++remoteIndex;
        connect(control, &QPushButton::clicked, this, [this, key = item.first] {
            if (!zaurusRemoteKey.isEmpty()) return;
            zaurusRemoteKey = key;
            if (!sendControl(frondControl::Action::Remote, true, zaurusRemoteKey)) {
                zaurusRemoteKey.clear();
                refresh();
            }
        });
    }
    microphoneToggle = new QCheckBox(tr("Microphone"), root);
    microphoneToggle->setObjectName("microphone");
    audioGrid->addWidget(microphoneToggle, 4, 0, 1, 3);
    microphoneState = new QLabel(root); audioGrid->addWidget(microphoneState, 5, 0, 1, 3);
    connect(microphoneToggle, &QCheckBox::clicked, this, [this](bool on) {
        send("microphone-mode", frondAudio::HostAudio::mode(on));
    });
    auto* camera = new CameraBox(root);
    camera->beforePopup = [this] { fillCamera(); };
    cameraBox = camera;
    cameraBox->setObjectName("camera");
    cameraLabel = label(tr("Camera"), 12, displayGrid); displayGrid->addWidget(cameraBox, 12, 1, 1, 2);
    cameraState = new QLabel(root); cameraState->setObjectName("cameraState"); cameraState->setWordWrap(true);
    displayGrid->addWidget(cameraState, 13, 1, 1, 2);
    fillCamera();
    connect(cameraBox, qOverload<int>(&QComboBox::activated), this, [this](int index) { chooseCamera(index); });
    network = new QComboBox(root);
    network->setObjectName("networkMode");
    fillNetworkModes({});
    network->setToolTip(tr("Virtual Wi-Fi uses the device's networking stack and a Frond access point. Internet via host passes the device's basic network calls on to this computer. Changing mode closes connections."));
    connect(network, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        send("network-mode", network->itemData(index).toString());
    });
    networkLabel = label(tr("Network"), 2);
    keyboard = new QCheckBox(tr("Attached"),root);
    keyboard->setObjectName("keyboardAttached");
    keyboard->setToolTip(tr("Needs Palm's Universal Wireless Keyboard driver 1.13 in the device, turned on in Keyboard."));
    connect(keyboard, &QCheckBox::clicked, this, [this](bool attached) {
        const auto change = frondPeripheral::Peripherals(int(runningDevice)).keyboard(
            true, attached, irda->currentData() != "off");
        if (!change || !send(QString::fromLatin1(change.command), attached ? "on" : "off"))
            keyboard->setChecked(!attached);
    });
    keyboardLabel = label(tr("Infrared keyboard"), 3);
    serial = new QComboBox(root);
    serial->setObjectName("serialMode");
    serial->addItem(tr("Off"), "off");
    serial->addItem(tr("Terminal (PTY)"), "pty");
    serial->addItem(tr("Wait for a peer"), "tcp");
    serial->addItem(tr("Sync Manager"), "sync");
    serialPort = new QSpinBox(root);
    serialPort->setObjectName("serialPort");
    serialPort->setRange(1, 65535);
    serialPort->setPrefix(tr("Port "));
    loadSerialSettings();
    serialLabel = label(tr("Serial port"), 10, grid); grid->addLayout(stack(serial, serialPort), 10, 1, 1, 2);
    serialState = new QLabel(root);
    serialState->setObjectName("serialState");
    serialState->setTextInteractionFlags(Qt::TextSelectableByMouse);
    grid->addWidget(serialState, 11, 1, 1, 2);
    // While running, the choice is saved only once the core has opened it.
    auto serialChanged = [this] {
        if (client.running()) {
            if (!leaveSerialPrinterOk()) {
                const QSignalBlocker blocked(serial);
                serial->setCurrentIndex(std::max(0, serial->findData(runningPreferences.serial)));
                return;
            }
            // The confirm dialog lets a poll go out, so the switch may have to wait for its reply.
            if (client.available()) send("serial-mode", serialArgument()); else serialQueued = true;
            return;
        }
        refresh();
    };
    connect(serial, qOverload<int>(&QComboBox::activated), this, serialChanged);
    connect(serialPort, &QSpinBox::editingFinished, this, [this, serialChanged] {
        if (serial->currentData() == "tcp") serialChanged();
    });
    showSerial({});
    usb = new QComboBox(root);
    usb->setObjectName("usbMode");
    usb->addItem(tr("Off"), "off");
    usb->addItem(tr("On"), "on");
    usb->addItem(tr("Read first sector"), "storage-probe");
    usb->addItem(tr("PC Link cable"), "pc-link");
    usb->addItem(tr("Terminal (PTY)"), "pty");
    usb->addItem(tr("Wait for a peer"), "tcp");
    usb->addItem(tr("Sync Manager"), "sync");
    usb->setToolTip(tr("Plugs the device into this computer's HotSync tools through a terminal or network port."));
    usbPort = new QSpinBox(root);
    usbPort->setObjectName("usbPort");
    usbPort->setRange(1, 65535);
    usbPort->setPrefix(tr("Port "));
    loadUsbSettings();
    usbLabel = label(tr("USB HotSync"), 12, grid); grid->addLayout(stack(usb, usbPort), 12, 1, 1, 2);
    usbState = new QLabel(root);
    usbState->setObjectName("usbState");
    usbState->setTextInteractionFlags(Qt::TextSelectableByMouse);
    grid->addWidget(usbState, 13, 1, 1, 2);
    auto usbChanged = [this] {
        if (client.running()) {
            if (client.available()) send("usb-mode", usbArgument());
            return;
        }
        refresh();
    };
    connect(usb, qOverload<int>(&QComboBox::activated), this, usbChanged);
    connect(usbPort, &QSpinBox::editingFinished, this, [this, usbChanged] {
        if (usb->currentData() == "tcp") usbChanged();
    });
    showUsb({});
    irda=new QComboBox(root);irda->setObjectName("irdaMode");
    irda->addItem(tr("Off"),"off");
    irda->addItem(tr("Terminal (PTY)"),"pty");
    irda->addItem(tr("Wait for a peer"),"tcp");
    irda->addItem(tr("Unix socket"),"unix");
    irda->addItem(tr("Printer"),"printer");
    irda->addItem(tr("Sync Manager"),"sync");
    irda->setToolTip(tr("Pick a connection to beam to another Frond. Pair them in File > Connections."));
    irdaPort=new QSpinBox(root);irdaPort->setObjectName("irdaPort");
    irdaPort->setRange(1,65535);irdaPort->setPrefix(tr("Port "));
    irdaUnix = new QLineEdit(root);
    irdaUnix->setObjectName("irdaUnix");
    irdaUnix->setPlaceholderText(tr("Absolute socket path"));
    loadIrdaSettings();
    irdaLabel = label(tr("Infrared beaming"), 5, grid); auto* irdaFields = stack(irda, irdaPort);
    irdaFields->addWidget(irdaUnix);
    grid->addLayout(irdaFields, 5, 1, 1, 2);
    irdaState=new QLabel(root);irdaState->setObjectName("irdaState");
    irdaState->setTextInteractionFlags(Qt::TextSelectableByMouse);grid->addWidget(irdaState, 6, 1, 1, 2);
    auto irdaChanged=[this] {
        if(client.running()){
            if (!leavePrinterOk()) { const QSignalBlocker blocked(irda); irda->setCurrentIndex(std::max(0, irda->findData("printer"))); return; }
            // The confirm dialog lets a poll go out, so the switch may have to wait for its reply.
            if(client.available())send("irda-mode",irdaArgument()); else irdaQueued=true;
            return;
        }
        refresh();
    };
    connect(irda,qOverload<int>(&QComboBox::activated),this,irdaChanged);
    connect(irdaPort,&QSpinBox::editingFinished,this,[this,irdaChanged]{if(irda->currentData()=="tcp")irdaChanged();});
    connect(irdaUnix, &QLineEdit::editingFinished, this, [this, irdaChanged] {
        if (irda->currentData() == "unix") irdaChanged();
    });

    bluetooth = new QComboBox(root);
    bluetooth->setObjectName("bluetoothMode");
    bluetooth->addItem(tr("Off"), "off");
    bluetooth->addItem(tr("This Frond"), "radio");
    bluetooth->addItem(tr("Mobile phone"), "phone");
    bluetooth->addItem(tr("GPS receiver…"), "gps");
    bluetooth->addItem(tr("Controller socket"), "socket");
    bluetoothSocket = new QLineEdit(root);
    bluetoothSocket->setObjectName("bluetoothSocket");
    bluetoothSocket->setPlaceholderText(tr("Absolute controller socket path"));
    loadBluetoothSettings();
    bluetoothLabel = label(tr("Bluetooth"), 7, grid); grid->addWidget(bluetooth, 7, 1, 1, 2); grid->addWidget(bluetoothSocket, 8, 0, 1, 3);
    bluetoothState = new QLabel(root); bluetoothState->setObjectName("bluetoothState");
    bluetoothState->setWordWrap(true); bluetoothState->setTextInteractionFlags(Qt::TextSelectableByMouse);
    grid->addWidget(bluetoothState, 9, 1, 1, 2);
    syncSettingsButton = new QPushButton(tr("Sync settings…"), root);
    syncSettingsButton->setObjectName("runningSyncSettings");
    grid->addWidget(syncSettingsButton, 4, 0, 1, 3);
    connect(syncSettingsButton, &QPushButton::clicked, this, [this] { editSyncSettings(sessionPath, this); });
    grid->setColumnStretch(1, 1);
    grid->setColumnMinimumWidth(2, 110);
    for (auto* c : {static_cast<QWidget*>(network), static_cast<QWidget*>(serial), static_cast<QWidget*>(usb), static_cast<QWidget*>(irda),
                    static_cast<QWidget*>(bluetooth)})
        c->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    holdLabel = new QLabel(tr("Hold"), root);
    holdToggle = new QCheckBox(tr("On"), root);
    holdToggle->setObjectName("hold");
    connect(holdToggle, &QCheckBox::clicked, this, [this](bool on) {
        if (frondFirmware::profile(runningDevice).frontend.holdSupported && holdKnown)
            sendControl(frondControl::Action::Hold, on);
    });
    // 68k devices: LCD contrast, sent live and kept in the machine settings and the session.
    contrastLabel = label(tr("Contrast"), 5, displayGrid);
    contrast = new QSlider(Qt::Horizontal, root);
    contrast->setObjectName("runningContrast");
    contrast->setRange(0, 100);
    contrast->setPageStep(10);
    contrast->setTracking(false);
    displayGrid->addWidget(contrast, 5, 1, 1, 2);
    runningButtons << contrast;
    connect(contrast, &QSlider::valueChanged, this, [this](int value) {
        if (client.available() && frondFirmware::runs68k(runningDevice) && value != runningPreferences.contrast)
            { contrastPending = true; send("display", "contrast=" + QString::number(value)); }
    });
    hpPanelKeys = new QWidget(root);
    auto* hpKeyLayout = new QVBoxLayout(hpPanelKeys);
    hpKeyLayout->setContentsMargins(0, 0, 0, 0);
    const QPair<QString, QString> hpKeys[] = {
        {tr("Backlight"), "backlight"}, {tr("Decrease contrast"), "contrast-down"},
        {tr("Increase contrast"), "contrast-up"},
    };
    for (const auto& key : hpKeys) {
        auto* control = new QPushButton(key.first, hpPanelKeys);
        hpKeyLayout->addWidget(control);
        connect(control, &QPushButton::clicked, this, [this, key] { send("hp-panel-key", key.second); });
    }
    displayGrid->addWidget(hpPanelKeys, 10, 0, 1, 3);
    siboKeys = new QWidget(root);
    auto* siboKeyLayout = new QVBoxLayout(siboKeys);
    siboKeyLayout->setContentsMargins(0, 0, 0, 0);
    const QPair<QString, QString> siboControls[] = {
        {tr("Decrease contrast"), "contrast-down"}, {tr("Increase contrast"), "contrast-up"},
        {tr("On/Esc"), "on"}, {tr("Off"), "off"}, {tr("Backlight"), "backlight"}, {tr("Contrast"), "contrast"},
    };
    for (const auto& key : siboControls) {
        auto* control = new QPushButton(key.first, siboKeys);
        control->setObjectName("sibo-" + key.second);
        siboKeyLayout->addWidget(control);
        connect(control, &QPushButton::clicked, this, [this, key] { send("sibo-key", key.second); });
    }
    for (const auto& entry : {QPair<QString, QString>{tr("Type barcode…"), "sibo-barcode"},
                              QPair<QString, QString>{tr("Scan barcode…"), "scan-barcode"}}) {
        auto* button = new QPushButton(entry.first, siboKeys);
        button->setObjectName(entry.second);
        siboKeyLayout->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, entry] {
            bool accepted = false;
            const auto value = QInputDialog::getText(this, tr("Enter barcode"), tr("Barcode"), QLineEdit::Normal, {}, &accepted);
            if (accepted && !value.isEmpty()) send(entry.second, value);
        });
    }
    netPadPower = new QPushButton(tr("On/Off"), siboKeys);
    netPadPower->setObjectName("netPadPower");
    siboKeyLayout->addWidget(netPadPower);
    connect(netPadPower, &QPushButton::clicked, this, [this] { sendControl(frondControl::Action::NetPadPower); });
    keysGrid->addWidget(siboKeys, 0, 0);
    // Settings the core changes while it runs. Each is kept in the machine settings first.
    sizeLabel = label(tr("Size"), 2, displayGrid);
    sizeSlider = new SizeBox(root);
    sizeSlider->setObjectName("runningSize");
    displayGrid->addWidget(sizeSlider, 2, 1, 1, 2);
    smoothToggle = new QCheckBox(tr("Smooth pixels"), root);
    smoothToggle->setObjectName("runningSmooth");
    displayGrid->addWidget(smoothToggle, 3, 0, 1, 3);
    mipsToggle = new QCheckBox(tr("Show CPU speed"), root);
    mipsToggle->setObjectName("runningShowMips");
    displayGrid->addWidget(mipsToggle, 4, 0, 1, 3);
    keyboardShow = new QCheckBox(tr("Show keyboard"), root);
    keyboardShow->setObjectName("runningShowKeyboard");
    displayGrid->addWidget(keyboardShow, 7, 0, 1, 3);
    screenOnlyToggle = new QCheckBox(tr("Screen only"), root);
    screenOnlyToggle->setObjectName("runningScreenOnly");
    displayGrid->addWidget(screenOnlyToggle, 6, 0, 1, 3);
    jogLabel = label(tr("Jog controls"), 8, displayGrid);
    jogBox = new QComboBox(root);
    jogBox->setObjectName("runningJogControls");
    for (auto jog : {frondSessions::JogControls::hidden, frondSessions::JogControls::screen, frondSessions::JogControls::keyboard})
        jogBox->addItem(frondSessions::jogControlsLabel(jog, false), int(jog));
    displayGrid->addWidget(jogBox, 8, 1, 1, 2);
    jogLandscapeLabel = label(tr("Jog in landscape"), 9, displayGrid);
    jogLandscapeBox = new QComboBox(root);
    jogLandscapeBox->setObjectName("runningJogLandscape");
    for (auto jog : {frondSessions::JogLandscape::hidden, frondSessions::JogLandscape::beside,
                     frondSessions::JogLandscape::under, frondSessions::JogLandscape::over})
        jogLandscapeBox->addItem(frondSessions::jogLandscapeLabel(jog), int(jog));
    displayGrid->addWidget(jogLandscapeBox, 9, 1, 1, 2);
    speedLabel = label(tr("Speed"), 0, speedGrid);
    speedBox = new QComboBox(root);
    speedBox->setObjectName("runningSpeed");
    fillSpeedBox(speedBox, false, "original");
    speedGrid->addWidget(speedBox, 0, 1, 1, 2);
    // The engine is chosen when the machine starts; here it only shows which one is running.
    engineLabel = label(tr("Engine"), 1, speedGrid);
    engineBox = new QComboBox(root);
    engineBox->setObjectName("runningEngine");
    engineBox->addItem(tr("Exact"), false);
    engineBox->addItem(tr("Fast"), true);
    engineBox->setEnabled(false);
    speedGrid->addWidget(engineBox, 1, 1, 1, 2);
    engineNote = new QLabel(tr("Applies at next start"), root);
    engineNote->setObjectName("runningEngineNote");
    engineNote->setEnabled(false);
    speedGrid->addWidget(engineNote, 2, 1, 1, 2);
    psionModelLabel = label(tr("Model"), 0, displayGrid);
    psionModelBox = new QComboBox(root);
    psionModelBox->setObjectName("runningPsionModel");
    psionModelBox->addItem(tr("Revo Plus"), QStringLiteral("revo-plus"));
    psionModelBox->addItem(tr("Diamond Mako"), QStringLiteral("mako"));
    psionModelBox->setToolTip(tr("Applies at next start"));
    displayGrid->addWidget(psionModelBox, 0, 1, 1, 2);
    rumbleToggle = new QCheckBox(tr("Rumble"), root);
    rumbleToggle->setObjectName("runningRumble");
    audioGrid->addWidget(rumbleToggle, 7, 0, 1, 3);
    fastAudioToggle = new QCheckBox(tr("Low-latency audio"), root);
    fastAudioToggle->setObjectName("runningFastAudio");
    fastAudioToggle->setToolTip(tr("Applies at next start"));
    audioGrid->addWidget(fastAudioToggle, 6, 0, 1, 3);
    audioNote = new QLabel(root);
    audioNote->setObjectName("runningAudioNote");
    audioNote->setEnabled(false);
    audioNote->setWordWrap(true);
    audioGrid->addWidget(audioNote, 8, 0, 1, 3);
    audioGrid->addWidget(cliePendingRow(root, "cliePendingAudio"), 9, 0, 1, 3);
    for (auto* w : std::initializer_list<QWidget*>{psionModelBox, rumbleToggle, fastAudioToggle}) runningButtons << w;
    // These only change the machine's settings; the core reads them when it starts.
    auto savedSetting = [this](auto change) {
        auto prefs = runningPreferences;
        change(prefs);
        if (const auto error = frondSessions::writePreferences(sessionPath, prefs); !error.isEmpty()) { liveDisplay({}); return failure(error); }
        runningPreferences = prefs;
    };
    connect(psionModelBox, qOverload<int>(&QComboBox::activated), this, [this, savedSetting] {
        savedSetting([this](auto& prefs) { prefs.mako = psionModelBox->currentData() == "mako"; });
    });
    connect(rumbleToggle, &QCheckBox::clicked, this, [this] {
        liveDisplay("rumble");
        palmHolder->setRumble(frondNotifications::HostNotifications::active(rumbleCue, runningPreferences.rumble, !stopping));
    });
    connect(fastAudioToggle, &QCheckBox::clicked, this, [this, savedSetting](bool on) {
        savedSetting([on](auto& prefs) { prefs.fastAudio = on; });
    });
    batteryLabel = label(tr("Battery"), 0, batteryGrid);
    batteryBox = new QComboBox(root);
    batteryBox->setObjectName("runningBattery");
    batteryBox->addItem(tr("Maximum"), "max");
    batteryBox->addItem(tr("Set level"), "level");
    batteryBox->addItem(tr("Computer battery"), "host");
    batteryGrid->addWidget(batteryBox, 0, 1, 1, 2);
    batteryLevelLabel = label({}, 1, batteryGrid);
    batteryLevel = new QSlider(Qt::Horizontal, root);
    batteryLevel->setObjectName("runningBatteryLevel");
    batteryLevel->setRange(0, 100);
    batteryLevel->setPageStep(10);
    batteryLevel->setTracking(false);
    batteryGrid->addWidget(batteryLevel, 1, 1, 1, 2);
    batteryCharging = new QCheckBox(tr("Charging"), root);
    batteryCharging->setObjectName("runningBatteryCharging");
    batteryGrid->addWidget(batteryCharging, 2, 0, 1, 3);
    h4350BatteryDoor = new QCheckBox(tr("Battery door open"), root);
    h4350BatteryDoor->setObjectName("h4350BatteryDoor");
    batteryGrid->addWidget(h4350BatteryDoor, 3, 0, 1, 3);
    connect(h4350BatteryDoor, &QCheckBox::clicked, this, [this](bool open) {
        if (!sendControl(frondControl::Action::BatteryDoor, open)) refresh();
    });
    connect(batteryBox, qOverload<int>(&QComboBox::activated), this, [this] { batteryChanged(); });
    connect(batteryLevel, &QSlider::valueChanged, this, [this] { batteryChanged(); });
    connect(batteryLevel, &QSlider::sliderMoved, this, [this](int value) { batteryLevelLabel->setText(tr("Level: %1").arg(value)); });
    connect(batteryCharging, &QCheckBox::clicked, this, [this] { batteryChanged(); });
    batteryTimer = new QTimer(this);
    connect(batteryTimer, &QTimer::timeout, this, [this] { batteryTick(); });
    hostWatcher = new QFutureWatcher<frondBattery::HostState>(this);
    connect(hostWatcher, &QFutureWatcher<frondBattery::HostState>::finished, this, [this] {
        hostBattery = hostWatcher->result();
        applyBattery();
    });
    for (auto* w : std::initializer_list<QWidget*>{sizeSlider, smoothToggle, mipsToggle, keyboardShow, screenOnlyToggle, jogBox, jogLandscapeBox, speedBox}) runningButtons << w;
    connect(sizeSlider, &QComboBox::currentIndexChanged, this, [this] { liveDisplay("size"); });
    connect(smoothToggle, &QCheckBox::clicked, this, [this] { liveDisplay("smooth"); });
    connect(mipsToggle, &QCheckBox::clicked, this, [this] { liveDisplay("mips"); });
    connect(keyboardShow, &QCheckBox::clicked, this, [this] { liveDisplay("keyboard"); });
    connect(screenOnlyToggle, &QCheckBox::clicked, this, [this] { liveDisplay("screenOnly"); });
    connect(jogBox, qOverload<int>(&QComboBox::activated), this, [this] { liveDisplay("jog"); });
    connect(jogLandscapeBox, qOverload<int>(&QComboBox::activated), this, [this] { liveDisplay("jogLandscape"); });
    connect(speedBox, qOverload<int>(&QComboBox::activated), this, [this] { liveDisplay("speed"); });
    auto* setControls = new QPushButton(tr("Set controls"), root);
    setControls->setObjectName("setControls");
    controllerGrid->addWidget(setControls, 0, 0, 1, 3);
    connect(setControls, &QPushButton::clicked, this, [this] { showControls(); });
    auto* reset = button(tr("Reset"), "reset");
    resetButton = reset;
    cradleToggle = new QCheckBox(tr("Cradle attached"), root);
    cradleToggle->setObjectName("cradleAttached");
    connectionsLayout->addWidget(cradleToggle, 0, Qt::AlignLeft);
    connect(cradleToggle, &QCheckBox::clicked, this, [this](bool attached) {
        if (!sendControl(frondControl::Action::Cradle, attached)) refresh();
    });
    hotSyncButton = button(tr("HotSync"), "hotsync");
    zaurusLidLabel = new QLabel(tr("Lid"), root);
    zaurusLid = new QComboBox(root);
    zaurusLid->setObjectName("zaurusLid");
    zaurusLid->addItem(tr("Open lid"), "open");
    zaurusLid->addItem(tr("Close lid"), "closed");
    zaurusLid->addItem(tr("Fold to portrait"), "folded");
    zaurusLid->setCurrentIndex(-1);
    zaurusLidLabel->setBuddy(zaurusLid);
    displayGrid->addWidget(zaurusLidLabel, 14, 0);
    displayGrid->addWidget(zaurusLid, 14, 1, 1, 2);
    psionCaseButton = button(tr("Close case"), "psionCase");
    displayGrid->addWidget(psionCaseButton, 15, 0, 1, 3);
    treoLidButton = button(tr("Open lid"), "treoLid");
    displayGrid->addWidget(treoLidButton, 16, 0, 1, 3);
    ritaFlipButton = button(tr("Flip"), "ritaFlip");
    displayGrid->addWidget(ritaFlipButton, 18, 0, 1, 3);
    connect(ritaFlipButton, &QPushButton::clicked, this, [this] {
        sendControl(frondControl::Action::Flip, ritaFlip != "open");
    });
    swivelButton = button(tr("Swivel screen"), "redwoodSwivel");
    displayGrid->addWidget(swivelButton, 17, 0, 1, 3);
    connect(swivelButton, &QPushButton::clicked, this, [this] { send("swivel", "toggle"); });
    connect(treoLidButton, &QPushButton::clicked, this, [this] {
        sendControl(frondControl::Action::Lid, treoLid != "open");
    });
    connect(psionCaseButton, &QPushButton::clicked, this, [this] {
        sendControl(frondControl::Action::Case, psionCase != "open");
    });
    zaurusBatteryDoor = new QCheckBox(tr("Battery door locked"), root);
    zaurusBatteryDoor->setObjectName("zaurusBatteryDoor");
    batteryGrid->addWidget(zaurusBatteryDoor, 3, 0, 1, 3);
    connect(zaurusLid, qOverload<int>(&QComboBox::activated), this, [this](int i) {
        sendControl(frondControl::Action::ZaurusLid, false, zaurusLid->itemData(i).toString());
    });
    connect(zaurusBatteryDoor, &QCheckBox::clicked, this, [this](bool locked) {
        sendControl(frondControl::Action::ZaurusDoor, locked);
    });
    auto maemoSwitch = [this, root, displayGrid](const QString& label, const char* command, int row) {
        auto* box = new QCheckBox(label, root);
        box->setObjectName(command);
        displayGrid->addWidget(box, row, 0, 1, 3);
        connect(box, &QCheckBox::clicked, this, [this, command](bool on) { send(command, on ? "on" : "off"); });
        return box;
    };
    maemoCameraOpen = maemoSwitch(tr("Camera open"), "maemo-camera-open", 18);
    maemoCameraTurn = maemoSwitch(tr("Turn camera"), "maemo-camera-turn", 19);
    maemoKeyboardLock = maemoSwitch(tr("Keyboard lock"), "maemo-keyboard-lock", 20);
    displayGrid->addWidget(cliePendingRow(root, "nokiaPendingDisplay"), 21, 0, 1, 3);
    const auto sensor = [&](const QString& title, const char* command, int row) {
        auto* action = button(title + "…", command);
        displayGrid->addWidget(action, row, 0, 1, 3);
        connect(action, &QPushButton::clicked, this, [this, command, title] {
            const auto type = currentDevice();
            QString value;
            if (QString(command) == "maemo-proximity") {
                QMessageBox choice(QMessageBox::NoIcon, title, title, QMessageBox::Cancel, this);
                auto* nearButton = choice.addButton(tr("Near"), QMessageBox::ActionRole);
                auto* farButton = choice.addButton(tr("Far"), QMessageBox::ActionRole);
                choice.setDefaultButton(QMessageBox::Cancel);
                choice.exec();
                if (choice.clickedButton() == nearButton) value = "near";
                else if (choice.clickedButton() == farButton) value = "far";
                else return;
            } else {
                bool ok = false;
                value = QInputDialog::getText(this, title, title, QLineEdit::Normal, {}, &ok);
                if (!ok) return;
                if (QString(command) == "maemo-temperature") {
                    value = QString::fromStdString(frondSensors::temperatureArgument(value.toStdString()));
                    if (value.isEmpty()) {
                        failure(tr("Enter a temperature from −55 to 125 °C."));
                        return;
                    }
                }
            }
            if (currentDevice() == type) send(command, value);
        });
        return action;
    };
    maemoTemperature = sensor(tr("Temperature (°C)"), "maemo-temperature", 22);
    maemoLight = sensor(tr("Light (broadband and infrared counts)"), "maemo-light", 23);
    maemoAcceleration = sensor(tr("Acceleration (X Y Z in milli-g)"), "maemo-acceleration", 24);
    maemoProximity = sensor(tr("Proximity"), "maemo-proximity", 25);
    maemoFm = button(tr("FM station audio…"), "maemoFm");
    maemoFmOff = button(tr("Disconnect FM station"), "maemoFmOff");
    maemoGpsHeading = new QLabel(tr("Serial GPS"), root);
    maemoGps = button(tr("Manual position…"), "maemoGps");
    maemoGpsHost = button(tr("Host location"), "maemoGpsHost");
    maemoGpsOff = button(tr("Off"), "maemoGpsOff");
    maemoLiveFm = new QLabel(tr("Live FM receiver"), root);
    maemoUsbHighSpeed = new QLabel(tr("High-speed USB cable"), root);
    maemoGpsInternal = new QLabel(tr("Internal GPS receiver"), root);
    n900Cellular = new QLabel(tr("Cellular calls and SMS"), root);
    n900DspVideo = new QLabel(tr("DSP video"), root);
    n900TvOut = new QLabel(tr("TV-out"), root);
    n900Cellular->setToolTip(tr("Maemo runs without a SIM."));
    maemoLiveFm->setToolTip(tr("Choose a WAV as the FM station source."));
    maemoUsbHighSpeed->setToolTip(tr("The virtual USB cable runs at full speed."));
    maemoGpsInternal->setToolTip(tr("Use Serial GPS for virtual fixes."));
    for (auto* row : {maemoLiveFm, maemoUsbHighSpeed, maemoGpsInternal, n900Cellular, n900DspVideo, n900TvOut}) row->setEnabled(false);
    for (QWidget* row : std::initializer_list<QWidget*>{
            maemoFm, maemoFmOff, maemoLiveFm, maemoUsbHighSpeed, maemoGpsInternal, maemoGpsHeading,
            maemoGpsHost, maemoGps, maemoGpsOff, n900Cellular, n900DspVideo, n900TvOut})
        connectionsLayout->addWidget(row, 0, Qt::AlignLeft);
    connect(maemoFm, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const auto frequency = QInputDialog::getDouble(this, tr("FM station audio"), tr("Frequency (MHz)"),
                                                       98.8, 87.5, 108.0, 1, &ok);
        if (!ok) return;
        const auto path = QFileDialog::getOpenFileName(this, tr("FM station audio"), {}, tr("WAV audio (*.wav)"));
        if (!path.isEmpty()) send("maemo-fm", QString::number(qRound(frequency * 1000000)) + " " + path);
    });
    connect(maemoFmOff, &QPushButton::clicked, this, [this] { send("maemo-fm", "off"); });
    auto* maemoGpsd = new GpsdPosition(this);
    auto* maemoGpsTimer = new QTimer(this);
    maemoGpsTimer->setInterval(1000);
    connect(maemoGpsTimer, &QTimer::timeout, this, [this, maemoGpsd] {
        maemoGpsd->poll();
        client.requestBackground(locationCommand(frondLocation::Receiver::Serial), maemoGpsd->argument());
    });
    connect(&client, &DesktopClient::finished, this, [maemoGpsTimer, maemoGpsd] {
        maemoGpsTimer->stop();
        maemoGpsd->stop();
    });
    connect(maemoGps, &QPushButton::clicked, this, [this, maemoGpsTimer, maemoGpsd] {
        bool accepted = false;
        const auto position = QInputDialog::getText(this, tr("Serial GPS"), tr("Latitude, longitude"),
                                                   QLineEdit::Normal, {}, &accepted);
        if (!accepted) return;
        auto coordinates = position.split(',');
        for (auto& coordinate : coordinates) coordinate = coordinate.trimmed();
        const auto argument = manualFix(coordinates);
        if (argument.isEmpty()) return failure(tr("Enter latitude, longitude as decimal degrees."));
        if (send(locationCommand(frondLocation::Receiver::Serial), argument)) {
            maemoGpsTimer->stop();
            maemoGpsd->stop();
        }
    });
    connect(maemoGpsHost, &QPushButton::clicked, this, [this, maemoGpsTimer] {
        if (send(locationCommand(frondLocation::Receiver::Serial), "host")) maemoGpsTimer->start();
    });
    connect(maemoGpsOff, &QPushButton::clicked, this, [this, maemoGpsTimer, maemoGpsd] {
        if (send(locationCommand(frondLocation::Receiver::Serial), "off")) {
            maemoGpsTimer->stop();
            maemoGpsd->stop();
        }
    });
    addLocation(root, grid);
    displayLayout->addStretch();
    connectionsLayout->addWidget(hotSyncButton, 0, Qt::AlignLeft);
    auto* pair = new QPushButton(tr("Pair with another Frond…"), root);
    pair->setObjectName("pairWith");
    connectionsLayout->addWidget(pair, 0, Qt::AlignLeft);
    messagesButton = new QPushButton(tr("Messages"), root);
    messagesButton->setObjectName("sessionMessages");
    connectionsLayout->addWidget(messagesButton, 0, Qt::AlignLeft);
    connect(messagesButton, &QPushButton::clicked, this, [this] { showMessages(runningMessagingId); });
    connectionsLayout->addStretch();
    // The side panels have a fixed width: lists shrink to it and readouts wrap instead of running off the right.
    // The USB port list keeps its own sizing, so "Wi-Fi adapter" isn't cut off.
    for (auto* box : panels->findChildren<QComboBox*>()) {
        if (box->objectName() == "usbPortChoice") continue;
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(6);
    }
    for (auto* readout : {microphoneState, serialState, usbState, irdaState, danaPending}) readout->setWordWrap(true);
    connect(pair, &QPushButton::clicked, this, &MainWindow::showConnections);
    connect(hotSyncButton, &QPushButton::clicked, this, [this] { sendControl(frondControl::Action::HotSync); });
    connect(reset, &QPushButton::clicked, this, [this] {
        if (confirmVerb(this, tr("Reset"), tr("Reset the %1 now?").arg(deviceLabel()), tr("Reset"))) sendControl(frondControl::Action::Reset);
    });
    connect(soundToggle, &QCheckBox::clicked, this, [this](bool enabled) {
        if (!frondFirmware::capabilities(runningDevice).sound) return;
        auto prefs = runningPreferences;
        prefs.audio = enabled;
        const auto error = frondSessions::writePreferences(sessionPath, prefs);
        if (!error.isEmpty()) {
            soundToggle->setChecked(runningPreferences.audio);
            return failure(error);
        }
        runningPreferences = prefs;
        send(frondAudio::HostAudio::playback(enabled));
    });

    auto* saveButton = button(tr("Save"), "save");
    auto* copyButton = button(tr("Save a copy…"), "saveCopy");
    auto* logButton = button(tr("Emulator log…"), "emulatorLog", true);
    auto* hardReset = button(tr("Hard reset"), "hardReset");
    this->saveButton = saveButton; saveCopyButton = copyButton; this->logButton = logButton; hardResetButton = hardReset;
        connect(saveButton, &QPushButton::clicked, this, [this] { save(); });
    connect(hardReset, &QPushButton::clicked, this, [this] {
        const bool cleanBoot = frondFirmware::isIpaq210(currentDevice());
        const bool maemo = frondFirmware::isMaemo(currentDevice());
        const auto message = maemo ? tr("Restart the tablet from power off? Files and settings are kept.")
                             : (deviceTypeIsCorgi5(int(currentDevice())) || deviceTypeIsPoodle5(int(currentDevice())))
                                 ? tr("Reset the internal flash to factory settings? SD and CF cards are kept.")
                             : frondFirmware::folds(currentDevice()) ? tr("Restore the factory C: drive? The MMC is kept.")
                             : cleanBoot ? tr("Start a clean boot? Windows Mobile may erase installed programs and files.")
                             : frondFirmware::isH4350(currentDevice())
                                 ? tr("Clear programs, settings and files in RAM? iPAQ File Store and the SD card are kept.")
                             : frondFirmware::isRx5915(currentDevice())
                                 ? tr("Erase programs, settings and files? iPAQ File Store and the SD card are kept.")
                             : frondFirmware::isTosa(currentDevice())
                                 ? tr("Erase the files and settings in Internal Flash?")
                             : frondFirmware::isA300(currentDevice())
                                 ? tr("Clear internal memory? SD and CF cards are kept.")
                                 : tr("Erase everything on the %1?").arg(deviceLabel());
        QMessageBox box(QMessageBox::Warning, tr("Hard reset"), message, QMessageBox::NoButton, this);
        auto* erase = box.addButton(maemo ? tr("Restart") : cleanBoot ? tr("Clean boot") : tr("Erase"), QMessageBox::DestructiveRole);
        auto* saveFirst = box.addButton(tr("Save first"), QMessageBox::AcceptRole);
        box.setDefaultButton(box.addButton(QMessageBox::Cancel));
        box.exec();
        if (box.clickedButton() == erase) sendControl(frondControl::Action::HardReset);
        else if (box.clickedButton() == saveFirst) {
            // Erases once the working copy saves; a failed save leaves the Palm as it is.
            save();
            hardResetAfterSave = !savingPath.isEmpty();
        }
    });
    connect(copyButton, &QPushButton::clicked, this, [this] { save(true); });
    auto* logDialog = new QDialog(this);
    logDialog->setWindowTitle(tr("Emulator log")); logDialog->resize(700, 400);
    auto* logLayout = new QVBoxLayout(logDialog);
    log = new QPlainTextEdit(logDialog); log->setObjectName("logText"); log->setReadOnly(true); log->setMaximumBlockCount(1000);
    logLayout->addWidget(log);
    auto* logButtons = new QDialogButtonBox(QDialogButtonBox::Close, logDialog);
    auto* logCopy = logButtons->addButton(tr("Copy all"), QDialogButtonBox::ActionRole);
    logCopy->setObjectName("logCopy");
    connect(logCopy, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(log->toPlainText()); });
    connect(logButtons, &QDialogButtonBox::rejected, logDialog, &QDialog::close);
    logLayout->addWidget(logButtons);
    connect(logButton, &QPushButton::clicked, logDialog, &QWidget::show);
    // This Frond and connections: the hub listens for the core first, then the core is pointed at it.
    auto bluetoothChanged = [this] {
        if (!client.running()) { refresh(); return; }
        if (!bluetoothViaHub()) {
            const auto argument = bluetoothArgument();
            if (argument == bluetoothCore) { attachBluetooth(); return; }
            if (client.available() && send("bluetooth-mode", argument)) bluetoothSent = argument;
            return;
        }
        attachBluetooth();
        if (bluetoothCore == bluetoothArgument()) {
            bluetoothCoreChoice = bluetoothChoice();
            if (bluetoothCoreChoice != "gps") {
                runningPreferences.bluetooth = bluetoothCoreChoice;
                savePeripherals();
            }
        } else applyBluetoothLink();
        refresh();
    };
    connect(bluetooth, qOverload<int>(&QComboBox::activated), this, [this, bluetoothChanged] {
        if (bluetooth->currentData() == "gps") {
            // The dialog runs its own event loop, so the old choice stays in place until a file is picked.
            const QSignalBlocker blocked(bluetooth);
            const auto mode = bluetoothCoreChoice.startsWith("socket:") ? QStringLiteral("socket") : bluetoothCoreChoice;
            bluetooth->setCurrentIndex(std::max(0, bluetooth->findData(mode)));
            const auto file = QFileDialog::getOpenFileName(this, tr("Choose GPS replay"), {},
                                                          tr("NMEA replay (*.nmea *.txt *.log);;All files (*)"));
            if (!file.isEmpty() && client.running()) {
                bluetoothGpsReplay = file;
                ++bluetoothGpsRun;
                bluetooth->setCurrentIndex(bluetooth->findData("gps"));
            }
        }
        bluetoothChanged();
    });
    connect(bluetoothSocket, &QLineEdit::editingFinished, this, [this, bluetoothChanged] {
        if (bluetooth->currentData() == "socket") bluetoothChanged();
    });

    stopButton = new QPushButton(tr("Save and stop"), root);
    stopButton->setObjectName("stop");
    forceButton = new QPushButton(tr("Force stop…"), root);
    forceButton->setObjectName("forceStop");
    forceButton->hide();
    setCentralWidget(outer);
    setAcceptDrops(true);
    connect(panels, &PanelHost::aboutToChange, this, [this](int page) {
        if (embedded && page >= 0 && !panelWasOpen && !isMaximized() && !isFullScreen()) baseWidth = width();
    });
    connect(panels, &PanelHost::changed, this, &MainWindow::panelChanged);
    // The same keys the Palm window sends back as shortcut events; Quit is the File menu's.
    for (const auto& key : runningRules::shortcutKeys()) {
        if (key.what == runningRules::Shortcut::Quit) continue;
        auto* shortcut = new QShortcut(QKeySequence(QString::fromLatin1(key.keys)), this);
        connect(shortcut, &QShortcut::activated, this, [this, what = key.what] { runShortcut(what); });
    }
    connect(&client, &DesktopClient::pointerPressed, this, [this](quint32 time) {
        if (!QApplication::activePopupWidget() && !QApplication::activeModalWidget()) palmHolder->focusPalm(time);
    });
    connect(&client, &DesktopClient::shortcut, this, [this](const QString& name) {
        // A dialog in front owns the keys.
        if (const auto what = runningRules::shortcutFor(name); what && !QApplication::activeModalWidget()) runShortcut(*what);
    });
    connect(&client, &DesktopClient::treoLidState, this, &MainWindow::showTreoLid);
    connect(&client, &DesktopClient::ritaFlipState, this, &MainWindow::showRitaFlip);
    connect(&client, &DesktopClient::newtonCardState, this, &MainWindow::showNewtonCards);
    connect(&client, &DesktopClient::sliderState, this, [this](bool open) {
        if (!frondFirmware::hasSlider(currentDevice()) || runningPreferences.showKeyboard == open) return;
        const auto before = runningPreferences;
        runningPreferences.showKeyboard = open;
        keyboardShow->setChecked(open);
        followLayout(resolvedScale, before);
        if (const auto error = frondSessions::writePreferences(sessionPath, runningPreferences); !error.isEmpty()) failure(error);
    });
    connect(stopButton, &QPushButton::clicked, this, [this] { stop(false); });
    connect(forceButton, &QPushButton::clicked, this, [this] {
        if (QMessageBox::warning(this, tr("Force stop"), tr("Stop without saving? Changes since the last save will be lost."),
                                 QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Discard) {
            allowClose = closeAfterStop; client.forceStop();
        }
    });
    runningBar = new RunningBar(this);
    addToolBar(Qt::TopToolBarArea, runningBar);
    runningBar->installEventFilter(this);
    connect(runningBar, &RunningBar::chosen, this, &MainWindow::barChosen);
    connect(runningBar->menu(), &QMenu::aboutToShow, this, [this] { pollGamepad(); pollPhone(); });
    connect(runningBar, &RunningBar::pressed, this, &MainWindow::barPressed);
    connect(runningBar, &RunningBar::recordHeld, this, [this](bool down) { voiceWanted = down; sendVoiceKey(); });
    connect(runningBar, &RunningBar::wifiSecurityChosen, this, [this](const QString& mode) {
        if (!frondFirmware::wifiSecurityModes(runningDevice).contains(mode)) return;
        if (!send("wifi-security", mode)) notify(tr("Wait a moment and try again."));
    });
    connect(runningBar, &RunningBar::networkChosen, this, [this](const QString& mode) {
        if (const auto index = network->findData(mode); index >= 0 && network->isEnabled()) { network->setCurrentIndex(index); emit network->activated(index); }
    });
    auto* file = menuBar()->addMenu(tr("&File"));
    importAction = file->addAction(tr("&Import machine…"), this, &MainWindow::importSessionDialog);
    importAction->setShortcut(QKeySequence::Open);
    backupAction = file->addAction(tr("Back up machines…"), this, [this] { machineBackup(false); });
    restoreAction = file->addAction(tr("Restore machines…"), this, [this] { machineBackup(true); });
    backupAction->setObjectName("backupMachines");
    restoreAction->setObjectName("restoreMachines");
    file->addAction(tr("Export settings…"), this, &MainWindow::exportSettings)->setObjectName("exportSettingsAction");
    file->addAction(tr("Import settings…"), this, &MainWindow::importSettingsDialog)->setObjectName("importSettingsAction");
    file->addAction(tr("C&ards…"), this, [this] { showCards(); })->setObjectName("cardsAction");
    file->addAction(tr("&Paired Fronds…"), this, &MainWindow::showConnections)->setObjectName("connectionsAction");
    file->addAction(tr("Messaging Centre…"), this, [this] { showMessages(); })->setObjectName("messagingCentreAction");
    file->addAction(tr("Sync Manager…"), this, &MainWindow::showSyncManager)->setObjectName("syncManagerAction");
    file->addAction(tr("&Firmware…"), this, [this] { showFirmware(); });
    file->addAction(tr("S&tored firmware…"), this, [this] { showStoredFirmware(this, firmwareRoot(), sessionFolder()); })->setObjectName("storedFirmware");
    file->addAction(tr("&Settings…"), this, [this] {
        settingsDialog->palmClipboard->setEnabled(!client.running() || !frondFirmware::runs68k(runningDevice));
        settingsDialog->txClipboard->setEnabled(!client.running() || int(runningDevice) != deviceTypeTX);
        settingsDialog->h4350Clipboard->setEnabled(!client.running() || int(runningDevice) != deviceTypeH4350);
        settingsDialog->aximX51vClipboard->setEnabled(!client.running() || int(runningDevice) != deviceTypeAximX51v);
        settingsDialog->ipaq210Clipboard->setEnabled(!client.running() || int(runningDevice) != deviceTypeIpaq210);
        settingsDialog->exec();
    });
    file->addSeparator();
    file->addAction(tr("&Quit"), QKeySequence::Quit, this, &QWidget::close);
    auto* help = menuBar()->addMenu(tr("&Help"));
    helpMenu = help;
    help->addAction(tr("Hardware &keyboard…"), this, [this] {
        showScrollableText(this, tr("Hardware keyboard"),
            tr("With the device window focused and the infrared keyboard detached:\n\n"
               "Arrow keys: five-way navigation\n"
               "Enter: centre select\n"
               "F1: Home\n"
               "F2: Calendar\n"
               "F3: Contacts\n"
               "F4: Web\n"
               "Escape: Power, on devices with a power key in the button bar, except the de-NVFS E2\n"
               "On the Tungsten E2 and E3, F1 to F4 are Calendar, Contacts, Tasks and Note Pad.\n"
               "On the Zire 72, F1 to F4 are Calendar, Contacts, Music and Camera, and F5 is the side voice button.\n"
               "On the Tungsten C, the host keyboard types, Alt is the blue key, Alt+Shift is Find, F1 to F4 are Date Book, Contacts, VersaMail and Web, F6 is Home, the Menu key is Menu, and the number pad's Enter is centre select.\n"
               "On the Tungsten T3, F1 to F4 are Calendar, Contacts, Tasks and Note Pad, and F5 is the voice button.\n"
               "On the Tungsten T5, F1 to F4 are Home, Calendar, Contacts and Files.\n"
               "On the LifeDrive, F1 to F4 are Home, Media, Files and Favorites, F5 is the voice button and F6 rotates the screen.\n"
               "On the Zire 31, F1 and F2 are Calendar and Contacts.\n"
               "On the Palm Z22, F1 and F2 are Calendar and Contacts.\n"
               "On the Pilots, F1 to F4 are Date Book, Address, To Do and Memo Pad, and the up and down arrows scroll.\n"
               "On the Sony CLIÉ TG50, F1 to F4 are Date Book, Address, To Do and Memo Pad, F5 is the voice button, F6 is Home, and left and right Alt are Blue and Red.\n"
               "On the Sony CLIÉ T415, F1 to F4 are Date Book, Address, To Do and Memo Pad, Page Up and Page Down turn the Jog Dial, End presses it, and Home is the Jog Dial's Back.\n"
               "On the Sony CLIÉ TJ25, TJ27, TJ35 and TJ37, F1 to F4 are Date Book, Address, To Do and Memo Pad, the left and right arrows are the arrow keys, Page Up and Page Down turn the Jog Dial, and End presses it.\n"
               "On the Sony CLIÉ NX60, NX70V, NX73V, NX80V and NZ90, F1 to F4 are Date Book, Address, To Do and Memo Pad, F5 is the voice button, left and right Alt are Fn and Alt (the blue and red keys on the NX73V and NX80V), Page Up and Page Down turn the Jog Dial, End presses it, and Home is Back.\n"
               "On the CLIÉ UX50, UX40, TH55 and VZ90, Page Up and Page Down turn the jog, End presses it, and Home is Back. The UX50 and UX40 take typing from the host keyboard.\n"
               "On the Tapwave Zodiac, the arrow keys push the stick, Enter and F10 press its centre, F1 to F4 are the Action buttons (bottom, right, left, top), F6 is Home, F7 is Function, and F8 and F9 are the left and right triggers.\n"
               "On the HP iPAQ rx1950 and rx5915, F5 is the record button.\n"
               "On the Nokia 770, Escape is Back, F4 is Menu, F5 is Home, F6 is Full screen, F7 and F8 are Zoom, and F10 is Power.\n"
               "On the Psions, the host keyboard is the device's keyboard, by key position: Alt is Fn, F1 and the Menu key are Menu, Escape is Esc, and Backspace and Delete are Delete.\n"
               "On the Series 5 and Series 5mx family, Insert, Home and Page Up are Record, Play and Stop.\n"
               "On the Geofox One, the number pad is the device's number pad.\n"
               "\n"
               "Shortcuts, in the device window and in this one:\n"
               "Ctrl+S: Save. Ctrl+Shift+S: Save a copy. Ctrl+W: Save and stop. Ctrl+I: Install.\n"
               "Ctrl+1 to Ctrl+4: Applications, Storage, Settings and Connections panels.\n"
               "Ctrl+M: Sound on or off. Ctrl+B: Hide or show the bar. Ctrl+L: Emulator log. Ctrl+R: Reset.\n"
               "F12: Screenshot. Ctrl+Q: Quit.\n"
               "With the infrared keyboard attached, the Ctrl keys go to the device and only F12 is a shortcut.\n\n"
               "Palm OS button assignments may change what the application buttons do."));
    });
    help->addAction(tr("&About Frond"), this, [this] {
        QMessageBox box(QMessageBox::NoIcon, tr("About Frond"),
            tr("<p><b>Frond %1</b><br>An emulator for classic handhelds.</p>"
               "<p>Copyright Frond, CloudpilotEmu and uARM authors.<br>"
               "GPL-3.0-or-later, with no warranty.</p>"
               "<p><a href=\"https://github.com/roge-rm/frond\">github.com/roge-rm/frond</a></p>")
                .arg(QStringLiteral(FROND_VERSION)), QMessageBox::Close, this);
        box.setTextFormat(Qt::RichText);
        box.setTextInteractionFlags(Qt::TextBrowserInteraction);
        auto* licences = box.addButton(tr("Licences"), QMessageBox::ActionRole);
        // Any button closes the box, so the licences open from here and the box comes back.
        do box.exec(); while (box.clickedButton() == licences && (showLicences(this), true));
    });
    help->addSeparator();
    auto* bench = help->addMenu(tr("Frond&Bench"));
    bench->menuAction()->setObjectName("frondBenchMenu");
    installBenchAction = bench->addAction(tr("&Install on this device"), this, &MainWindow::installFrondBench);
    installBenchAction->setObjectName("installFrondBenchAction");
    saveBenchAction = bench->addAction(tr("&Save FrondBench.prc…"), this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, tr("Save FrondBench.prc"), QDir::home().filePath("FrondBench.prc"), tr("Palm applications (*.prc)"));
        if (!path.isEmpty() && !saveFrondBench(path)) failure(tr("Couldn't save the file."));
    });
    saveBenchAction->setObjectName("saveFrondBenchAction");
    connect(&client, &DesktopClient::diagnostic, this, [this](const QString& text) {
        log->moveCursor(QTextCursor::End); log->insertPlainText(text);
    });
    connect(&client, &DesktopClient::error, this, [this](const QString& message) {
        zaurusPcLink->machineStopped();
        clearNokiaLinkJob();
        installQueue.clear(); installTotal = 0; installFailed.clear(); installHint = 0;
        // The end of the emulator log, since the log button goes away when the core stops.
        auto lines = log->toPlainText().split('\n');
        while (!lines.isEmpty() && lines.last().trimmed().isEmpty()) lines.removeLast();
        const auto details = lines.mid(qMax(0, int(lines.size()) - 40)).join('\n');
        auto refused = runningRules::machineStopText(details);
        if (refused.isEmpty()) refused = frondSessions::refusal(details);
        if (refused.isEmpty()) refused = frondSessions::romRefusal(details);
        failure(refused.isEmpty() ? message : refused, details);
    });
    connect(&client, &DesktopClient::stalled, this, [this] {
        if (zaurusPcLink->isVisible()) zaurusPcLink->reject();
        forceButton->show(); runningBar->setForceStop(true); notify(tr("The emulator is not responding. Waiting for it to finish…"), 0);
    });
    connect(&client, &DesktopClient::started, this, [this] {
        firmwareLaunchLock.reset();
        microphoneArmed = false; microphoneState->clear();
        springboardCameraFitted = false;
        fillCamera(); showCamera("pattern");
        busy = false; hardResetAfterSave = false;
        frondSessions::touchWork(sessionPath);
        notify(tr("Running. Machines save automatically on close.")); refresh();
        if (stopping) save();
        else send("device-state");
    });
    connect(&client, &DesktopClient::finished, this, [this] {
        rumbleCue = false;
        palmHolder->setRumble(false);
        firmwareLaunchLock.reset();
        phonePowered.reset(); phoneSimIn.reset(); phonePowerTarget.reset(); ++phoneOperation;
        gdbRelay.stop();
        zaurusPcLink->machineStopped();
        clearNokiaLinkJob();
        zaurusRemoteRelease->stop();
        zaurusRemoteKey.clear();
        if (syncWindow && frondFirmware::isNokiaGeos(runningDevice)) syncWindow->hide();
        syncMachineId.clear(); syncMachineError.clear(); syncRunning = false; voiceWanted = voiceSent = false;
        askPartnership(false);
        askMatch({});
        if (exchangeDialog) exchangeDialog->reject();
        else endExchange();
        if (cardProgress) { cardProgress->hide(); cardProgress->deleteLater(); cardProgress = nullptr; }
        irSyncWorks = true; irSyncStartupPending = false;
        holdKnown = holdOn = irdaQueued = serialQueued = false; gamepadState.clear(); cradleSetting.clear(); cradleStartupPending = false;
        springboardCameraFitted = false; showCamera("pattern");
        mipsTimer->stop();
        batteryTimer->stop();
        palmHolder->release(); embedded = embedWanted = embedTried = panelWasOpen = fitOffPending = showPending = false;
        applicationListing.clear(); stagedApp.reset(); ++deleteGeneration;
        appsStale = false; deleteApp = {}; knownDatabases.clear(); appsPanel->setDatabases({});
        magicCapInstalled->clear();
        magicCapCardApps->clear();
        magicCapPackage = magicCapPackageAsked = false;
        if (internalFiles) internalFiles->close();
        internalJob = {}; internalListWanted = false;
        microphoneArmed = false; microphoneState->clear();
        installQueue.clear(); installTotal = 0; installFailed.clear(); installHint = 0;
        busy = false; stopping = false; hardResetAfterSave = false; cardPresent = cardInserted = false;
        zaurusCfKnown = zaurusCfPresent = zaurusCfInserted = zaurusCfProtectKnown = false;
        tosaJacketState.clear();
        tosaJacketCfState.clear();
        zaurusInstallSlot.clear();
        zaurusSdFamilyState.clear();
        casioCameraState.clear();
        casioModemState.clear();
        zaurusCfNetwork.clear();
        zaurusCfNetworkStatus.clear();
        siboSsd.clear();
        siboFactorySpell = false;
        hpCfSocketState.clear();
        hpPcCardState.clear();
        waveLanState.clear();
        netPadGsmState.clear();
        cfModemState.clear();
        cfModemStartup = false;
        psionPcModemState.clear();
        netBookEthernetState.clear();
        geofoxModemState.clear();
        zaurusUsbDriveKnown = zaurusUsbDriveAttached = zaurusUsbDriveStartup = false;
        ipaqUsbHostState.clear();
        for (auto* box : {maemoCameraOpen, maemoCameraTurn, maemoKeyboardLock}) {
            box->setProperty("maemoStateKnown", false);
            box->setChecked(false);
        }
        zaurusSdFamily->setCurrentIndex(-1);
        card2Present = card2Inserted = sd2Known = secondStartPending = firstStartPending = false; cardSlot = 0; startCards.clear(); runningDevice = frondFirmware::Device::tx;
        copyLock.reset(); savingPath.clear();
        frondSessions::removeStaging(copyStaging); copyStaging.clear(); pendingCopy.clear();
        // A linked card goes back to the drawer once the final save is in, under the session lock.
        if (finalSaved && sessionLock)
            if (const auto error = frondCards::releaseAtClose(sessionFolder(), frondSessions::machineDirOf(sessionPath)); !error.isEmpty())
                log->appendPlainText(error);
        finalSaved = false; linkedWatcher.reset(); linkedWatcherId.clear(); linkedHolder.clear(); cardMove = {};
    linked2Watcher.reset(); linked2WatcherId.clear(); cardSlot = 0; secondStartPending = false;
        palmWifiInserted = false;
        sdKnown = protectionKnown = protection2Known = protectionStartPending = protection2StartPending = false; showSerial({}); link.setSticky("serial", {}); serialLinkText.clear(); loadSerialSettings(); showUsb({}); loadUsbSettings(); showIrda({}); link.setSticky("ir", {}); irdaLinkText.clear(); loadIrdaSettings(); showBluetooth({}); link.setSticky("bt", {}); bluetoothAttach = {}; bluetoothListening = false; bluetoothLinkText.clear(); bluetoothCore = bluetoothCoreChoice = "off"; bluetoothSent.clear(); loadBluetoothSettings(); sessionLock.reset(); forceButton->hide(); runningBar->setForceStop(false); refreshSessions();
        refresh();
        // The machine's card is free for Files and the rest once its lock is gone.
        if (cardsWindow) cardsWindow->refresh();
        if (closeAfterStop) { allowClose = true; close(); }
        else notify(tr("Stopped."));
    });
    connect(&client, &DesktopClient::closeRequested, this, [this] { stop(false); });
    connect(&client, &DesktopClient::microphoneState, this, [this](const QString& state) {
        microphoneArmed = state == "on";
        microphoneState->setText(state.startsWith("off ") ? state.mid(4) : QString());
        refresh();
    });
    connect(&client, &DesktopClient::cameraState, this, [this](const QString& state) {
        if (deviceTypeIsLego5(int(currentDevice())) || deviceTypeIsVzVisor5(int(currentDevice())))
            springboardCameraFitted = state != "unavailable";
        showCamera(state);
        refresh();
    });
    connect(&client, &DesktopClient::serialState, this, [this](const QString& state) { showSerial(state); });
    connect(&client, &DesktopClient::usbState, this, [this](const QString& state) { showUsb(state); });
    connect(&client, &DesktopClient::syncMatch, this, &MainWindow::askMatch);
    connect(&client, &DesktopClient::syncState, this, &MainWindow::showSyncStatus);
    connect(&client, &DesktopClient::bluetoothState, this, &MainWindow::showBluetooth);
    connect(&client, &DesktopClient::controllerState, this, [this](bool connected) {
        controllerConnected = connected;
        applyTouchControls();
    });
    connect(&client, &DesktopClient::rumbleState, this, [this](bool on) {
        rumbleCue = on;
        palmHolder->setRumble(frondNotifications::HostNotifications::active(on, runningPreferences.rumble, !stopping));
    });
    connect(&client,&DesktopClient::infraredState,this,[this](const QString& state){showIrda(state);});
    // A Bluetooth switch waiting for the core to be free goes once the current request is done.
    connect(&client, &DesktopClient::result, this, [this] { QTimer::singleShot(0, this, [this] {
        applyBluetoothLink();
        if (irdaQueued && client.running() && !stopping && client.available()) { irdaQueued = false; send("irda-mode", irdaArgument()); }
        if (serialQueued && client.running() && !stopping && client.available()) { serialQueued = false; send("serial-mode", serialArgument()); }
        if (!controllerMapUnsent.isEmpty() && client.running() && !stopping && client.available() &&
            send("controller-map", controllerMapUnsent)) controllerMapUnsent.clear();
        sendButtons();
        askMagicCapPackage();
        sendAppActive();
    }); });
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        appActiveUnsent = state == Qt::ApplicationActive ? "on" : "off";
        sendAppActive();
    });
    connect(&link, &LinkClient::message, this, [this](const QJsonObject& m) {
        const auto type = m.value("type").toString();
        if (type == "ir") showIrdaLink(m);
        else if (type == "serial") showSerialLink(m);
        else if (type == "bt") showBluetoothLink(m);
        else if (type == "state") refreshIrdaChoices();
    });
    storeWatcher = new QFileSystemWatcher(this);
    if (QDir().mkpath(frondLink::storeFolder())) storeWatcher->addPath(frondLink::storeFolder());
    connect(storeWatcher, &QFileSystemWatcher::directoryChanged, this, [this] { refreshIrdaChoices(); });
    connect(&client, &DesktopClient::cardState, this, [this](const QString& state) {
        if (state != "inserted") return;
        sdKnown = cardPresent = cardInserted = true;
        refresh();
    });
    connect(&client, &DesktopClient::sdProgress, this, [this](qint64 done, qint64 total) {
        if (cardProgress && total > 0) cardProgress->setValue(int(done * 1000 / total));
    });
    connect(&client, &DesktopClient::jobProgress, this, [this](const QString& text) {
        if (cardProgress) cardProgress->setLabelText(text + QStringLiteral("…"));
    });
    connect(&client, &DesktopClient::jobQuestion, this, &MainWindow::askJobQuestion);
    connect(&client, &DesktopClient::result, this, [this](QString command, bool ok, QString code, QString message) {
        if (client.property("danaCardRequest").toString()==command) return;
        if (command == "save" && autosaving) {
            autosaving = false;
            if (!ok) {
                autosaveTimer->stop();
                message = tr("Autosave stopped for this session. %1").arg(message);
            }
        }
        // While stopping, a result that leaves the request slot free goes on to the save, whichever branch takes it.
        // The save and quit results lead the stop on themselves, as do a Files exchange and a card move.
        const auto saveWhenFree = qScopeGuard([this, command] {
            if (stopping && command != "save" && command != "quit" && client.running() && client.available() &&
                exchangeStage == ExchangeStage::None && cardMove.stage == CardMove::None)
                save();
        });
        const bool contacts = command.startsWith("geos-pccom-contacts");
        if (contacts || command.startsWith("geos-pccom-backup") || command.startsWith("geos-pccom-restore")) {
            const bool started = command == "geos-pccom-backup" || command == "geos-pccom-restore" || command == "geos-pccom-contacts";
            if (started) {
                if (ok && code == "pending") {
                    nokiaLinkJob = command;
                    if (syncWindow) syncWindow->setPcLinkBusy(true);
                }
                busy = false;
                refresh();
            } else if (ok && code == "pending") {
                return;
            }
            if (ok && code == "pending") {
                if (stopping) return;
                nokiaLinkProgress = new QProgressDialog(message, tr("Cancel"), 0, 0, this);
                nokiaLinkProgress->setWindowTitle(tr("Nokia PC Link"));
                nokiaLinkProgress->setWindowModality(Qt::NonModal);
                nokiaLinkProgress->setMinimumDuration(0);
                nokiaLinkCancelling = false;
                connect(nokiaLinkProgress, &QProgressDialog::canceled, this, [this] {
                    nokiaLinkCancelling = true;
                    if (nokiaLinkJob == "geos-pccom-contacts") {
                        if (client.available()) client.request(nokiaLinkJob + "-cancel");
                        else client.cancelContactsPoll();
                    }
                });
                if (!nokiaLinkPoll) {
                    nokiaLinkPoll = new QTimer(this);
                    connect(nokiaLinkPoll, &QTimer::timeout, this, [this] {
                        if (stopping || !client.running()) {
                            nokiaLinkPoll->stop();
                            if (!client.running()) nokiaLinkJob.clear();
                            delete nokiaLinkProgress;
                            nokiaLinkProgress = nullptr;
                        } else if (client.available()) {
                            client.request(nokiaLinkJob + (nokiaLinkCancelling ? "-cancel" : "-state"));
                        }
                    });
                }
                nokiaLinkPoll->start(1000);
                nokiaLinkProgress->show();
            } else {
                clearNokiaLinkJob();
                if (syncWindow && !stopping) syncWindow->refresh();
                refresh();
                if (!stopping) {
                    if (ok || code == "cancelled") notify(message);
                    else failure(message);
                }
            }
            return;
        }
        if (command.startsWith("zaurus-pc-link-") || command.startsWith("pc-files-") ||
            command == "pc-link-mode" || command == "pc-link-state") {
            zaurusPcLink->reply(command, ok, code, message);
            forceButton->hide();
            runningBar->setForceStop(false);
            return;
        }
        if (stopping) zaurusPcLink->pump();
        if (command == "dana-view" || command == "dana-view-state") {
            forceButton->hide(); refresh();
            if (stopping && exchangeStage == ExchangeStage::None) save();
            return;
        }
        if (cardProgress) { cardProgress->hide(); cardProgress->deleteLater(); cardProgress = nullptr; }
        busy = false; forceButton->hide(); runningBar->setForceStop(false); refresh();
        QTimer::singleShot(0, this, [this] {
            if (internalListWanted) listInternal();
            if (appsStale) listApps();
            sendPartnershipAnswer();
        });
        if (command == "applications-list") {
            if (stopping) return;
            applicationListing.clear();
            if (!ok) { appsPanel->setDatabases({}, message); return; }
            std::vector<runningRules::Database> rows;
            for (const auto& row : message.split('\n', Qt::SkipEmptyParts)) {
                const auto fields = row.split(' ');
                if (fields.size() < 3 || !fields.at(1).contains('R')) continue;
                ListedApplication entry{fields.first(), {}};
                for (const auto& field : fields.mid(2))
                    entry.databases << QString::fromLatin1(QByteArray::fromHex(field.toLatin1()));
                const auto name = entry.databases.first();
                if (applicationListing.contains(name)) {
                    applicationListing[name].token.clear();
                    continue;
                }
                applicationListing.insert(name, entry);
                rows.push_back({name, "appl", {}, true});
            }
            std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
                return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
            });
            appsPanel->setDatabases(rows);
            return;
        }
        if (command == "applications-remove") {
            if (!deleteApp.active || stopping) { deleteApp = {}; return; }
            deleteApp = {};
            appsStale = true;
            if (ok) notify(tr("Application deleted."));
            else failure(message);
            return;
        }
        if (command == "applications-install") {
            if (!ok && code == "alreadyExists") {
                const auto file = stagedApp;
                busy = true;
                if (!stopping && file && !message.isEmpty() &&
                    confirmApplication(this, tr("Replace"), tr("Replace %1?").arg(file->name))) {
                    if (file != stagedApp) return;
                    if (!stopping && send("applications-install", message + " " + file->path())) return;
                    code = "failed";
                    message = tr("Couldn't send the replacement.");
                } else {
                    if (file != stagedApp) return;
                    code = "cancelled";
                    message = tr("Cancelled.");
                }
                busy = false;
                refresh();
            }
            if (!ok && (code == "changed" || code == "notFound"))
                message = tr("The application changed. Choose the file again.");
            if (ok && code == "needs-reset" && !stopping) {
                if (internalJob.active) internalJob.restoreNeedsReset = true;
                else {
                    auto* box = new QMessageBox(QMessageBox::Information, tr("Install"), message, QMessageBox::Ok, this);
                    box->setAttribute(Qt::WA_DeleteOnClose);
                    box->open();
                }
            }
            stagedApp.reset();
            command = "install";
        }
        // The answer is the map the core now uses, already saved; nothing to show.
        if (command == "controller-map" || command == "rumble") {
            if (!ok) log->appendPlainText(command + ": " + message);
            if (stopping) save();
            return;
        }
        if (command == "sync-start" || command == "activesync-start") {
            if (stopping) { save(); return; }
            if (ok) { if (!syncRunning) notify(message, 0); }
            else { log->appendPlainText(command + ": " + message); notify(message, 8000); }
            return;
        }
        if (command == "irda-sync-support") {
            const bool startup = irSyncStartupPending;
            irSyncStartupPending = false;
            // An older core without the command takes it as it always did.
            irSyncWorks = !ok || message != "no";
            if (irSyncWorks) irSyncRefused.remove(sessionPath); else irSyncRefused.insert(sessionPath);
            refresh();
            if (stopping) save();
            else if (startup) afterIrSync();
            return;
        }
        if (command == "cradle-setting") {
            const bool startup = cradleStartupPending;
            cradleStartupPending = false;
            showCradle(ok ? message : QString());
            if (stopping) save();
            else if (startup) afterCradle();
            return;
        }
        if (command == "zaurus-sd-family") {
            const bool initial = zaurusSdFamilyState.isEmpty();
            if (ok && zaurusSdFamily->findData(message) >= 0) zaurusSdFamilyState = message;
            else if (!initial && !stopping) failure(message);
            zaurusSdFamily->setCurrentIndex(zaurusSdFamily->findData(zaurusSdFamilyState));
            refresh();
            if (initial && !stopping) {
                zaurusUsbDriveStartup = runningRules::queryZaurusUsbHost(runningDevice, command) && send("zaurus-usb-host");
                if (!zaurusUsbDriveStartup) send("network-state");
            }
            return;
        }
        if (command == "geofox-modem" || command == "geofox-modem-state") {
            if (ok) geofoxModemState = message.section(' ', 0, 0);
            else if (!stopping) failure(message);
            refresh();
            if (stopping) save();
            else if (command == "geofox-modem-state") send("cf-state");
            return;
        }
        if (command.startsWith("sibo-ssd-")) {
            if (ok) {
                siboFactorySpell = code == "ssd-factory-spell";
                siboSsd = message.split('\n');
                for (qsizetype i = 1; i < siboSsd.size(); ++i)
                    siboSsd[i] = QString::fromUtf8(QByteArray::fromHex(siboSsd[i].toLatin1()));
            } else if (!stopping) failure(message);
            refresh();
            if (stopping) save();
            else if (command == "sibo-ssd-state") send("network-state");
            return;
        }
        if (command == "wavelan-card" || command == "wavelan-card-state") {
            if (ok) waveLanState = message;
            else if (command == "wavelan-card" && !stopping) failure(message);
            refresh();
            return;
        }
        if (command == "netpad-gsm-card" || command == "netpad-gsm-card-state") {
            if (ok) netPadGsmState = message;
            else if (command == "netpad-gsm-card" && !stopping) failure(message);
            refresh();
            return;
        }
        if (command == "cf-modem" && frondFirmware::palmCfModem(runningDevice)) {
            const bool startup = cfModemStartup;
            const bool ejected = ok && cfModemState == "modem" && message == "off";
            cfModemStartup = false;
            if (ok) cfModemState = message.section(' ', 0, 0);
            else if (!stopping) failure(message);
            refresh();
            if (stopping) save();
            else if (startup) send(cardCommand("state", 0));
            else if (ejected) {
                const int slot = secondSlot() ? 1 : 0;
                const auto argument = frondCards::startAttachArgument(sessionFolder(), runningMachineDir(), slot);
                if (!argument.isEmpty()) send(cardCommand("put-in", slot), argument);
            }
            return;
        }
        if (command == "series7-modem" || command == "series7-modem-state" ||
            command == "netbook-ethernet" || command == "netbook-ethernet-state") {
            const bool modem = command.startsWith("series7");
            if (ok) (modem ? psionPcModemState : netBookEthernetState) = message.section(' ', 0, 0);
            else if (!command.endsWith("-state") && !stopping) failure(message);
            refresh();
            if (stopping) save();
            return;
        }
        if (command == "netpad-display") {
            if (stopping) save();
            return;
        }
        if (command == "hp-cf-socket" || command == "hp-pc-card") {
            if (ok) {
                if (command == "hp-cf-socket") hpCfSocketState = message;
                else hpPcCardState = message.section(' ', 0, 0);
            } else if (!stopping) failure(message);
            refresh();
            if (stopping) { save(); return; }
            if (command == "hp-cf-socket" && send("hp-pc-card")) return;
            if (!zaurusCfKnown) send("cf-state");
            return;
        }
        if (int(runningDevice) == deviceTypeCasioBe300 &&
            (command == "cf-modem" || command == "cf-camera" || command == "cf-network" || command == "cf-card")) {
            if (!ok && !stopping) failure(message);
            if (command == "cf-card") {
                if (ok) {
                    zaurusCfKnown = zaurusCfPresent = true;
                    zaurusCfInserted = code == "inserted";
                } else zaurusCfKnown = false;
            } else {
                auto& state = command == "cf-network" ? zaurusCfNetwork :
                              command == "cf-camera" ? casioCameraState : casioModemState;
                state = ok ? message.section(' ', 0, 0) : QString();
                if (command == "cf-camera" && state != "in") showCamera("unavailable");
            }
            refresh();
            if (stopping) { save(); return; }
            if (command == "cf-card" && ok) send("cf-protection");
            else if (command == "cf-network") send("cf-modem");
            else if (command == "cf-modem") send("cf-camera");
            else send("cf-state");
            return;
        }
        if (command == "zaurus-cf-network") {
            const bool initial = zaurusCfNetwork.isEmpty();
            if (ok) {
                zaurusCfNetwork = message.section(' ', 0, 0);
                zaurusCfNetworkStatus = message.section(' ', 1, 1);
            } else if (!stopping) failure(message);
            refresh();
            if (!stopping) {
                if (initial && !zaurusCfKnown) send("cf-state");
                else if ((deviceTypeIsSpitz5(int(runningDevice)) || frondFirmware::isTosa(runningDevice)) && !zaurusUsbDriveKnown) send("zaurus-usb-host");
            }
            return;
        }
        if (command == "ipaq-cf-network" || command == "clie-cf-network") {
            const auto previous = zaurusCfNetwork;
            if (ok) {
                zaurusCfNetwork = message.section(' ', 0, 0);
                zaurusCfNetworkStatus = message.section(' ', 1, 1);
            } else if (!stopping) failure(message);
            refresh();
            if (!stopping && (!zaurusCfKnown || (zaurusCfNetwork == "off" && previous != "off")))
                send("cf-state");
            return;
        }
        if (command == "zaurus-usb-host") {
            if (ok) {
                zaurusUsbDriveKnown = message == "off" || message.startsWith("drive ");
                zaurusUsbDriveAttached = message.startsWith("drive ");
            } else if (!stopping && !zaurusUsbDriveStartup) failure(message);
            refresh();
            if (zaurusUsbDriveStartup) {
                zaurusUsbDriveStartup = false;
                if (!stopping) send("network-state");
            }
            return;
        }
        if (command == "ipaq-usb-host" || command == "ipaq-usb-print" || command == "maemo-usb-host") {
            if (ok) ipaqUsbHostState = message;
            else if (!stopping) failure(message);
            refresh();
            return;
        }
        if (command == "zaurus-remote-key" && !zaurusRemoteKey.isEmpty())
            zaurusRemoteRelease->start(ok ? 400 : 0);
        if (command == "psion-case") {
            if (ok) showPsionCase(message);
            else failure(message);
            return;
        }
        if (command == "rita-flip") {
            if (ok) showRitaFlip(message);
            else if (!stopping) failure(message);
            if (stopping) save();
            return;
        }
        if (command == "treo-lid" || command == "geos-lid" || command == "fold") {
            if (ok) showTreoLid(message);
            else failure(message);
            return;
        }
        if (command == "ipaq-battery-door") {
            if (ok) h4350BatteryDoorState = message;
            else failure(message);
            refresh();
            if (stopping) save();
            return;
        }
        if (auto* box = maemoSwitchFor(command)) {
            if (ok) box->setChecked(message == "on");
            else {
                box->setProperty("maemoStateKnown", false);
                refresh();
                failure(message);
            }
            return;
        }
        if (command == locationCommand(frondLocation::Receiver::BuiltIn)) {
            if (!ok) failure(message);
            showLocation(ok ? message : locationSource + ' ' + locationPosition);
            if (stopping) save();
            return;
        }
        if (command == locationCommand(frondLocation::Receiver::Serial) || command == "maemo-fm") {
            if (!ok) failure(message);
            return;
        }
        if (command == "zaurus-lid" || command == "zaurus-battery-door") {
            if (ok) showZaurusHardware(message);
            else failure(message);
            if (stopping) save();
            return;
        }
        if (command.startsWith("newton-card-")) {
            if (stopping) { save(); return; }
            if (ok) showNewtonCards(message);
            else failure(message);
            if (command == "newton-card-state" && !networkApplied) send("network-state");
            return;
        }
        if (command.startsWith("newton-dock-")) {
            if (stopping) { save(); return; }
            if (!ok) failure(message);
            else if (command == "newton-dock-applications")
                QMessageBox::information(this, tr("Installed packages"), message.isEmpty() ? tr("No installed packages") : message.trimmed());
            else if (command == "newton-dock-sync") {
                notify(tr("Sync complete: %1").arg(message), 10000);
                if (syncWindow && !QApplication::activeModalWidget()) syncWindow->refresh();
            } else notify(tr("Newton Dock complete."));
            return;
        }
        if (command == "db-list") { databasesReply(ok, code, message); return; }
        if (command.startsWith("magiccap-")) {
            if (command == "magiccap-package") {
                magicCapPackage = ok && code == "present";
            } else if (!ok) {
                failure(message);
            } else if (command == "magiccap-sync") {
                notify(tr("Sync complete: %1").arg(message), 10000);
                if (syncWindow) syncWindow->refresh();
            } else if (command == "magiccap-apps" || command == "magiccap-card-apps") {
                auto* list = command == "magiccap-apps" ? magicCapInstalled : magicCapCardApps;
                list->clear();
                for (const auto& row : message.split('\n', Qt::SkipEmptyParts))
                    list->addItem(QString::fromUtf8(QByteArray::fromHex(row.toLatin1())));
                notify(list->count() == 0 ? tr("No packages.") : QString());
            } else {
                if (command == "magiccap-helper") magicCapPackage = true;
                if (command == "magiccap-eject") magicCapPackageAsked = false;
                if (command == "magiccap-delete" || command == "magiccap-install" ||
                    command == "magiccap-helper" || command == "magiccap-eject")
                    magicCapInstalled->clear();
                if (command == "magiccap-helper" || command == "magiccap-stage" || command == "magiccap-backup-card" ||
                    command == "magiccap-eject" || command == "magiccap-backup")
                    magicCapCardApps->clear();
                notify(message);
            }
            refresh();
            return;
        }
        if (command == "psion-files") { psionFilesReply(ok, message); return; }
        // The reply carries the sync's result.
        if (command == "psion-sync" || command == "phone-sync" || command == "geos-sync") {
            if (stopping) return;
            if (ok) notify(tr("Sync complete: %1").arg(message), 10000);
            else if (code == "cancelled") notify(tr("Cancelled."));
            else { log->appendPlainText(tr("Sync failed: %1").arg(message)); notify(tr("Sync failed: %1").arg(message), 10000); }
            if (syncWindow && !QApplication::activeModalWidget()) syncWindow->refresh();
            return;
        }
        if (command == "phone-backups") {
            if (stopping) return;
            if (ok) phoneBackupsListed(message);
            else failure(message);
            return;
        }
        if (command == "phone-backup" || command == "phone-restore") {
            if (stopping) return;
            if (ok) notify(message, 10000);
            else if (code == "cancelled") notify(tr("Cancelled."));
            else failure(message);
            return;
        }
        if (command == "psion-backup" || command == "psion-restore") {
            if (stopping) return;
            if (ok) notify(command == "psion-backup" ? tr("C: backed up.") : tr("C: restored."));
            else if (code == "cancelled") notify(tr("Cancelled."));
            else failure(message);
            return;
        }
        if (command == "winmo-apps") {
            if (!ok) appsPanel->showInstalledPrograms(false, message);
            return;
        }
        if (command == "wifi-module-state") {
            if (ok) printerPanel->setModuleReadout(frondPrint::moduleReadout(message, printerPanel->moduleOn()));
            return;
        }
        // At start the machine's USB port choice goes to the core, then the panel shows what the core has.
        if (usbPortStart && (command == "usb-port" || command == "usb-port-state")) {
            if (stopping) { usbPortStart = usbPortResync = false; save(); return; }
            if (command == "usb-port") {
                if (!ok) failure(message);
                usbPortResync = true;
                if (send("usb-port-state")) return;
                usbPortResync = false;
            } else usbPortReply(false, message);
            usbPortStart = false;
            // The Dana's start ends here: Add device's cards go in now.
            if (!startCards.isEmpty() && putInStartCard()) return;
            notify(tr("Running. Machines save automatically on close."));
            return;
        }
        if (command == "usb-port-state" || (command == "usb-port" && ok)) {
            usbPortReply(command == "usb-port", message);
            if (stopping && command == "usb-port") save();
            return;
        }
        if (command == "usb-port") {
            // The core keeps what it had; ask it which that is.
            if (stopping) { save(); return; }
            failure(message);
            usbPortResync = true;
            send("usb-port-state");
            return;
        }
        if (command == "irprinter") {
            printerResult(irPrint, ok, message);
            if (stopping) save();
            return;
        }
        if (command == "serialprinter") {
            printerResult(serialPrint, ok, message);
            if (stopping) save();
            return;
        }
        if (command == "wprt-printer") {
            printerResult(pcPrint, ok, message);
            if (stopping) save();
            return;
        }
        if (command == "printer") {
            const bool chain = printerResult(usbPrint, ok, message);
            if (stopping) { save(); return; }
            if (chain) {
                // A failed attach has already asked for the state.
                usbPortStart = true;
                if (usbPortResync) return;
                usbPortResync = true;
                if (send("usb-port-state")) return;
                usbPortStart = usbPortResync = false;
                if (!startCards.isEmpty() && putInStartCard()) return;
                notify(tr("Running. Machines save automatically on close."));
            }
            else if (!busy) notify(QString());
            return;
        }
        if (command == "keyboard-grab") return;
        if (command == "window-id") {
            embedReply(ok, message);
            // The core's window started hidden for the embedding; without it the core shows it.
            if (!embedded && !stopping && send("window-show")) {
                showPending = true;
                return;
            }
            afterEmbedding();
            return;
        }
        if (command == "window-show" && showPending) {
            showPending = false;
            if (!ok) log->appendPlainText(command + ": " + message);
            afterEmbedding();
            return;
        }
        if (command == "display" && fitOffPending) {
            fitOffPending = false;
            if (!ok) log->appendPlainText(command + ": " + message);
            if (stopping) save();
            else afterDevice();
            return;
        }
        if (deleteApp.active && !stopping && command == "delete-db") { deleteReply(ok, code, message); return; }
        if (command == "input-replay") {
            replayFiles.reset();
            const bool rearm = ok && replayMicrophone;
            replayMicrophone = false;
            if (ok) {
                if (replayKind == "screenshot") notify(tr("Screenshot saved: %1").arg(replayShot));
                if (rearm) send("microphone-mode", "on");
                return;
            }
        }
        if (command == "zaurus-install" && installTotal > 0) {
            if (ok && QFileInfo::exists(sessionPath)) {
                settings.setValue("lastSession", sessionPath);
                QFile::remove(frondSessions::markerPath(sessionPath));
                QFile::remove(frondSessions::workPath(sessionPath));
            }
            if (installResult(ok, code, message)) return;
            if (ok && !stopping) notify(tr("Packages queued. Insert the card and open Add/Remove Software on the Zaurus."));
            else if (code == "cancelled" && !stopping) notify(tr("Cancelled."));
            return;
        }
        if (command == "install") appsStale = true;
        if (command == "restore-databases" && internalJob.active && !stopping) {
            if (ok) {
                internalJob.done = message.toInt();
                internalJob.restoreNeedsReset = code == "needs-reset";
                internalNext();
            } else {
                internalReply(false, message, code == "cancelled");
            }
            return;
        }
        if (internalJob.active && !stopping && (command == "install" || command == "export-db" || command == "delete-db" ||
                                                command == "psion-put" || command == "psion-get" || command == "psion-mkdir" ||
                                                command == "psion-delete" || command == "psion-rename")) {
            internalReply(ok, message, code == "cancelled");
            return;
        }
        // Windows CE: install takes the SD card out and puts it back, so once the last file is done the core is
        // asked where the card is now. One request at a time, so not while the batch goes on.
        if ((command == "install" || command == "install-copy") && frondFirmware::installsToCard(runningDevice)) {
            if (installTotal > 0 && installResult(ok, code, message)) {
                if (installTotal == 0 && !stopping) send(cardCommand("state"));
                return;
            }
            if (stopping) return;
            if (!ok && code != "cancelled") failure(message);
            else if (ok) notify(message);
            send(cardCommand("state"));
            return;
        }
        if ((command == "install" || command == "install-copy") && installTotal > 0 && installResult(ok, code, message)) return;
        if (!ok && cardMove.stage != CardMove::None) { cardMoveFailed(command, message); return; }
        if (!ok && exchangeStage != ExchangeStage::None) { exchangeResult(false, message); return; }
        if (!ok) {
            if (code == "cancelled" && !stopping) { notify(tr("Cancelled.")); return; }
            if (command == "save") { copyLock.reset(); pendingCopy.clear(); frondSessions::removeStaging(copyStaging); copyStaging.clear(); }
            hardResetAfterSave = false;
            log->appendPlainText(command + ": " + message);
            if (command == "hold-state" || command == "hold") { holdKnown = false; refresh(); }
            if (command == "sd-state" || command == "ms-state") sdKnown = false;
            if (command == "sd2-state") sd2Known = false;
            if (command == "cf-state") zaurusCfKnown = false;
            if (command == "cf-protect" || command == "cf-protection") zaurusCfProtectKnown = false;
            if (command.startsWith("cf-")) refresh();
            // A card that didn't go in at start stays in the folder for the next start.
            if (firstStartPending && (command == cardCommand("state", 0) || command == cardCommand("put-in", 0))) {
                firstStartPending = false;
                if (!stopping) {
                    if (command == cardCommand("put-in", 0)) failure(tr("Couldn't put the card in. %1").arg(frondDanaCards::message(message)));
                    if (secondSlot()) {
                        secondStartPending = true;
                        send("sd2-state");
                    } else send("network-state");
                    return;
                }
            }
            if (secondStartPending && (command == "sd2-state" || command == cardCommand("put-in", 1))) {
                secondStartPending = false;
                if (!stopping) {
                    if (command == cardCommand("put-in", 1)) failure(tr("Couldn't put card 2 in. %1").arg(frondDanaCards::message(message)));
                    send("network-state");
                    return;
                }
            }
            if (command == "ms-type") msExportPending = false;
            if (command == "ms-protection" || command == "ms-read-only" ||
                command == "sd-protection" || command == "sd-read-only") { protectionKnown = false; refresh(); }
            if (command == "sd2-protection" || command == "sd2-read-only") { protection2Known = false; refresh(); }
            if (!stopping && command == "sd-protection" && protectionStartPending) {
                protectionStartPending = false;
                secondStartPending = secondSlot();
                send(secondStartPending ? "sd2-state" : "network-state");
                return;
            }
            if (command == "phone-power" || command == "phone-sim" || command == "phone-signal") {
                phonePowerTarget.reset();
                refresh();
            }
            if (command == "headphones") refresh();
            if (command == "sd2-protection" && protection2StartPending) {
                protection2StartPending = false;
                if (!stopping) { send("network-state"); return; }
            }
            if (command == "microphone-mode") { microphoneArmed = false; microphoneState->setText(message); }
            if (command == "camera-mode") { showCamera(message.startsWith("pattern") ? message : "pattern " + message); refresh(); }
            if (command == "serial-mode") {
                const auto board = frondFirmware::profile(runningDevice).board;
                if (board == DeviceBoard5::newtonA || board == DeviceBoard5::newtonB) {
                    loadSerialSettings();
                    client.requestBackground("serial-state");
                } else {
                    showSerial("off " + message);
                }
                attachSerial();
            }
            if (command == "usb-mode") {
                if (frondFirmware::zaurusPcLink(runningDevice) && !stopping) send("usb-state");
                else showUsb("off " + message);
            }
            if (command == "irda-mode") {
                if (runningPreferences.infrared == "printer") { printerClearHeld(irPrint); irPrint.status = {}; }
                showIrda("off error: " + message); attachInfrared();
            }
            if (command == "bluetooth-mode") {
                bluetoothSent.clear();
                const QSignalBlocker blocked(bluetooth);
                frondLink::addConnectionChoices(bluetooth, bluetoothCoreChoice, false);
                bluetooth->setCurrentIndex(std::max(0, bluetooth->findData(bluetoothCoreChoice.startsWith("socket:") ? QString("socket") : bluetoothCoreChoice)));
                if (bluetoothCoreChoice.startsWith("socket:")) bluetoothSocket->setText(bluetoothCoreChoice.mid(7));
                attachBluetooth();
            }
            if (command == "display" && contrastPending) { const QSignalBlocker blocked(contrast); contrast->setValue(runningPreferences.contrast); }
            if (command == "display") { contrastPending = false; liveDisplay({}); }
            if (stopping) {
                if (command == "save" && savingPath == sessionPath) askStop(message);
                else save();
                return;
            }
            if (code == "not-ready" && (command == "export" || command == "export-db" || command == "install" || command == "launch-app"))
                failure(message + tr("\n\nWait for Palm OS to finish its current activity, then try again."));
            else failure(message);
            if (command == "network-mode" && networkStartPending) { networkStartPending = false; send("network-state"); return; }
            if (command == "network-mode" && moduleStartPending) { moduleStartPending = false; send("network-state"); return; }
            if (command == "hold" && !stopping) send("hold-state");
            if (command == "ms-read-only" && !stopping) send("ms-protection");
            return;
        }
        if (command == "ms-type" && msExportPending) {
            msExportPending = false;
            const bool pro = message.startsWith("pro ");
            const auto file = outputFile(tr("Export image"), pro ? tr("Memory Stick Pro images (*.img)") : tr("Memory Stick images (*.frondms)"),
                                         pro ? "Memory Stick Pro.img" : "Memory Stick.frondms");
            if (!file.isEmpty()) send("ms-export", file);
            return;
        }
        if (command == "device-state") {
            showDevice(message);
            cameraRead = frondFirmware::profile(runningDevice).frontend.camera;
            if (stopping) save();
            else if (embedWanted && !embedTried) { embedTried = true; send("window-id"); }
            else afterDevice();
            return;
        }
        if (command == "hold-state") {
            holdKnown = message == "on" || message == "off";
            holdOn = message == "on";
            refresh();
            if (stopping) save();
            else send(storageSupported() ? cardCommand("state", 0) : "network-state");
            return;
        }
        if (command == "hard-reset" && frondFirmware::installsToCard(currentDevice()))
            appsPanel->setDatabases({});
        if (!stopping && frondFirmware::isH4350(runningDevice) &&
            (command == "reset" || command == "hard-reset")) {
            h4350BatteryDoorState.clear();
            batteryTimer->start(1000);
            batteryTick();
        }
        if ((command == "save" || command == "reset" || command == "hard-reset") && !stopping &&
            frondFirmware::profile(runningDevice).frontend.camera) cameraRead = true;
        if ((command == "hold" || command == "reset" || command == "hard-reset") &&
            !stopping && frondFirmware::profile(runningDevice).frontend.holdPresent) {
            send("hold-state");
            return;
        }
        if (!stopping && frondFirmware::psionCaseSwitch(runningDevice) &&
            (command == "reset" || command == "hard-reset"))
            client.requestBackground("psion-case");
        if (!stopping && frondFirmware::runs(runningDevice, DeviceHardware5::lid) &&
            (command == "reset" || command == "hard-reset"))
            client.requestBackground(lidCommand());
        if (!stopping && frondFirmware::isZodiac(runningDevice) &&
            (command == "cradle" || command == "reset" || command == "hard-reset") && send("cradle-setting")) return;
        if (!stopping && deviceTypeIsZaurus5(int(runningDevice)) &&
            (command == "reset" || command == "hard-reset" || command == "zaurus-update-mode")) {
            zaurusUsbDriveKnown = false;
            zaurusUpdateState.clear();
            send("zaurus-cf-network");
        }
        if (!stopping && (frondFirmware::isIpaq210(runningDevice) || frondFirmware::isClieNx73(runningDevice)) &&
            (command == "reset" || command == "hard-reset"))
            send(cfNetworkCommand());
        // frond-68k's state replies go on with the card's key and flags: the first word says it.
        const auto word = message.section(' ', 0, 0);
        if (command == "sd-state" || command == "ms-state") {
            palmWifiInserted = command == "sd-state" && message.section(' ', 1, 1) == "wifi";
            sdKnown = word == "none" || word == "inserted" || word == "ejected";
            cardPresent = palmWifiInserted ? message.section(' ', 2, 2) == "ejected"
                                           : sdKnown && word != "none";
            cardInserted = word == "inserted" && !palmWifiInserted;
        }
        else if (command == "sd-wifi-insert" || command == "sd-wifi-eject" ||
                 (palmWifiInserted && command == "sd-eject")) {
            palmWifiInserted = command == "sd-wifi-insert";
            if (send("sd-state")) return;
        }
        else if (command == "sd-create" || command == "sd-insert" || command == "sd-reinsert" || command == "sd-attach" ||
                 command == "ms-create" || command == "ms-insert" || command == "ms-reinsert" || command == "ms-attach") {
            // frond-68k says ejected for a card attached as a save left it.
            cardPresent = true;
            cardInserted = word != "ejected";
        }
        else if (command == "sd-eject" || command == "ms-eject") cardInserted = false;
        else if (command == "sd-take-out" || command == "ms-take-out") cardPresent = cardInserted = false;
        else if (command == "sd-put-in" || command == "ms-put-in") {
            cardPresent = true;
            cardInserted = code != "ejected";
        }
        if ((command.startsWith("sd-") || command.startsWith("ms-")) &&
            command != "sd-state" && command != "ms-state") sdKnown = true;
        if (command == "sd2-state") {
            sd2Known = word == "none" || word == "inserted" || word == "ejected";
            card2Present = sd2Known && word != "none";
            card2Inserted = word == "inserted";
        }
        else if (command == "sd2-create" || command == "sd2-insert" || command == "sd2-reinsert" || command == "sd2-put-in" ||
                 command == "sd2-attach") {
            card2Present = true;
            card2Inserted = word != "ejected";
        }
        else if (command == "sd2-eject") card2Inserted = false;
        else if (command == "sd2-take-out") card2Present = card2Inserted = false;
        if (command.startsWith("sd2-") && command != "sd2-state") sd2Known = true;
        if (command == "ms-protection" || command == "ms-read-only" || command == "sd-protection" || command == "sd-read-only") {
            protectionKnown = message == "read-only" || message == "writable";
            cardReadOnly->setChecked(message == "read-only");
        }
        if (command == "sd2-protection" || command == "sd2-read-only") {
            protection2Known = message == "read-only" || message == "writable";
            card2ReadOnly->setChecked(message == "read-only");
        }
        if (command == "tosa-jacket") tosaJacketState = message;
        if (command == "jacket-cf-insert" || command == "jacket-cf-eject" || command == "jacket-cf-reinsert")
            tosaJacketCfState = code;
        if (command.startsWith("jacket-cf-") || command == "tosa-jacket") refresh();
        const bool firstCfState = !zaurusCfKnown;
        if (command == "cf-state") {
            zaurusCfKnown = word == "none" || word == "inserted" || word == "ejected";
            zaurusCfPresent = zaurusCfKnown && word != "none";
            zaurusCfInserted = word == "inserted";
        } else if (command == "cf-create" || command == "cf-insert" || command == "cf-reinsert" || command == "cf-put-in") {
            zaurusCfKnown = zaurusCfPresent = true;
            zaurusCfInserted = code != "ejected" && word != "ejected";
        } else if (command == "cf-eject") {
            zaurusCfInserted = false;
        } else if (command == "cf-take-out") {
            zaurusCfPresent = zaurusCfInserted = false;
        }
        if (command == "cf-protection" || command == "cf-protect") {
            zaurusCfProtectKnown = message == "read-only" || message == "writable";
            zaurusCfProtect->setChecked(message == "read-only");
        }
        if (cardMove.stage != CardMove::None && continueCardMove(command, message)) return;
        if (exchangeStage != ExchangeStage::None) { exchangeResult(true, message); return; }
        if (command.startsWith("cf-")) refresh();
        const bool cfNetworkSlot = frondFirmware::hasCfNetworkSlot(runningDevice);
        if (command == "cf-state" && !stopping && (!cfNetworkSlot || zaurusCfNetwork == "off") &&
            (int(runningDevice) != deviceTypeCasioBe300 || (firstCfState && !cardChange("storage", true).isEmpty()))) {
            const auto dir = runningMachineDir();
            if (const auto slot = frondSessions::zaurusCfSwapOf(dir)) {
                const bool insert = slot->inserted && geofoxModemState != "modem";
                if (zaurusCfPresent && !zaurusCfInserted && insert && send("cf-reinsert")) return;
                if (!zaurusCfPresent && QFileInfo::exists(dir + '/' + frondSessions::zaurusExternalCf) &&
                    send("cf-put-in", putInArgument(compactFlashSlot, QString::fromLatin1(slot->identity),
                                                   slot->writeProtected, insert))) return;
            }
        }
        if (!stopping && zaurusCfPresent && (command == "cf-state" || command == "cf-create" || command == "cf-insert" || command == "cf-put-in" || command == "cf-eject" ||
                                                     command == "cf-reinsert") &&
            send("cf-protection")) return;
        if (!stopping && (command == "cf-state" || command == "cf-protection")) {
            if (deviceTypeIsZaurus5(int(runningDevice))) {
                if (zaurusSdFamilyState.isEmpty() && send("zaurus-sd-family")) return;
            } else {
                if (!zaurusUsbDriveKnown && runningRules::queryZaurusUsbHost(runningDevice, command)) {
                    zaurusUsbDriveStartup = send("zaurus-usb-host");
                    if (zaurusUsbDriveStartup) return;
                }
                if (send("network-state")) return;
            }
        }
        if (command == "wifi-security" && frondFirmware::wifiSecurityModes(runningDevice).contains(message)) {
            runningPreferences.wifiSecurity = message;
            savePeripherals();
            refresh();
            return;
        }
        if (command == "network-state" || command == "network-mode") {
            const auto index = network->findData(message);
            if (index >= 0) network->setCurrentIndex(index);
            const bool offered = frondFirmware::networkModes(runningDevice).contains(message);
            // The start-up apply's reply carries the start chain on, as network-state does.
            networkStartReply = command == "network-mode" && networkStartPending;
            networkStartPending = false;
            // The machine's saved mode goes on at the first read after start; a change from the menu is saved.
            if (command == "network-state" && !networkApplied) {
                networkApplied = true;
                const auto wanted = runningPreferences.network;
                if (!stopping && wanted != message && frondFirmware::networkModes(runningDevice).contains(wanted)) {
                    networkStartPending = true;
                    if (send("network-mode", wanted)) return;
                    networkStartPending = false;
                }
            } else if (command == "network-mode" && offered && message != runningPreferences.network) {
                runningPreferences.network = message;
                savePeripherals();
            }
        }
        if (command == "microphone-state" || command == "microphone-mode") {
            microphoneArmed = message == "on";
            microphoneState->setText(message.startsWith("off ") ? message.mid(4) : QString());
            if (command == "microphone-mode") {
                runningPreferences.microphone = microphoneArmed;
                frondSessions::writePreferences(sessionPath, runningPreferences);
            }
        }
        if (command == "camera-state" || command == "camera-mode") { showCamera(message); refresh(); if (command == "camera-state") return; }
        if (command=="keyboard-state" || command=="keyboard-attach") keyboard->setChecked(message=="attached");
        // Without Palm's driver the keys go nowhere, so say so once the keyboard is in.
        if (command == "keyboard-attach" && ok && message == "attached" && !stopping) {
            keyboardDriverCheck = true;
            if (send("db-list")) return;
            keyboardDriverCheck = false;
        }
        if (command == "gamepad") gamepadReply(message);
        if (command == "phone-power" || command == "phone-sim" || command == "phone-signal")
            phoneReply(message);
        if (command == "headphones" || command == "zaurus-remote") {
            if (command == "zaurus-remote") zaurusRemoteState = message;
            else if (zaurusRemoteState == "in") zaurusRemoteState = "out";
            runningPreferences.headphonesIn = command == "headphones" && message == "in";
            if (const auto error = frondSessions::writePreferences(sessionPath, runningPreferences); !error.isEmpty()) failure(error);
            refresh();
        }
        if (command == "display" && contrastPending) {
            contrastPending = false;
            runningPreferences.contrast = contrast->value();
            runningPreferences.contrastSet = true;
            if (const auto error = frondSessions::writePreferences(sessionPath, runningPreferences); !error.isEmpty()) failure(error);
        }
        if (command == "serial-mode") { runningPreferences.serial = serialChoice(); savePeripherals(); attachSerial(); }
        if (command == "serial-state" || command == "serial-mode") showSerial(message);
        if (command == "usb-mode" && !frondFirmware::zaurusPcLink(runningDevice)) {
            runningPreferences.usb = usbArgument();
            savePeripherals();
        }
        if (command == "usb-state" || command == "usb-mode") showUsb(message);
        if (command == "irda-mode") {
            if (runningPreferences.infrared == "printer" && irdaChoice() != "printer") { printerClearHeld(irPrint); irPrint.status = {}; }
            runningPreferences.infrared = irdaChoice(); savePeripherals(); attachInfrared();
        }
        if(command=="irda-state" || command=="irda-mode")showIrda(message);
        if(command=="bluetooth-state" || command=="bluetooth-mode") {
            if(command=="bluetooth-mode") {
                bluetoothCore = bluetoothSent.isEmpty() ? bluetoothArgument() : bluetoothSent;
                bluetoothSent.clear();
                bluetoothCoreChoice = bluetoothChoice();
                if (bluetoothCoreChoice != "gps") {
                    runningPreferences.bluetooth = bluetoothCoreChoice;
                    savePeripherals();
                }
                attachBluetooth();
            }
            showBluetooth(message);
        }
        refresh();
        // A mode picked while the core was answering the one before is sent now, unless the core already has it.
        if (command == "bluetooth-mode" && !stopping && client.running()) {
            if (bluetoothViaHub()) applyBluetoothLink();
            else if (const auto argument = bluetoothArgument(); argument != bluetoothCore && client.available() && send("bluetooth-mode", argument)) bluetoothSent = argument;
        }
        if ((command == "network-state" || (command == "network-mode" && networkStartReply)) && !stopping && !frondFirmware::isDana(runningDevice)) { send("keyboard-state"); return; }
        if (command == "keyboard-state" && !stopping && frondFirmware::capabilities(runningDevice).serial && serialArgument() != "off") { send("serial-state"); return; }
        if ((command == "keyboard-state" || command == "serial-state") && !stopping &&
            (frondFirmware::isZaurus(runningDevice) || frondFirmware::isA300(runningDevice) ||
             (frondFirmware::capabilities(runningDevice).usb && usbArgument() != "off"))) { send("usb-state"); return; }
        const bool m68k = frondFirmware::runs68k(runningDevice);
        // frond-68k: slot 1's card goes in by path now when the core left it out at start.
        bool firstDone = false;
        if (firstStartPending && !stopping && (command == cardCommand("state", 0) || command == cardCommand("put-in", 0))) {
            if (command == cardCommand("state", 0)) {
                const auto argument = cardPresent || cfModemBlocks(0) ? QString() : frondCards::startAttachArgument(sessionFolder(), runningMachineDir(), 0);
                if (!argument.isEmpty() && send(cardCommand("put-in", 0), argument)) return;
            }
            firstStartPending = false;
            firstDone = true;
        }
        const bool zodiac = frondFirmware::isZodiac(runningDevice);
        const bool sdWriteProtection = deviceProfileSdWriteProtection5(int(runningDevice));
        if (!stopping && sdWriteProtection && cardPresent && command == "sd-state" && send("sd-protection")) {
            protectionStartPending = true;
            return;
        }
        const bool protectedStart = command == "sd-protection" && protectionStartPending;
        if (command == "sd-protection") protectionStartPending = false;
        if ((command == "sd-state" || protectedStart || firstDone) && !stopping && secondSlot()) {
            secondStartPending = true;
            send("sd2-state");
            return;
        }
        // A changed card that the core left out of slot 2 goes in after startup.
        if (secondStartPending && command == "sd2-state" && !stopping && !card2Present && !cfModemBlocks(1)) {
            const auto argument = m68k ? frondCards::startAttachArgument(sessionFolder(), runningMachineDir(), 1)
                                       : frondCards::secondPutIn(sessionFolder(), runningMachineDir());
            if (!argument.isEmpty() && send(cardCommand("put-in", 1), argument)) return;
        }
        if (secondStartPending && !stopping && (command == "sd2-state" || command == cardCommand("put-in", 1))) {
            secondStartPending = false;
            protection2StartPending = zodiac && card2Present && send("sd2-protection");
            if (!protection2StartPending) send("network-state");
            return;
        }
        if (!stopping && sdWriteProtection && cardPresent &&
            (command == "sd-create" || command == "sd-insert" || command == "sd-put-in")) {
            send("sd-protection");
            return;
        }
        if (!stopping && zodiac) {
            if (card2Present && (command == "sd2-create" || command == "sd2-insert" || command == "sd2-put-in" ||
                                 command == "sd2-state"))
                { send("sd2-protection"); return; }
            // Only the start chain goes on to the network; a query after a card change ends there.
            if (command == "sd2-protection" && protection2StartPending) {
                protection2StartPending = false;
                send("network-state");
                return;
            }
        }
        if ((command == "sd-state" || command == "ms-state" || command == "ms-protection" || protectedStart || firstDone) && !stopping) {
            if (command == "ms-state" && cardPresent && !m68k && send("ms-protection")) return;
            if (cfNetworkSlot && !zaurusCfKnown &&
                send(zaurusCfNetwork.isEmpty() ? cfNetworkCommand() : "cf-state")) return;
            if ((deviceTypeIsPsionThera5(int(runningDevice)) || frondFirmware::isTosa(runningDevice)) &&
                !zaurusCfKnown && send("cf-state")) return;
            if (int(runningDevice) == deviceTypeClieVZ90 && !zaurusCfKnown &&
                frondFirmware::runs(runningDevice, DeviceHardware5::compactFlash) && send("cf-state")) return;
            send("network-state"); return;
        }
        // The Dana's USB port always gets the machine's choice, Off included, since a session brings the
        // device it was saved with.
        if ((command == "network-state" || (command == "network-mode" && (moduleStartPending || networkStartReply))) && !stopping) {
            const auto caps = frondFirmware::capabilities(runningDevice);
            // The Dana Wireless's radio first, as the machine had it.
            if (caps.builtInWifi && !moduleStartSent) {
                moduleStartSent = moduleStartPending = true;
                if (send("network-mode", runningPreferences.wifiModule ? "wireless" : "disabled")) return;
                moduleStartPending = false;
            }
            moduleStartPending = false;
            const auto& port = runningPreferences.usbPort;
            if (caps.usbPrinter && port == "printer") {
                usbPrint.stage = PrinterStage::Chain;
                if (send("printer", "attach on")) return;
                usbPrint.stage = PrinterStage::None;
            } else if (caps.usbPrinter || caps.usbWifi) {
                usbPortStart = true;
                if (send("usb-port", caps.usbWifi && port == "wifi" ? "wifi" : "off")) return;
                usbPortStart = false;
            }
        }
        if ((command == "ms-create" || command == "ms-insert" || command == "ms-reinsert" || command == "ms-put-in") && !stopping) { send("ms-protection"); return; }
        // A new machine's cards go in one slot after another once its start replies are in.
        if (!startCards.isEmpty() && command != "save" && putInStartCard()) return;
        if (command.startsWith("geos-pccom-")) notify(message, 8000);
        else notify(command == "save" ? tr("Saved.") : tr("Running. Machines save automatically on close."));
        const bool savedWorkingCopy = command == "save" && savingPath == sessionPath;
        if (command == "save") {
            if (savedWorkingCopy) {
                if (frondFirmware::psionBootSetup(runningDevice))
                    frondSessions::clearPsionProBootInputs(runningMachineDir());
                if (frondFirmware::isNokiaGeos(runningDevice))
                    QFile::remove(runningMachineDir() + '/' + frondSessions::nokiaGeosStartMmc);
                // While Files has the card out, the slot keeps swap until it's back in.
                if (exchangeStage == ExchangeStage::None) {
                    const auto dir = frondSessions::machineDirOf(sessionPath);
                    frondCards::clearSwap(dir);
                    if (zaurusCfPresent) QFile::remove(dir + '/' + frondSessions::zaurusExternalCfSlot);
                }
                if (stopping) finalSaved = true;
                settings.setValue("lastSession", sessionPath); settings.sync();
                QFile::remove(frondSessions::markerPath(sessionPath));
                QFile::remove(frondSessions::workPath(sessionPath));
                refreshSessions();
            }
            if (!savedWorkingCopy) {
                auto error = frondSessions::writePreferences(savingPath, runningPreferences);
                // Save a Copy wrote into a staging folder; it replaces the destination only now. It
                // carries slot.json as an export does.
                if (error.isEmpty() && !pendingCopy.isEmpty())
                    error = frondCards::stageSlot(runningMachineDir(), frondSessions::machineDirOf(savingPath));
                if (error.isEmpty() && !pendingCopy.isEmpty()) error = frondSessions::publishStaged(copyStaging, pendingCopy);
                if (!pendingCopy.isEmpty()) frondSessions::removeStaging(copyStaging);
                pendingCopy.clear(); copyStaging.clear();
                if (!error.isEmpty()) failure(error);
            }
            copyLock.reset();
            savingPath.clear();
        }
        if (command == "save" && hardResetAfterSave && !stopping) {
            hardResetAfterSave = false;
            if (savedWorkingCopy) { sendControl(frondControl::Action::HardReset); return; }
        }
        if (stopping && command != "quit") {
            if (savedWorkingCopy) send("quit");
            else save();
        }
        // The camera goes back to the pattern on a save, reset or load; read it once the other replies are in.
        else if (cameraRead && !stopping && command != "camera-state") { cameraRead = false; send("camera-state"); }
    });
    networkTip = network->toolTip(); keyboardTip = keyboard->toolTip(); serialTip = serial->toolTip();
    usbTip = usb->toolTip(); irdaTip=irda->toolTip();
    ApplicationFile::clean();
    frondCards::startUp(sessionFolder(), QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/dana-cards"));
    refreshSessions();
    notify(tr("Ready. Machines save automatically on close."));
    QTimer::singleShot(0, this, [this] {
        if (startupHandled) return;
        startupHandled = true;
        const auto last = settings.value("lastSession").toString();
        if (settings.value("resume", true).toBool() && QFileInfo::exists(last)) openSession(last, true);
    });
}
// The bar's name and subtitle. With the readout on and the Palm not embedded, the speed goes in the subtitle.
// The network modes the device supports, from its profile.
void MainWindow::fillNetworkModes(const QStringList& modes) {
    const auto current = network->currentData().toString();
    networkModes = modes;
    network->clear();
    for (const auto& mode : modes.isEmpty() ? QStringList{"disabled", "wireless"} : modes)
        network->addItem(frondFirmware::networkModeLabel(mode), mode);
    if (const int at = network->findData(current); at >= 0) network->setCurrentIndex(at);
}

void MainWindow::updateBarMachine() {
    const auto speed = runningPreferences.showMips && !embedded ? speedText : QString();
    const auto machine = client.running() && !sessionPath.isEmpty() ? QFileInfo(sessionPath).completeBaseName() : QString();
    runningBar->setMachine(machine, runningRules::subtitle(runningRules::traitsFor(currentDevice()), runningPreferences.fastEngine && frondFirmware::engineChoice(currentDevice()),
                                                           frondFirmware::deviceName(currentDevice()), speed, machine));
}
void MainWindow::refresh() {
    if (messagesButton) messagesButton->setVisible(client.running() && !runningMessagingId.isEmpty());
    const bool running = client.running();
    danaControls->setVisible(running && frondFirmware::isDana(runningDevice));
    danaControls->setEnabled(running && !stopping);
    home->setVisible(!running);
    runArea->setVisible(running);
    palmHolder->setVisible(running && embedded);
    // Auto-hide keeps the handle in a window, so the Palm doesn't move as the bar comes and goes.
    barHandle->setVisible(running && !fullScreenOn && !touchHiddenNow && (!runningBar->barShown() || barFloats()));
    statusBar()->setVisible(!running);
    if (running != machineMenuShown) {
        machineMenuShown = running;
        centralWidget()->layout()->setContentsMargins(running ? QMargins() : QMargins(9, 9, 9, 9));
        if (running) {
            menuBar()->insertMenu(helpMenu->menuAction(), runningBar->menu());
            listGeometry = saveGeometry();
            appsStale = true;
        } else {
            leaveFullScreen();
            if (barFloating) {
                barFloating = false;
                overlayTimer->stop();
                edgeTimer->stop();
                addToolBar(Qt::TopToolBarArea, runningBar);
            }
            menuBar()->removeAction(runningBar->menu()->menuAction());
            runningBar->setBarShown(true);
            panels->open(-1);
            // The panel's and the Palm's minimum sizes go with them once the layout settles.
            panels->setMinimumWidth(0); panels->setMaximumWidth(QWIDGETSIZE_MAX);
            if (layout()) layout()->activate();
            centralWidget()->layout()->activate();
            if (!listGeometry.isEmpty()) {
                restoreGeometry(listGeometry);
                // The rows were laid out while the window was still the running size, so their right edge, with the "..." button, would stay off the narrower list.
                QTimer::singleShot(0, this, [this, geometry = listGeometry] {
                    if (client.running()) return;
                    restoreGeometry(geometry);
                    sessionList->doItemsLayout();
                });
            }
            listGeometry.clear();
        }
        if (running) fitWindow();
    }
    // A part the device has that Frond doesn't run yet shows its reason, dim, where its state reads; a real state replaces it.
    {
        const auto dev = currentDevice();
        const auto reasonOn = [&](QLabel* state, DeviceHardware5 hw) {
            const QString reason = frondFirmware::has(dev, hw) && !frondFirmware::runs(dev, hw) ? frondFirmware::hardwareTip(dev, hw) : QString();
            const QString shownReason = state->property("greyReason").toString();
            if (!reason.isEmpty() && state->text().isEmpty()) {
                state->setText(reason); state->setProperty("greyReason", reason); state->setEnabled(false);
            } else if (!shownReason.isEmpty() && (reason != shownReason || state->text() != shownReason)) {
                if (state->text() == shownReason) state->clear();
                state->setProperty("greyReason", QString()); state->setEnabled(true);
            }
        };
        reasonOn(serialState, DeviceHardware5::serial); reasonOn(usbState, DeviceHardware5::usb);
        reasonOn(irdaState, DeviceHardware5::infrared); reasonOn(bluetoothState, DeviceHardware5::bluetooth);
    }
    for (auto* state : {serialState, usbState, irdaState, bluetoothState, microphoneState, cameraState}) state->setVisible(!state->text().isEmpty());
    setWindowTitle(running && !sessionPath.isEmpty() ? QFileInfo(sessionPath).completeBaseName() : tr("Frond"));
    const auto* current = sessionList->currentItem();
    startButton->setEnabled(!running && !busy && current && !current->data(Qt::UserRole + 1).toBool());
    addButton->setEnabled(!running && !busy);
    stopButton->setEnabled(running && !busy && !stopping);
    const auto caps = frondFirmware::capabilities(currentDevice());
    const bool palmWifiAvailable = deviceProfileHasPalmSdioWifi5(int(currentDevice()));
    const bool supportsNetwork = frondFirmware::runs(currentDevice(), DeviceHardware5::network);
    if (const auto modes = frondFirmware::networkModes(currentDevice()); modes != networkModes) fillNetworkModes(modes);
    const bool infraredKeyboard = frondFirmware::infraredKeyboard(currentDevice());
    const bool linkedCards = frondFirmware::linkedCards(currentDevice());
    const QString pendingUsb = QString::fromLatin1(deviceProfilePendingUsb5(int(currentDevice())));
    auto* pending = findChild<QLabel*>("danaPendingPeripherals");
    pending->setText(pendingUsb.isEmpty() ? QString() : greyedTitle(pendingUsb, frondFirmware::hardwareReason()));
    pending->setToolTip(frondFirmware::hardwareReason());
    pending->setVisible(!pendingUsb.isEmpty());
    updateCliePendingRows(this, currentDevice());
    const int psionModel = int(currentDevice());
    const bool netBook = psionModel == deviceTypePsionNetBook;
    const bool netPad = psionModel == deviceTypePsionNetPad;
    const bool waveLanSupported = netBook || netPad;
    const bool series7 = psionModel == deviceTypePsionSeries7;
    const bool pcCard = series7 || netBook;
    const bool useConnection = running && client.available() && !busy && !stopping;
    const bool modemIn = psionPcModemState == "modem";
    const bool ethernetIn = netBookEthernetState == "ethernet";
    const bool gsmInserted = netPadGsmState == "inserted" || netPadGsmState == "connected";
    const bool waveLanIn = waveLanState == "inserted" || waveLanState == "connected";
    const bool pcSlotFree = sdKnown && !cardInserted && psionPcModemState == "off" &&
                           (!netBook || (netBookEthernetState == "off" && waveLanState == "off"));
    const bool cfAvailable = frondFirmware::palmCfModem(currentDevice());
    cfModem->setVisible(cfAvailable);
    cfModem->setChecked(cfModemState == "modem");
    cfModem->setEnabled(cfAvailable && useConnection && exchangeStage == ExchangeStage::None &&
                        cardMove.stage == CardMove::None && !cardChange("modem", !cfModem->isChecked()).isEmpty());
    psionPcModem->setVisible(pcCard);
    psionPcModem->setChecked(modemIn);
    psionPcModem->setEnabled(useConnection && !cardChange("modem", !modemIn).isEmpty());
    netBookEthernet->setVisible(netBook);
    netBookEthernet->setChecked(ethernetIn);
    netBookEthernet->setEnabled(useConnection && !cardChange("ethernet", !ethernetIn).isEmpty());
    waveLanCard->setVisible(waveLanSupported || series7);
    waveLanCard->setEnabled(useConnection && !cardChange("wavelan", !waveLanIn).isEmpty());
    waveLanCard->setChecked(waveLanIn);
    waveLanCard->setText(waveLanState == "connected" ? tr("WaveLAN Wi-Fi (connected)") : tr("WaveLAN Wi-Fi"));
    if (series7) waveLanCard->setText(greyedTitle(tr("WaveLAN Wi-Fi"), frondFirmware::imageReason()));
    waveLanCard->setToolTip(series7 ? frondFirmware::imageReason() : QString());
    netPadGsmCard->setEnabled(useConnection && !cardChange("gsm", !gsmInserted).isEmpty());
    netPadGsmCard->setChecked(gsmInserted);
    netPadGsmCard->setText(netPadGsmState == "connected" ? tr("GSM/GPRS (connected)") : tr("GSM/GPRS"));
    if (netPadGsmState == "unsupported") netPadGsmCard->setText(greyedTitle(tr("GSM/GPRS"), frondFirmware::imageReason()));
    netPadGsmCard->setToolTip(netPadGsmState == "unsupported" ? tr("Needs netPad ROM build 247.") : QString());
    findChild<QWidget*>("netPadPendingConnections")->setVisible(psionModel == deviceTypePsionNetPad);
    printerPanel->setSupported(caps.usbPrinter, caps.usbWifi);
    printerPanel->setModuleSupported(caps.builtInWifi);
    printerPanel->setEnabled(running && !stopping);
    irPrint.panel->setEnabled(running && !stopping);
    pcPrint.panel->setEnabled(running && !stopping);
    serialPrint.panel->setEnabled(running && !stopping);
    const bool linkedStick = linkedCards && deviceProfileLinkedStick5(frondFirmware::profile(currentDevice()));
    portableExport->setVisible(linkedCards && !linkedStick && running);
    portableExport->setEnabled(client.available() && !busy && !stopping && exchangeStage == ExchangeStage::None);
    // A part the device has that Frond doesn't run yet shows its reason; one it doesn't have is hidden below.
    const auto part = [&](QWidget* w, DeviceHardware5 hw, const QString& tip) { w->setToolTip(frondFirmware::hardwareTip(currentDevice(), hw, tip)); };
    part(network, DeviceHardware5::network, networkTip); part(keyboard, DeviceHardware5::infraredKeyboard, keyboardTip);
    part(serial, DeviceHardware5::serial, serialTip); part(serialPort, DeviceHardware5::serial, {});
    const bool zaurus = frondFirmware::isZaurus(currentDevice());
    const bool ipaq210 = int(currentDevice()) == deviceTypeIpaq210;
    part(usb, DeviceHardware5::usb, frondFirmware::usbNetwork(currentDevice()) ? QString() : usbTip); part(usbPort, DeviceHardware5::usb, {});
    part(irda, DeviceHardware5::infrared, infraredKeyboard && keyboard->isChecked() ? runningRules::keyboardOnReason() : irdaTip);
    part(irdaPort, DeviceHardware5::infrared, {});
    const bool enabled = client.available() && !busy && !stopping && exchangeStage == ExchangeStage::None;
    for (auto* w : runningButtons) w->setEnabled(enabled);
    saveCopyButton->setEnabled(enabled && !frondFirmware::hasInternalDisk(currentDevice()));
    microphoneToggle->setEnabled(enabled && frondFirmware::runs(currentDevice(), DeviceHardware5::microphone));
    microphoneToggle->setChecked(running && microphoneArmed);
    cameraBox->setEnabled(enabled && (springboardCameraFitted || frondFirmware::runs(currentDevice(), DeviceHardware5::camera)));
    if (springboardCameraFitted) {
        cameraBox->setToolTip({});
        cameraLabel->setToolTip({});
    } else {
        part(cameraBox, DeviceHardware5::camera, {});
        part(cameraLabel, DeviceHardware5::camera, {});
    }
    soundToggle->setEnabled(enabled && caps.sound);
    soundToggle->setChecked(caps.sound && runningPreferences.audio);
    const bool headphonesSupported = frondFirmware::headphonesSupported(currentDevice());
    const bool poodle = deviceTypeIsPoodle5(int(currentDevice()));
    const bool remoteSupported = frondInput::HostInput(int(currentDevice())).remote;
    const bool remoteAttached = remoteSupported && zaurusRemoteState == "in";
    const bool remoteKnown = zaurusRemoteState == "in" || zaurusRemoteState == "out";
    const bool jackReady = enabled && zaurusRemoteKey.isEmpty();
    const bool headphonesPresent = frondFirmware::has(currentDevice(), DeviceHardware5::headphones);
    headphonesToggle->setVisible(headphonesSupported || headphonesPresent);
    headphonesToggle->setToolTip(headphonesSupported || !headphonesPresent ? QString() : frondFirmware::hardwareReason());
    headphonesToggle->setEnabled(jackReady && headphonesSupported);
    headphonesToggle->setChecked(running && runningPreferences.headphonesIn && !remoteAttached);
    const bool collie = frondFirmware::isCollie(currentDevice());
    zaurusRemoteToggle->setText(collie ? tr("Wired remote in") : tr("CE-RH2 remote in"));
    zaurusRemoteToggle->setToolTip(collie ? frondFirmware::hardwareReason() : QString());
    zaurusRemoteToggle->setVisible(remoteSupported || collie);
    zaurusRemoteToggle->setEnabled(remoteSupported && jackReady && remoteKnown);
    zaurusRemoteToggle->setChecked(remoteAttached);
    zaurusRemoteKeys->setVisible(remoteAttached);
    zaurusRemoteKeys->setEnabled(jackReady);
    showBattery();
    const bool m68k = frondFirmware::runs68k(currentDevice());
    const auto rowTraits = runningRules::traitsFor(currentDevice());
    const auto has = [&](DeviceHardware5 hw) { return frondFirmware::has(currentDevice(), hw); };
    phoneGroup->setVisible(running && rowTraits.phone);
    phonePower->setChecked(phonePowerTarget.value_or(phonePowered.value_or(false)));
    phonePower->setEnabled(enabled && rowTraits.phonePower && phonePowered.has_value() && !phonePowerTarget.has_value());
    phoneSim->setVisible(phoneSimIn.has_value());
    phoneSim->setChecked(phoneSimIn.value_or(false));
    phoneSim->setEnabled(enabled && phonePowered == false && !phonePowerTarget.has_value());
    const bool movingSignal = phoneSignal->isSliderDown();
    phoneSignal->setEnabled(enabled && phonePowered.has_value());
    if (!movingSignal) {
        const QSignalBlocker blocked(phoneSignal);
        phoneSignal->setValue(phoneStrength);
        phoneSignalValue->setText(phonePowered.has_value() ? QString::number(phoneStrength) : QString());
    }
    auto shown = [&](bool present, std::initializer_list<QWidget*> widgets) {
        for (auto* w : widgets) w->setVisible(present);
    };
    {
        const QSignalBlocker blocked(irda);
        const auto mode = irda->currentData();
        frondLink::setPhoneChoice(irda, caps.irPhone, frondFirmware::irPhoneUnchecked(currentDevice()),
                                 frondFirmware::irPcLink(currentDevice()));
        if (const int at = irda->findData(mode); at >= 0) irda->setCurrentIndex(at);
        frondLink::setInfraredPrinterChoice(irda, frondFirmware::infraredPrinter(currentDevice()),
            (frondFirmware::isRita(currentDevice()) || frondFirmware::isNokiaGeos(currentDevice()))
                ? frondFirmware::hardwareReason() : QString());
    }
    {
        const QSignalBlocker blocked(serial);
        const auto mode = serial->currentData();
        frondLink::setModemChoice(serial, caps.modem);
        frondLink::setPppChoice(serial, m68k && caps.serial && frondFirmware::directPpp(currentDevice()));
        frondLink::setKeyboardChoice(serial, has(DeviceHardware5::serialKeyboard), frondFirmware::runs(currentDevice(), DeviceHardware5::serialKeyboard),
                                     frondFirmware::hardwareReason());
        if (const int at = serial->findData(mode); at >= 0) serial->setCurrentIndex(at);
        frondLink::setLocalTalkChoice(serial, frondFirmware::profile(currentDevice()));
    }
    // Hardware the device doesn't have is hidden.
    shown(has(DeviceHardware5::serial), {serialLabel, serial, serialPort});
    if (!caps.serial && has(DeviceHardware5::localTalk)) {
        const auto reason = frondLink::localTalkReason(frondFirmware::profile(currentDevice()));
        serialState->setText(frondLink::localTalkTitle());
        serialState->setToolTip(reason);
        serialState->setEnabled(false);
        serialState->setVisible(true);
    } else {
        serialState->setEnabled(true);
        serialState->setToolTip({});
        serialState->setVisible(has(DeviceHardware5::serial));
    }
    shown(int(currentDevice()) != deviceTypePalmTungstenW && !deviceTypeIsNokiaS80v25(int(currentDevice())) && !frondFirmware::isLinda(currentDevice()) &&
          has(DeviceHardware5::network), {networkLabel, network});
    shown(has(DeviceHardware5::infraredKeyboard), {keyboardLabel, keyboard});
    shown(has(DeviceHardware5::infrared), {irdaLabel, irda, irdaPort});
    if (!has(DeviceHardware5::infrared)) irdaState->setVisible(false);
    shown(has(DeviceHardware5::usb) || zaurus, {usbLabel, usb, usbPort});
    shown(has(DeviceHardware5::bluetooth), {bluetoothLabel, bluetooth, bluetoothSocket});
    shown(has(DeviceHardware5::microphone), {microphoneToggle});
    part(microphoneToggle, DeviceHardware5::microphone, {});
    const bool cameraPresent = (has(DeviceHardware5::camera) &&
        (int(currentDevice()) != deviceTypeCasioBe300 || casioCameraState == "in")) || (running && springboardCameraFitted);
    shown(cameraPresent, {cameraLabel, cameraBox});
    if (!cameraPresent) cameraState->setVisible(false);
    if (!has(DeviceHardware5::usb) && !zaurus) usbState->setVisible(false);
    if (!has(DeviceHardware5::bluetooth)) bluetoothState->setVisible(false);
    shown(frondFirmware::lcdContrast(currentDevice()), {contrastLabel, contrast});
    shown(!m68k, {mipsToggle});
    shown(embedded, {sizeLabel, sizeSlider});
    shown(runningRules::traitsFor(currentDevice()).keyboardChoice, {keyboardShow});
    shown(true, {screenOnlyToggle});
    const bool slider = frondFirmware::hasSlider(currentDevice());
    const auto bareReason = slider ? QString()
                          : runningPreferences.screenOnly ? tr("Off while Screen only is on")
                          : touchHiddenNow ? tr("Off while the touch controls are hidden") : QString();
    keyboardShow->setEnabled(enabled && bareReason.isEmpty());
    keyboardShow->setText(slider ? tr("Open slider")
                         : bareReason.isEmpty() ? tr("Show keyboard") : tr("Show keyboard (%1)").arg(bareReason));
    shown(currentDevice() == frondFirmware::deviceFromId("psion-revo-plus"), {psionModelLabel, psionModelBox});
    shown(frondNotifications::HostNotifications(int(currentDevice())).vibrate, {rumbleToggle});
    rumbleToggle->setText(frondFirmware::profile(currentDevice()).board == DeviceBoard5::imx1Zodiac ? tr("Rumble") : tr("Vibrate"));
    shown(frondAudio::lowLatencyAvailable(currentDevice()) ||
          (!rowTraits.listsPresentOnly && !frondAudio::lowLatencyRefused(currentDevice())), {fastAudioToggle});
    fastAudioToggle->setEnabled(enabled && frondAudio::lowLatencyAvailable(currentDevice()));
    fastAudioToggle->setToolTip(frondAudio::lowLatencyAvailable(currentDevice()) ? QString() : runningRules::notOnDeviceReason());
    {
        QStringList greyed;
        if (!caps.sound) greyed << tr("Sound: %1").arg(frondFirmware::hardwareReason());
        if (!fastAudioToggle->isHidden() && !frondAudio::lowLatencyAvailable(currentDevice()))
            greyed << tr("Low-latency audio: %1").arg(runningRules::notOnDeviceReason());
        audioNote->setText(greyed.join('\n'));
        audioNote->setVisible(!greyed.isEmpty());
    }
    const auto& jogFrontend = frondFirmware::profile(currentDevice()).frontend;
    shown(!frondFirmware::isMaemo(currentDevice()) && frondSessions::jogControlsShown(jogFrontend), {jogLabel, jogBox});
    shown(frondSessions::jogLandscapeShown(jogFrontend), {jogLandscapeLabel, jogLandscapeBox});
    fillJogPlacementBox(jogBox, currentDevice());
    shown(true, {speedLabel, speedBox});
    speedBox->setEnabled(!deviceTypeIsJornada5(int(currentDevice())));
    shown(frondFirmware::engineChoice(currentDevice()), {engineLabel, engineBox, engineNote});
    engineBox->setCurrentIndex(runningPreferences.fastEngine ? 1 : 0);
    // Refilled only when the device family changes, so an open list isn't rebuilt by a later refresh.
    if (speedBox->count() != frondSessions::speedChoices(m68k).size())
        fillSpeedBox(speedBox, m68k, frondSessions::speedName(runningPreferences));
    liveDisplay({});
    shown(frondFirmware::isZodiac(currentDevice()), {cradleToggle});
    cradleToggle->setEnabled(enabled && !cradleSetting.isEmpty());
    cradleToggle->setChecked(cradleSetting == "attached");
    shown(frondFirmware::hasHotSyncButton(currentDevice()), {hotSyncButton});
    hotSyncButton->setEnabled(enabled && !(cradleSetting == "detached"));
    controllerGroup->setVisible(runningRules::traitsFor(currentDevice()).controls);
    shown(frondFirmware::psionCaseSwitch(currentDevice()), {psionCaseButton});
    const bool rita = frondFirmware::isRita(currentDevice());
    shown(rita, {ritaFlipButton});
    ritaFlipButton->setEnabled(enabled && !ritaFlip.isEmpty());
    shown(!rita && frondFirmware::has(currentDevice(), DeviceHardware5::lid), {treoLidButton});
    treoLidButton->setEnabled(enabled && !treoLid.isEmpty());
    shown(deviceTypeIsClieRedwood5(int(currentDevice())) || deviceTypeIsClieNx5(DeviceType5(int(currentDevice()))), {swivelButton});
    swivelButton->setEnabled(enabled);
    psionCaseButton->setEnabled(enabled && !psionCase.isEmpty());
    const bool n800 = int(currentDevice()) == deviceTypeNokiaN800;
    const bool n810 = int(currentDevice()) == deviceTypeNokiaN810;
    const bool n900 = frondFirmware::isNokiaN900(currentDevice());
    maemoCameraOpen->setText(n900 ? tr("Camera cover open") : tr("Camera open"));
    shown(n800 || n900, {maemoCameraOpen, maemoFm, maemoFmOff, maemoLiveFm});
    shown(n800, {maemoCameraTurn});
    const frondSensors::HostSensors sensors{int(currentDevice())};
    shown(sensors.temperature, {maemoTemperature});
    shown(sensors.light, {maemoLight});
    shown(sensors.acceleration, {maemoAcceleration});
    shown(sensors.proximity, {maemoProximity});
    shown(n810, {maemoKeyboardLock, maemoGpsHeading, maemoGps, maemoGpsHost, maemoGpsOff});
    shown(n810 || n900, {maemoGpsInternal});
    maemoGpsInternal->setToolTip(n900 ? QString() : tr("Use Serial GPS for virtual fixes."));
    shown(n900, {n900Cellular, n900DspVideo, n900TvOut});
    shown(frondFirmware::isRx5915(currentDevice()), {locationLabel, location});
    locationState->setVisible(frondFirmware::isRx5915(currentDevice()) && !locationState->text().isEmpty());
    location->setEnabled(enabled && location->currentIndex() >= 0);
    shown(n800 || n810 || n900, {maemoUsbHighSpeed});
    for (QWidget* row : std::initializer_list<QWidget*>{
            maemoTemperature, maemoLight, maemoAcceleration, maemoProximity,
            maemoFm, maemoFmOff, maemoGps, maemoGpsHost, maemoGpsOff})
        row->setEnabled(enabled);
    for (auto* box : {maemoCameraOpen, maemoCameraTurn, maemoKeyboardLock})
        box->setEnabled(enabled && box->property("maemoStateKnown").toBool());
    shown(remoteSupported, {zaurusLidLabel, zaurusLid});
    zaurusBatteryDoor->setVisible(deviceTypeIsZaurus5(int(currentDevice())));
    zaurusLid->setEnabled(enabled && zaurusLid->currentIndex() >= 0);
    zaurusBatteryDoor->setEnabled(enabled && zaurusLid->currentIndex() >= 0);
    contrast->setEnabled(enabled);
    const auto& frontend = frondFirmware::profile(currentDevice()).frontend;
    holdLabel->setText(deviceHoldIsSilent5(int(currentDevice())) ? tr("Silent") : tr("Hold"));
    holdLabel->setVisible(frontend.holdPresent);
    holdToggle->setVisible(frontend.holdPresent);
    holdLabel->setEnabled(frontend.holdSupported);
    holdToggle->setEnabled(enabled && frontend.holdSupported && holdKnown);
    holdToggle->setChecked(holdKnown && holdOn);
    for (QWidget* w : {static_cast<QWidget*>(holdLabel), static_cast<QWidget*>(holdToggle)})
        w->setToolTip(frontend.holdSupported ? QString() : frondFirmware::hardwareReason());
    importAction->setEnabled(!running && !busy);
    backupAction->setEnabled(!running && !busy);
    restoreAction->setEnabled(!running && !busy);
    network->setEnabled(enabled && supportsNetwork);
    const frondPeripheral::Peripherals peripherals{int(currentDevice())};
    keyboard->setEnabled(enabled && peripherals.keyboard(true, !keyboard->isChecked(), irda->currentData() != "off"));
    const bool editable = !busy && !stopping && (!running || enabled);
    const auto protocol = frondDesktopSync::protocol(currentDevice());
    const bool newton = deviceTypeIsNewton5(int(currentDevice()));
    const bool diagnostics = currentDevice() == runningDevice && running && emateDiagnostics;
    const auto dockReason = newton ? runningRules::newtonGuestReason(currentDevice(), diagnostics, u"sync") : QString();
    const bool syncAvailable = frondDesktopSync::available(protocol) && dockReason.isEmpty();
    syncSettingsButton->setVisible(syncAvailable || newton);
    syncSettingsButton->setEnabled(enabled && !syncRunning && nokiaLinkJob.isEmpty() && syncAvailable);
    syncSettingsButton->setToolTip(dockReason);
    const auto offerMode = [](QComboBox* combo, const char* data, bool on) {
        const int row = combo->findData(data);
        if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
            if (auto* item = model->item(row)) item->setEnabled(on);
        if (auto* view = qobject_cast<QListView*>(combo->view())) view->setRowHidden(row, !on);
    };
    const bool hotSyncAvailable = syncAvailable && frondDesktopSync::serialHotSync(currentDevice());
    const bool usbSyncAvailable = syncAvailable && frondDesktopSync::usbHotSync(currentDevice());
    offerMode(serial, "sync", hotSyncAvailable);
    serial->setItemData(serial->findData("sync"), clieSerialSyncTip(currentDevice()), Qt::ToolTipRole);
    if (!hotSyncAvailable && serial->currentData() == "sync") serial->setCurrentIndex(serial->findData("off"));
    const bool faxFitted = sibo::supportsThreeFax(int(currentDevice())) && !sessionPath.isEmpty() &&
                           QFileInfo(runningMachineDir() + "/cards/" + sibo::threeFaxRomFile).isFile();
    serial->setEnabled(editable && peripherals.port(DeviceHardware5::serial, faxFitted));
    serialPort->setEnabled(caps.serial && !faxFitted && serial->currentData() == "tcp"); serialPort->setReadOnly(!editable);
    if (!frondFirmware::serialAbsent(currentDevice())) serialPort->setVisible(serial->currentData() == "tcp");
    // Windows CE's USB is a network link (RNDIS): on or off, no endpoint.
    const bool usbNetwork = frondFirmware::usbNetwork(currentDevice());
    // Rows the device doesn't take are hidden in the list and disabled, so the wheel and arrow keys skip them too.
    const bool a300 = frondFirmware::isA300(currentDevice());
    offerMode(usb, "on", usbNetwork && !zaurus);
    offerMode(usb, "pty", !zaurus && !collie && !a300 && (!usbNetwork || ipaq210));
    offerMode(usb, "tcp", !zaurus && !collie && !a300 && (!usbNetwork || ipaq210));
    offerMode(usb, "sync", usbSyncAvailable);
    const bool storageProbe = deviceTypeIsSpitz5(int(currentDevice())) || int(currentDevice()) == deviceTypeZaurusC860;
    offerMode(usb, "storage-probe", storageProbe);
    offerMode(usb, "pc-link", zaurus || collie || a300);
    const auto usbMode = usb->currentData().toString();
    if (usbMode != "off") {
        const bool available = zaurus || collie || a300 ? (storageProbe && usbMode == "storage-probe") || usbMode == "pc-link"
            : (usbNetwork && usbMode == "on") ||
              (!collie && (!usbNetwork || ipaq210) && (usbMode == "pty" || usbMode == "tcp")) ||
              (usbMode == "sync" && usbSyncAvailable);
        if (!available) usb->setCurrentIndex(usb->findData("off"));
    }
    const bool h4350 = frondFirmware::isH4350(currentDevice());
    h4350BatteryDoor->setVisible(h4350);
    h4350BatteryDoor->setEnabled(enabled && !h4350BatteryDoorState.isEmpty());
    h4350BatteryDoor->setChecked(h4350BatteryDoorState == "open");
    const bool usbJornada820 = int(currentDevice()) == deviceTypeHpJornada820;
    usbLabel->setText(deviceTypeIsJornada5(int(currentDevice())) && !usbJornada820 ? tr("USB serial")
                          : usbJornada820 ? tr("USB") : h4350 ? tr("USB ActiveSync") : frondFirmware::isMaemo(currentDevice()) ? tr("USB cable")
                          : zaurus || collie || a300 || frondFirmware::folds(currentDevice()) ? tr("USB cable") : usbNetwork ? tr("USB") : tr("USB HotSync"));
    part(usbLabel, DeviceHardware5::usb, {});
    usb->setToolTip(collie || poodle ? QString() : tr("Plugs the device into this computer's HotSync tools through a terminal or network port."));
    usb->setItemText(usb->findData("on"), ipaq210 ? tr("ActiveSync cable") : tr("On"));
    // A port field shows only for the mode that uses it.
    usbPort->setVisible((has(DeviceHardware5::usb) || zaurus) && (!usbNetwork || ipaq210) && usb->currentData() == "tcp");
    const bool usbSupported = frondFirmware::runs(currentDevice(), DeviceHardware5::usb);
    usb->setEnabled(editable && (zaurus ? running && (poodle || frondFirmware::isTosa(currentDevice()) || deviceTypeIsCorgi5(int(currentDevice())) || (zaurusUsbDriveKnown && !zaurusUsbDriveAttached)) : usbSupported && (!collie || running)));
    usbPort->setEnabled(usbSupported && usb->currentData() == "tcp"); usbPort->setReadOnly(!editable);
    // IR HotSync: the HotSync app's IR to a PC/Handheld, on a HotSync device with infrared.
    const bool irSyncAvailable = syncAvailable && protocol == frondDesktopSync::Protocol::hotSync && caps.infrared && irSyncWorks;
    offerMode(irda, "sync", irSyncAvailable);
    {
        const QSignalBlocker blocked(irda);
        frondLink::showEndpointChoice(irda, "unix", rita);
    }
    irdaUnix->setVisible(rita && irda->currentData() == "unix");
    irdaUnix->setEnabled(caps.infrared && !keyboard->isChecked());
    irdaUnix->setReadOnly(!editable);
    part(irdaUnix, DeviceHardware5::infrared, {});
    if (!irSyncAvailable && irda->currentData() == "sync") irda->setCurrentIndex(irda->findData("off"));
    irda->setEnabled(editable && peripherals.port(DeviceHardware5::infrared, keyboard->isChecked()));
    irdaPort->setEnabled(caps.infrared && !keyboard->isChecked() && irda->currentData()=="tcp"); irdaPort->setReadOnly(!editable);
    if (has(DeviceHardware5::infrared)) irdaPort->setVisible(irda->currentData() == "tcp");
    {
        const QSignalBlocker blocked(bluetooth);
        frondLink::showEndpointChoice(bluetooth, "phone", !rita);
        frondLink::showEndpointChoice(bluetooth, "gps", running);
    }
    const bool bluetoothSupported = frondFirmware::runs(currentDevice(), DeviceHardware5::bluetooth) && !bluetoothImageMissing;
    bluetooth->setEnabled(editable && bluetoothSupported);
    bluetoothSocket->setEnabled(bluetoothSupported && bluetooth->currentData() == "socket"); bluetoothSocket->setReadOnly(!editable);
    if (has(DeviceHardware5::bluetooth)) bluetoothSocket->setVisible(bluetooth->currentData() == "socket");
    const auto bluetoothTip = bluetoothImageMissing ? QString::fromLatin1(deviceImageReason5) : QString();
    part(bluetooth, DeviceHardware5::bluetooth, bluetoothTip);
    part(bluetoothLabel, DeviceHardware5::bluetooth, bluetoothTip);
    part(bluetoothSocket, DeviceHardware5::bluetooth, bluetoothTip);
    // Which card buttons show follows the card's state, as on Android.
    const bool memoryStick = this->memoryStick();
    const bool supported = storageSupported();
    const bool second = secondSlot();
    storageHeading->setText(n810 ? tr("miniSD") : second ? tr("Card 1") : memoryStick ? tr("Memory Stick")
                            : deviceProfileStorageSlot5(frondFirmware::profile(currentDevice())) == DeviceStorageSlot5::mmc
                                ? tr("MMC") : pcCard ? tr("PC Card") : tr("SD card"));
    panels->setTitle(1, tr("Storage"));
    internalButton->setEnabled(enabled && !internalFiles);
    auto traits = runningRules::traitsFor(currentDevice(), powerSupported);
    traits.syncManager = protocol != frondDesktopSync::Protocol::none;
    const bool guest = traits.guestServices;
    const bool phoneLink = runningRules::phoneLink(currentDevice());
    const bool sisInstall = frondFirmware::psionLink(currentDevice()) || phoneLink;
    const bool folderInstall = frondFirmware::isMde(currentDevice());
    const bool x51v = int(currentDevice()) == deviceTypeAximX51v;
    newtonApps->setVisible(newton);
    newtonStorage->setVisible(newton);
    const auto newtonType = static_cast<DeviceType5>(currentDevice());
    const auto newtonSlots = newtonCard::slotCount(newtonType);
    for (unsigned index = 0; index < 2; ++index) {
        newtonCards[index]->setVisible(index < newtonSlots);
        newtonCards[index]->setEnabled(enabled);
        newtonCards[index]->setText(newtonSlots > 1 ? tr("PC Card %1").arg(index + 1) : tr("PC Card"));
    }
    newtonRadio->setVisible(newtonType == deviceTypeMotorolaMarco);
    newtonTelephone->setVisible(newtonType == deviceTypeSiemensNotePhone);
    newtonTvRemote->setVisible(newtonType == deviceTypeNewtonMp130);
    if (newton) {
        for (auto* section : {newtonApps, newtonStorage}) {
            for (auto* button : section->findChildren<QPushButton*>()) {
                const auto reason = runningRules::newtonGuestReason(currentDevice(), diagnostics,
                    button->property("newtonAction").toString());
                button->setEnabled(enabled && reason.isEmpty());
                button->setToolTip(reason);
            }
        }
    }
    const bool astro = int(runningDevice) == deviceTypeMagicLinkPic2000;
    const bool magicCap = running && (astro || int(runningDevice) == deviceTypeMotorolaEnvoy);
    magicCapApps->findChild<QPushButton*>("magiccap-delete")->setVisible(astro);
    appsPanel->setVisible(!magicCap && !newton);
    magicCapApps->setVisible(magicCap);
    magicCapStorage->setVisible(magicCap);
    magicCapApps->setEnabled(enabled);
    magicCapStorage->setEnabled(enabled);
    // Everything that talks to Frond Link needs its package, which Frond doesn't ship.
    for (const char* name : {"magiccap-connect", "magiccap-disconnect", "magiccap-apps", "magiccap-delete",
                             "magiccap-card-apps", "magiccap-install"})
        magicCapApps->findChild<QPushButton*>(name)->setEnabled(magicCapPackage);
    magicCapStorage->findChild<QPushButton*>("magiccap-backup")->setEnabled(magicCapPackage);
    magicCapStorage->findChild<QPushButton*>("magiccap-card-apps")->setEnabled(magicCapPackage);
    magicCapNote->setVisible(!magicCapPackage);
    appsPanel->setEnabled(enabled && (guest || traits.cardInstall || zaurus || sisInstall || folderInstall || x51v));
    appsPanel->setInstallOnly(!guest, x51v || (!guest && traits.cardInstall && !h4350));
    appsPanel->setPackageQueue(zaurus);
    appsPanel->setToolTip(guest || traits.cardInstall || zaurus || sisInstall || folderInstall || x51v
                             ? QString() : (n800 || n810) ? tr("Use Diablo’s Application manager.")
                             : n900 ? tr("Use Fremantle’s Application manager.") : runningRules::notOnDeviceReason());
    zaurusSdFamilyRow->setVisible(deviceTypeIsZaurus5(int(currentDevice())) && supported);
    zaurusSdFamily->setEnabled(enabled && !cardInserted && !zaurusSdFamilyState.isEmpty());
    const bool psion = frondFirmware::isPsion(currentDevice());
    const bool corgi = deviceTypeIsCorgi5(int(currentDevice()));
    const bool internalFlash = corgi || poodle;
    findChild<QWidget*>("corgiStorage")->setVisible(internalFlash);
    internalHeading->setText(internalFlash ? tr("Internal Flash") : zaurus ? tr("Internal CF") : psion ? tr("C: drive") : tr("Internal"));
    placeInternalGroup(psion);
    const bool hp = frondFirmware::isHp360lx(currentDevice());
    internalHeading->setVisible(!magicCap && !newton && !hp && !ipaq210 && !frondFirmware::isRx5915(currentDevice()) &&
                               (!zaurus || internalFlash || frondFirmware::hasZaurusMicrodrive(currentDevice())) && (!psion || sisInstall));
    const bool diablo = n800 || n810;
    internalButton->setVisible(!magicCap && !newton && (diablo || runningRules::internalFiles(currentDevice())));
    internalButton->setEnabled(!diablo && enabled && !internalFiles);
    internalButton->setToolTip(diablo ? tr("Use Diablo’s File Manager.") : QString());
    psionBackupButton->setVisible(sisInstall);
    psionRestoreButton->setVisible(sisInstall);
    psionBackupButton->setEnabled(enabled && !internalFiles && !internalJob.active);
    psionRestoreButton->setEnabled(enabled && !internalFiles && !internalJob.active);
    const bool palmBackups = runningRules::palmBackups(currentDevice());
    for (auto* button : {palmBackupButton, palmRestoreButton}) {
        button->setVisible(diablo || n900 || palmBackups || x51v || internalFlash);
        button->setEnabled(palmBackups && enabled && !internalFiles && !internalJob.active && !palmBackup.active);
        button->setToolTip(internalFlash ? tr("Use Backup/Restore in Qtopia.") : x51v ? tr("Guest backup and restore are unavailable.") : diablo ? tr("Use Diablo’s Backup.") : n900 ? tr("Use Fremantle’s Backup.") : QString());
    }
    zaurusUsbDrivePanel->setVisible(deviceTypeIsSpitz5(int(currentDevice())) || frondFirmware::isTosa(currentDevice()));
    zaurusUsbDrivePanel->setEnabled(enabled);
    zaurusUsbDriveState->setText(!zaurusUsbDriveKnown ? tr("Not known") :
                                 zaurusUsbDriveAttached ? tr("Read-only") : tr("No drive"));
    zaurusUsbDriveRetry->setVisible(!zaurusUsbDriveKnown);
    zaurusUsbDriveInsert->setVisible(zaurusUsbDriveKnown && !zaurusUsbDriveAttached);
    zaurusUsbDriveInsert->setEnabled(bool(peripherals.usbHost("drive", "off", zaurusUsbCableAttached)));
    zaurusUsbDriveEject->setVisible(zaurusUsbDriveKnown && zaurusUsbDriveAttached);
    ipaqUsbHostPanel->setVisible(!zaurus && (ipaq210 || frondFirmware::runs(currentDevice(), DeviceHardware5::usbHost)));
    const auto dock = ipaqUsbHostState.section(' ', 0, 0);
    ipaqUsbHost->setCurrentIndex(ipaqUsbHost->findData(dock));
    ipaqUsbHost->setEnabled(enabled && !dock.isEmpty());
    const bool jornada820 = int(currentDevice()) == deviceTypeHpJornada820;
    const auto choices = peripherals.usbChoices(dock.toStdString(), false);
    for (int row = 1; row < ipaqUsbHost->count(); ++row) {
        const auto name = ipaqUsbHost->itemData(row).toString().toStdString();
        offerMode(ipaqUsbHost, name.c_str(), std::find(choices.begin(), choices.end(), name) != choices.end() ||
                                              (diablo && name == "printer" && dock == "off"));
    }
    if (auto* form = qobject_cast<QFormLayout*>(ipaqUsbHostPanel->layout()))
        if (auto* label = qobject_cast<QLabel*>(form->labelForField(ipaqUsbHost)))
            label->setText(diablo || jornada820 ? tr("USB host") : tr("USB dock"));
    if (auto* model = qobject_cast<QStandardItemModel*>(ipaqUsbHost->model())) {
        auto* printer = model->item(ipaqUsbHost->findData("printer"));
        printer->setToolTip(diablo ? tr("The stock Diablo kernel has no USB printer driver.") : QString());
        if (diablo) printer->setEnabled(false);
    }
    ipaqUsbHostImage->setVisible(dock == "off" && peripherals.usbHost("drive", "off", false));
    ipaqUsbHostImage->setEnabled(enabled);
    ipaqUsbHostSave->setVisible(dock == "printer");
    ipaqUsbHostSave->setEnabled(enabled && ipaqUsbHostState.section("bytes=", 1).toULongLong() > 0);
    const bool geofox = frondFirmware::isGeofox(currentDevice());
    cfHeading->setText(geofox ? tr("PC Card") : tr("CompactFlash"));
    const bool geofoxModemIn = geofox && geofoxModemState == "modem";
    geofoxModem->setVisible(geofox);
    geofoxModem->setText(geofoxModemIn ? tr("Eject PC Card modem") : tr("Insert PC Card modem"));
    geofoxModem->setEnabled(enabled && (geofoxModemIn ||
        (geofoxModemState == "off" && zaurusCfKnown && !zaurusCfInserted)));
    zaurusCfPanel->setVisible(frondFirmware::hasCompactFlash(currentDevice()));
    tosaJacketPanel->setVisible(frondFirmware::isTosa(currentDevice()));
    const bool jacketReady = enabled && !tosaJacketState.isEmpty() && !tosaJacketCfState.isEmpty();
    const bool jacketAttached = tosaJacketState == "on";
    const bool jacketCardIn = tosaJacketCfState == "inserted";
    const bool jacketCardOut = tosaJacketCfState == "ejected";
    tosaJacketToggle->setChecked(jacketAttached);
    tosaJacketToggle->setEnabled(jacketReady);
    tosaJacketImport->setEnabled(jacketReady && jacketAttached && !jacketCardIn);
    tosaJacketEject->setEnabled(jacketReady && jacketCardIn);
    tosaJacketReinsert->setEnabled(jacketReady && jacketAttached && jacketCardOut);
    tosaJacketExport->setEnabled(jacketReady && jacketCardOut);
    const int springboardType = int(currentDevice());
    springboardPanel->setVisible(running && (deviceTypeIsLego5(springboardType) || deviceTypeIsVzVisor5(springboardType)));
    springboardPanel->setEnabled(enabled);
    zaurusCfPanel->setEnabled(enabled);
    const bool jornada = deviceTypeIsJornada5(int(currentDevice()));
    hpCfSocketRow->setVisible(hp);
    hpPcCardRow->setVisible(hp || jornada);
    const bool sibo = frondFirmware::isSibo(currentDevice());
    const bool siena = int(currentDevice()) == deviceTypePsionSiena;
    siboKeys->setVisible(sibo || netPad);
    netPadPower->setVisible(netPad);
    keysGroup->setVisible(sibo || netPad);
    siboKeys->findChild<QPushButton*>("sibo-on")->setText(siena ? tr("On/Clear") : tr("On/Esc"));
    const bool workabout = deviceTypeIsWorkabout5(int(currentDevice()));
    siboKeys->findChild<QPushButton*>("sibo-backlight")->setVisible(workabout || deviceTypeSiboHasBacklight5(int(currentDevice())));
    for (const auto* name : {"sibo-contrast-down", "sibo-contrast-up"})
        siboKeys->findChild<QPushButton*>(name)->setVisible(sibo && !workabout);
    for (const auto* name : {"sibo-contrast", "sibo-barcode"})
        siboKeys->findChild<QPushButton*>(name)->setVisible(workabout);
    for (const auto* name : {"sibo-on", "sibo-off"})
        siboKeys->findChild<QPushButton*>(name)->setVisible(sibo);
    siboKeys->findChild<QPushButton*>("scan-barcode")->setVisible(workabout || netPad);
    siboSlotB->setVisible(!siena);
    const bool faxSupported = sibo::supportsThreeFax(int(currentDevice()));
    siboFax->setVisible(faxSupported);
    siboFax->setEnabled(enabled && faxFitted);
    siboFax->setToolTip(faxFitted ? tr("Open fax pages in Messaging Centre") : tr("Choose a 3Fax ROM when adding the device."));
    siboKeys->setEnabled(enabled);
    siboStorage->setVisible(sibo);
    siboStorage->setEnabled(enabled);
    const bool doorOpen = siboSsd.value(0) == "open";
    siboDoor->setText(siboSsd.isEmpty() ? (siena ? tr("Read external SSD drive") : tr("Read SSD slots")) : doorOpen ? tr("Close SSD door") : tr("Open SSD door"));
    auto free = siboSsd.mid(3);
    free.removeAll(siboSsd.value(1));
    free.removeAll(siboSsd.value(2));
    for (auto* button : {siboSlotA, siboSlotB}) {
        const bool slotB = button == siboSlotB;
        const auto slot = siena ? tr("External SSD drive") : slotB ? tr("Slot B") : tr("Slot A");
        const auto name = siboSsd.value(slotB ? 2 : 1);
        const bool factory = !slotB && siboFactorySpell;
        button->setText(factory ? tr("%1 · Acorn Spell (protected)").arg(slot)
                               : name.isEmpty() ? tr("%1 · Insert SSD…").arg(slot) : tr("%1 · Eject %2").arg(slot, name));
        button->setEnabled(!factory && doorOpen && (!name.isEmpty() || !free.isEmpty()));
    }
    hpPanelKeys->setVisible(hp);
    hpPanelKeys->setEnabled(enabled);
    if (hp || jornada) {
        const bool adapter = hp && hpCfSocketState == "pc-card";
        const bool modem = hpPcCardState == "modem";
        const bool ethernet = hpPcCardState == "ethernet";
        const bool socketKnown = (jornada || !hpCfSocketState.isEmpty()) && !hpPcCardState.isEmpty();
        if (hp) {
            hpCfAdapter->setChecked(adapter);
            hpCfAdapter->setEnabled(enabled && socketKnown && zaurusCfKnown && !zaurusCfInserted && !modem && !ethernet);
        }
        hpPcModem->setChecked(modem);
        hpPcModem->setEnabled(enabled && socketKnown && !adapter && (modem || hpPcCardState == "off"));
        hpPcEthernet->setChecked(ethernet);
        hpPcEthernet->setEnabled(enabled && socketKnown && !adapter && (ethernet || hpPcCardState == "off"));
    }
    const bool cfNetworkSlot = frondFirmware::hasCfNetworkSlot(currentDevice());
    const bool clieNx73 = frondFirmware::isClieNx73(currentDevice());
    const bool cfNetworkAttached = !zaurusCfNetwork.isEmpty() && zaurusCfNetwork != "off";
    const bool casioCf = int(currentDevice()) == deviceTypeCasioBe300;
    auto showCard = [&](QPushButton* row, const char* name, const QString& attach, const QString& eject) {
        const bool present = casioCf && !cardChange(name, false).isEmpty();
        row->setVisible(casioCf && (present || !cardChange(name, true).isEmpty()));
        row->setText(present ? eject : attach);
    };
    showCard(casioLan, "ethernet", tr("Insert NE2000 Ethernet"), tr("Eject NE2000 Ethernet"));
    showCard(casioModem, "modem", tr("Insert modem"), tr("Eject modem"));
    showCard(casioCamera, "camera", tr("Insert camera"), tr("Eject camera"));
    const bool cfSlotFree = casioCf ? !cardChange("storage", true).isEmpty() : zaurusCfKnown && !zaurusCfInserted && (!cfNetworkSlot || zaurusCfNetwork == "off") &&
                            (!geofox || geofoxModemState == "off");
    zaurusEthernet->setVisible(cfNetworkSlot && !clieNx73 && cfSlotFree);
    zaurusEthernet->setText(ipaq210 ? tr("Insert Socket Low Power Ethernet") : tr("Insert Billionton BIL-10BT Ethernet"));
    zaurusWifi->setVisible(cfNetworkSlot && (zaurus || clieNx73) && cfSlotFree);
    zaurusWifi->setText(clieNx73 ? tr("Insert Sony PEGA-WL110 Wi-Fi") : tr("Insert D-Link DCF-660W Wi-Fi"));
    zaurusCfNetworkEject->setVisible(cfNetworkAttached && !casioCf);
    zaurusCfReconnect->setVisible(cfNetworkAttached && zaurusCfNetworkStatus == "offline");
    zaurusCfState->setText(casioCf && casioCameraState == "in" ? tr("Camera inserted") :
                           casioCf && casioModemState == "in" ? tr("Modem inserted") :
                           casioCf && cfNetworkAttached ? tr("NE2000 Ethernet") :
                           geofoxModemIn ? tr("Modem inserted") :
                           zaurusCfNetwork == "ne2000" ? tr("Socket Low Power Ethernet") :
                           zaurusCfNetwork == "ethernet" ? ipaq210 ? tr("CF Ethernet") : tr("Billionton BIL-10BT Ethernet") :
                           zaurusCfNetwork == "wifi" ? clieNx73 ? tr("Sony PEGA-WL110 Wi-Fi") : tr("D-Link DCF-660W Wi-Fi") :
                           !zaurusCfKnown ? tr("Not known") : !zaurusCfPresent ? tr("No card")
                           : zaurusCfInserted ? tr("Inserted") : tr("Ejected"));
    zaurusCfRetry->setVisible(!zaurusCfKnown ||
                             (casioCf && (casioCameraState.isEmpty() || casioModemState.isEmpty() || zaurusCfNetwork.isEmpty())) || (geofox && geofoxModemState.isEmpty()) ||
                             (cfNetworkSlot && zaurusCfNetwork.isEmpty()) ||
                             (zaurusCfPresent && !zaurusCfProtectKnown));
    zaurusCfAttach->setText(zaurusCfPresent ? tr("Replace image…") : tr("Import image…"));
    cfCreate->setVisible(cfSlotFree);
    zaurusCfAttach->setVisible(cfSlotFree);
    zaurusCfReinsert->setVisible(zaurusCfPresent && cfSlotFree);
    zaurusCfEject->setVisible(zaurusCfInserted);
    zaurusCfFiles->setVisible(zaurusCfPresent && (cfSlotFree || (!zaurus && zaurusCfInserted)));
    zaurusCfExport->setVisible(zaurusCfPresent && cfSlotFree);
    zaurusCfProtect->setVisible(zaurusCfPresent && !cfNetworkAttached && !geofoxModemIn &&
                                (!casioCf || cfSlotFree || zaurusCfInserted));
    zaurusCfProtect->setEnabled(zaurusCfProtectKnown && !zaurusCfInserted);
    installBenchAction->setEnabled(enabled && guest);
    hardResetButton->setEnabled(runningRules::hardResetEnabled(enabled, traits));
    hardResetButton->setToolTip(traits.hardReset ? QString() : frondFirmware::hardwareReason());
    const bool cfOnly = frondFirmware::hasCompactFlash(currentDevice()) && !supported;
    const bool pendingStorage = frondFirmware::isTungstenSlider(currentDevice()) && !supported;
    storageHeading->setVisible((!cfOnly && supported) || pendingStorage);
    storageHeading->setEnabled(supported);
    sdStatus->setEnabled(supported);
    const bool known = sdKnown && running && supported;
    palmWifiCard->setVisible(known && (palmWifiAvailable || palmWifiInserted));
    palmWifiCard->setEnabled(enabled && !cardInserted);
    palmWifiCard->setText(palmWifiInserted ? tr("Eject Palm Wi-Fi Card") : tr("Insert Palm Wi-Fi Card"));
    const auto storageReason = frondFirmware::hardwareReason();
    storageHeading->setToolTip(pendingStorage ? storageReason : QString());
    sdStatus->setToolTip(pendingStorage ? storageReason : QString());
    sdStatus->setText(pendingStorage ? (memoryStick ? tr("Memory Stick") : tr("SD card")) : !known ? tr("Not known") : !cardPresent ? tr("No card") : cardInserted ? tr("Inserted") : tr("Ejected"));
    // The picker button already says "No card" or the card's name, and Eject shows it's in.
    sdStatus->setVisible(pendingStorage || (!cfOnly && supported && (!known || (cardPresent && !cardInserted))));
    sdReinsert->setVisible(known && cardPresent && !cardInserted);
    sdExchange->setVisible(known && cardPresent && (!zaurus || !cardInserted));
    sdEject->setVisible(known && cardInserted);
    sdExport->setVisible(known && cardPresent && !cardInserted);
    const bool zodiac = frondFirmware::isZodiac(runningDevice);
    const bool sdWriteProtection = deviceProfileSdWriteProtection5(int(runningDevice));
    sdRetry->setVisible(!pendingStorage && (!known || ((memoryStick || sdWriteProtection) && cardPresent && !protectionKnown)));
    cardPick->setVisible(known && (!pcCard || (!cardInserted && pcSlotFree)));
    const auto pickedName = known ? runningCardName() : QString();
    cardPick->setText(pickedName.isEmpty() || pickedName == tr("No card") ? tr("Insert card…") : pickedName);
    if (pcCard && cardPresent && !cardInserted && !pcSlotFree) sdReinsert->hide();
    sdImport->setVisible(known && !cardPresent && supported);
    // A linked card held by another machine, or free to go in.
    const auto slot = running ? frondCards::readSlot(runningMachineDir()) : frondCards::Slot{};
    QString linkedText;
    bool linkedFree = false;
    if (known && !cardPresent && !slot.link.isEmpty()) {
        frondCards::Card card;
        const auto library = frondCards::libraryFor(sessionFolder());
        if (frondCards::readCard(frondCards::entryDir(library, slot.link), &card)) {
            linkedFree = QFileInfo(frondCards::entryDir(library, slot.link) + '/' + frondCards::fileOfKind(card.kind)).isFile();
            linkedText = linkedFree ? tr("%1 is free").arg(card.name)
                                    : card.machine.isEmpty() ? tr("%1 is in another machine").arg(card.name) : tr("%1 is in %2").arg(card.name, card.machine);
        }
    }
    if (running && !slot.link.isEmpty() && linkedWatcherId != slot.link) {
        linkedWatcherId = slot.link;
        linkedWatcher = std::make_unique<frondCards::FreeWatcher>(frondCards::libraryFor(sessionFolder()), slot.link, [this](bool) { refresh(); });
    }
    linkedState->setText(linkedText);
    linkedState->setVisible(!linkedText.isEmpty() && supported);
    linkedInsert->setVisible(linkedFree && supported);
    sdUnlink->setVisible(known && !slot.link.isEmpty() && supported);
    sdUnlink->setEnabled(enabled);
    for (auto* b : {cardPick, sdImport, sdReinsert, sdExchange, sdEject, sdExport, sdRetry, linkedInsert}) {
        if (!supported) b->setVisible(false);
        b->setEnabled(enabled && supported);
    }
    if (cfModemBlocks(0)) {
        for (auto* b : {cardPick, sdImport, sdReinsert, linkedInsert}) b->setEnabled(false);
    }
    if (zaurus && cardInserted) cardPick->setEnabled(false);
    if (palmWifiInserted) {
        sdStatus->hide();
        linkedState->hide();
        for (auto* b : {cardPick, sdImport, sdReinsert, sdExchange, sdEject, sdExport, sdRetry, linkedInsert})
            b->hide();
    }
    // A frond-68k card still linked from where an older Frond kept it (it couldn't be moved into
    // Cards) can be ejected, put back and exported, but not changed or opened in Files.
    const auto oldPlace = [&](int n) { return m68k && running && present(n) && frondCards::cardFileIn(runningMachineDir(), n).isEmpty(); };
    if (oldPlace(0)) { for (auto* b : {cardPick, sdExchange, sdImport}) b->setEnabled(false); sdUnlink->setVisible(false); }
    // Slot 2, as slot 1 above.
    const bool known2 = sd2Known && running && second;
    storage2Heading->setVisible(second);
    storage2Heading->setText(n810 ? tr("Internal Storage") : tr("Card 2"));
    sd2Status->setText(n810 ? tr("2 GB") :
                      !known2 ? tr("Not known") : !card2Present ? tr("No card") : card2Inserted ? tr("Inserted") : tr("Ejected"));
    sd2Status->setToolTip(n810 ? tr("Use Diablo’s File Manager.") : QString());
    sd2Status->setVisible(second && (n810 || !known2 || (card2Present && !card2Inserted)));
    sd2Reinsert->setVisible(second && known2 && card2Present && !card2Inserted);
    sd2Exchange->setVisible(second && known2 && card2Present);
    sd2Eject->setVisible(second && known2 && card2Inserted);
    sd2Export->setVisible(second && known2 && card2Present && !card2Inserted);
    sd2Retry->setVisible(second && (!known2 || (zodiac && card2Present && !protection2Known)));
    card2Pick->setVisible(second && known2);
    const auto picked2Name = known2 ? runningCardName(1) : QString();
    card2Pick->setText(picked2Name.isEmpty() || picked2Name == tr("No card") ? tr("Insert card…") : picked2Name);
    sd2Import->setVisible(second && known2 && !card2Present);
    const auto slot2 = running && second ? frondCards::readSlot(runningMachineDir(), 1) : frondCards::Slot{};
    QString linked2Text;
    bool linked2Free = false;
    if (known2 && !card2Present && !slot2.link.isEmpty()) {
        frondCards::Card card;
        const auto library = frondCards::libraryFor(sessionFolder());
        if (frondCards::readCard(frondCards::entryDir(library, slot2.link), &card)) {
            linked2Free = QFileInfo(frondCards::entryDir(library, slot2.link) + '/' + frondCards::fileOfKind(card.kind)).isFile();
            linked2Text = linked2Free ? tr("%1 is free").arg(card.name)
                                      : card.machine.isEmpty() ? tr("%1 is in another machine").arg(card.name) : tr("%1 is in %2").arg(card.name, card.machine);
        }
    }
    if (running && !slot2.link.isEmpty() && linked2WatcherId != slot2.link) {
        linked2WatcherId = slot2.link;
        linked2Watcher = std::make_unique<frondCards::FreeWatcher>(frondCards::libraryFor(sessionFolder()), slot2.link, [this](bool) { refresh(); });
    }
    linked2State->setText(linked2Text);
    linked2State->setVisible(second && !linked2Text.isEmpty());
    linked2Insert->setVisible(second && linked2Free);
    sd2Unlink->setVisible(second && known2 && !slot2.link.isEmpty());
    sd2Unlink->setEnabled(enabled);
    for (auto* b : {card2Pick, sd2Import, sd2Reinsert, sd2Exchange, sd2Eject, sd2Export, sd2Retry, linked2Insert}) b->setEnabled(enabled && second);
    if (cfModemBlocks(1)) {
        for (auto* b : {card2Pick, sd2Import, sd2Reinsert, linked2Insert}) b->setEnabled(false);
    }
    if (oldPlace(1)) { for (auto* b : {card2Pick, sd2Exchange, sd2Import}) b->setEnabled(false); sd2Unlink->setVisible(false); }
    if (n810) for (auto* b : {card2Pick, sd2Import, sd2Reinsert, sd2Exchange, sd2Eject, sd2Export,
                              sd2Retry, linked2Insert, sd2Unlink}) b->hide();
    // frond-68k's stick takes its protection from Cards when it goes in.
    cardReadOnly->setVisible((memoryStick || sdWriteProtection) && supported && known && cardPresent && !m68k);
    cardReadOnly->setEnabled(enabled && protectionKnown && !cardInserted);
    card2ReadOnly->setVisible(zodiac && known2 && card2Present);
    card2ReadOnly->setEnabled(enabled && protection2Known && !card2Inserted);
    runningRules::State state;
    state.ready = enabled;
    state.running = running;
    if (holdKnown) state.hold = holdOn;
    state.phonePowered = phonePowered;
    state.keyboardAttached = keyboard->isChecked();
    if (gamepadState == "attached" || gamepadState == "detached") state.gamepad = gamepadState == "attached";
    if (gamepadState == "busy") state.gamepad = false;
    state.gamepadBusy = gamepadState == "busy";
    state.beamOff = irda->currentData() == "off";
    state.microphone = microphoneArmed ? "on" : microphoneState->text().isEmpty() ? "off" : "off " + microphoneState->text();
    state.network = network->currentData().toString();
    if (frondFirmware::secureWifi(currentDevice())) {
        state.separateWifiSecurity = networkModes.isEmpty();
        if (state.separateWifiSecurity || state.network == "wireless") {
            state.wifiDevice = currentDevice();
            state.wifiSecurityModes = frondFirmware::wifiSecurityModes(currentDevice());
            state.wifiSecurity = runningPreferences.wifiSecurity;
        }
    }
    const bool lindaSerial = frondFirmware::isLinda(runningDevice) && runningPreferences.serial != "off";
    state.pcLinkUse = lindaSerial ? tr("Serial port in use")
                    : !nokiaLinkJob.isEmpty() ? tr("PC Link in use")
                    : deviceTypeIsSpitz5(int(runningDevice)) && zaurusUsbDriveAttached ? tr("USB flash drive inserted")
                    : zaurusUsbCableAttached ? tr("USB cable connected") : QString();
    const bool runningPoodle = deviceTypeIsPoodle5(int(runningDevice));
    state.updateAvailable = !runningPoodle && zaurusUpdateState == "available";
    state.updateKnown = runningPoodle || !zaurusUpdateState.isEmpty();
    state.barShown = runningBar->barShown();
    state.touchHidden = touchHiddenNow;
    state.screenOnly = runningPreferences.screenOnly;
    state.embedded = embedded;
    state.fullScreen = fullScreenOn;
    QList<QPair<QString, QString>> modes;
    for (int i = 0; i < network->count(); i++) modes << qMakePair(network->itemData(i).toString(), network->itemText(i));
    updateBarMachine();
    // The bar's card icon follows slot 1, or slot 2 when slot 1 is empty.
    const bool primaryPresent = cardPresent || palmWifiInserted;
    const bool iconSecond = second && known2 && card2Present && !(known && primaryPresent);
    runningBar->apply(traits, state, iconSecond ? runningRules::cardIcon(true, true, true, card2Inserted)
                                                : runningRules::cardIcon(supported, known, primaryPresent,
                                                                         cardInserted || palmWifiInserted),
                      caps.sound && runningPreferences.audio, modes);
    const bool syncButton = frondDesktopSync::startsFromBar(currentDevice());
    const auto syncLabel = newton ? tr("Sync") : !syncButton ? QString() :
                           protocol == frondDesktopSync::Protocol::geos ? tr("Receive contacts") :
                           protocol == frondDesktopSync::Protocol::hotSync ? tr("HotSync") :
                           protocol == frondDesktopSync::Protocol::activeSync ? tr("ActiveSync") :
                           protocol == frondDesktopSync::Protocol::psion || protocol == frondDesktopSync::Protocol::magicCap ||
                           protocol == frondDesktopSync::Protocol::newton || protocol == frondDesktopSync::Protocol::pcLink ? tr("Sync") : QString();
    runningBar->setSyncButton(syncLabel, protocol == frondDesktopSync::Protocol::activeSync ? "activesync" : "hotsync",
                              syncAvailable && !syncRunning && nokiaLinkJob.isEmpty() && enabled && !outOfCradle() &&
                              (protocol != frondDesktopSync::Protocol::magicCap || magicCapPackage), dockReason);
    if (barFloats()) showOverlayBar(overlayBarShown && (fullScreenOn || runningBar->barShown()));
    else runningBar->setVisible(running && runningBar->barShown());
}
// The panel's width: 300 px at the usual font, wider for a larger one.
int MainWindow::panelWidthNow() const { return std::max(runningRules::panelWidth, fontMetrics().averageCharWidth() * 42); }
void MainWindow::notify(const QString& text, int ms) {
    if (client.running()) runningBar->say(text, ms);
    else statusBar()->showMessage(text);
}
void MainWindow::togglePanel(int page) { panels->open(panels->current() == page ? -1 : page); }
void MainWindow::panelChanged(int page) {
    runningBar->setOpenPanel(page);
    if (fullScreenOn) {
        placeOverlays();
        if (page < 0 && overlayBarShown) overlayTimer->start();
    }
    if (page != 0 && appsRetryTimer) appsRetryTimer->stop();
    if (page == 0) { appsStale = true; listApps(); }
    setPanelOpen(page >= 0);
}
// Embedded, the panel opens at the right of the Palm and the window grows by its width. Without
// the embedding the window is as wide as a panel needs and as tall as the bar and the open panel.
void MainWindow::setPanelOpen(bool open) {
    const bool changed = open != panelWasOpen;
    panelWasOpen = open;
    if (embedded) {
        panels->setFixedWidth(panelWidthNow());
        // Showing the panel can already stretch the window to the layout's minimum, so opening
        // starts from the width the window had without it.
        if (changed && client.running() && !isMaximized() && !isFullScreen()) {
            // The layout's minimum width drops with the panel; settle it before shrinking.
            runArea->layout()->invalidate();
            centralWidget()->layout()->invalidate();
            if (layout()) { layout()->invalidate(); layout()->activate(); }
            // The Palm follows the window, so a window that would pass the screen edge is held to it and the Palm shrinks to fit.
            if (open) {
                const auto* screen = windowHandle() && windowHandle()->screen() ? windowHandle()->screen() : QGuiApplication::primaryScreen();
                const int room = screen ? screen->availableGeometry().width() - (frameGeometry().width() - width()) : INT_MAX;
                resize(std::min(runningRules::windowWidth(baseWidth, true, panelWidthNow()), std::max(room, panelWidthNow() + 1)), height());
            }
            else {
                // The layout's minimum width settles after the panel is gone.
                // A window held to the screen goes back to the width it had without the panel.
                const int target = std::max(1, width() >= baseWidth + panelWidthNow() ? width() - panelWidthNow() : baseWidth);
                QTimer::singleShot(0, this, [this, target] {
                    if (client.running() && embedded && !panelWasOpen && !isMaximized() && !isFullScreen()) resize(target, height());
                });
            }
        }
        return;
    }
    fitWindow();
}
void MainWindow::fitWindow() {
    if (!client.running() || isMaximized() || isFullScreen() || embedded) return;
    panels->setMinimumHeight(panels->isVisibleTo(this) ? 420 : 0);
    if (layout()) layout()->activate();
    centralWidget()->layout()->activate();
    resize(480, 1);
    // The layout's minimum height settles after the panel is gone.
    QTimer::singleShot(0, this, [this] { if (client.running() && !isMaximized() && !isFullScreen() && !embedded) resize(480, 1); });
}
// Full screen is only for the embedded Palm. The menu bar goes, the bar and an open panel float
// over the Palm (native windows of the main window, so they stack above the embedded one) and the Palm fits the screen.
void MainWindow::toggleFullScreen() {
    if (fullScreenOn) leaveFullScreen();
    else enterFullScreen();
}
void MainWindow::enterFullScreen() {
    if (fullScreenOn || !client.running() || !embedded) return;
    fullScreenOn = true;
    fullScreenWasMaximized = isMaximized();
    fullScreenReturnSize = QSize(panelWasOpen ? baseWidth : width(), height());
    menuBar()->hide();
    removeToolBar(runningBar);
    for (QWidget* w : {static_cast<QWidget*>(runningBar), static_cast<QWidget*>(panels)}) {
        w->setParent(this);
        w->setAttribute(Qt::WA_NativeWindow);
        w->setAutoFillBackground(true);
    }
    bodyLayout->removeWidget(panels);
    barHandle->hide();
    showFullScreen();
    // Full screen takes the desktop's shortcuts, so Ctrl+F1 to F8 and Ctrl+Esc reach the Dana.
    if (frondFirmware::isDana(runningDevice)) send("keyboard-grab", "on");
    overlayBarShown = true;
    panels->setVisible(panels->current() >= 0);
    refresh();
    placeOverlays();
    overlayTimer->start();
}
void MainWindow::leaveFullScreen() {
    if (!fullScreenOn) return;
    // A panel left open would squeeze the Palm in the smaller window.
    panels->open(-1);
    fullScreenOn = false;
    if (frondFirmware::isDana(runningDevice)) send("keyboard-grab", "off");
    overlayTimer->stop();
    edgeTimer->stop();
    panels->setParent(runArea);
    bodyLayout->addWidget(panels);
    panels->setVisible(panels->current() >= 0);
    if (!barFloating) addToolBar(Qt::TopToolBarArea, runningBar);
    else overlayTimer->start();
    menuBar()->show();
    if (fullScreenWasMaximized) showMaximized();
    else {
        // The window manager brings back the size from before full screen, which is wider by a
        // panel when one was open then.
        showNormal();
        if (fullScreenReturnSize.width() > 0) resize(fullScreenReturnSize);
    }
    refresh();
}
void MainWindow::showOverlayBar(bool on) {
    overlayBarShown = on;
    runningBar->setVisible(on);
    if (on) edgeTimer->stop();
    else if (barFloats() && edgeReveals()) edgeTimer->start();
    placeOverlays();
}
bool MainWindow::barFloats() const {
    return fullScreenOn || barFloating;
}
// The pointer brings the floating bar back: in full screen always, in a window while the bar isn't hidden.
bool MainWindow::edgeReveals() const {
    return fullScreenOn || runningBar->barShown();
}
// Auto-hide with the Palm embedded in a window: the bar leaves the tool bar area and floats over the
// Palm's top edge as its own native window, like in full screen; the handle above the Palm brings it back.
void MainWindow::setBarFloating(bool on) {
    if (on == barFloating) return;
    barFloating = on;
    if (fullScreenOn) return;
    if (on) {
        removeToolBar(runningBar);
        runningBar->setParent(this);
        runningBar->setAttribute(Qt::WA_NativeWindow);
        runningBar->setAutoFillBackground(true);
        overlayBarShown = runningBar->barShown();
        overlayTimer->start();
    } else {
        overlayTimer->stop();
        edgeTimer->stop();
        addToolBar(Qt::TopToolBarArea, runningBar);
    }
    refresh();
    placeOverlays();
}
void MainWindow::placeOverlays() {
    if (!barFloats()) return;
    // Each is its own X window, so the raise goes to the window; the Palm's goes first.
    const auto raise = [](QWidget* w) { if (w->windowHandle()) w->windowHandle()->raise(); else w->raise(); };
    palmHolder->raisePalm();
    const auto area = runArea->size();
    const auto origin = runArea->mapTo(this, QPoint(0, 0));
    // In a window the bar spans the Palm only; the panel beside it stays clear.
    runningBar->setGeometry(origin.x(), origin.y(), fullScreenOn ? area.width() : palmHolder->width(), runningBar->height());
    if (!fullScreenOn) {
        if (overlayBarShown) raise(runningBar);
        return;
    }
    if (panels->current() >= 0) {
        panels->setGeometry(runningRules::overlayPanel(area, overlayBarShown ? runningBar->height() : 0, panelWidthNow()).translated(origin));
        raise(panels);
    }
    if (overlayBarShown) raise(runningBar);
}
bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (barFloats()) {
        if (watched == runningBar && event->type() == QEvent::Enter) overlayTimer->stop();
        else if (watched == runningBar && event->type() == QEvent::Leave) overlayTimer->start();
        else if (watched == runArea && event->type() == QEvent::Resize) QTimer::singleShot(0, this, &MainWindow::placeOverlays);
    }
    return QMainWindow::eventFilter(watched, event);
}
// Shows or hides the bar, keeps the choice in the machine's settings and keeps the Palm's size.
void MainWindow::setBarShown(bool shown) {
    if (shown == runningBar->barShown()) return;
    runningBar->setBarShown(shown);
    runningPreferences.barShown = shown;
    if (!sessionPath.isEmpty() && client.running())
        if (const auto error = frondSessions::writePreferences(sessionPath, runningPreferences); !error.isEmpty()) failure(error);
    if (barFloats()) {
        // Floating, the bar takes no room: the handle brings it back.
        showOverlayBar(shown);
        if (shown) overlayTimer->start();
        refresh();
        return;
    }
    barHandle->setVisible(client.running() && !shown && !touchHiddenNow);
    if (embedded && !isMaximized() && !isFullScreen()) {
        const int change = runningBar->height() - runningRules::handleHeight;
        resize(width(), height() + (shown ? change : -change));
    }
    refresh();
}
// After the window-id reply and the window-show it may need. The core started fitted for the
// embedding; on its own it goes back to following the Palm's size (Rotate, keyboard, jog).
// frond-68k can't change that live and has no rotation.
void MainWindow::afterEmbedding() {
    if (!embedded && !stopping && !frondFirmware::runs68k(runningDevice) &&
        !frondFirmware::caseFitsWindow(runningDevice) && send("display", "fit=none")) {
        fitOffPending = true;
        return;
    }
    if (stopping) save();
    else afterDevice();
}
// The window-id reply. An X11 or Windows id is wrapped and shown under the bar; anything else leaves the
// core's own window and the bar-only window as they are.
void MainWindow::embedReply(bool ok, const QString& message) {
    const auto id = ok ? runningRules::parseWindowId(message, QGuiApplication::platformName()) : 0;
    embedded = id && palmHolder->embed(id);
    if (!embedded) {
        log->appendPlainText(!ok || !id ? tr("The device stays in its own window: %1").arg(message)
                                        : tr("The device stays in its own window: window %1 couldn't be embedded.").arg(id));
        // A hidden bar couldn't be brought back there; the saved choice stays for the next embedding.
        runningBar->setBarShown(true);
        refresh();
        return;
    }
    panels->setMinimumHeight(0);
    panels->setFixedWidth(panelWidthNow());
    palmHolder->show();
    setBarFloating(runningPreferences.barMode == QLatin1String("autohide"));
    if (fullScreenOn && frondFirmware::isDana(runningDevice)) send("keyboard-grab", "on");
    if (!isMaximized() && !isFullScreen()) {
        if (layout()) layout()->activate();
        centralWidget()->layout()->activate();
        auto size = sizeHint().expandedTo(minimumSizeHint());
        const auto* screen = windowHandle() ? windowHandle()->screen() : QGuiApplication::primaryScreen();
        if (screen && !screen->availableGeometry().isEmpty()) size = size.boundedTo(screen->availableGeometry().size());
        resize(size);
    }
    refresh();
}
QString MainWindow::appTouchControls() const {
    const auto value = settings.value("touchControls", "controller").toString();
    return frondSessions::touchControlsValid(value) ? value : QStringLiteral("controller");
}
void MainWindow::applyTouchControls() {
    const bool hidden = frondSessions::touchHidden(runningPreferences.touchControls, appTouchControls(), controllerConnected);
    if (hidden == touchHiddenNow) return;
    touchHiddenNow = hidden;
    sendButtons();
    refresh();
}
// Sends buttons= when the wanted state differs from what the core has. A busy core gets it once the
// current request is done (the result handler calls this again).
void MainWindow::sendButtons() {
    const bool hidden = buttonsHidden();
    if (hidden == buttonsHiddenSent || !client.running() || stopping || !client.available()) return;
    if (send("display", QStringLiteral("buttons=") + (hidden ? "off" : "on"))) buttonsHiddenSent = hidden;
}
// What follows the device name: the first state questions, in the order the window needs them.
// A display setting changed in the panel: kept in the machine settings, then sent to the core. With
// nothing named it only shows the settings in the controls.
void MainWindow::liveDisplay(const QString& what) {
    if (what.isEmpty() || !client.available()) {
        const QSignalBlocker a(sizeSlider), b(smoothToggle), m(mipsToggle), c(keyboardShow), d(jogBox), e(speedBox), f(jogLandscapeBox);
        sizeSlider->setValue(runningPreferences.scale);
        smoothToggle->setChecked(runningPreferences.smooth);
        mipsToggle->setChecked(runningPreferences.showMips);
        updateMips();
        keyboardShow->setChecked(runningPreferences.showKeyboard);
        screenOnlyToggle->setChecked(runningPreferences.screenOnly);
        {
            const QSignalBlocker g(psionModelBox), h(rumbleToggle), i(fastAudioToggle);
            psionModelBox->setCurrentIndex(runningPreferences.mako ? 1 : 0);
            rumbleToggle->setChecked(runningPreferences.rumble);
            fastAudioToggle->setChecked(runningPreferences.fastAudio && frondAudio::lowLatencyAvailable(currentDevice()));
        }
        const int jog = jogBox->findData(int(runningPreferences.jogControls));
        jogBox->setCurrentIndex(jog >= 0 ? jog : jogBox->findData(int(frondSessions::JogControls::screen)));
        jogLandscapeBox->setCurrentIndex(std::max(0, jogLandscapeBox->findData(int(runningPreferences.jogLandscape))));
        speedBox->setCurrentIndex(std::max(0, speedBox->findData(frondSessions::speedForCore(
            runningPreferences, frondFirmware::runs68k(currentDevice())))));
        return;
    }
    auto prefs = runningPreferences;
    QString command = "display", argument;
    const auto onOff = [](bool on) { return on ? QStringLiteral("on") : QStringLiteral("off"); };
    if (what == "size") prefs.scale = sizeSlider->value();
    else if (what == "smooth") { prefs.smooth = smoothToggle->isChecked(); argument = "smooth=" + onOff(prefs.smooth); }
    else if (what == "mips") {
        prefs.showMips = mipsToggle->isChecked();
        if (const auto error = frondSessions::writePreferences(sessionPath, prefs); !error.isEmpty()) { liveDisplay({}); return failure(error); }
        runningPreferences = prefs;
        updateMips();
        return;
    }
    else if (what == "keyboard") { prefs.showKeyboard = keyboardShow->isChecked(); argument = "keyboard=" + onOff(prefs.showKeyboard); }
    else if (what == "screenOnly") prefs.screenOnly = screenOnlyToggle->isChecked();
    else if (what == "rumble") { prefs.rumble = rumbleToggle->isChecked(); command = "rumble"; argument = onOff(prefs.rumble); }
    else if (what == "jog") {
        prefs.jogControls = frondSessions::JogControls(jogBox->currentData().toInt());
        argument = "jog=" + frondSessions::jogControlsName(prefs.jogControls);
    } else if (what == "jogLandscape") {
        prefs.jogLandscape = frondSessions::JogLandscape(jogLandscapeBox->currentData().toInt());
        argument = "jog-landscape=" + frondSessions::jogLandscapeName(prefs.jogLandscape);
    } else if (what == "speed") {
        frondSessions::setSpeed(&prefs, speedBox->currentData().toString());
        command = "speed"; argument = frondSessions::speedName(prefs);
    }
    if (const auto error = frondSessions::writePreferences(sessionPath, prefs); !error.isEmpty()) { liveDisplay({}); return failure(error); }
    const int oldScale = resolvedScale;
    const auto before = runningPreferences;
    runningPreferences = prefs;
    if (what == "size") {
        // The core follows the window, so the window is what changes size.
        const int next = sizeQuartersFor(prefs, currentDevice());
        if (embedded && !isMaximized() && !isFullScreen() && oldScale != next) {
            const auto now = palmHolder->size(), target = runningRules::scaledPalm(now, oldScale, next);
            resize(width() + target.width() - now.width(), height() + target.height() - now.height());
        }
        resolvedScale = next;
        return;
    }
    if (what == "screenOnly") {
        sendButtons();
        refresh();
        followLayout(oldScale, before);
        return;
    }
    send(command, argument);
    if (what == "keyboard" || what == "jog") followLayout(oldScale, before);
}
// Fit and Whole steps follow the machine's layout: a new layout takes the window to the size the choice gives it.
void MainWindow::followLayout(int oldQuarters, const frondSessions::Preferences& before) {
    if (runningPreferences.scale >= 4) return;
    const auto device = currentDevice();
    const int next = sizeQuartersFor(runningPreferences, device);
    resolvedScale = next;
    if (!embedded || isMaximized() || isFullScreen() || (next == oldQuarters && before.showKeyboard == runningPreferences.showKeyboard &&
            before.jogControls == runningPreferences.jogControls && before.screenOnly == runningPreferences.screenOnly)) return;
    resizeToLayout();
}
// Gives the machine's view its size at the resolved scale.
void MainWindow::resizeToLayout() {
    if (!embedded || isMaximized() || isFullScreen()) return;
    const auto size = deviceWindowSize(currentDevice(), runningPreferences.showKeyboard, runningPreferences.jogControls,
                                       runningPreferences.screenOnly, runningPreferences.netPadPortrait, foldedShut());
    const QSize target(size.width() * resolvedScale / 4, size.height() * resolvedScale / 4), now = palmHolder->size();
    resize(width() + target.width() - now.width(), height() + target.height() - now.height());
}
int MainWindow::sizeQuartersFor(const frondSessions::Preferences& prefs, frondFirmware::Device device) const {
    return sizeChoiceQuarters(prefs.scale, device, prefs.showKeyboard, prefs.jogControls, prefs.screenOnly, prefs.netPadPortrait,
                              foldedShut());
}
// The Battery setting as the core's text. Host mode uses the last host reading; it never reads the host here.
QString MainWindow::batterySpec() const {
    return frondBattery::spec(runningPreferences.batteryMode, runningPreferences.batteryLevel, runningPreferences.batteryCharging,
                              hostBattery, batteryChargingSupported || !batteryKnown);
}
void MainWindow::batteryChanged() {
    auto prefs = runningPreferences;
    prefs.batteryMode = batteryBox->currentData().toString();
    prefs.batteryLevel = batteryLevel->value();
    // A greyed Charging keeps the saved choice; only the text sent drops it.
    if (batteryCharging->isEnabled()) prefs.batteryCharging = batteryCharging->isChecked();
    if (const auto error = frondSessions::writePreferences(sessionPath, prefs); !error.isEmpty()) { showBattery(); return failure(error); }
    runningPreferences = prefs;
    showBattery();
    if (prefs.batteryMode == "host") readHostBattery();
    else applyBattery();
}
// Reads the host's battery on another thread; the reading is sent when it arrives.
void MainWindow::readHostBattery() {
    if (hostWatcher->isRunning()) return;
    hostWatcher->setFuture(QtConcurrent::run([] { return frondBattery::readHost(); }));
}
// Sends the battery text when it differs from the last one sent; tries again shortly if the core is busy.
void MainWindow::applyBattery() {
    if (!client.running() || stopping || !batterySupported) return;
    const auto spec = batterySpec();
    if (spec == batterySent) return;
    const auto request = frondControl::MachineControl(int(runningDevice)).request(
        frondControl::Action::BatterySet, false, spec.toStdString());
    if (!request) return;
    if (client.requestBackground(request.command, QString::fromStdString(request.argument))) { batterySent = spec; return; }
    if (batteryRetry) return;
    batteryRetry = true;
    QTimer::singleShot(500, this, [this] { batteryRetry = false; applyBattery(); });
}
void MainWindow::batteryTick() {
    if (!client.running() || stopping) return;
    if (frondFirmware::isRita(runningDevice) && ritaFlip.isEmpty() && client.requestBackground("rita-flip")) return;
    if (frondFirmware::isH4350(runningDevice) && h4350BatteryDoorState.isEmpty())
        client.requestBackground("ipaq-battery-door");
    else if (!batteryKnown) {
        const auto query = frondControl::MachineControl(int(runningDevice)).request(frondControl::Action::Battery);
        if (query) client.requestBackground(query.command);
    } else if (runningPreferences.batteryMode == "host") readHostBattery();
}
// Shows the setting in the controls.
void MainWindow::showBattery() {
    const QSignalBlocker a(batteryBox), b(batteryLevel), c(batteryCharging);
    const auto& mode = runningPreferences.batteryMode;
    batteryBox->setCurrentIndex(std::max(0, batteryBox->findData(mode)));
    batteryLevel->setValue(runningPreferences.batteryLevel);
    batteryLevelLabel->setText(tr("Level: %1").arg(runningPreferences.batteryLevel));
    batteryCharging->setChecked(runningPreferences.batteryCharging);
    const bool externalPower = frondControl::MachineControl(int(runningDevice)).externalPowerLabel();
    const bool level = mode == "level";
    batteryLevelLabel->setVisible(level);
    batteryLevel->setVisible(level);
    batteryCharging->setVisible(mode != "host");
    const bool on = client.available() && batteryKnown && batterySupported;
    for (QWidget* w : {static_cast<QWidget*>(batteryBox), static_cast<QWidget*>(batteryLevel)}) w->setEnabled(on);
    batteryCharging->setEnabled(on && batteryChargingSupported);
    batteryCharging->setText(externalPower ? tr("External power") : tr("Charging"));
    if (on && !batteryChargingSupported) batteryCharging->setText(batteryCharging->text() + QStringLiteral(" (%1)").arg(frondFirmware::hardwareReason()));
}
// The speed readout: polled once a second while it is on, for an ARM device that is up and idle.
// The reply starts "312.00 MHz, limit ...".
void MainWindow::updateMips() {
    const bool wanted = runningPreferences.showMips && client.running() && !frondFirmware::runs68k(runningDevice);
    if (!wanted) {
        mipsTimer->stop();
        palmHolder->setMips({});
        if (!speedText.isEmpty()) { speedText.clear(); updateBarMachine(); }
        return;
    }
    if (!mipsTimer->isActive()) { mipsTimer->start(); pollMips(); }
}
void MainWindow::pollMips() {
    // It doesn't use the request slot, so it never holds up or drops anything the user does.
    if (!client.running() || stopping || QApplication::activeModalWidget()) return;
    client.requestBackground("speed-state");
}
// The Camera choices: the test pattern, a picture, and one entry per V4L2 capture device (greyed when there are none).
void MainWindow::fillCamera() {
    const QSignalBlocker blocked(cameraBox);
    const auto current = cameraBox->currentData().toString();
    cameraBox->clear();
    cameraBox->addItem(tr("Test pattern"), "pattern");
    cameraBox->addItem(tr("Picture…"), "picture");
    const auto webcams = frondWebcams::list();
    for (const auto& path : webcams) cameraBox->addItem(webcams.size() == 1 ? tr("Webcam") : tr("Webcam %1").arg(path), "webcam:" + path);
    if (webcams.isEmpty()) {
        cameraBox->addItem(tr("Webcam"), "webcam:");
        if (auto* model = qobject_cast<QStandardItemModel*>(cameraBox->model())) model->item(2)->setEnabled(false);
    }
    const auto index = current.isEmpty() ? -1 : cameraBox->findData(current);
    cameraBox->setCurrentIndex(index >= 0 ? index : 0);
}
// Shows the core's camera state: `pattern`, `picture`, `webcam`, or `pattern REASON` after a failure.
void MainWindow::showCamera(const QString& state) {
    const QSignalBlocker blocked(cameraBox);
    const auto word = state.section(' ', 0, 0);
    cameraState->setText(word == "pattern" ? state.mid(8) : QString());
    if (word == "pattern" || word == "unavailable") cameraBox->setCurrentIndex(0);
    else if (word == "picture") cameraBox->setCurrentIndex(1);
    else if (word == "webcam") {
        const auto index = cameraBox->findData("webcam:" + cameraWebcam);
        cameraBox->setCurrentIndex(index >= 0 ? index : qMin(2, cameraBox->count() - 1));
    }
    cameraState->setVisible(!cameraState->text().isEmpty());
}
void MainWindow::chooseCamera(int index) {
    auto selectSource = [this](frondCamera::Mode mode, const QString& path = {}) {
        const auto argument = frondCamera::argument(mode, path.toStdString());
        if (argument.empty()) { send("camera-state"); return; }
        send("camera-mode", QString::fromStdString(argument));
    };
    const auto choice = cameraBox->itemData(index).toString();
    if (choice == "picture") {
        QFileDialog dialog(this, tr("Camera picture"), QDir::homePath(), tr("Pictures (*.png *.jpg *.jpeg *.bmp);;All files (*)"));
        dialog.setObjectName("cameraPicture");
        dialog.setOption(QFileDialog::DontUseNativeDialog);
        dialog.setFileMode(QFileDialog::ExistingFile);
        if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) { send("camera-state"); return; }
        selectSource(frondCamera::Mode::picture, dialog.selectedFiles().first());
    } else if (choice.startsWith("webcam:")) {
        cameraWebcam = choice.mid(7);
        if (cameraWebcam.isEmpty()) return;
        selectSource(frondCamera::Mode::webcam, cameraWebcam);
    } else selectSource(frondCamera::Mode::pattern);
}
void MainWindow::afterDevice() {
    // Asks the core what it supports, once a second until it answers, then the host battery once a minute.
    batteryTimer->start(1000);
    if (frondFirmware::psionCaseSwitch(runningDevice)) client.requestBackground("psion-case");
    if (frondFirmware::runs(runningDevice, DeviceHardware5::lid)) client.requestBackground(lidCommand());

    batteryTick();
    const auto protocol = frondDesktopSync::protocol(runningDevice);
    if (frondFirmware::runs68k(runningDevice) && frondFirmware::capabilities(runningDevice).infrared &&
        frondDesktopSync::available(protocol) && protocol == frondDesktopSync::Protocol::hotSync && send("irda-sync-support")) {
        irSyncStartupPending = true;
        return;
    }
    afterIrSync();
}
void MainWindow::afterIrSync() {
    if (frondFirmware::isZodiac(runningDevice) && send("cradle-setting")) {
        cradleStartupPending = true;
        return;
    }
    afterCradle();
}
void MainWindow::afterCradle() {
    if (frondFirmware::palmCfModem(runningDevice) && send("cf-modem")) {
        cfModemStartup = true;
        return;
    }
    if (int(runningDevice) == deviceTypeCasioBe300 && send("cf-network")) return;
    if (deviceTypeIsNewton5(int(runningDevice)) && send("newton-card-state")) return;
    if (frondFirmware::isSibo(runningDevice) && send("sibo-ssd-state")) return;
    if (frondFirmware::isHp360lx(runningDevice) && send("hp-cf-socket")) return;
    if (deviceTypeIsJornada5(int(runningDevice)) && send("hp-pc-card")) return;
    if (frondFirmware::isGeofox(runningDevice) && send("geofox-modem-state")) return;
    send(frondFirmware::profile(runningDevice).frontend.holdPresent ? "hold-state" :
         frondFirmware::isNokiaGeosMmc(runningDevice) ? "sd-state" :
         storageSupported() ? cardCommand("state", 0) :
         frondFirmware::hasCompactFlash(runningDevice) ? "cf-state" : "network-state");
}
// A cradle device out of its cradle has no cable or HotSync button to sync with; network HotSync stays.
bool MainWindow::outOfCradle() const {
    return cradleSetting == "detached" && !deviceProfileNetworkHotSync5(frondFirmware::profile(runningDevice));
}
void MainWindow::showCradle(const QString& state) {
    cradleSetting = state == "attached" || state == "detached" ? state : QString();
    refresh();
}

// The game controller's state, asked in the background each second and when the Machine menu opens,
// so a session load or a peripheral taking the connector shows in the menu.
void MainWindow::pollPhone() {
    if (client.running() && !stopping && runningRules::traitsFor(runningDevice).phone)
        client.requestBackground("phone-state");
}

void MainWindow::phoneReply(const QString& message) {
    const auto words = message.split(' ');
    if (words.size() != 3 || (words[0] != "on" && words[0] != "off")) return;
    bool valid = false;
    const int signal = words[2].toInt(&valid);
    if (!valid || signal < 0 || signal > 31) return;
    const bool on = words[0] == "on";
    const std::optional<bool> sim = words[1] == "-" ? std::nullopt :
        words[1] == "in" ? std::optional(true) : words[1] == "out" ? std::optional(false) : std::nullopt;
    const bool reachedTarget = phonePowerTarget == on;
    if (reachedTarget) phonePowerTarget.reset();
    if (!reachedTarget && phonePowered == on && phoneSimIn == sim && phoneStrength == signal) return;
    phonePowered = on;
    phoneSimIn = sim;
    phoneStrength = signal;
    refresh();
}

void MainWindow::changePhonePower(bool on) {
    if (phonePowerTarget || !phonePowered || phonePowered == on) { refresh(); return; }
    if (!send("phone-power", on ? "on" : "off")) { refresh(); return; }
    phonePowerTarget = on;
    refresh();
    const auto operation = ++phoneOperation;
    QTimer::singleShot(6000, this, [this, operation] {
        if (phoneOperation != operation || !phonePowerTarget) return;
        phonePowerTarget.reset();
        pollPhone();
        refresh();
    });
}

QCheckBox* MainWindow::maemoSwitchFor(const QString& command) const {
    if (command == "maemo-camera-open") return maemoCameraOpen;
    if (command == "maemo-camera-turn") return maemoCameraTurn;
    if (command == "maemo-keyboard-lock") return maemoKeyboardLock;
    return nullptr;
}

// The built-in GPS: off, a typed position or gpsd's. The core keeps the choice with the machine, so it is asked
// for once at each start; host fixes then go to it once a second.
void MainWindow::addLocation(QWidget* root, QGridLayout* grid) {
    locationLabel = new QLabel(tr("Location"), root);
    location = new QComboBox(root);
    location->setObjectName("location");
    location->addItem(tr("Off"), "off");
    location->addItem(tr("Manual position…"), "manual");
    location->addItem(tr("Host location"), "host");
    location->setCurrentIndex(-1);
    locationLabel->setBuddy(location);
    locationState = new QLabel(root);
    locationState->setObjectName("locationState");
    grid->addWidget(locationLabel, 14, 0);
    grid->addWidget(location, 14, 1, 1, 2);
    grid->addWidget(locationState, 15, 1, 1, 2);
    for (QWidget* row : std::initializer_list<QWidget*>{locationLabel, location, locationState}) row->hide();
    auto* gpsd = new GpsdPosition(this);
    auto* timer = new QTimer(this);
    timer->setInterval(1000);
    connect(&client, &DesktopClient::started, this, [this, timer] {
        showLocation({});
        if (frondFirmware::isRx5915(runningDevice)) timer->start();
    });
    connect(&client, &DesktopClient::finished, this, [this, timer, gpsd] {
        timer->stop();
        gpsd->stop();
        showLocation({});
    });
    connect(timer, &QTimer::timeout, this, [this, gpsd] {
        if (stopping || !client.available()) return;
        if (locationSource.isEmpty()) { client.requestBackground(locationCommand(frondLocation::Receiver::BuiltIn)); return; }
        if (locationSource != "host") { gpsd->stop(); return; }
        gpsd->poll();
        const auto fix = gpsd->fix();
        locationState->setText(!fix.isEmpty() ? tr("Using computer location")
                               : gpsd->connected() ? tr("Waiting for computer location") : tr("Computer location is off"));
        client.requestBackground(locationCommand(frondLocation::Receiver::BuiltIn), gpsd->argument());
    });
    connect(location, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        const auto source = location->itemData(index).toString();
        QString argument = source;
        if (source == "manual") {
            bool accepted = false;
            const auto position = QInputDialog::getText(this, tr("Manual position"), tr("Latitude, longitude"),
                                                       QLineEdit::Normal, locationPosition, &accepted);
            auto coordinates = position.split(',');
            for (auto& coordinate : coordinates) coordinate = coordinate.trimmed();
            argument = accepted ? manualFix(coordinates) : QString();
            if (accepted && argument.isEmpty()) failure(tr("Enter latitude, longitude as decimal degrees."));
        }
        if (argument.isEmpty() || !send(locationCommand(frondLocation::Receiver::BuiltIn), argument)) showLocation(locationSource + ' ' + locationPosition);
    });
}

// The core's answer: the source and the typed position.
void MainWindow::showLocation(const QString& state) {
    locationSource = state.section(' ', 0, 0);
    locationPosition = state.section(' ', 1).trimmed();
    const QSignalBlocker blocked(location);
    location->setCurrentIndex(location->findData(locationSource));
    if (locationSource == "manual") locationState->setText(QString(locationPosition).replace(',', ", "));
    else if (locationSource != "host") locationState->clear();
    else if (locationState->text().isEmpty()) locationState->setText(tr("Waiting for computer location"));
    locationState->setVisible(frondFirmware::isRx5915(currentDevice()) && !locationState->text().isEmpty());
    location->setEnabled(client.available() && !locationSource.isEmpty());
}

void MainWindow::pollMaemoSwitches() {
    const bool n900 = frondFirmware::isNokiaN900(runningDevice);
    if (!client.available() || stopping || !(frondFirmware::isNokiaN8x0(runningDevice) || n900)) return;
    const QStringList commands = n900 ? QStringList{"maemo-camera-open"} : int(runningDevice) == deviceTypeNokiaN800
        ? QStringList{"maemo-camera-open", "maemo-camera-turn"} : QStringList{"maemo-keyboard-lock"};
    for (const auto& command : commands) {
        if (maemoSwitchFor(command)->property("maemoStateKnown").toBool()) continue;
        client.requestBackground(command);
        return;
    }
}

void MainWindow::pollGamepad() {
    if (!client.running() || stopping || !frondFirmware::profile(runningDevice).frontend.clieGamepad) return;
    client.requestBackground("gamepad-state");
}
// The reply to gamepad or gamepad-state. The machine setting follows the core, so a session loaded
// with the other state keeps it on the next start; a pad the connector refused keeps the setting.
void MainWindow::gamepadReply(const QString& message) {
    const QString state = message.startsWith("attached") ? "attached" : message == "detached busy" ? "busy"
                        : message == "detached" ? "detached" : QString();
    if (state == gamepadState) return;
    gamepadState = state;
    const bool attached = state == "attached";
    if (!sessionPath.isEmpty() && (state == "attached" || state == "detached") &&
        (!runningPreferences.gamepadSet || runningPreferences.gamepad != attached)) {
        runningPreferences.gamepad = attached;
        runningPreferences.gamepadSet = true;
        if (const auto error = frondSessions::writePreferences(sessionPath, runningPreferences); !error.isEmpty()) failure(error);
    }
    refresh();
}
void MainWindow::barChosen(runningRules::Id id) {
    using runningRules::Id;
    // Each row does what its control does, so the menu and the panels always agree.
    switch (id) {
        case Id::Hold: holdToggle->click(); break;
        case Id::Keyboard: keyboard->click(); break;
        case Id::Gamepad:
            if (gamepadState == "attached" || gamepadState == "detached") send("gamepad", gamepadState == "attached" ? "off" : "on");
            break;
        case Id::Microphone: microphoneToggle->click(); break;
        case Id::Applications: togglePanel(0); break;
        case Id::Storage: togglePanel(1); break;
        case Id::Display: panels->open(2); break;
        case Id::Phone: pollPhone(); panels->open(3); break;
        case Id::Connections: panels->open(3); break;
        case Id::Screenshot: screenshot(); break;
        case Id::TouchControls: {
            if (runningPreferences.screenOnly) break;
            // The quick toggle sets this machine's own choice: Show while hidden, else Hide.
            auto prefs = runningPreferences;
            prefs.touchControls = touchHiddenNow ? QStringLiteral("show") : QStringLiteral("hide");
            if (const auto error = frondSessions::writePreferences(sessionPath, prefs); !error.isEmpty()) return failure(error);
            runningPreferences = prefs;
            applyTouchControls();
            break;
        }
        case Id::HideBar: setBarShown(!runningBar->barShown()); break;
        case Id::Save: saveButton->click(); break;
        case Id::SaveCopy: saveCopyButton->click(); break;
        case Id::Log: logButton->click(); break;
        case Id::Reset: resetButton->click(); break;
        case Id::UpdateMode:
            if (QMessageBox::question(this, tr("Start in update mode"), tr("Restart the %1 in update mode now?").arg(deviceLabel())) == QMessageBox::Yes)
                send("zaurus-update-mode");
            break;
        case Id::HardReset: hardResetButton->click(); break;
        case Id::SaveStop: stopButton->click(); break;
        case Id::FullScreen: toggleFullScreen(); break;
        case Id::SyncManager: showSyncManager(); break;
        case Id::PcLink:
            if (!nokiaLinkJob.isEmpty() || (frondFirmware::isLinda(runningDevice) &&
                (!client.available() || stopping || runningPreferences.serial != "off"))) break;
            if (frondFirmware::isNokiaGeos(runningDevice)) {
                QMessageBox choices(this);
                choices.setWindowTitle(tr("PC Link"));
                choices.setText(tr("Nokia PC Link"));
                auto* share = choices.addButton(tr("Share a file over PC Link…"), QMessageBox::ActionRole);
                auto* disconnect = choices.addButton(tr("Disconnect PC Link file share"), QMessageBox::ActionRole);
                auto* backup = choices.addButton(tr("Back up over PC Link…"), QMessageBox::ActionRole);
                auto* restore = choices.addButton(tr("Restore over PC Link…"), QMessageBox::ActionRole);
                restore->setEnabled(!frondFirmware::isNokiaGeosMmc(runningDevice) || (sdKnown && !cardPresent));
                choices.addButton(QMessageBox::Cancel);
                choices.exec();
                if (choices.clickedButton() == share) {
                    const auto path = QFileDialog::getOpenFileName(this, tr("Share a file over PC Link"));
                    if (!path.isEmpty()) send("geos-pccom-share", path);
                } else if (choices.clickedButton() == disconnect) {
                    send("geos-pccom-disconnect");
                } else if (choices.clickedButton() == backup) {
                    const auto path = outputFile(tr("Back up Nokia"), tr("ZIP archives (*.zip)"), "Nokia.zip");
                    if (!path.isEmpty()) send("geos-pccom-backup", path);
                } else if (choices.clickedButton() == restore) {
                    const auto path = QFileDialog::getOpenFileName(this, tr("Open Nokia backup"), {}, tr("ZIP archives (*.zip)"));
                    if (!path.isEmpty() && QMessageBox::question(this, tr("Restore Nokia"),
                            tr("Replace the selected data on the Nokia with data from this backup?"),
                            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
                        send("geos-pccom-restore", path);
                }
            } else {
                zaurusPcLink->browse(int(runningDevice));
            }
            break;
        case Id::Network: break;
    }
}
// Each key does what its bar button or menu row does; a control that is greyed out does nothing.
void MainWindow::runShortcut(runningRules::Shortcut what) {
    using runningRules::Shortcut;
    if (what == Shortcut::Quit) { close(); return; }
    if (!client.running()) return;
    const bool idle = client.available() && !busy && !stopping && exchangeStage == ExchangeStage::None;
    switch (what) {
        case Shortcut::Save: if (idle) barChosen(runningRules::Id::Save); break;
        case Shortcut::SaveCopy: if (idle) barChosen(runningRules::Id::SaveCopy); break;
        case Shortcut::SaveStop: stopButton->click(); break;
        case Shortcut::Install:
            if (idle && installDropAllowed()) emit appsPanel->installRequested();
            break;
        case Shortcut::Applications:
            togglePanel(0);
            break;
        case Shortcut::Card: togglePanel(1); break;
        case Shortcut::Display: togglePanel(2); break;
        case Shortcut::Connections: togglePanel(3); break;
        case Shortcut::Sound: soundToggle->click(); break;
        case Shortcut::HideBar: if (embedded) barChosen(runningRules::Id::HideBar); break;
        case Shortcut::Log: barChosen(runningRules::Id::Log); break;
        case Shortcut::Reset: barChosen(runningRules::Id::Reset); break;
        case Shortcut::Screenshot: screenshot(); break;
        case Shortcut::FullScreen: toggleFullScreen(); break;
        case Shortcut::Quit: break;
    }
}
// Sends the Record button's state to the core when it differs from what the core has. One request is
// in flight at a time; the reply sends the next change.
void MainWindow::sendVoiceKey() {
    if (voiceWanted == voiceSent || !client.available()) return;
    client.requestBackground("voice-key", voiceWanted ? "d" : "u");
}
void MainWindow::barPressed(RunningBar::Button button) {
    switch (button) {
        case RunningBar::Button::Stop: stopButton->click(); break;
        case RunningBar::Button::Applications: togglePanel(0); break;
        case RunningBar::Button::Card: togglePanel(1); break;
        case RunningBar::Button::Sync: startSync(); break;
        case RunningBar::Button::Sound: soundToggle->click(); break;
        case RunningBar::Button::Rotate: send("rotate"); break;
        case RunningBar::Button::Power: replay(runningRules::powerReplay(runningDevice), "power"); break;
        case RunningBar::Button::ForceStop: forceButton->click(); break;
    }
}
// Writes the replay file and hands it to the core. The core drops the microphone for a replay,
// so it is turned back on when the replay is loaded.
bool MainWindow::replay(const QString& lines, const QString& kind) {
    if (lines.isEmpty() || !client.available() || busy || stopping) return false;
    replayFiles = std::make_unique<QTemporaryDir>();
    QFile file(replayFiles->filePath("input.replay"));
    if (!replayFiles->isValid() || !file.open(QIODevice::WriteOnly) || file.write(lines.toUtf8()) < 0) {
        replayFiles.reset();
        failure(tr("Couldn't write the input file."));
        return false;
    }
    file.close();
    replayMicrophone = microphoneArmed; replayKind = kind;
    if (!send("input-replay", file.fileName())) { replayFiles.reset(); replayMicrophone = false; return false; }
    return true;
}
void MainWindow::screenshot() {
    const auto folder = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) + "/Frond";
    if (!QDir().mkpath(folder)) return failure(tr("Couldn't make the folder %1.").arg(folder));
    const auto name = runningRules::screenshotName(QFileInfo(sessionPath).completeBaseName(),
                                                   QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss"));
    const auto lines = runningRules::snapshotReplay(folder + "/" + name);
    if (name.isEmpty() || lines.isEmpty()) return failure(tr("Couldn't make the screenshot file name."));
    replayShot = name;
    replay(lines, "screenshot");
}
QString MainWindow::sessionFolder() const {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/frond/sessions";
}
QString MainWindow::firmwareRoot() const {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/frond/firmware";
}
QString MainWindow::sessionFile() const {
    const auto* item = sessionList->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}
frondSessions::Info MainWindow::infoFor(const QString& path) const { return frondSessions::describe(path); }

namespace {
// Calls back when the row's palette changes, such as a light or dark switch.
class RowPaletteWatcher : public QObject {
 public:
    RowPaletteWatcher(QObject* parent, std::function<void()> changed) : QObject(parent), changed(std::move(changed)) {}
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::PaletteChange) changed();
        return false;
    }
 private:
    std::function<void()> changed;
};
// Draws its text on one line, cut with an ellipsis when the row is narrower.
class ElidedLabel : public QLabel {
 public:
    using QLabel::QLabel;
    QSize minimumSizeHint() const override { return {0, QLabel::sizeHint().height()}; }
 protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setPen(palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled, foregroundRole()));
        painter.drawText(rect(), Qt::AlignVCenter | Qt::AlignLeft, fontMetrics().elidedText(text(), Qt::ElideRight, width()));
    }
};
}

// The session path with the folder resolved, as the settings keep it; the file need not exist.
static QString canonicalSession(const QString& path) {
    const QFileInfo file(path);
    const auto folder = file.dir().canonicalPath();
    return folder.isEmpty() ? file.absoluteFilePath() : folder + '/' + file.fileName();
}

// Rebuilds the list from the managed folder, keeping 'select' (else the current row) selected.
void MainWindow::refreshSessions(const QString& select) {
    const auto keep = select.isEmpty() ? sessionFile() : select;
    const QSignalBlocker blocked(sessionList);
    sessionList->clear();
    int row = 0, selectRow = -1;
    for (const auto& info : frondSessions::list(sessionFolder())) {
        const auto device = frondFirmware::deviceFromId(info.device);
        if (!info.old && !QFileInfo::exists(frondSessions::preferencesPath(info.path))) {
            QLockFile lock(info.path + ".lock"); lock.setStaleLockTime(0);
            if (frondSessions::tryLockSession(lock, info.path)) {
                frondSessions::Preferences prefs;
                loadPreferences(info.path, device, &prefs);
            }
        }
        const auto label = info.old && device == frondFirmware::Device::automatic ? QString() : frondFirmware::deviceName(device);
        QStringList parts;
        // The device is left out when the machine is still called that.
        if (!label.isEmpty() && label != info.name) parts << label;
        if (info.old) parts << tr("Saved by an older Frond");
        else if (info.saved) parts << tr("Saved %1").arg(QLocale().toString(info.when, QLocale::ShortFormat))
                                   << tr("%1 MB").arg(QLocale().toString(info.size / 1e6, 'f', 1));
        else parts << tr("Not saved");
        // "<device> · Saved <date> · <size>", the date, time and number in the locale's format, as on Android
        const auto detail = parts.join(QString::fromUtf8(" · "));
        auto* item = new QListWidgetItem(sessionList);
        item->setData(Qt::UserRole, info.path);
        item->setData(Qt::UserRole + 1, info.old);
        item->setToolTip(info.path);
        auto* line = new QWidget;
        auto* box = new QHBoxLayout(line);
        box->setContentsMargins(4, 2, 2, 2);
        auto* text = new QVBoxLayout;
        text->setSpacing(0);
        auto* name = new ElidedLabel(info.name, line);
        name->setObjectName("sessionName");
        auto nameFont = name->font(); nameFont.setBold(true); name->setFont(nameFont);
        auto* second = new ElidedLabel(detail, line);
        second->setObjectName("sessionDetail");
        if (info.old) { name->setEnabled(false); second->setEnabled(false); }
        else {
            // The detail follows the row's selection, so a palette change redoes the row's colours, not just the dim.
            frondDimText::apply(second);
            line->installEventFilter(new RowPaletteWatcher(line, [this] { QTimer::singleShot(0, this, [this] { updateRowColours(); }); }));
        }
        name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        second->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        text->addWidget(name); text->addWidget(second);
        box->addLayout(text, 1);
        auto* more = new QPushButton(QString::fromUtf8("…"), line);
        more->setObjectName("rowMenu");
        more->setToolTip(tr("More"));
        more->setAccessibleName(tr("More actions for %1").arg(info.name));
        more->setFixedWidth(32);
        more->setMenu(rowMenu(info.path, more));
        box->addWidget(more);
        item->setSizeHint(QSize(0, line->sizeHint().height() + 6));
        sessionList->setItemWidget(item, line);
        if (info.path == keep) selectRow = row;
        row++;
    }
    if (selectRow < 0 && row > 0) selectRow = 0;
    if (selectRow >= 0) sessionList->setCurrentRow(selectRow);
    updateRowColours();
    sessionList->setVisible(row > 0);
    emptyBox->setVisible(row == 0);
    addButton->setVisible(row > 0);
    emptyNote->setVisible(row == 0);
    refresh();
}
// The selected row's text takes the highlighted-text colour so it reads on the selection colour; the others are dim.
void MainWindow::updateRowColours() {
    for (int i = 0; i < sessionList->count(); ++i) {
        auto* item = sessionList->item(i);
        auto* line = sessionList->itemWidget(item);
        if (!line || item->data(Qt::UserRole + 1).toBool()) continue;
        const bool selected = item == sessionList->currentItem();
        for (auto* label : line->findChildren<QLabel*>()) {
            if (label->objectName() == "sessionName" && !selected) label->setPalette(QPalette());
            else if (label->objectName() == "sessionDetail" && !selected) frondDimText::apply(label);
            else if (selected && (label->objectName() == "sessionName" || label->objectName() == "sessionDetail")) {
                auto palette = label->palette();
                // The label's text role is Text or WindowText depending on the parent's background, so both are set.
                for (auto group : {QPalette::Active, QPalette::Inactive}) {
                    const auto colour = sessionList->palette().color(group, QPalette::HighlightedText);
                    palette.setColor(group, QPalette::WindowText, colour);
                    palette.setColor(group, QPalette::Text, colour);
                }
                label->setPalette(palette);
            }
        }
    }
}
// Rename, Export and Delete for one session; each action looks the session up again when used.
QMenu* MainWindow::rowMenu(const QString& path, QWidget* parent) {
    const auto info = infoFor(path);
    auto* menu = new QMenu(parent);
    auto* edit = menu->addAction(tr("Edit settings…"), this, [this, path] { QTimer::singleShot(0, this, [this, path] { editSession(path); }); });
    edit->setObjectName("editSession");
    edit->setEnabled(!info.old && !client.running() && !busy && !frondSessions::inUse(path));
    auto* rename = menu->addAction(tr("Rename…"), this, [this, path] { QTimer::singleShot(0, this, [this, path] { renameSession(path); }); });
    rename->setObjectName("renameSession"); rename->setEnabled(!info.old);
    auto* duplicate = menu->addAction(tr("Duplicate"), this, [this, path] { QTimer::singleShot(0, this, [this, path] { duplicateSession(path); }); });
    duplicate->setObjectName("duplicateSession");
    const bool internalDisk = frondFirmware::hasInternalDisk(frondFirmware::deviceFromId(info.device));
    duplicate->setEnabled(!info.old && !client.running() && !busy && !frondSessions::inUse(path));
    auto* exportAction = menu->addAction(tr("Export…"), this, [this, path] { QTimer::singleShot(0, this, [this, path] { exportSession(path); }); });
    exportAction->setObjectName("exportSession");
    exportAction->setEnabled(info.saved && !info.old && (!internalDisk || (!client.running() && !busy && !frondSessions::inUse(path))));
    const bool settingsFree = !info.old && !client.running() && !busy && !frondSessions::inUse(path);
    if (info.saved && frondFirmware::isNokiaGeosMmc(frondFirmware::deviceFromId(info.device))) {
        const auto change = [this, path](bool removeCard) {
            QTimer::singleShot(0, this, [this, path, removeCard] { changeNokiaMmc(path, removeCard); });
        };
        menu->addAction(tr("Change MMC…"), this, [change] { change(false); })->setEnabled(settingsFree);
        menu->addAction(tr("Remove MMC…"), this, [change] { change(true); })->setEnabled(
            settingsFree && frondSessions::sdGenerationOf(info.path));
    }
    auto* exportSettingsAction = menu->addAction(tr("Export settings…"), this, [this, path] { QTimer::singleShot(0, this, [this, path] { exportMachineSettings(path); }); });
    exportSettingsAction->setObjectName("exportMachineSettings");
    exportSettingsAction->setEnabled(settingsFree);
    auto* importSettingsAction = menu->addAction(tr("Import settings…"), this, [this, path] { QTimer::singleShot(0, this, [this, path] { importMachineSettings(path); }); });
    importSettingsAction->setObjectName("importMachineSettings");
    importSettingsAction->setEnabled(settingsFree);
    auto* remove = menu->addAction(tr("Delete"), this, [this, path] { QTimer::singleShot(0, this, [this, path] { deleteSession(path); }); });
    remove->setObjectName("deleteSession");
    return menu;
}
void MainWindow::changeNokiaMmc(const QString& path, bool remove) {
    const auto info = infoFor(path);
    if (client.running() || busy || !info.saved || info.old ||
        !frondFirmware::isNokiaGeosMmc(frondFirmware::deviceFromId(info.device))) return;
    const auto session = QFileInfo(frondSessions::resolveFrond(info.path)).canonicalFilePath();
    if (session.isEmpty()) return;
    const auto folder = QFileInfo(session).absolutePath();
    auto lock = std::make_shared<QLockFile>(session + ".lock");
    lock->setStaleLockTime(0);
    if (!frondSessions::tryLockSession(*lock, session)) {
        failure(tr("Stop this machine before changing its MMC."));
        return;
    }
    const auto image = remove ? QStringLiteral("empty") :
        QFileDialog::getOpenFileName(this, tr("Choose an MMC image"), {}, tr("Raw card images (*.img *.mmc);;All files (*)"));
    if (image.isEmpty()) return;
    QStringList args{folder, "--nokia-mmc-change", image};
    if (frondSessions::sdGenerationOf(session) || QFileInfo::exists(folder + "/sd.frondsd")) {
        const auto parent = QFileDialog::getExistingDirectory(this, tr("Keep the outgoing MMC in"), QDir::homePath());
        if (parent.isEmpty()) return;
        const auto base = parent + '/' + QFileInfo(folder).fileName() + tr(" MMC");
        auto keep = base;
        for (int n = 2; QFileInfo::exists(keep) || QFileInfo(keep).isSymLink(); ++n)
            keep = base + ' ' + QString::number(n);
        args << "--nokia-mmc-keep" << keep;
    }
    auto* process = new QProcess(this);
    auto* progress = new QProgressDialog(remove ? tr("Removing MMC…") : tr("Changing MMC…"), {}, 0, 0, this);
    progress->setCancelButton(nullptr);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(0);
    busy = true;
    refresh();
    const auto done = [this, process, progress, lock](bool ok) {
        const auto details = QString::fromUtf8(process->readAllStandardError()).trimmed();
        progress->deleteLater();
        process->deleteLater();
        lock->unlock();
        busy = false;
        refreshSessions();
        if (ok) notify(tr("MMC changed."));
        else failure(tr("Couldn't change this machine's MMC."), details.isEmpty() ? process->errorString() : details);
    };
    connect(process, &QProcess::finished, this, [done](int code, QProcess::ExitStatus status) {
        done(code == 0 && status == QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this, [done](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) done(false);
    });
    process->start(core, args);
}
frondSessions::Preferences MainWindow::defaultPreferences(frondFirmware::Device device) const {
    const frondSessions::Preferences fresh;
    const auto scale = fittingScaleQuarters(device, fresh.showKeyboard, fresh.jogControls, false, fresh.netPadPortrait);
    frondSessions::Preferences prefs{frondSessions::sizeChoice(settings.value("windowScale", frondSessions::sizeFloor(scale)).toInt()),
            settings.value("smoothLcd", false).toBool(), settings.value("audio", true).toBool(),
            settings.value("fastAudio", false).toBool()};
    // A new machine starts with its peripherals off.
    prefs.peripheralsSet = true;
    prefs.fastEngine = frondFirmware::fastByDefault(device);
    prefs.showKeyboard = frondFirmware::keyboardShownByDefault(device);
    return prefs;
}
void MainWindow::migratePeripherals(frondSessions::Preferences* prefs) {
    if (prefs->peripheralsSet) return;
    auto mode = [this](const char* key, const char* portKey, int port) {
        const auto value = settings.value(key, "off").toString();
        return value == "tcp" ? "tcp:" + QString::number(settings.value(portKey, port).toInt()) : value == "pty" ? value : QStringLiteral("off");
    };
    prefs->serial = mode("serialMode", "serialPort", 5023);
    prefs->usb = mode("usbMode", "usbPort", 5024);
    prefs->infrared = mode("irdaMode", "irdaPort", 5030);
    const auto socket = settings.value("bluetoothSocket").toString();
    prefs->bluetooth = settings.value("bluetoothEnabled", false).toBool() && !socket.isEmpty() ? "socket:" + socket : QStringLiteral("off");
    prefs->peripheralsSet = true;
}
void MainWindow::savePeripherals() {
    if (sessionPath.isEmpty()) return;
    runningPreferences.peripheralsSet = true;
    if (const auto error = frondSessions::writePreferences(sessionPath, runningPreferences); !error.isEmpty()) failure(error);
}
QString MainWindow::loadPreferences(const QString& path, frondFirmware::Device device, frondSessions::Preferences* prefs,
                                    const QString& source) {
    if (frondSessions::readPreferences(path, prefs, frondFirmware::fastByDefault(device))) {
        if (deviceTypeIsJornada5(int(device))) frondSessions::setSpeed(prefs, "original");
        // Peripherals the device hasn't got are dropped in memory only; the file keeps them until the next save.
        if (prefs->peripheralsSet) {
            frondSessions::dropAbsentPeripherals(device, prefs);
            return {};
        }
        migratePeripherals(prefs);
        frondSessions::dropAbsentPeripherals(device, prefs);
        return frondSessions::writePreferences(path, *prefs);
    }
    if (QFileInfo::exists(frondSessions::preferencesPath(path))) return tr("Couldn't read the machine settings.");
    *prefs = defaultPreferences(device);
    // New machines write their settings when added, so a missing file is a machine from before the
    // choice: it keeps the controls left of the screen and takes the old global peripherals.
    prefs->jogControls = frondSessions::JogControls::screen;
    prefs->peripheralsSet = false;
    prefs->romLanguage = frondAudio::romLanguage(device, source.isEmpty() ? path : source);
    migratePeripherals(prefs);
    frondSessions::dropAbsentPeripherals(device, prefs);
    return frondSessions::writePreferences(path, *prefs);
}
void MainWindow::editSession(const QString& path) {
    if (client.running() || busy) return;
    const auto info = infoFor(path);
    if (info.old) return;
    QLockFile lock(path + ".lock"); lock.setStaleLockTime(0);
    if (!frondSessions::tryLockSession(lock, path)) return failure(tr("This machine is open in another Frond."));
    frondSessions::Preferences prefs;
    const auto device = frondFirmware::deviceFromId(info.device);
    if (const auto error = loadPreferences(path, device, &prefs); !error.isEmpty()) return failure(error);
    if (frondFirmware::isMde(device) && info.saved && prefs.mdeImage.isEmpty()) {
        if (const auto* image = frondAudio::sessionMdeImage(info.path)) prefs.mdeImage = QString::fromLatin1(image->id);
    }
    MachineSettingsDialog dialog(device, prefs, this);
    dialog.controls->controlsSources = controlsSources(path, device);
    dialog.controls->setFirmwareRoot(firmwareRoot());
    if (sibo::supportsThreeFax(int(device)) &&
        QFileInfo(frondSessions::machineDirOf(path) + "/cards/" + sibo::threeFaxRomFile).isFile()) {
        dialog.controls->serial->setEnabled(false);
        dialog.controls->serialPort->setEnabled(false);
    }
    {
        const auto protocol = frondDesktopSync::protocol(device);
        const bool hotSync = frondDesktopSync::available(protocol) && protocol == frondDesktopSync::Protocol::hotSync;
        dialog.controls->offerSync(frondDesktopSync::serialHotSync(device), hotSync && !irSyncRefused.contains(canonicalSession(path)));
    }
    if (frondDesktopSync::available(frondDesktopSync::protocol(device))) {
        const bool diagnostics = frondAudio::emateDiagnostics(device, info.saved ? info.path : QString(),
            frondFirmware::storedPrimaryFirmware(firmwareRoot(), device));
        auto* sync = new QPushButton(tr("Sync settings…"), &dialog);
        sync->setEnabled(!diagnostics);
        if (diagnostics) sync->setToolTip(tr("Newton Dock is unavailable in eMate factory diagnostics."));
        sync->setObjectName("machineSyncSettings");
        dialog.controls->addToConnections(sync);
        connect(sync, &QPushButton::clicked, &dialog, [this, path, &dialog] { editSyncSettings(path, &dialog); });
    }
    if (dialog.exec() != QDialog::Accepted) return;
    // The dialog doesn't edit the game controller; the file's current value stays, whatever the
    // dialog was opened with.
    auto values = dialog.controls->values();
    frondSessions::Preferences current;
    if (loadPreferences(path, device, &current).isEmpty()) {
        values.gamepad = current.gamepad;
        values.gamepadSet = current.gamepadSet;
    }
    if (const auto error = frondSessions::writePreferences(path, values); !error.isEmpty()) failure(error);
}
void MainWindow::renameSession(const QString& path) {
    const auto info = infoFor(path);
    bool ok;
    const auto name = QInputDialog::getText(this, tr("Rename"), tr("Name"), QLineEdit::Normal, info.name, &ok);
    if (!ok) return;
    // Resolved before the rename, while the session's folder still exists.
    const auto before = canonicalSession(path);
    const auto error = frondSessions::rename(sessionFolder(), info, name);
    if (!error.isEmpty()) return failure(error);
    const auto renamed = frondSessions::filePath(sessionFolder(), frondSessions::cleanName(name));
    if (settings.value("lastSession").toString() == before)
        settings.setValue("lastSession", canonicalSession(renamed));
    refreshSessions(renamed);
}
// A running or open machine can't be duplicated; stop it first. A machine with a card asks once
// what the copy gets: the same card linked (first), a copy of it, or no card.
void MainWindow::duplicateSession(const QString& path) {
    if (client.running() || busy) return;
    const auto info = infoFor(path);
    auto choice = frondSessions::CardChoice::copy;
    if (info.saved && !info.old) {
        const auto dir = frondSessions::machineDirOf(info.path);
        frondCards::reconcile(sessionFolder());
        // Each slot's card, held or linked; Copy needs every one of them in the machine.
        QStringList names;
        bool holds = true;
        for (int n = 0; n < frondCards::slotCount; ++n) {
            const auto slot = frondCards::readSlot(dir, n);
            const auto name = frondCards::cardNameOf(sessionFolder(), dir, n);
            const bool in = !frondCards::cardFileIn(dir, n).isEmpty() && !slot.card.isEmpty();
            if (name.isEmpty() || (!in && slot.link.isEmpty())) continue;
            names << name;
            holds &= in;
        }
        const auto cardName = names.join(tr(" and "));
        if (!names.isEmpty()) {
            QDialog dialog(this);
            dialog.setObjectName("duplicateCard");
            dialog.setWindowTitle(tr("Duplicate %1").arg(info.name));
            auto* layout = new QVBoxLayout(&dialog);
            auto* link = new QRadioButton(tr("Link %1").arg(cardName), &dialog);
            link->setObjectName("duplicateLink");
            auto* copy = new QRadioButton(tr("Copy %1").arg(cardName), &dialog);
            copy->setObjectName("duplicateCopy");
            auto* none = new QRadioButton(tr("No card"), &dialog);
            none->setObjectName("duplicateNone");
            auto* clause = new QLabel(&dialog);
            clause->setObjectName("duplicateClause");
            clause->setWordWrap(true);
            for (auto* r : {link, copy, none}) layout->addWidget(r);
            layout->addWidget(clause);
            copy->setVisible(holds);
            link->setChecked(true);
            QStringList copyNames;
            for (const auto& name : names) copyNames << frondCards::freeCardName(frondCards::libraryFor(sessionFolder()), name);
            const auto copyName = copyNames.join(tr(" and "));
            auto update = [&] {
                clause->setText(link->isChecked() ? tr("The copy shares %1 with %2.").arg(cardName, info.name)
                                : copy->isChecked() ? (names.size() > 1 ? tr("The copy gets its own cards, %1.") : tr("The copy gets its own card, %1.")).arg(copyName)
                                                    : frondFirmware::isZaurus(frondFirmware::deviceFromId(info.device))
                                                        || frondFirmware::isMaemoSlider(frondFirmware::deviceFromId(info.device))
                                                        ? tr("The copy has no removable card.") : tr("The copy has no card."));
            };
            for (auto* r : {link, copy, none}) connect(r, &QRadioButton::toggled, &dialog, update);
            update();
            auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
            buttons->button(QDialogButtonBox::Ok)->setText(tr("Duplicate"));
            layout->addWidget(buttons);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            if (dialog.exec() != QDialog::Accepted) return;
            choice = link->isChecked() ? frondSessions::CardChoice::link
                   : copy->isChecked() ? frondSessions::CardChoice::copy : frondSessions::CardChoice::none;
        }
    }
    QProgressDialog dialog(tr("Duplicating %1…").arg(info.name), tr("Cancel"), 0, 1000, this);
    dialog.setObjectName("duplicateProgress");
    dialog.setWindowModality(Qt::WindowModal);
    dialog.setMinimumDuration(500);
    dialog.setValue(0);
    QString name;
    const auto error = frondSessions::duplicate(sessionFolder(), info, &name, [&](qint64 done, qint64 total) {
        dialog.setValue(total > 0 ? int(done * 1000 / total) : 0);
        QCoreApplication::processEvents();
        return !dialog.wasCanceled();
    }, choice);
    const bool cancelled = dialog.wasCanceled();
    dialog.close();
    if (!error.isEmpty() && !cancelled) failure(error);
    refreshSessions(error.isEmpty() ? frondSessions::filePath(sessionFolder(), name) : QString());
    if (cardsWindow) cardsWindow->refresh();
}
void MainWindow::exportSession(const QString& path) {
    const auto info = infoFor(path);
    if (!info.saved) return;
    const bool internalDisk = frondFirmware::hasInternalDisk(frondFirmware::deviceFromId(info.device));
    if (internalDisk && (client.running() || busy)) return;
    const auto target = outputFile(tr("Export"), tr("Frond machines (*.frond)"), info.name + ".frond");
    if (target.isEmpty()) return;
    if (!confirmReplace(frondSessions::exportDestDir(target))) return;
    // Copying and packing a T|X takes a couple of seconds, so it runs on a worker behind a progress
    // dialog. The session's lock is held for it, so Cards greys its media as for a running machine;
    // one locked already is running, and Cards greys it anyway.
    QLockFile hold(info.path + ".lock");
    hold.setStaleLockTime(0);
    const bool held = !internalDisk && frondSessions::tryLockSession(hold, info.path);
    if (held && cardsWindow) cardsWindow->refresh();
    const auto error = runCardJob(this, tr("Exporting %1…").arg(info.name), [&](const frondSessions::CopyProgress& progress) {
        if (exportHook) exportHook();
        return frondSessions::exportFile(info, target, progress);
    });
    if (held) hold.unlock();
    if (cardsWindow) cardsWindow->refresh();
    if (error == frondSessions::cancelledText()) return;
    if (!error.isEmpty()) failure(error);
    else notify(tr("Machine exported to %1.").arg(frondSessions::exportDestDir(target)));
}
void MainWindow::deleteSession(const QString& path) {
    const auto info = infoFor(path);
    // A card in the machine goes back to Cards; the dialog says so.
    QString question = tr("Delete %1?").arg(info.name) + ' ' + tr("Its saved state and settings are deleted.");
    if (frondFirmware::isZaurus(frondFirmware::deviceFromId(info.device)) &&
        QFileInfo::exists(frondSessions::machineDirOf(path) + '/' + frondSessions::zaurusExternalCf)) {
        question += ' ' + tr("Its external CF image will also be deleted.");
    }
    if (info.saved && !info.old) {
        const auto dir = frondSessions::machineDirOf(info.path);
        if (frondFirmware::isNokiaGeosMmc(frondFirmware::deviceFromId(info.device)) && QFileInfo::exists(dir + "/sd.frondsd"))
            question += ' ' + tr("Its MMC image will also be deleted.");
        frondCards::reconcile(sessionFolder());
        quint32 version = 0;
        frondCards::descriptorsOf(info.path, &version);
        QStringList held;
        for (int n = 0; n < frondCards::slotCount; ++n)
            if (!frondCards::cardFileIn(dir, n).isEmpty() && !frondCards::readSlot(dir, n).card.isEmpty())
                held << frondCards::cardNameOf(sessionFolder(), dir, n);
        if (held.size() > 1)
            question += ' ' + tr("Its cards %1 stay in Cards.").arg(held.join(tr(" and ")));
        else if (!held.isEmpty())
            question += ' ' + tr("Its card %1 stays in Cards.").arg(held.first());
        else if (version == 6 && frondCards::v6HasCard(info.path))
            question += ' ' + tr("Its card stays in Cards.");
    }
    if (!confirmVerb(this, tr("Delete"), question, tr("Delete"))) return;
    const auto last = canonicalSession(path);
    const auto error = runCardJob(this, tr("Deleting %1…").arg(info.name), [&](const frondSessions::CopyProgress& progress) {
        return frondSessions::remove(info, progress);
    });
    if (cardsWindow) cardsWindow->refresh();
    if (!error.isEmpty()) failure(error);
    else if (settings.value("lastSession").toString() == last) settings.remove("lastSession");
    refreshSessions();
}
QString MainWindow::importSession(const QString& path) {
    QString name;
    const auto folder = sessionFolder();
    // A packed NAND is unpacked and checked on a worker behind a progress dialog.
    const auto error = runCardJob(this, tr("Importing the machine…"), [&](const frondSessions::CopyProgress& progress) {
        return frondSessions::importFile(folder, path, &name, progress);
    });
    if (error.isEmpty()) refreshSessions(frondSessions::filePath(sessionFolder(), name));
    // An open Cards window lists the imported machine's card.
    if (cardsWindow) {
        frondCards::reconcile(sessionFolder());
        cardsWindow->refresh();
    }
    return error;
}
void MainWindow::machineBackup(bool restore) {
    if (client.running() || busy) return;
    const auto folder = sessionFolder();
    const auto filter = tr("Frond machine backups (*.zip)");
    QList<frondSessions::Info> machines;
    QString path;
    if (restore) {
        path = QFileDialog::getOpenFileName(this, tr("Restore machines"), {}, filter);
        if (path.isEmpty() || !confirmVerb(this, tr("Restore machines"),
            tr("Restore all machines as new copies? Existing machines will stay as they are."), tr("Restore"))) return;
    } else {
        QStringList skipped;
        for (const auto& info : frondSessions::list(folder)) {
            if (info.saved && !info.old) machines << info;
            else skipped << info.name;
        }
        if (machines.isEmpty()) return failure(tr("There are no saved machines to back up."));
        auto question = tr("Back up %1 saved machines with their settings and attached cards?").arg(machines.size());
        if (!skipped.isEmpty()) question += "\n\n" + tr("Unsaved or older machines will be skipped.") + "\n" + skipped.join('\n');
        if (!confirmVerb(this, tr("Back up machines"), question, tr("Back up"))) return;
        path = QFileDialog::getSaveFileName(this, tr("Back up machines"),
            QDir::homePath() + "/Frond " + QDate::currentDate().toString(Qt::ISODate) + ".zip", filter);
        if (path.isEmpty()) return;
        if (!path.endsWith(".zip", Qt::CaseInsensitive)) return failure(tr("Choose a ZIP file."));
    }
    if (client.running() || busy) return;
    int count = machines.size();
    busy = true;
    refresh();
    const auto error = runCardJob(this, restore ? tr("Restoring machines…") : tr("Backing up machines…"),
        [&](const frondSessions::CopyProgress& progress) {
            return restore ? frondBackup::restore(folder, path, count, progress)
                           : frondBackup::save(machines, path, progress);
        });
    busy = false;
    if (restore) {
        frondCards::reconcile(folder);
        refreshSessions();
        if (cardsWindow) cardsWindow->refresh();
    }
    refresh();
    if (error == frondSessions::cancelledText()) return;
    if (!error.isEmpty()) failure(error);
    else notify((restore ? tr("Machines restored: %1") : tr("Machines backed up: %1")).arg(count));
}

void MainWindow::importSessionDialog() {
    if (client.running()) return;
    const auto path = QFileDialog::getOpenFileName(this, tr("Import machine"), {}, tr("Frond machines (*.frond *.session *.zip);;All files (*)"));
    if (path.isEmpty()) return;
    const auto error = importSession(path);
    if (error == frondSessions::cancelledText()) return;
    if (!error.isEmpty()) failure(error);
    else notify(tr("Machine imported."));
}
// The other machines of this device, with the controller map each has.
QList<ControlsSource> MainWindow::controlsSources(const QString& excludePath, frondFirmware::Device device) {
    QList<ControlsSource> sources;
    const auto& profile = frondFirmware::profile(device);
    for (const auto& info : frondSessions::list(sessionFolder())) {
        if (info.old || info.path == excludePath || frondFirmware::deviceFromId(info.device) != device) continue;
        frondSessions::Preferences prefs;
        if (!frondSessions::readPreferences(info.path, &prefs, frondFirmware::fastByDefault(device))) continue;
        sources.append({info.name, controllerMapFor(prefs, profile), !prefs.controllerMapSet});
    }
    return sources;
}
QJsonObject MainWindow::appSettingsObject() const {
    return frondSettingsFile::appObject(settings.value("resume", true).toBool(), settings.value("allowUnsupportedRoms", false).toBool(),
                                        settings.value("gdbServer", false).toBool(), settings.value("gdbPort", 2159).toInt(),
                                        settings.value("gdbNetwork", false).toBool(), appTouchControls(),
                                        settingsDialog->autosave->currentData().toInt());
}
void MainWindow::applyAppSettings(const QJsonObject& object) {
    // The dialog's boxes write the settings as they change.
    settingsDialog->autosave->setCurrentIndex(settingsDialog->autosave->findData(object.value("autosaveMinutes").toInt()));
    settingsDialog->resume->setChecked(object.value("resume").toBool());
    settingsDialog->allowUnsupportedRoms->setChecked(object.value("allowUnsupportedRoms").toBool());
    settingsDialog->gdbServer->setChecked(object.value("debugger").toBool());
    settingsDialog->gdbPort->setValue(object.value("debuggerPort").toInt());
    settingsDialog->gdbNetwork->setChecked(object.value("debuggerNetwork").toBool());
    settingsDialog->touchControls->setCurrentIndex(std::max(0, settingsDialog->touchControls->findData(object.value("touchControls").toString())));
}
// Asks whether the settings go in one file or in one for the app and one for each machine.
void MainWindow::exportSettings() {
    QMessageBox ask(QMessageBox::Question, tr("Export settings"), tr("Put everything in one file, or make one file for the app and one for each machine?"), QMessageBox::NoButton, this);
    auto* one = ask.addButton(tr("One file"), QMessageBox::AcceptRole);
    auto* separate = ask.addButton(tr("Separate files"), QMessageBox::AcceptRole);
    ask.addButton(QMessageBox::Cancel);
    ask.exec();
    if (ask.clickedButton() != one && ask.clickedButton() != separate) return;
    QJsonArray machines;
    QList<QPair<QString, QJsonObject>> entries;
    for (const auto& info : frondSessions::list(sessionFolder())) {
        if (info.old) continue;
        const auto device = frondFirmware::deviceFromId(info.device);
        frondSessions::Preferences prefs;
        if (device == frondFirmware::Device::automatic || !frondSessions::readPreferences(info.path, &prefs, frondFirmware::fastByDefault(device))) continue;
        const auto entry = frondSettingsFile::machineEntry(info.name, info.device, prefs);
        machines.append(entry);
        entries.append({info.name, entry});
    }
    auto write = [&](const QString& file, const QByteArray& bytes) {
        QSaveFile out(file);
        if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
            failure(tr("Couldn't write %1.").arg(QFileInfo(file).fileName()));
            return false;
        }
        return true;
    };
    if (ask.clickedButton() == one) {
        const auto file = QFileDialog::getSaveFileName(this, tr("Export settings"), QDir::homePath() + "/Frond settings.json", tr("Frond settings (*.json)"));
        if (file.isEmpty()) return;
        if (write(file, frondSettingsFile::fileBytes(appSettingsObject(), machines))) notify(tr("Settings exported."));
        return;
    }
    const auto folder = QFileDialog::getExistingDirectory(this, tr("Export settings to a folder"), QDir::homePath());
    if (folder.isEmpty()) return;
    QStringList existing;
    if (QFileInfo::exists(folder + "/Frond app settings.json")) existing << "Frond app settings.json";
    for (const auto& [name, entry] : entries) {
        const auto file = frondSessions::cleanName(name) + " settings.json";
        if (QFileInfo::exists(folder + '/' + file)) existing << file;
    }
    if (!existing.isEmpty() &&
        QMessageBox::question(this, tr("Export settings"), tr("These files are already there. Replace them?") + "\n\n" + existing.join('\n'),
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
    if (!write(folder + "/Frond app settings.json", frondSettingsFile::fileBytes(appSettingsObject(), {}))) return;
    for (const auto& [name, entry] : entries)
        if (!write(folder + '/' + frondSessions::cleanName(name) + " settings.json", frondSettingsFile::fileBytes({}, QJsonArray{entry}))) return;
    notify(tr("Settings exported."));
}
// Shows what a file would change and applies it once confirmed. Machines are matched by name; one for another device or
// one that is open is left out and the box says so.
void MainWindow::importSettingsDialog() {
    if (client.running() || busy) return failure(tr("Stop the running machine first."));
    const auto file = QFileDialog::getOpenFileName(this, tr("Import settings"), {}, tr("Frond settings (*.json);;All files (*)"));
    if (file.isEmpty()) return;
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly)) return failure(tr("Couldn't read that file."));
    const auto parsed = frondSettingsFile::parse(in.read(8 << 20));
    if (!parsed.error.isEmpty()) return failure(parsed.error);
    QStringList lines;
    const auto app = parsed.app.isEmpty() ? QJsonObject() : frondSettingsFile::appApply(appSettingsObject(), parsed.app);
    if (!parsed.app.isEmpty()) {
        const auto changes = frondSettingsFile::appChanges(appSettingsObject(), parsed.app);
        lines << tr("App settings") + (changes.isEmpty() ? tr(": no changes") : QString());
        for (const auto& line : changes) lines << "    " + line;
    }
    struct Job { QString path; frondFirmware::Device device; frondSessions::Preferences prefs; };
    QList<Job> jobs;
    QSet<QString> usedPaths;
    for (const auto& value : parsed.machines) {
        const auto entry = value.toObject();
        const auto name = entry.value("name").toString();
        const auto infos = frondSessions::list(sessionFolder());
        const auto found = std::find_if(infos.begin(), infos.end(), [&](const frondSessions::Info& i) { return !i.old && i.name == name; });
        if (found == infos.end()) { lines << tr("%1: not set up here, left out").arg(name); continue; }
        if (std::count_if(infos.begin(), infos.end(), [&](const frondSessions::Info& i) { return !i.old && i.name == name; }) > 1) {
            lines << tr("%1: more than one machine has this name, left out").arg(name); continue;
        }
        if (usedPaths.contains(found->path)) { lines << tr("%1: already given settings from this file, left out").arg(name); continue; }
        usedPaths.insert(found->path);
        const auto device = frondFirmware::deviceFromId(found->device);
        if (const auto why = frondSettingsFile::refuse(entry, device); !why.isEmpty()) { lines << tr("%1: left out. %2").arg(name, why); continue; }
        if (frondSessions::inUse(found->path)) { lines << tr("%1: open in another Frond, left out").arg(name); continue; }
        frondSessions::Preferences before;
        if (!frondSessions::readPreferences(found->path, &before, frondFirmware::fastByDefault(device))) { lines << tr("%1: couldn't read its settings, left out").arg(name); continue; }
        const auto after = frondSettingsFile::applyMachine(before, entry, device);
        const auto changes = frondSettingsFile::machineChanges(before, after);
        lines << name + (changes.isEmpty() ? tr(": no changes") : QString());
        for (const auto& line : changes) lines << "    " + line;
        if (!changes.isEmpty()) jobs.append({found->path, device, after});
    }
    const bool appChanged = !parsed.app.isEmpty() && !frondSettingsFile::appChanges(appSettingsObject(), parsed.app).isEmpty();
    if (jobs.isEmpty() && !appChanged) {
        QMessageBox::information(this, tr("Import settings"), tr("Nothing to change.") + "\n\n" + lines.join('\n'));
        return;
    }
    if (QMessageBox::question(this, tr("Import settings"), tr("These settings will change:") + "\n\n" + lines.join('\n'),
                              QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Ok) return;
    if (appChanged) applyAppSettings(app);
    QStringList failed;
    for (const auto& job : jobs) {
        QLockFile lock(job.path + ".lock"); lock.setStaleLockTime(0);
        if (!frondSessions::tryLockSession(lock, job.path)) { failed << tr("%1: open in another Frond").arg(infoFor(job.path).name); continue; }
        if (const auto error = frondSessions::writePreferences(job.path, job.prefs); !error.isEmpty()) failed << infoFor(job.path).name + ": " + error;
    }
    refreshSessions();
    if (failed.isEmpty()) notify(tr("Settings imported."));
    else failure(tr("Some machines weren't changed."), failed.join('\n'));
}
void MainWindow::exportMachineSettings(const QString& path) {
    const auto info = infoFor(path);
    const auto device = frondFirmware::deviceFromId(info.device);
    if (info.old || device == frondFirmware::Device::automatic) return;
    frondSessions::Preferences prefs;
    if (!frondSessions::readPreferences(path, &prefs, frondFirmware::fastByDefault(device))) return failure(tr("Couldn't read the machine settings."));
    const auto file = QFileDialog::getSaveFileName(this, tr("Export settings"), QDir::homePath() + '/' + frondSessions::cleanName(info.name) + " settings.json",
                                                   tr("Frond settings (*.json)"));
    if (file.isEmpty()) return;
    const auto bytes = frondSettingsFile::fileBytes({}, QJsonArray{frondSettingsFile::machineEntry(info.name, info.device, prefs)});
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) return failure(tr("Couldn't write %1.").arg(QFileInfo(file).fileName()));
    notify(tr("Settings exported."));
}
// One machine's settings and controls from a file, which must be for the same device.
void MainWindow::importMachineSettings(const QString& path) {
    if (client.running() || busy) return failure(tr("Stop the running machine first."));
    const auto info = infoFor(path);
    const auto device = frondFirmware::deviceFromId(info.device);
    if (info.old || device == frondFirmware::Device::automatic) return;
    const auto file = QFileDialog::getOpenFileName(this, tr("Import settings"), {}, tr("Frond settings (*.json);;All files (*)"));
    if (file.isEmpty()) return;
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly)) return failure(tr("Couldn't read that file."));
    const auto parsed = frondSettingsFile::parse(in.read(8 << 20));
    if (!parsed.error.isEmpty()) return failure(parsed.error);
    if (parsed.machines.isEmpty()) return failure(tr("That file has no machine settings in it."));
    // The entry with this machine's name, else the only one.
    QJsonObject entry;
    for (const auto& value : parsed.machines) if (value.toObject().value("name").toString() == info.name) entry = value.toObject();
    if (entry.isEmpty()) {
        if (parsed.machines.size() != 1) return failure(tr("That file has settings for several machines and none named %1.").arg(info.name));
        entry = parsed.machines.first().toObject();
    }
    if (const auto why = frondSettingsFile::refuse(entry, device); !why.isEmpty()) return failure(why);
    QLockFile lock(path + ".lock"); lock.setStaleLockTime(0);
    if (!frondSessions::tryLockSession(lock, path)) return failure(tr("This machine is open in another Frond."));
    frondSessions::Preferences before;
    if (!frondSessions::readPreferences(path, &before, frondFirmware::fastByDefault(device))) return failure(tr("Couldn't read the machine settings."));
    const auto after = frondSettingsFile::applyMachine(before, entry, device);
    const auto changes = frondSettingsFile::machineChanges(before, after);
    if (changes.isEmpty()) return (void)QMessageBox::information(this, tr("Import settings"), tr("Nothing to change."));
    if (QMessageBox::question(this, tr("Import settings"), tr("These settings of %1 will change:").arg(info.name) + "\n\n" + changes.join('\n'),
                              QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Ok) return;
    if (const auto error = frondSessions::writePreferences(path, after); !error.isEmpty()) return failure(error);
    notify(tr("Settings imported."));
}
void MainWindow::showFirmware(frondFirmware::Device device) {
    FirmwareDialog dialog(firmwareRoot(), device, this);
    dialog.exec();
}
// True once the device's firmware is stored, asking for it through the Firmware dialog if not.
bool MainWindow::ensureFirmware(frondFirmware::Device device) {
    if (frondFirmware::ready(firmwareRoot(), device)) return true;
    FirmwareDialog dialog(firmwareRoot(), device, this);
    if (dialog.exec() != QDialog::Accepted) return false;
    if (frondFirmware::ready(firmwareRoot(), device)) return true;
    failure(tr("That firmware is for the %1. The %2 still needs its own.")
                .arg(frondFirmware::deviceName(dialog.imported()), frondFirmware::deviceName(device)));
    return false;
}
void MainWindow::addDevice() {
    if (client.running() || busy) return;
    const auto selected = sessionFile().isEmpty() ? frondFirmware::Device::automatic
        : frondFirmware::deviceFromId(infoFor(sessionFile()).device);
    const auto prefs = defaultPreferences(selected);
    FirmwareDialog dialog(firmwareRoot(), selected, this, &prefs, !settings.contains("windowScale"));
    dialog.offerCards(sessionFolder());
    if (dialog.exec() != QDialog::Accepted) return;
    const auto device = dialog.imported();
    if (frondFirmware::isZaurus(device)) {
        QString path;
        if (const auto error = dialog.storeZaurus(path); !error.isEmpty()) return failure(error);
        refreshSessions(path);
        startSession(infoFor(path));
        return;
    }
    const auto chosenCards = dialog.chosenCards();
    const auto mmcSource = frondFirmware::isNokiaGeosMmc(device) ? dialog.nokiaGeosMmcSource() : QString();
    const QFileInfo mmc(mmcSource);
    const auto mmcSizeError = tr("Choose a raw MMC image with a supported capacity.");
    if (!mmcSource.isEmpty() && (!mmc.isFile() || !frondNokiaGeosMmcImage::fits(mmc.size()))) return failure(mmcSizeError);
    const auto name = frondSessions::reserve(sessionFolder(), frondFirmware::deviceName(device), frondFirmware::deviceId(device));
    if (name.isEmpty())
        return failure(tr("Couldn't create the machine storage folder. Free some space and try again."));
    const auto path = frondSessions::filePath(sessionFolder(), name);
    QLockFile lock(path + ".lock"); lock.setStaleLockTime(0);
    if (!frondSessions::tryLockSession(lock, path)) return failure(tr("This machine is open in another Frond."));
    if (frondFirmware::psionBootSetup(device)) {
        const bool netBook = frondFirmware::isNetBook(device);
        const auto dir = frondSessions::machineDirOf(path);
        const auto stage = [&](const QString& source, bool card) {
            const auto target = dir + '/' + (card ? frondSessions::psionProBootCard : frondSessions::psionProBootOs);
            const auto pending = path + ".tmp-psion-boot";
            auto error = runCardJob(this, tr("Copying boot image…"), [&](const frondSessions::CopyProgress& progress) {
                qint64 done = 0;
                bool cancelled = false;
                const auto watch = [&](qint64 copied, qint64 total) {
                    cancelled = !progress(copied, total);
                    return !cancelled;
                };
                if (!frondSessions::copyChunked(source, pending, &done, QFileInfo(source).size(), watch, card) ||
                    !QFile::setPermissions(pending, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
                    return cancelled ? frondSessions::cancelledText() : tr("Couldn't copy the boot image.");
                return QString();
            });
            if (error.isEmpty()) error = frondFirmware::validatePsionBoot(device, pending, card);
            if (error.isEmpty() && !QFile::rename(pending, target)) error = tr("Couldn't save the boot image.");
            if (!error.isEmpty()) QFile::remove(pending);
            return error;
        };
        auto error = stage(dialog.psionBootSource(), !netBook && dialog.psionBootUsesCard());
        if (error.isEmpty() && netBook && !dialog.netBookCardSource().isEmpty())
            error = stage(dialog.netBookCardSource(), true);
        if (!error.isEmpty()) {
            lock.unlock();
            frondSessions::removeMachineFolder(dir);
            if (error != frondSessions::cancelledText()) failure(error);
            return;
        }
    }
    if (!mmcSource.isEmpty()) {
        const auto dir = frondSessions::machineDirOf(path);
        const auto target = dir + '/' + frondSessions::nokiaGeosStartMmc;
        const auto pending = target + ".frond.tmp-import";
        const auto error = runCardJob(this, tr("Copying the MMC image…"), [&](const frondSessions::CopyProgress& progress) {
            qint64 done = 0;
            bool cancelled = false;
            const auto watch = [&](qint64 copied, qint64 total) {
                cancelled = !progress(copied, total);
                return !cancelled;
            };
            if (!frondSessions::copyChunked(mmcSource, pending, &done, mmc.size(), watch, true) ||
                !QFile::setPermissions(pending, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
                return cancelled ? frondSessions::cancelledText() : tr("Couldn't copy the MMC image.");
            QFile copy(pending);
            if (!copy.open(QIODevice::ReadOnly)) return tr("Couldn't read the MMC image.");
            const auto magic = copy.read(7);
            if (copy.size() != mmc.size() || magic == "FRONDSD" || magic == "FRONDCF") return mmcSizeError;
            copy.close();
            return QFile::rename(pending, target) ? QString() : tr("Couldn't save the MMC image.");
        });
        if (!error.isEmpty()) {
            lock.unlock();
            frondSessions::removeMachineFolder(dir);
            if (error != frondSessions::cancelledText()) failure(error);
            return;
        }
    }
    if (const auto error = dialog.storeSiboAccessories(frondSessions::machineDirOf(path)); !error.isEmpty()) {
        lock.unlock();
        frondSessions::removeMachineFolder(frondSessions::machineDirOf(path));
        return failure(error);
    }
    if (const auto error = frondSessions::writePreferences(path, dialog.machineSettings->values()); !error.isEmpty()) {
        lock.unlock();
        frondSessions::removeMachineFolder(frondSessions::machineDirOf(path));
        return failure(error);
    }
    lock.unlock();
    refreshSessions(path);
    startSession(infoFor(path));
    if (client.running()) startCards = chosenCards;
}
// The command line and resume: a session file anywhere. One outside the managed folder runs
// from a new folder in it and is saved there.
void MainWindow::openSession(const QString& path, bool launchNow) {
    startupHandled = true;
    if (client.running()) return;
    if (!launchNow) {
        const auto error = importSession(QFileInfo(path).absoluteFilePath());
        if (!error.isEmpty() && error != frondSessions::cancelledText()) failure(error);
        return;
    }
    if (!QDir().mkpath(sessionFolder())) return failure(tr("Couldn't create the machine storage folder. Free some space and try again."));
    const auto resolved = frondSessions::locate(sessionFolder(), QFileInfo(path).absoluteFilePath());
    const auto source = QFileInfo(resolved).canonicalFilePath();
    if (source.isEmpty() || !(QFileInfo(source).isFile() || QFileInfo(source).isDir()))
        return failure(tr("Choose an existing machine file."));
    // Compare canonical paths so an XDG data directory symlink does not clone on every resume.
    const auto managedRoot = QFileInfo(sessionFolder()).canonicalFilePath();
    const auto load = QFileInfo(source).isDir() ? frondSessions::sessionFrondIn(source) : source;
    const auto header = frondSessions::readHeader(load);
    auto device = frondFirmware::deviceFromId(header.device);
    if (frondFirmware::hasInternalDisk(device) || frondFirmware::isSibo(device) || frondFirmware::isNokiaN900(device)) {
        if (!source.startsWith(managedRoot + '/')) {
            QString name;
            const auto error = runCardJob(this, tr("Importing the machine…"), [&](const frondSessions::CopyProgress& progress) {
                return frondSessions::importFile(managedRoot, source, &name, progress);
            });
            if (!error.isEmpty()) {
                if (error != frondSessions::cancelledText()) failure(error);
                return;
            }
            const auto imported = frondSessions::filePath(managedRoot, name);
            refreshSessions(imported);
            startSession(infoFor(imported));
        } else {
            startSession(infoFor(load));
        }
        return;
    }
    if (device == frondFirmware::Device::automatic) device = frondFirmware::Device::tx;
    if (!QFileInfo(coreFor(device)).isExecutable()) return failure(tr("The Frond emulator executable could not be found. Reinstall Frond or build both desktop and core targets."));
    QString target = load;
    QStringList arguments{load};
    bool reserved = false;
    if (!source.startsWith(managedRoot + '/')) {
        // The marker holds the new name until the first save, so no other Frond takes it. The core
        // copies or extracts the cards into that folder and runs from there, so the original
        // and the folder around it stay as they were.
        const auto name = frondSessions::reserve(managedRoot, frondFirmware::deviceName(device), frondFirmware::deviceId(device));
        if (name.isEmpty()) return failure(tr("Couldn't create the machine storage folder. Free some space and try again."));
        target = frondSessions::filePath(managedRoot, name);
        arguments << "--work-folder" << frondSessions::machineDir(managedRoot, name);
        QFile work(frondSessions::workPath(target));
        if (!work.open(QIODevice::WriteOnly)) {
            QFile::remove(frondSessions::markerPath(target));
            frondSessions::removeMachineFolder(frondSessions::machineDirOf(target));
            return failure(tr("Couldn't create the machine storage folder. Free some space and try again."));
        }
        reserved = true;
    }
    launch(target, arguments, device);
    if (reserved && !busy) {
        QFile::remove(frondSessions::markerPath(target));
        QFile::remove(frondSessions::preferencesPath(target));
        frondSessions::removeMachineFolder(frondSessions::machineDirOf(target));
    }
    refreshSessions();
}
QString MainWindow::coreFor(frondFirmware::Device device) const {
    return frondFirmware::runs68k(device) ? core68k : core;
}
void MainWindow::start() {
    if (client.running()) return;
    startupHandled = true;
    const auto path = sessionFile();
    if (path.isEmpty()) return;
    startSession(infoFor(path));
}
void MainWindow::startSession(const frondSessions::Info& info) {
    if (client.running() || info.old) return;
    startupHandled = true;
    const auto device = frondFirmware::deviceFromId(info.device);
    std::unique_ptr<QLockFile> firmwareLock;
    if (!QFileInfo(coreFor(device)).isExecutable()) return failure(tr("The Frond emulator executable could not be found. Reinstall Frond or build both desktop and core targets."));
    QStringList arguments;
    if (info.saved) {
        const auto source = QFileInfo(info.path).canonicalFilePath();
        if (source.isEmpty()) return failure(tr("Choose an existing machine file."));
        arguments << source;
        // A machine added with an unsupported ROM keeps opening it. A Treo session records the flag itself, and the
        // selected firmware variant may not be the session's.
        if (!frondFirmware::isTreo(device) && frondFirmware::storedAnyFirmware(firmwareRoot(), device)) arguments << "--any-firmware";
    } else if (!frondFirmware::isZaurus(device)) {
        if (!ensureFirmware(device)) return;
        QStringList ritaFiles;
        if (frondFirmware::splitFirmware(device)) {
            firmwareLock = std::make_unique<QLockFile>(frondFirmware::folder(firmwareRoot(), device) + "/active-set.lock");
            firmwareLock->setStaleLockTime(0);
            if (!firmwareLock->tryLock()) return failure(tr("The firmware set is in use. Try again."));
            ritaFiles = frondFirmware::ritaSet(firmwareRoot(), device, frondFirmware::ritaFamily(device));
            if (ritaFiles.isEmpty()) return failure(tr("Import the %1 firmware first.").arg(frondFirmware::deviceName(device)));
        }
        const auto [primary, nand] = frondFirmware::isTreo(device) ? frondFirmware::storedTreoPair(firmwareRoot()) :
            qMakePair(frondFirmware::storedPrimaryFirmware(firmwareRoot(), device), frondFirmware::storedNand(firmwareRoot(), device));
        arguments << "--device" << frondFirmware::deviceId(device) << (ritaFiles.isEmpty() ? primary : ritaFiles[0]);
        if (!ritaFiles.isEmpty()) {
            if (frondFirmware::folds(device)) arguments << "--nokia-language" << ritaFiles[1] << "--nokia-user" << ritaFiles[2];
            else arguments << "--p900-rolf" << ritaFiles[1] << "--p900-cdrive" << ritaFiles[2];
        }
        if (!nand.isEmpty()) arguments << "--nand" << nand;
        const bool anyFirmware = ritaFiles.isEmpty() ? frondFirmware::storedAnyFirmware(firmwareRoot(), device)
            : QFileInfo(QFileInfo(ritaFiles[0]).absolutePath() + "/any-firmware").isFile();
        if (anyFirmware) arguments << "--any-firmware";
        if (frondFirmware::isSibo(device)) {
            frondSessions::Preferences prefs;
            frondSessions::readPreferences(info.path, &prefs);
            if (prefs.siboRamKib) arguments << "--ram-kib" << QString::number(prefs.siboRamKib);
        }
        if (frondFirmware::isMde(device)) {
            frondSessions::Preferences prefs;
            frondSessions::readPreferences(info.path, &prefs);
            if (!prefs.mdeImage.isEmpty()) arguments[2] = frondFirmware::mdeImagePath(firmwareRoot(), prefs.mdeImage);
            if (!QFileInfo(arguments.value(2)).isFile()) return failure(tr("Import the selected Device Emulator image."));
            if (prefs.mdeRamMib) arguments << "--ram-size" << QString::number(prefs.mdeRamMib);
            if (prefs.mdeStorageMib) arguments << "--mde-storage" << QString::number(prefs.mdeStorageMib);
            // An image with no profile: the session records the screen and edition after this first start.
            // An other id whose hash has a profile now starts as that known image.
            if (deviceEmulator::IsCustomImageId(prefs.mdeImage.toStdString())) {
                if (!arguments.contains("--any-firmware")) arguments << "--any-firmware";
                arguments << "--mde-screen" << (prefs.mdeScreen.isEmpty() ? QStringLiteral("240x320") : prefs.mdeScreen)
                          << "--mde-edition" << (prefs.mdeEdition.isEmpty() ? QStringLiteral("pocketpc") : prefs.mdeEdition);
            }
        }
        if (deviceTypeIsPsionStrongArm5(int(device))) {
            frondSessions::Preferences prefs;
            frondSessions::readPreferences(info.path, &prefs);
            if (prefs.strongArmRamMib && deviceProfileSupportsRam5(int(device), unsigned(prefs.strongArmRamMib) << 20))
                arguments << "--ram-size" << QString::number(prefs.strongArmRamMib);
            if (frondFirmware::isNetPad(device)) {
                arguments << "--netpad-panel" << (prefs.netPadTransflective ? "transflective" : "reflective")
                          << "--netpad-orientation" << (prefs.netPadPortrait ? "portrait" : "landscape");
            }
        }
        if (int(device) == deviceTypePsionSeries5 || int(device) == deviceTypeOregonOsaris || frondFirmware::isGeofox(device)) {
            frondSessions::Preferences prefs;
            frondSessions::readPreferences(info.path, &prefs);
            const int ram = frondFirmware::isGeofox(device) ? prefs.geofoxRamMib :
                            int(device) == deviceTypePsionSeries5 ? prefs.series5RamMib : prefs.osarisRamMib;
            arguments << "--ram-size" << QString::number(ram);
        }
    }
    if (!QDir().mkpath(sessionFolder())) return failure(tr("Couldn't create the machine storage folder. Free some space and try again."));
    const auto folder = frondSessions::machineDirOf(canonicalSession(info.path));
    if (frondFirmware::isNokiaGeosMmc(device) && !info.saved) {
        const QFileInfo card(folder + '/' + frondSessions::nokiaGeosStartMmc);
        if (card.exists()) {
            if (!card.isFile() || card.isSymLink()) return failure(tr("Couldn't read the MMC image."));
            arguments << "--sd" << card.absoluteFilePath();
        }
    }
    if (frondFirmware::psionBootSetup(device) && !info.saved) {
        const bool netBook = frondFirmware::isNetBook(device);
        const QFileInfo card(folder + '/' + frondSessions::psionProBootCard);
        const QFileInfo os(folder + '/' + frondSessions::psionProBootOs);
        const bool haveOs = os.isFile() && !os.isSymLink();
        const bool haveCard = card.isFile() && !card.isSymLink();
        if (netBook && !haveOs) return failure(tr("Choose an OS image (OS.IMG or ZIP) when adding a netBook."));
        if (!haveOs && !haveCard) return failure(tr("Choose an OS image or CompactFlash boot card when adding a Series 5mx Pro."));
        if (haveOs) arguments << "--psion-os" << os.absoluteFilePath();
        if (haveCard && (netBook || !haveOs)) arguments << "--cf" << card.absoluteFilePath();
    }
    if (frondFirmware::isZaurus(device)) {
        const QFileInfo cf(folder + '/' + frondSessions::zaurusCf);
        const bool microdrive = frondFirmware::hasZaurusMicrodrive(device);
        if (microdrive && (!cf.isFile() || cf.isSymLink())) return failure(tr("The machine's internal CF image is missing."));
        if (!info.saved) {
            const auto backup = folder + '/' + frondSessions::zaurusNand;
            if (!QFileInfo(backup).isFile()) return failure(tr("The machine's Zaurus NAND backup is missing."));
            arguments << "--device" << frondFirmware::deviceId(device) << backup;
            const auto prom = folder + '/' + frondSessions::zaurusProm;
            if (QFileInfo(prom).isFile()) arguments << "--spitz-prom" << prom;
        }
        if (microdrive) arguments << "--microdrive" << cf.absoluteFilePath() << "--microdrive-writable";
    }
    // A new machine runs in its own folder, where cards above 128 MB live until the first save.
    if (!info.saved) {
        if (!QDir().mkpath(folder)) return failure(tr("Couldn't create the machine storage folder. Free some space and try again."));
        if (QFileInfo(folder).canonicalFilePath() != QFileInfo(sessionFolder()).canonicalFilePath())
            arguments << "--work-folder" << folder;
    }
    firmwareLaunchLock = std::move(firmwareLock);
    launch(canonicalSession(info.path), arguments, device);
    if (!client.running()) firmwareLaunchLock.reset();
}
// Starts the core on 'arguments' (the session file or the firmware) and saves to 'target'.
void MainWindow::launch(const QString& target, QStringList arguments, frondFirmware::Device startDevice) {
    sessionPath = target;
    for (auto& state : newtonCardStates) state.clear();
    holdKnown = holdOn = false;
    gamepadState.clear();
    cradleSetting.clear();
    cradleStartupPending = false;
    zaurusLid->setCurrentIndex(-1);
    psionCase.clear();
    treoLid.clear();
    ritaFlip.clear();
    ritaFlipButton->setText(tr("Flip"));
    zaurusUsbCableAttached = false;
    zaurusRemoteRelease->stop();
    zaurusRemoteState.clear();
    zaurusUpdateState.clear();
    zaurusResetCount.clear();
    zaurusRemoteKey.clear();
    const auto caps = frondFirmware::capabilities(startDevice);
    const bool m68k = frondFirmware::runs68k(startDevice);
    if (m68k) {
        // frond-68k runs from the one session file. Give the Visor its image folder below.
        for (const auto* option : {"--nand", "--work-folder"})
            for (int i = arguments.indexOf(option); i >= 0; i = arguments.indexOf(option))
                arguments.remove(i, std::min<qsizetype>(2, arguments.size() - i));
    }
    if (deviceTypeIsLego5(int(startDevice)) || deviceTypeIsVzVisor5(int(startDevice))) {
        const auto folder = frondSessions::machineDirOf(sessionPath);
        if (!folder.isEmpty()) arguments << "--work-folder" << folder;
    }
    sessionLock = std::make_unique<QLockFile>(sessionPath + ".lock");
    sessionLock->setStaleLockTime(0);
    if (!sessionLock->tryLock()) {
        sessionLock.reset();
        return failure(tr("This machine is already open, or its lock file could not be created."));
    }
    // A core left running by a Frond that stopped still holds the session while it saves.
    if (frondSessions::coreRunning(sessionPath)) {
        sessionLock.reset();
        return failure(tr("The Frond that last ran this machine is still saving it. Try again in a moment."));
    }
    if (!QFileInfo::exists(frondSessions::preferencesPath(target)) && !arguments.isEmpty() &&
        frondSessions::readPreferences(arguments.first(), &runningPreferences, frondFirmware::fastByDefault(startDevice))) {
        if (const auto error = frondSessions::writePreferences(target, runningPreferences); !error.isEmpty()) {
            sessionLock.reset(); return failure(error);
        }
    }
    const auto sourceSession = !arguments.isEmpty() && !arguments.first().startsWith("--") ? arguments.first() : QString();
    if (const auto error = loadPreferences(target, startDevice, &runningPreferences, sourceSession); !error.isEmpty()) {
        sessionLock.reset(); return failure(error);
    }
    runningDevice = startDevice == frondFirmware::Device::automatic ? frondFirmware::Device::tx : startDevice;
    emateDiagnostics = frondAudio::emateDiagnostics(runningDevice, sourceSession,
        frondFirmware::storedPrimaryFirmware(firmwareRoot(), runningDevice));
    if (deviceTypeIsWorkabout5(int(runningDevice))) {
        const auto& connector = runningPreferences.workaboutSerial;
        if (!connector.isEmpty() && (connector != "laser" || int(runningDevice) == deviceTypePsionWorkabout))
            arguments << "--workabout-serial" << connector;
        if (runningPreferences.workaboutNicd) arguments << "--workabout-nicd";
    }
    if (frondFirmware::isRx5915(runningDevice))
        arguments << "--rom-language" << (runningPreferences.romLanguage.isEmpty() ? "original" : "english");
    if (int(runningDevice) == deviceTypePsionSiena && !runningPreferences.sienaLanguage.isEmpty())
        arguments << "--siena-language" << runningPreferences.sienaLanguage;
    const bool dana = frondFirmware::isDana(startDevice);
    danaControls->setValues(runningPreferences.danaView);
    danaView.configure(dana, runningPreferences.danaView, devicePixelRatioF());
    if (dana) arguments << "--dana-view" << frondDana::argument(runningPreferences.danaView, devicePixelRatioF());
    loadSerialSettings(); loadUsbSettings(); loadIrdaSettings(); loadBluetoothSettings();
    if (syncWindow && frondFirmware::isNokiaGeos(startDevice)) syncWindow->hide();
    syncMachineId.clear(); syncMachineError.clear(); syncRunning = false;
    if (!emateDiagnostics && frondDesktopSync::available(frondDesktopSync::protocol(startDevice))) {
        syncMachineId = frondDesktopSync::machineId(target, syncMachineError);
        if (!syncMachineId.isEmpty()) arguments << "--sync-machine" << syncMachineId;
    }
    const bool clieSerialUnavailable = frondFirmware::isClieHhe(startDevice) && !frondDesktopSync::serialHotSync(startDevice);
    if ((syncMachineId.isEmpty() || clieSerialUnavailable) && serial->currentData() == "sync")
        serial->setCurrentIndex(serial->findData("off"));
    if (syncMachineId.isEmpty()) {
        if (usb->currentData() == "sync") usb->setCurrentIndex(usb->findData("off"));
        if (irda->currentData() == "sync") irda->setCurrentIndex(irda->findData("off"));
    }
    const bool faxFitted = sibo::supportsThreeFax(int(startDevice)) &&
                           QFileInfo(frondSessions::machineDirOf(target) + "/cards/" + sibo::threeFaxRomFile).isFile();
    if (caps.serial && !faxFitted && serialArgument() != "off" &&
        (serialArgument() != "keyboard" || frondPeripheral::Peripherals(int(startDevice)).keyboard(false, true, faxFitted)))
        arguments << "--serial" << serialArgument();
    // Calls to the HotSync number go to the machine's Sync Manager profile, or to a PTY without one.
    if ((caps.modem || frondFirmware::palmCfModem(startDevice)) &&
        frondFirmware::runs68k(startDevice)) arguments << "--modem-sync" << modemSyncArgument();
    if (frondFirmware::runs(startDevice, DeviceHardware5::usb) && usbArgument() != "off") arguments << "--usb" << usbArgument();
    frondLink::setInfraredPrinterChoice(irda, frondFirmware::infraredPrinter(startDevice),
            (frondFirmware::isRita(startDevice) || frondFirmware::isNokiaGeos(startDevice))
            ? frondFirmware::hardwareReason() : QString());
    if (caps.infrared && irdaArgument() != "off") arguments << "--irda" << irdaArgument();
    if (frondFirmware::isNokiaGeos(startDevice) && runningPreferences.nokiaTestPhone)
        arguments << "--nokia-phone-peer" << "test";
    // This Frond and connections start off: the hub listens first, then bluetooth-mode points the core at it.
    bluetoothCore = caps.bluetooth && !bluetoothViaHub() ? bluetoothArgument() : QStringLiteral("off");
    bluetoothCoreChoice = bluetoothCore == "off" ? QStringLiteral("off") : bluetoothChoice();
    bluetoothSent.clear(); bluetoothListening = false; bluetoothAttach = {};
    networkApplied = networkStartPending = networkStartReply = false;
    if (bluetoothCore != "off") arguments << "--bluetooth" << bluetoothCore;
    bluetoothLinkText = caps.bluetooth && bluetoothChoice().startsWith("link:") && !frondLink::knownLink(bluetoothChoice())
        ? tr("Bluetooth: Unknown connection") : QString();
    irdaLinkText = caps.infrared && irdaChoice().startsWith("link:") && !frondLink::knownLink(irdaChoice())
        ? tr("Infrared: Unknown connection") : QString();
    serialLinkText = caps.serial && serialChoice().startsWith("link:") && !frondLink::knownLink(serialChoice())
        ? tr("Serial: Unknown connection") : QString();
    soundToggle->setChecked(caps.sound && runningPreferences.audio);
    if (!caps.sound || !runningPreferences.audio) arguments << "--no-sound";
    if (!runningPreferences.rumble) arguments << "--no-rumble";
    controllerMapUnsent.clear();
    appActiveUnsent = QGuiApplication::applicationState() == Qt::ApplicationActive ? "on" : "off";
    if (runningPreferences.controllerMapSet && !runningPreferences.controllerMap.isEmpty())
        arguments << "--controller-map" << runningPreferences.controllerMap;
    if (frondFirmware::profile(startDevice).board == DeviceBoard5::imx1Zodiac)
        arguments << frondSessions::musicArguments(runningPreferences) << frondSessions::directStickArguments(runningPreferences);
    if (int(startDevice) == deviceTypeAximX51v) arguments << frondSessions::hostGpu3dArguments(runningPreferences);
    if (frondFirmware::webPages(startDevice))
        arguments << frondSessions::webPagesArguments(runningPreferences, frondSessions::machineDirOf(target));
    // Nothing is known about this machine yet; the core's answer to battery-state sets it right.
    batteryKnown = batterySupported = false;
    h4350BatteryDoorState.clear();
    batteryChargingSupported = true;
    // The core starts, or reopens a saved machine, with the host's level now, not the default until the first read.
    if (runningPreferences.batteryMode == "host") hostBattery = frondBattery::readHost();
    batterySent = batterySpec();
    if (const auto power = frondControl::MachineControl(int(runningDevice)).request(
            frondControl::Action::BatteryLaunch, false, batterySent.toStdString()))
        arguments << power.command << QString::fromStdString(power.argument);
    else if (!batterySent.isEmpty()) qWarning("Skipping invalid battery launch setting");
    arguments << frondSessions::wifiArguments(runningDevice, runningPreferences);
    if (runningPreferences.headphonesIn && frondFirmware::headphonesSupported(runningDevice))
        arguments << "--headphones-in";
    powerSupported = frondAudio::powerButtonSupported(startDevice, sourceSession, frondFirmware::storedPrimaryFirmware(firmwareRoot(), startDevice));
    if (!m68k && runningPreferences.fastAudio) {
        const auto option = frondAudio::lowLatencyOption(startDevice, sourceSession,
            frondFirmware::storedPrimaryFirmware(firmwareRoot(), startDevice));
        if (!option.isEmpty()) arguments << option;
    }
    // Draw a 160-pixel Palm LCD at twice its pixel size at 1×.
    const auto& lcd = frondFirmware::profile(startDevice).frontend;
    const bool lowRes = lcd.width == 160 || (m68k && lcd.height == 160);
    // The core's window is in device pixels on X11, so the size follows the screen's scale factor. Windows and macOS windows scale themselves.
    const double ratio = QGuiApplication::platformName() == QLatin1String("xcb") ? devicePixelRatioF() : 1.0;
    resolvedScale = sizeQuartersFor(runningPreferences, startDevice);
    arguments << "--window-scale" << QString::number(std::min(8.0, resolvedScale / (lowRes ? 2.0 : 4.0) * ratio));
    // The Palm's window follows Frond's window when it is embedded.
    embedWanted = !frondFirmware::isRita(startDevice) && runningRules::embedPossible(QGuiApplication::platformName(), qEnvironmentVariableIsSet("FROND_TRY_EMBED"));
    embedTried = embedded = false;
    // fit, so the Palm takes the window's size at the quarter steps too; whole would floor 1.25x to 1x.
    const bool caseFits = frondFirmware::caseFitsWindow(startDevice);
    if (embedWanted || caseFits) arguments << "--window-fit" << "fit";
    if (embedWanted) arguments << "--window-hidden";
    // A controller already plugged in is only known once the core says, which then hides them.
    controllerConnected = false;
    touchHiddenNow = frondSessions::touchHidden(runningPreferences.touchControls, appTouchControls(), false);
    if (buttonsHidden()) arguments << "--hide-buttons";
    buttonsHiddenSent = buttonsHidden();
    runningBar->setBarShown(runningPreferences.barShown);
    if (runningPreferences.smooth) arguments << "--smooth-lcd";
    if (int(startDevice) == deviceTypeTX && settingsDialog->txClipboard->isChecked()) arguments << "--clipboard";
    if (int(startDevice) == deviceTypeH4350 && settingsDialog->h4350Clipboard->isChecked()) arguments << "--ce-clipboard";
    if (int(startDevice) == deviceTypeAximX51v && settingsDialog->aximX51vClipboard->isChecked()) arguments << "--ce-clipboard";
    if (int(startDevice) == deviceTypeIpaq210 && settingsDialog->ipaq210Clipboard->isChecked()) arguments << "--ce-clipboard";
    if (m68k) {
        if (runningPreferences.contrastSet && frondFirmware::lcdContrast(startDevice))
            arguments << "--contrast" << QString::number(runningPreferences.contrast);
        if (settingsDialog->palmClipboard->isChecked()) arguments << "--clipboard";
    } else if (runningPreferences.fastEngine && frondFirmware::engineChoice(startDevice)) arguments << "--engine" << "fast";
    else if (frondFirmware::coreDefaultsFast(startDevice)) arguments << "--engine" << "exact";
    if (const auto speed = frondSessions::speedForCore(runningPreferences, m68k); speed != "original") arguments << "--speed" << speed;
    {
        const QSignalBlocker blocked(contrast);
        contrast->setValue(runningPreferences.contrast);
    }
    if (const auto slider = frondControl::MachineControl(int(startDevice)).request(
            frondControl::Action::Slider, runningPreferences.showKeyboard))
        arguments << QString::fromLatin1(slider.command) << QString::fromStdString(slider.argument);
    else if (runningRules::traitsFor(startDevice).keyboardChoice && !runningPreferences.showKeyboard)
        arguments << "--hide-keyboard";
    if (startDevice == frondFirmware::deviceFromId("psion-revo-plus"))
        arguments << "--psion-model" << (runningPreferences.mako ? "mako" : "revo-plus");
    if (frondFirmware::isGeofox(startDevice) && !runningPreferences.geofoxKeyboard.isEmpty())
        arguments << "--geofox-keyboard" << runningPreferences.geofoxKeyboard;
    if (!frondFirmware::isMaemo(startDevice) && frondSessions::jogControlsShown(frondFirmware::profile(startDevice).frontend))
        arguments << "--jog-controls" << frondSessions::jogControlsName(runningPreferences.jogControls);
    if (frondSessions::jogLandscapeShown(frondFirmware::profile(startDevice).frontend))
        arguments << "--jog-controls-landscape" << frondSessions::jogLandscapeName(runningPreferences.jogLandscape);
    // The machine's game controller setting wins over the session's at start.
    if (frondFirmware::profile(startDevice).frontend.clieGamepad && runningPreferences.gamepadSet)
        arguments << "--gamepad" << (runningPreferences.gamepad ? "on" : "off");
    // A saved machine in the managed folder: its slot (a linked card it takes now) gives the card
    // flags. frond-68k takes its cards by path once it runs (firstStartPending), and first the
    // cards an older Frond kept in dana-cards/ move into the machine and Cards.
    finalSaved = false; linkedWatcher.reset(); linkedWatcherId.clear(); linkedHolder.clear(); cardMove = {};
    linked2Watcher.reset(); linked2WatcherId.clear(); cardSlot = 0; secondStartPending = false;
    firstStartPending = frondFirmware::linkedCards(startDevice);
    const auto machine = frondSessions::machineDirOf(target);
    runningMessagingId.clear();
    if (frondFirmware::isNokiaGeos(startDevice)) {
        QString problem;
        runningMessagingId = frondDesktopSync::machineId(target, problem);
        if (!runningMessagingId.isEmpty())
            arguments << "--messaging-folder" << messagingRoot() << "--messaging-machine" << runningMessagingId;
    }
    if (frondFirmware::isMde(startDevice)) {
        const auto port = [](const QString& text) {
            const auto value = text.trimmed();
            return value.isEmpty() ? QString("off") : value;
        };
        const auto& mde = runningPreferences;
        arguments << "--mde-network" << mde.mdeNetwork << "--mde-sync" << mde.mdeSync
                  << "--mde-audio-route" << QString::number(mde.mdeAudioRoute)
                  << "--mde-cellular" << port(mde.mdeCellular)
                  << "--mde-com1" << port(mde.mdeCom1) << "--mde-com2" << port(mde.mdeCom2)
                  << "--mde-com3" << port(mde.mdeCom3) << "--mde-infrared" << port(mde.mdeInfrared);
        if (!mde.mdeFolder.isEmpty()) arguments << "--mde-folder" << mde.mdeFolder;
        if (mde.mdeBar != "phone") arguments << "--mde-bar" << mde.mdeBar;
        if (!syncMachineId.isEmpty() && port(mde.mdeCellular) != "off") {
            runningMessagingId = syncMachineId;
            arguments << "--messaging-folder" << messagingRoot() << "--messaging-machine" << runningMessagingId;
        }
    }
    if (runningRules::symbianMessaging(startDevice) && !syncMachineId.isEmpty()) {
        runningMessagingId = syncMachineId;
        arguments << "--messaging-folder" << messagingRoot() << "--messaging-machine" << runningMessagingId;
    }
    if (frondFirmware::isTreo(startDevice)) {
        const auto variant = !sourceSession.isEmpty() ? frondAudio::sessionTreoVariant(sourceSession) :
            frondFirmware::treoVariant(arguments.value(2));
        // A new machine on the "Other" firmware has no messaging, even with a stock IPL.
        const bool otherFirmware = sourceSession.isEmpty() && frondFirmware::storedAnyFirmware(firmwareRoot(), startDevice);
        if (variant == treo650Firmware::Variant::Gsm120 && !otherFirmware && !syncMachineId.isEmpty()) {
            runningMessagingId = syncMachineId;
            arguments << "--messaging-folder" << messagingRoot() << "--messaging-machine" << runningMessagingId;
        }
    }
    if ((!m68k || frondFirmware::linkedCards(startDevice)) && !sourceSession.isEmpty() &&
        QFileInfo(sourceSession).canonicalFilePath() == QFileInfo(target).canonicalFilePath() &&
        QFileInfo(frondCards::sessionsOf(machine)).canonicalFilePath() == QFileInfo(sessionFolder()).canonicalFilePath()) {
        if (m68k)
            frondCards::moveLinkedIn(sessionFolder(), machine,
                                     QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/dana-cards"));
        QString cardRecoveryError;
        arguments << frondCards::takeAtStart(sessionFolder(), machine, &linkedHolder, nullptr, m68k, &cardRecoveryError);
        if (!cardRecoveryError.isEmpty()) {
            sessionLock.reset();
            firstStartPending = false;
            return failure(cardRecoveryError);
        }
        for (int n = 0; n < frondCards::slotCount; ++n) {
            const auto slot = frondCards::readSlot(machine, n);
            if (slot.link.isEmpty() || !frondCards::cardFileIn(machine, n).isEmpty()) continue;
            (n ? linked2WatcherId : linkedWatcherId) = slot.link;
            (n ? linked2Watcher : linkedWatcher) = std::make_unique<frondCards::FreeWatcher>(frondCards::libraryFor(sessionFolder()), slot.link,
                                                                                         [this](bool) { refresh(); });
        }
    } else if (frondFirmware::linkedCards(startDevice)) {
        arguments << frondCards::outsideArguments(arguments.value(0), sessionFolder(),
                                                 QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/dana-cards"));
    }
    if (frondFirmware::hasCompactFlash(startDevice) && frondSessions::zaurusCfSwapOf(machine) && !arguments.contains("--card-swap"))
        arguments << "--card-swap";
    // If Frond goes without stopping the Palm, the core saves the working session itself.
    arguments << "--save-on-disconnect" << QFileInfo(target).absoluteFilePath();
    // With the gdb server on, the core listens on this computer's loopback and the Palm waits for gdb. Over the
    // network, the core takes a free loopback port and gdbRelay takes gdb on the chosen port of every address; when
    // the relay can't listen, gdb stays on that loopback port and the notice says why.
    const bool gdbWanted = settings.value("gdbServer", false).toBool() && frondFirmware::gdbServer(startDevice);
    const quint16 gdbPort = quint16(settings.value("gdbPort", 2159).toInt());
    QString gdbWhere = QStringLiteral("127.0.0.1:%1").arg(gdbPort), gdbError;
    gdbRelay.stop();
    if (gdbWanted && settings.value("gdbNetwork", false).toBool()) {
        const quint16 corePort = GdbRelay::freeLoopbackPort();
        if (!corePort) {
            gdbError = tr("no free port");
            arguments << "--gdb" << QString::number(gdbPort);
        } else if (gdbRelay.start(gdbPort, corePort, &gdbError)) {
            arguments << "--gdb" << QString::number(corePort);
            QStringList where;
            for (const auto& address : GdbRelay::addresses())
                where << (address.contains(':') ? QStringLiteral("[%1]:%2") : QStringLiteral("%1:%2")).arg(address).arg(gdbPort);
            if (!where.isEmpty()) gdbWhere = where.join(QStringLiteral(", "));
        } else {
            arguments << "--gdb" << QString::number(corePort);
            gdbWhere = QStringLiteral("127.0.0.1:%1").arg(corePort);
        }
    } else if (gdbWanted) {
        arguments << "--gdb" << QString::number(gdbPort);
    }
    // The ARM core waits for gdb before it answers the control link; frond-68k runs the Palm and answers first.
    client.setWaitsBeforeLink(gdbWanted && !frondFirmware::runs68k(startDevice));
    stopping = closeAfterStop = allowClose = false;
    log->clear(); busy = true;
    const QString host = frondInstallerRunner::conduitHostPath();
    QProcessEnvironment environment(QProcessEnvironment::InheritFromParent);
    if (!host.isEmpty() && qEnvironmentVariableIsEmpty("FROND_PALM_CONDUIT_HOST")) {
        environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("FROND_PALM_CONDUIT_HOST"), host);
    }
    const bool launched = client.start(coreFor(startDevice), arguments, environment);
    if (!launched) { busy = false; sessionLock.reset(); gdbRelay.stop(); }
    else { attachInfrared(); attachSerial(); attachBluetooth(); }
    refresh();
    notify(!launched ? tr("Could not start the device.") : !gdbError.isEmpty() ? tr("gdb over the network: %1. Waiting for gdb at %2").arg(gdbError, gdbWhere)
                     : gdbWanted ? tr("Waiting for gdb at %1").arg(gdbWhere)
                                                                      : tr("Starting the device…"));
}
QString MainWindow::bluetoothChoice() const {
    const auto mode = bluetooth->currentData().toString();
    return mode == "socket" ? "socket:" + bluetoothSocket->text() : mode;
}
bool MainWindow::bluetoothViaHub() const {
    const auto choice = bluetoothChoice();
    return choice == "radio" || choice == "phone" || choice == "gps" || (choice.startsWith("link:") && choice != "link:local" && frondLink::knownLink(choice));
}
// The core's endpoint: the socket path, or the hub's socket for this window.
QString MainWindow::bluetoothArgument() const {
    const auto choice = bluetoothChoice();
    return frondLink::connectionArgument(int(runningDevice), DeviceHardware5::bluetooth, choice, [&] {
        if (!bluetoothViaHub()) return QString();
        const auto tag = QString::number(QCoreApplication::applicationPid());
        return frondLink::coreSocketPath("bt", choice == "gps" ? tag + "-gps" + QString::number(bluetoothGpsRun) : tag);
    });
}
void MainWindow::loadBluetoothSettings() {
    bluetoothGpsReplay.clear();
    const auto value = frondFirmware::isRita(runningDevice) && runningPreferences.bluetooth == "phone"
        ? QStringLiteral("off") : runningPreferences.bluetooth;
    const QSignalBlocker blocked(bluetooth);
    frondLink::addConnectionChoices(bluetooth, value, false);
    bluetooth->setCurrentIndex(std::max(0, bluetooth->findData(value.startsWith("socket:") ? QString("socket") : value)));
    if (value.startsWith("socket:")) bluetoothSocket->setText(value.mid(7));
}
void MainWindow::showBluetooth(const QString& state) {
    const bool imageMissing = int(currentDevice()) == deviceTypeClieTH55 && state == "unavailable";
    const bool changed = imageMissing != bluetoothImageMissing;
    bluetoothImageMissing = imageMissing;
    if (imageMissing) {
        bluetoothState->clear();
        if (changed) { attachBluetooth(); refresh(); }
        return;
    }
    // Through the hub its status shows instead of the socket.
    if (!state.isEmpty() && state != "off" && bluetoothViaHub() && bluetoothCore == bluetoothArgument()) {
        bluetoothState->setText(bluetoothLinkText); refresh(); return;
    }
    bluetoothState->setText(state.isEmpty() || state=="off" ? QString() : tr("Bluetooth: %1").arg(state));
}
void MainWindow::attachBluetooth() {
    const bool wanted = client.running() && !bluetoothImageMissing && frondFirmware::capabilities(runningDevice).bluetooth && bluetoothViaHub() &&
                        !bluetoothArgument().startsWith("off");
    if (!wanted) {
        link.setSticky("bt", {}); bluetoothAttach = {}; bluetoothListening = false;
        if (!bluetoothChoice().startsWith("link:")) bluetoothLinkText.clear();
        return;
    }
    const auto choice = bluetoothChoice();
    QJsonObject op{{"op", "bt-attach"}, {"machine", QFileInfo(sessionPath).completeBaseName()},
                         {"device", frondFirmware::deviceName(runningDevice)},
                         {"link", choice == "radio" || choice == "phone" || choice == "gps" ? QStringLiteral("radio") : choice.mid(5)},
                         {"socket", bluetoothArgument()}};
    // The phone is a second device on this Frond's radio, which the hub runs beside it.
    if (choice == "phone") op["phone"] = true;
    if (choice == "gps") op["gpsReplay"] = bluetoothGpsReplay;
    // With a Sync Manager profile assigned the phone gets a radio private to this machine and syncs to it.
    if (choice == "phone" && !syncMachineId.isEmpty()) {
        frondSync::SyncLibrary library;
        QString error;
        if (frondDesktopSync::openLibrary(library, error) &&
            library.FindAssignment(frondSync::MachineDeviceKey(syncMachineId.toStdString()))) {
            op["syncFolder"] = QString::fromStdString(std::string(library.Root()));
            op["syncMachine"] = syncMachineId;
        }
    }
    if (op == bluetoothAttach) return;
    bluetoothAttach = op;
    bluetoothListening = false;
    bluetoothLinkText = choice == "radio"   ? tr("Bluetooth: This Frond's radio")
                        : choice == "phone" ? tr("Bluetooth: %1, with the mobile phone").arg(phoneRadioName())
                        : choice == "gps" ? tr("Bluetooth GPS: starting…")
                                            : tr("Bluetooth: connecting to %1").arg(frondLink::connectionName(choice.mid(5)));
    link.setSticky("bt", op);
    if (bluetoothCore == bluetoothArgument()) bluetoothState->setText(bluetoothLinkText);
    refresh();
}
// Points the core at the hub's socket once the hub listens there and the core is free.
void MainWindow::applyBluetoothLink() {
    if (!client.running() || stopping || !frondFirmware::capabilities(runningDevice).bluetooth ||
        bluetoothImageMissing || !bluetoothViaHub() || !bluetoothListening || !bluetoothSent.isEmpty()) return;
    const auto argument = bluetoothArgument();
    if (argument == bluetoothCore || !client.available()) return;
    if (send("bluetooth-mode", argument)) bluetoothSent = argument;
}
// A machine with a Sync Manager profile gets a radio of its own for the phone; others share the app's.
QString MainWindow::phoneRadioName() const {
    return bluetoothAttach.contains("syncMachine") ? tr("This machine's own radio") : tr("This Frond's radio");
}
void MainWindow::showBluetoothLink(const QJsonObject& s) {
    const auto peer = s.value("peer").toString(), state = s.value("state").toString();
    QString text;
    if (!s.value("listening").toBool()) text = tr("Bluetooth: couldn't make the controller socket");
    else if (state == "radio" && bluetoothChoice() == "phone") {
        // The phone's call: idle, dialling or online SPEED, once the phone has said.
        const auto call = s.value("call").toString().split(' ');
        const auto radioName = phoneRadioName();
        text = call[0] == "online" && call.size() > 1 ? tr("Bluetooth: %1, Mobile phone: online at %2").arg(radioName, call[1])
               : call[0] == "dialling" ? tr("Bluetooth: %1, Mobile phone: dialling").arg(radioName)
               : call[0] == "idle" ? tr("Bluetooth: %1, Mobile phone: idle").arg(radioName)
                                    : tr("Bluetooth: %1, with the mobile phone").arg(radioName);
    }
    else if (state == "radio" && bluetoothChoice() == "gps") {
        const auto gps = s.value("gps").toString();
        if (gps == "connected") text = tr("Bluetooth GPS: connected");
        else if (gps == "finished") text = tr("Bluetooth GPS: replay finished");
        else if (gps == "ready") text = tr("Bluetooth GPS: ready to pair or connect");
        else if (gps == "error") text = tr("Bluetooth GPS: could not start or read the replay");
        else text = tr("Bluetooth GPS: starting…");
    }
    else if (state == "radio") text = tr("Bluetooth: This Frond's radio");
    else if (state == "noradio") text = tr("Bluetooth: this Frond has no radio (btvirt is missing)");
    else if (state == "nophone") text = bluetoothChoice() == "gps"
        ? tr("Bluetooth GPS: receiver program is missing")
        : tr("Bluetooth: this Frond has no mobile phone (bluetooth-phone is missing)");
    else if (state == "here") text = tr("Bluetooth: this Frond's radio, with %1").arg(peer);
    else if (state == "there") text = tr("Bluetooth: %1's radio").arg(peer);
    else if (state == "notfound") text = tr("Bluetooth: %1 not found").arg(peer);
    else if (state == "keychanged") text = tr("Bluetooth: %1 key changed, pair again").arg(peer);
    else if (state == "forgotten") text = tr("Bluetooth: pair again with %1").arg(peer);
    else if (state == "unknown") text = tr("Bluetooth: Unknown connection");
    else text = tr("Bluetooth: connecting to %1").arg(peer);
    bluetoothLinkText = text;
    const bool listening = s.value("listening").toBool();
    if (listening && !bluetoothListening) { bluetoothListening = true; applyBluetoothLink(); }
    if (client.running() && bluetoothViaHub()) { bluetoothState->setText(text); refresh(); }
}
QString MainWindow::irdaChoice() const {
    const auto choice = irda->currentData().toString();
    if (choice == "unix") return "unix:" + irdaUnix->text().trimmed();
    return choice == "tcp" ? "tcp:" + QString::number(irdaPort->value()) : choice;
}
// A connection runs the core's IR on a Unix socket the hub joins to the link; one per window.
QString MainWindow::irdaArgument() const {
    const auto choice = irdaChoice();
    return frondLink::connectionArgument(int(runningDevice), DeviceHardware5::infrared, choice, [&] {
        if (!frondLink::knownLink(choice)) return QString();
        return frondLink::coreSocketPath("ir", QString::number(QCoreApplication::applicationPid()));
    });
}
// Leaving printer mode throws away output that is still held or arriving.
bool MainWindow::leavePrinterOk() {
    if (runningPreferences.infrared != "printer" || irdaChoice() == "printer") return true;
    const auto& s = irPrint.status;
    const bool unsaved = !irPrint.held.isEmpty() || (s.valid && (s.bytes > 0 || s.receiving > 0 || s.state == "receiving"));
    if (!unsaved) return true;
    return QMessageBox::question(this, tr("Discard the print?"),
                                 tr("The infrared printer has output you haven't saved or printed. Changing the choice discards it."),
                                 QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Discard;
}
// Leaving the serial port's Printer or Printer via PC cuts off a job still arriving; held jobs stay.
bool MainWindow::leaveSerialPrinterOk() {
    const auto& was = runningPreferences.serial;
    if ((was != "printer" && was != "plp-printer") || serialChoice() == was) return true;
    const auto& s = was == "printer" ? serialPrint.status : pcPrint.status;
    if (!s.valid || (s.receiving <= 0 && s.state != "receiving")) return true;
    return QMessageBox::question(this, tr("Discard the print?"),
                                 was == "printer"
                                     ? tr("The serial printer is receiving a print. Changing the choice discards it.")
                                     : tr("The PC printer is receiving a print. Changing the choice discards it."),
                                 QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Discard;
}
void MainWindow::loadIrdaSettings() {
    // A saved Mobile phone on a device whose phone link isn't checked starts off, as on Android.
    const auto value = runningPreferences.infrared == "phone" && frondFirmware::irPhoneUnchecked(runningDevice) &&
        !frondFirmware::irPcLink(runningDevice)
        ? QStringLiteral("off") : runningPreferences.infrared;
    const QSignalBlocker blocked(irda);
    frondLink::setPhoneChoice(irda, frondFirmware::capabilities(runningDevice).irPhone,
                             frondFirmware::irPhoneUnchecked(runningDevice), frondFirmware::irPcLink(runningDevice));
    frondLink::addConnectionChoices(irda, value);
    irda->setCurrentIndex(std::max(0, irda->findData(
        value.startsWith("tcp:") || value.startsWith("unix:") ? value.section(':', 0, 0) : value)));
    irdaUnix->setText(value.startsWith("unix:") ? value.mid(5) : QString());
    irdaPort->setValue(value.startsWith("tcp:") ? value.mid(4).toInt() : 5030);
}
void MainWindow::refreshIrdaChoices() {
    for (auto* combo : {irda, serial, bluetooth}) {
        const auto current = combo->currentData().toString();
        const QSignalBlocker blocked(combo);
        frondLink::addConnectionChoices(combo, current, combo != bluetooth);
        combo->setCurrentIndex(std::max(0, combo->findData(current)));
    }
}
void MainWindow::showIrda(const QString& state) {
    if(state.isEmpty()){irdaState->clear();return;}
    const auto parts=state.split(' ',Qt::SkipEmptyParts);
    const auto mode=parts.value(0).section(':',0,0);
    // On a connection the hub's status shows instead of the socket.
    if (mode == "unix" && irda->currentData().toString().startsWith("link:")) { irdaState->setText(irdaLinkText); refresh(); return; }
    // Off can be the reply while the Unix socket path is still being entered.
    if (mode != "off" || irda->currentData() != "unix" || QDir::isAbsolutePath(irdaUnix->text()))
        irda->setCurrentIndex(std::max(0,irda->findData(mode)));
    if(mode=="tcp"){
        const auto port=parts.value(1).section(':',-1).toInt();if(port>0)irdaPort->setValue(port);
    }
    if (mode == "printer") { irdaState->setText(tr("Printer: ready")); refresh(); return; }
    // "sync idle|linked|open; SYNC-STATE": the IR HotSync PC.
    if (mode == "sync") {
        const auto phase = parts.value(1).section(';', 0, 0);
        irdaState->setText(phase == "idle" ? tr("Infrared: Sync Manager") : tr("Infrared: Sync Manager, linked"));
        refresh(); return;
    }
    if (mode == "phone") {
        const auto phase = parts.value(1);
        if (frondFirmware::irPcLink(runningDevice)) {
            irdaState->setText(phase == "direct" ? tr("PC Link: linked") : tr("PC Link: ready"));
            refresh();
            return;
        }
        irdaState->setText(phase == "online" && parts.size() > 2 ? tr("Mobile phone: online at %1").arg(parts[2])
                           : phase == "dialling" ? tr("Mobile phone: dialling")
                           : phase == "linked" ? tr("Mobile phone: linked") : tr("Mobile phone: idle"));
        refresh(); return;
    }
    irdaState->setText(state=="off"?QString():tr("Infrared: %1").arg(state));refresh();
}
void MainWindow::attachInfrared() {
    const auto choice = irdaChoice();
    const bool wanted = client.running() && frondFirmware::capabilities(runningDevice).infrared &&
                        frondLink::knownLink(choice) && irdaArgument().startsWith("unix:");
    if (!wanted) { link.setSticky("ir", {}); if (!choice.startsWith("link:")) irdaLinkText.clear(); return; }
    irdaLinkText = tr("Infrared: connecting to %1").arg(frondLink::connectionName(choice.mid(5)));
    link.setSticky("ir", {{"op", "ir-attach"}, {"machine", QFileInfo(sessionPath).completeBaseName()},
                          {"device", frondFirmware::deviceName(runningDevice)}, {"link", choice.mid(5)},
                          {"socket", irdaArgument().mid(5)}});
    irdaState->setText(irdaLinkText);
    refresh();
}
void MainWindow::showIrdaLink(const QJsonObject& s) {
    const auto peer = s.value("peer").toString(), state = s.value("state").toString(), far = s.value("far").toString();
    const auto machine = s.value("machine").toString().isEmpty() ? s.value("device").toString() : s.value("machine").toString();
    QString text;
    if (state == "joined") text = far == "asleep" ? tr("Infrared: %1, device asleep").arg(peer) :
                                  far == "paused" ? tr("Infrared: %1, device paused").arg(peer) :
                                  tr("Infrared: %1, joined to %2").arg(peer, machine);
    else if (state == "waiting") text = tr("Infrared: waiting for a machine on %1").arg(peer);
    else if (state == "busy") text = tr("Infrared on %1 is in use by %2").arg(peer, s.value("busyBy").toString());
    else if (state == "notfound") text = tr("Infrared: %1 not found").arg(peer);
    else if (state == "keychanged") text = tr("Infrared: %1 key changed, pair again").arg(peer);
    else if (state == "forgotten") text = tr("Infrared: pair again with %1").arg(peer);
    else if (state == "unknown") text = tr("Infrared: Unknown connection");
    else text = tr("Infrared: connecting to %1").arg(peer);
    irdaLinkText = text;
    if (client.running() && irda->currentData().toString().startsWith("link:")) { irdaState->setText(text); refresh(); }
}
QString MainWindow::messagingRoot() const {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/messaging";
}

void MainWindow::showMessages(const QString& selected, bool showFaxes) {
    auto store = frondRadio::MessagingCentre::Open(messagingRoot().toStdString());
    if (!store) return failure(tr("Couldn't open Messaging Centre."));
    std::vector<MessagingWindow::Recipient> recipients;
    for (const auto& info : frondSessions::list(sessionFolder())) {
        const auto device = frondFirmware::deviceFromId(info.device);
        const bool mde = frondFirmware::isMde(device);
        const bool geos = frondFirmware::isNokiaGeos(device);
        const bool rita = runningRules::symbianMessaging(device);
        if (info.old || (!mde && !geos && !rita && !frondFirmware::isTreo(device))) continue;
        QString id = frondDesktopSync::readMachineId(info.path);
        if (id.isEmpty()) {
            QLockFile lock(info.path + ".lock");
            lock.setStaleLockTime(0);
            if (!frondSessions::tryLockSession(lock, info.path)) continue;
            QString problem;
            id = frondDesktopSync::machineId(info.path, problem);
        }
        if (id.isEmpty()) continue;
        const auto variant = geos || rita ? treo650Firmware::Variant::Unknown :
            info.saved ? frondAudio::sessionTreoVariant(info.path) :
            frondFirmware::storedAnyFirmware(firmwareRoot(), device) ? treo650Firmware::Variant::Unknown :
            frondFirmware::treoVariant(frondFirmware::storedPrimaryFirmware(firmwareRoot(), device));
        bool gsm = geos || rita || variant == treo650Firmware::Variant::Gsm120 || id == runningMessagingId;
        if (mde) {
            frondSessions::Preferences preferences;
            frondSessions::readPreferences(info.path, &preferences);
            const auto* image = deviceEmulator::FindInstalledImage(preferences.mdeImage.toStdString());
            if (!image && info.saved) image = frondAudio::sessionMdeImage(info.path);
            gsm = id == runningMessagingId || (image && deviceEmulator::HasCellular(*image) &&
                  !preferences.mdeCellular.trimmed().isEmpty() && preferences.mdeCellular.trimmed() != "off");
        } else if (!geos && !rita && variant == treo650Firmware::Variant::Unknown && id != runningMessagingId) {
            continue;
        }
        const frondRadio::MessagingCapabilities caps{gsm, gsm && !mde && !geos};
        const auto number = store->Register(id.toStdString(), caps);
        if (!number.empty() && (caps.sms || caps.mms || !store->Messages(number).empty()))
            recipients.push_back({id, info.name, QString::fromStdString(number), caps});
    }
    auto faxMachines = [this] {
        std::vector<MessagingWindow::FaxMachine> machines;
        for (const auto& info : frondSessions::list(sessionFolder()))
            machines.push_back({info.name, frondSessions::machineDirOf(info.path)});
        return machines;
    };
    auto* window = new MessagingWindow(std::move(store), std::move(recipients), selected,
                                       std::move(faxMachines), showFaxes, this);
    window->show();
    window->raise();
    window->activateWindow();
}

void MainWindow::showConnections() {
    if (!connectionsWindow) connectionsWindow = new ConnectionsWindow(&link, this);
    connectionsWindow->show();
    connectionsWindow->raise();
    connectionsWindow->activateWindow();
}

void MainWindow::showControls() {
    if (!client.running()) return;
    const auto& profile = frondFirmware::profile(runningDevice);
    if (!controlsShown(profile)) return;
    ControlsDialog dialog(profile, controllerMapFor(runningPreferences, profile), this);
    connect(&dialog, &ControlsDialog::changed, this, [this](const ControllerMap& map, bool defaults) {
        auto prefs = runningPreferences;
        prefs.controllerMapSet = !defaults;
        prefs.controllerMap = defaults ? QString() : QString::fromStdString(map.encode());
        if (const auto error = frondSessions::writePreferences(sessionPath, prefs); !error.isEmpty()) return failure(error);
        runningPreferences = prefs;
        controllerMapUnsent = QString::fromStdString(map.encode());
        if (!stopping && client.available() && send("controller-map", controllerMapUnsent)) controllerMapUnsent.clear();
    });
    dialog.setCopySources(controlsSources(sessionPath, runningDevice));
    dialog.exec();
}
void MainWindow::showSyncManager() {
    if (!syncWindow) {
        syncWindow = new SyncWindow(this);
        connect(syncWindow, &SyncWindow::startSyncRequested, this, [this] {
            syncWindow->hide();
            startSync();
        });
        connect(syncWindow, &SyncWindow::phoneFilesRequested, this, [this](const QString& folder) {
            if (!client.available() || stopping || folder.isEmpty() ||
                frondDesktopSync::protocol(runningDevice) != frondDesktopSync::Protocol::pcLink) return;
            syncWindow->hide();
            zaurusPcLink->browse(int(runningDevice), folder);
        });
    }
    syncWindow->machineNames.clear();
    for (int i = 0; i < sessionList->count(); ++i) {
        const auto path = sessionList->item(i)->data(Qt::UserRole).toString();
        const auto id = frondDesktopSync::readMachineId(path);
        if (!id.isEmpty())
            syncWindow->machineNames.insert(QString::fromStdString(frondSync::MachineDeviceKey(id.toStdString())),
                                            QFileInfo(path).completeBaseName());
    }
    // Opened during a session: only what applies to that device's kind.
    const auto protocol = client.running() && !emateDiagnostics ?
        frondDesktopSync::protocol(runningDevice) : frondDesktopSync::Protocol::none;
    syncWindow->setRunningMachine(protocol != frondDesktopSync::Protocol::none ? syncMachineId : QString());
    syncWindow->setDeviceKind(protocol == frondDesktopSync::Protocol::hotSync      ? "palm"
                              : protocol == frondDesktopSync::Protocol::activeSync ? "winmo"
                              : protocol == frondDesktopSync::Protocol::psion      ? "psion"
                              : protocol == frondDesktopSync::Protocol::newton     ? "newton"
                              : protocol == frondDesktopSync::Protocol::magicCap   ? "magiccap"
                              : protocol == frondDesktopSync::Protocol::geos       ? "geos"
                              : protocol == frondDesktopSync::Protocol::pcLink     ? "symbian"
                                                                                   : "",
                              protocol == frondDesktopSync::Protocol::pcLink);
    syncWindow->setPcLinkBusy(!nokiaLinkJob.isEmpty());
    syncWindow->show();
    syncWindow->refresh();
    syncWindow->raise();
    syncWindow->activateWindow();
}

QString MainWindow::modemSyncArgument() {
    if (syncMachineId.isEmpty()) return "pty";
    frondSync::SyncLibrary library;
    QString error;
    if (!frondDesktopSync::openLibrary(library, error)) return "pty";
    return library.FindAssignment(frondSync::MachineDeviceKey(syncMachineId.toStdString())) ? "sync" : "pty";
}

bool MainWindow::editSyncSettings(const QString& session, QWidget* parent) {
    QString error;
    const auto id = client.running() ? syncMachineId : frondDesktopSync::machineId(session, error);
    if (id.isEmpty()) {
        QMessageBox::warning(parent, tr("Sync settings"), error.isEmpty() ? syncMachineError : error);
        return false;
    }
    auto device = runningDevice;
    if (!client.running()) {
        const auto info = infoFor(session);
        device = frondFirmware::deviceFromId(info.device);
    }
    const auto info = infoFor(session);
    if (client.running() ? emateDiagnostics : frondAudio::emateDiagnostics(device, info.saved ? info.path : QString(),
            frondFirmware::storedPrimaryFirmware(firmwareRoot(), device))) return false;
    if (!frondDesktopSync::editMachine(parent, id, frondDesktopSync::protocol(device),
                                       frondDesktopSync::cradleHotSync(device) &&
                                           deviceProfileNetworkHotSync5(frondFirmware::profile(device)),
                                       int(device) != deviceTypePsionSeries5 && int(device) != deviceTypeOregonOsaris && !frondFirmware::isGeofox(device),
                                       frondFirmware::isMde(device) || int(device) == deviceTypeIpaq210)) return false;
    if (syncWindow) syncWindow->refresh();
    if (client.available() && frondFirmware::runs68k(runningDevice) &&
        (frondFirmware::capabilities(runningDevice).modem || frondFirmware::palmCfModem(runningDevice)))
        send("modem-sync", modemSyncArgument());
    if (client.running()) attachBluetooth();
    return true;
}

bool MainWindow::syncAssigned() {
    if (syncMachineId.isEmpty()) return failure(syncMachineError), false;
    frondSync::SyncLibrary library;
    QString error;
    if (!frondDesktopSync::openLibrary(library, error)) return failure(error), false;
    const auto key = frondSync::MachineDeviceKey(syncMachineId.toStdString());
    if (library.FindAssignment(key)) return true;
    const auto startedSession = sessionPath;
    return editSyncSettings(startedSession, this) && client.available() && !busy && !stopping &&
           sessionPath == startedSession && library.FindAssignment(key);
}

void MainWindow::clearNokiaLinkJob() {
    if (nokiaLinkPoll) nokiaLinkPoll->stop();
    delete nokiaLinkProgress;
    nokiaLinkProgress = nullptr;
    nokiaLinkJob.clear();
    if (syncWindow) syncWindow->setPcLinkBusy(false);
}

void MainWindow::startSync() {
    if (!client.available() || busy || stopping || syncRunning || !nokiaLinkJob.isEmpty() || exchangeStage != ExchangeStage::None ||
        emateDiagnostics || !frondDesktopSync::startsFromBar(runningDevice)) return;
    if (syncMachineId.isEmpty()) return failure(syncMachineError);
    frondSync::SyncLibrary library;
    QString error;
    if (!frondDesktopSync::openLibrary(library, error)) return failure(error);
    const auto key = frondSync::MachineDeviceKey(syncMachineId.toStdString());
    if (!syncAssigned()) return;
    const auto assignment = library.FindAssignment(key);
    if (!assignment) return;
    if (frondDesktopSync::protocol(runningDevice) == frondDesktopSync::Protocol::activeSync) {
        send("activesync-start", "ask");
        return;
    }
    if (frondDesktopSync::protocol(runningDevice) == frondDesktopSync::Protocol::newton) {
        send("newton-dock-sync");
        return;
    }
    if (frondDesktopSync::protocol(runningDevice) == frondDesktopSync::Protocol::psion) {
        send("psion-sync");
        return;
    }
    if (frondDesktopSync::protocol(runningDevice) == frondDesktopSync::Protocol::pcLink) {
        send("phone-sync");
        return;
    }
    if (frondDesktopSync::protocol(runningDevice) == frondDesktopSync::Protocol::geos) {
        send(frondDesktopSync::geosContactsCommand(runningDevice));
        return;
    }
    if (frondDesktopSync::protocol(runningDevice) == frondDesktopSync::Protocol::magicCap) {
        send("magiccap-sync");
        return;
    }
    QString connection;
    if (deviceProfileNetworkHotSync5(frondFirmware::profile(runningDevice))) {
        const auto selected = library.FindProfile(assignment->profileId);
        frondSync::SyncProfile profile;
        std::string problem;
        if (!selected) return failure(tr("This profile is unavailable."));
        if (!profile.Open(library.ProfilePath(*selected), problem)) return failure(QString::fromStdString(problem));
        connection = profile.HotSyncUsesNetwork(key) ? "network" : "local";
    }
    send("sync-start", connection);
}

void MainWindow::showSyncStatus(const QString& state) {
    const bool wasRunning = syncRunning;
    syncRunning = state.startsWith("syncing ");
    if (wasRunning != syncRunning) refresh();
    const bool active = frondDesktopSync::protocol(runningDevice) == frondDesktopSync::Protocol::activeSync;
    const auto kind = frondDesktopSync::protocol(runningDevice);
    const bool plain = kind == frondDesktopSync::Protocol::geos || kind == frondDesktopSync::Protocol::psion || kind == frondDesktopSync::Protocol::pcLink;
    const auto label = active ? tr("ActiveSync") : plain ? tr("Sync") : tr("HotSync");
    const bool question = active && syncRunning && state.section(' ', 2, 2) == "partnership-question";
    askPartnership(question);
    if (question) notify(tr("ActiveSync: waiting for an answer"), 0);
    else if (syncRunning) notify(tr("%1: %2").arg(label, state.mid(8)), 0);
    else if (state.startsWith("done ") || state.startsWith("failed ")) {
        const bool failed = state.startsWith("failed ");
        const auto details = state.section(": ", 1);
        notify(failed ? tr("%1 failed: %2").arg(label, details) : tr("%1 complete: %2").arg(label, details), 10000);
        log->appendPlainText(tr("%1: %2").arg(label, state));
        if (!failed && panels->current() == 0) { appsStale = true; listApps(); }
        if (syncWindow && !QApplication::activeModalWidget()) syncWindow->refresh();
    } else if (state == "off" && wasRunning) notify({}, 0);
}

void MainWindow::askMatch(const QString& question) {
    if (auto* old = matchDialog.data()) {
        matchDialog = nullptr;
        old->close();
    }
    if (question.isEmpty() || stopping) return;
    const auto data = QJsonDocument::fromJson(question.toUtf8()).object();
    const auto id = data["id"].toString();
    if (id.isEmpty()) return;
    const auto computer = data["computer"].toObject(), device = data["device"].toObject();
    auto* dialog = new QDialog(cardProgress ? static_cast<QWidget*>(cardProgress) : this);
    matchDialog = dialog;
    dialog->setObjectName("syncMatch");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Possible match in %1").arg(data["kind"].toString()));
    auto* layout = new QVBoxLayout(dialog);
    auto* area = new QScrollArea(dialog);
    area->setWidgetResizable(true);
    auto* content = new QWidget;
    auto* grid = new QGridLayout(content);
    auto cell = [&](int row, int column, const QString& text, bool highlight) {
        auto* label = new QLabel(content);
        label->setTextFormat(Qt::PlainText);
        label->setText(text);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        auto font = label->font();
        font.setBold(highlight);
        label->setFont(font);
        grid->addWidget(label, row, column);
    };
    cell(0, 1, tr("Handheld"), true);
    cell(0, 2, tr("Computer"), true);
    auto keys = computer.keys() + device.keys();
    keys.removeDuplicates();
    int row = 1;
    for (const auto& key : keys) {
        const bool differs = computer.value(key) != device.value(key);
        cell(row, 0, key, differs);
        cell(row, 1, device.value(key).toString(tr("(missing)")), differs);
        cell(row++, 2, computer.value(key).toString(tr("(missing)")), differs);
    }
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(2, 1);
    grid->setRowStretch(row, 1);
    area->setWidget(content);
    layout->addWidget(area);
    auto* buttons = new QDialogButtonBox(dialog);
    layout->addWidget(buttons);
    auto add = [&](const QString& choice, const QString& text) {
        if (choice != "defer" && !data["allowed"].toArray().contains(choice)) return;
        auto* button = buttons->addButton(text, QDialogButtonBox::ActionRole);
        button->setAutoDefault(false);
        if (choice == "defer") button->setDefault(true);
        connect(button, &QPushButton::clicked, dialog, [dialog, choice] {
            dialog->setProperty("choice", choice);
            dialog->accept();
        });
    };
    add("handheld", tr("Use handheld"));
    add("computer", tr("Use computer"));
    add("both", tr("Keep both"));
    add("defer", tr("Decide later"));
    connect(dialog, &QDialog::finished, this, [this, dialog, id](int result) {
        if (matchDialog != dialog) return;
        matchDialog = nullptr;
        if (!client.answerMatch(id, result == QDialog::Accepted ? dialog->property("choice").toString() : "defer"))
            failure(tr("Could not send your sync choice."));
    });
    dialog->resize(700, 420);
    dialog->open();
}

// Opened without a nested event loop, like failure(). Closing it (Esc) connects as a guest, as
// cancelling desktop ActiveSync's setup did.
void MainWindow::askPartnership(bool open) {
    if (!open) {
        partnershipUnsent.clear();
        partnershipAnswered = false;
        if (auto* box = partnershipBox.data()) {
            partnershipBox = nullptr;
            box->close();
        }
        return;
    }
    if (partnershipBox || partnershipAnswered) return;
    auto* box = new QMessageBox(QMessageBox::Question, tr("ActiveSync"), tr("Set up an ActiveSync partnership with this device?"),
                                QMessageBox::NoButton, this);
    box->setObjectName("partnershipQuestion");
    auto* setUp = box->addButton(tr("Set up"), QMessageBox::AcceptRole);
    auto* guest = box->addButton(tr("Connect as guest"), QMessageBox::RejectRole);
    setUp->setObjectName("partnershipSetUp");
    guest->setObjectName("partnershipGuest");
    box->setDefaultButton(setUp);
    box->setEscapeButton(guest);
    connect(box, &QDialog::finished, box, &QObject::deleteLater);
    connect(box, &QDialog::finished, this, [this, box, setUp] {
        if (partnershipBox != box) return;
        partnershipBox = nullptr;
        partnershipAnswered = true;
        partnershipUnsent = box->clickedButton() == setUp ? "set-up" : "guest";
        sendPartnershipAnswer();
    });
    partnershipBox = box;
    box->open();
}
void MainWindow::sendPartnershipAnswer() {
    if (partnershipUnsent.isEmpty() || !client.running() || stopping || !client.available()) return;
    if (client.requestBackground("activesync-answer", partnershipUnsent)) partnershipUnsent.clear();
}

bool MainWindow::cfModemBlocks(int slot) const {
    return frondFirmware::palmCfModem(runningDevice) &&
           slot == int(secondSlot()) && cfModemState != "off";
}

QString MainWindow::cardChange(const char* name, bool insert) const {
    if (frondFirmware::palmCfModem(currentDevice())) {
        const bool occupied = secondSlot() ? !sd2Known || card2Present : !sdKnown || cardPresent;
        const auto change = frondPeripheral::Peripherals(int(currentDevice())).card(name,
            {cfModemState.toStdString(), {}, {}, {}, occupied}, insert);
        return QString::fromLatin1(change.command);
    }
    if (int(currentDevice()) == deviceTypeCasioBe300) {
        const auto change = frondPeripheral::Peripherals(deviceTypeCasioBe300).card(name,
            {casioModemState.toStdString(), zaurusCfNetwork.toStdString(), {}, {}, zaurusCfInserted,
             casioCameraState.toStdString(), zaurusCfKnown}, insert);
        return change ? QString::fromLatin1(change.command) : QString();
    }
    const auto change = frondPeripheral::Peripherals(int(currentDevice())).card(name,
        {psionPcModemState.toStdString(), netBookEthernetState.toStdString(), waveLanState.toStdString(),
         netPadGsmState.toStdString(), !sdKnown || cardInserted}, insert);
    return QString::fromLatin1(change.command);
}

void MainWindow::changeUsbHost(const QString& choice, const QString& image) {
    const auto current = frondFirmware::isZaurus(runningDevice)
        ? (zaurusUsbDriveKnown ? (zaurusUsbDriveAttached ? "drive" : "off") : "")
        : ipaqUsbHostState.section(' ', 0, 0).toStdString();
    const auto change = frondPeripheral::Peripherals(int(runningDevice)).usbHost(
        choice.toStdString(), current, zaurusUsbCableAttached);
    if (!change) return refresh();
    send(QString::fromLatin1(change.command), choice == "drive" ? image : choice);
}

QString MainWindow::serialChoice() const {
    const auto mode = serial->currentData().toString();
    return mode == "tcp" ? "tcp:" + QString::number(serialPort->value()) : mode;
}
// A connection runs the core's serial port on a Unix socket the hub opens once the channel joins.
QString MainWindow::serialArgument() const {
    const auto choice = serialChoice();
    return frondLink::connectionArgument(int(runningDevice), DeviceHardware5::serial, choice, [&] {
        if (!frondLink::knownLink(choice)) return QString();
        return frondLink::coreSocketPath("serial", QString::number(QCoreApplication::applicationPid()));
    });
}
void MainWindow::attachSerial() {
    const auto choice = serialChoice();
    const bool wanted = client.running() && frondFirmware::capabilities(runningDevice).serial &&
                        frondLink::knownLink(choice) && serialArgument().startsWith("unix:");
    if (!wanted) { link.setSticky("serial", {}); if (!choice.startsWith("link:")) serialLinkText.clear(); return; }
    serialLinkText = tr("Serial: connecting to %1").arg(frondLink::connectionName(choice.mid(5)));
    link.setSticky("serial", {{"op", "serial-attach"}, {"machine", QFileInfo(sessionPath).completeBaseName()},
                              {"device", frondFirmware::deviceName(runningDevice)}, {"link", choice.mid(5)},
                              {"socket", serialArgument().mid(5)}});
    serialState->setText(serialLinkText);
    refresh();
}
void MainWindow::showSerialLink(const QJsonObject& s) {
    const auto peer = s.value("peer").toString(), state = s.value("state").toString(), far = s.value("far").toString();
    const auto machine = s.value("machine").toString().isEmpty() ? s.value("device").toString() : s.value("machine").toString();
    QString text;
    if (state == "joined") text = far == "asleep" ? tr("Serial: %1, port closed").arg(peer) :
                                  far == "paused" ? tr("Serial: %1, device paused").arg(peer) :
                                  tr("Serial: %1, joined to %2").arg(peer, machine);
    else if (state == "waiting") text = tr("Serial: waiting for a machine on %1").arg(peer);
    else if (state == "busy") text = tr("Serial on %1 is in use by %2").arg(peer, s.value("busyBy").toString());
    else if (state == "notfound") text = tr("Serial: %1 not found").arg(peer);
    else if (state == "keychanged") text = tr("Serial: %1 key changed, pair again").arg(peer);
    else if (state == "forgotten") text = tr("Serial: pair again with %1").arg(peer);
    else if (state == "unknown") text = tr("Serial: Unknown connection");
    else text = tr("Serial: connecting to %1").arg(peer);
    serialLinkText = text;
    if (client.running() && serial->currentData().toString().startsWith("link:")) { serialState->setText(text); refresh(); }
}
// Live readout of the core's serial-state reply: "off", "off <error>" or
// "<pty|tcp> <endpoint> <connected|waiting>". Empty while no core is running.
// While running, the mode and port follow what the core actually has open.
void MainWindow::showSerial(const QString& state) {
    const auto parts = state.split(' ');
    // On a connection the hub's status shows instead of the socket.
    if (parts[0] == "unix" && serial->currentData().toString().startsWith("link:")) {
        serialState->setText(serialLinkText); refresh(); return;
    }
    if (!state.isEmpty()) {
        serial->setCurrentIndex(std::max(0, serial->findData(parts[0])));
        if (parts[0] == "tcp" && parts.size() > 1) {
            const auto port = parts[1].section(':', -1).toInt();
            if (port > 0) serialPort->setValue(port);
        }
        refresh();
    }
    if (state.isEmpty()) serialState->clear();
    else if (parts[0] == "off") serialState->setText(parts.size() > 1 ? tr("Serial: off, %1").arg(state.mid(4)) : QString());
    else if (parts[0] == "sync") serialState->setText(tr("Serial: Sync Manager"));
    else if (parts[0] == "localtalk") serialState->setText(frondLink::localTalkTitle());
    else if (parts[0] == "keyboard") {
        // "keyboard ready|low-power|pulsing|asleep|idle" from the core's Palm Portable Keyboard.
        const auto phase = parts.value(1);
        serialState->setText(phase == "ready" ? tr("Keyboard: ready") : phase == "pulsing" ? tr("Keyboard: waking the driver")
                             : phase == "asleep" ? tr("Keyboard: no driver answered") : tr("Keyboard: low power"));
    }
    else if (parts[0] == "ppp") serialState->setText(parts.size() > 1 ? tr("Direct PPP: %1").arg(state.mid(4)) : tr("Direct PPP"));
    else if (parts[0] == "plp-printer") printerShow(pcPrint);
    else if (parts[0] == "printer") printerShow(serialPrint);
    else if (parts[0] == "modem" && parts.size() > 1) {
        // "modem STATE [SPEED]; hotsync pty /dev/pts/N connected|waiting" with a HotSync link.
        const auto modem = state.section("; ", 0, 0).split(' ');
        const auto sync = state.section("; hotsync ", 1).split(' ');
        auto text = modem.value(1) == "online" && modem.size() > 2 ? tr("Modem: online at %1").arg(modem[2])
                    : modem.value(1) == "dialling" ? tr("Modem: dialling") : tr("Modem: idle");
        if (sync.size() > 1) text = tr("%1, HotSync on %2").arg(text, sync[1]);
        serialState->setText(text);
    }
    else if (parts.size() == 3)
        serialState->setText(tr("Serial: %1, %2").arg(parts[1], parts[2] == "connected" ? tr("connected") : tr("waiting for a connection")));
    else serialState->setText(tr("Serial: %1").arg(state));
}
void MainWindow::loadSerialSettings() {
    const auto& value = runningPreferences.serial;
    const QSignalBlocker blocked(serial);
    frondLink::setModemChoice(serial, frondFirmware::capabilities(runningDevice).modem);
    frondLink::setPrinterChoice(serial, frondFirmware::serialPrinter(runningDevice));
    frondLink::setPcPrinterChoice(serial, frondFirmware::psionLink(runningDevice));
    frondLink::setPppChoice(serial, frondFirmware::directPpp(runningDevice) && frondFirmware::capabilities(runningDevice).serial);
    frondLink::setKeyboardChoice(serial, frondFirmware::runs68k(runningDevice) && frondFirmware::capabilities(runningDevice).serial,
                                 frondFirmware::serialKeyboard(runningDevice));
    frondLink::addConnectionChoices(serial, value);
    frondLink::setLocalTalkChoice(serial, frondFirmware::profile(runningDevice));
    serial->setCurrentIndex(std::max(0, serial->findData(value.startsWith("tcp:") ? QString("tcp") : value)));
    if (value == "localtalk" && !frondLink::localTalkReason(frondFirmware::profile(runningDevice)).isEmpty())
        serial->setCurrentIndex(serial->findData("off"));
    serialPort->setValue(value.startsWith("tcp:") ? value.mid(4).toInt() : 5023);
}
QString MainWindow::usbArgument() const {
    const auto mode = usb->currentData().toString();
    const auto choice = mode == "tcp" ? "tcp:" + QString::number(usbPort->value()) : mode;
    return frondLink::connectionArgument(int(runningDevice), DeviceHardware5::usb, choice, [] { return QString(); });
}
// The core's usb-state reply: "off", "off <error>", "<pty|tcp> <endpoint> <connected|waiting> <bus phase>"
// or, for a network link, "on <bus phase>[ rndis up| rndis starting]".
void MainWindow::showUsb(const QString& state) {
    const auto parts = state.split(' ');
    zaurusUsbCableAttached = !state.isEmpty() && frondFirmware::zaurusPcLink(runningDevice) && parts[0] != "off";
    if (!state.isEmpty()) {
        usb->setCurrentIndex(std::max(0, usb->findData(parts[0])));
        if (parts[0] == "tcp" && parts.size() > 1) {
            const auto port = parts[1].section(':', -1).toInt();
            if (port > 0) usbPort->setValue(port);
        }
    }
    if (state.isEmpty()) usbState->clear();
    else if (parts[0] == "off") usbState->setText(parts.size() > 1 ? tr("USB: off, %1").arg(state.mid(4)) : QString());
    else if (parts[0] == "sync") usbState->setText(tr("USB: Sync Manager"));
    else if (zaurusUsbCableAttached)
        usbState->setText(parts.value(1) == "running" ? tr("USB: %1 enumerated").arg(deviceLabel()) : tr("USB: cable in"));
    else if (parts[0] == "on")
        usbState->setText(state.endsWith(" rndis up") ? tr("USB: network up") : parts.size() > 1 && parts[1] == "running"
                          ? tr("USB: %1 enumerated").arg(deviceLabel()) : tr("USB: cable in"));
    else if (parts.size() == 4)
        usbState->setText(tr("USB: %1, %2, %3").arg(parts[1], parts[2] == "connected" ? tr("connected") : tr("waiting for a connection"),
                                                    parts[3] == "running" ? tr("%1 enumerated").arg(deviceLabel()) : tr("%1 %2").arg(deviceLabel(), parts[3])));
    else usbState->setText(tr("USB: %1").arg(state));
    if (!state.isEmpty()) refresh();
}
void MainWindow::loadUsbSettings() {
    const auto value = frondFirmware::zaurusPcLink(runningDevice) ? QStringLiteral("off") : runningPreferences.usb;
    usb->setCurrentIndex(std::max(0, usb->findData(value.startsWith("tcp:") ? QString("tcp") : value)));
    usbPort->setValue(value.startsWith("tcp:") ? value.mid(4).toInt() : 5024);
    for (auto* source : {&usbPrint, &irPrint, &pcPrint, &serialPrint}) { source->ledger = {}; source->held.clear(); source->status = {}; source->stage = PrinterStage::None; source->dir.reset(); }
    irPrint.panel->hideReceived();
    pcPrint.panel->hideReceived();
    pcPrint.panel->hide();
    serialPrint.panel->hideReceived();
    serialPrint.panel->hide();
    usbPortStart = usbPortResync = false;
    printerPanel->setPort(runningPreferences.usbPort);
    moduleStartSent = moduleStartPending = false;
    printerPanel->setModuleOn(runningPreferences.wifiModule);
    printerPanel->setModuleReadout({});
    printerPanel->setReadout(false, 0);
    printerPanel->hideReceived();
}
void MainWindow::printerPoll() {
    if (!client.running() || stopping || busy || irdaQueued || serialQueued || !client.available()) return;
    const auto caps = frondFirmware::capabilities(runningDevice);
    const auto port = printerPanel->port();
    // One request at a time: every source that's wanted takes a turn of the poll, the Dana Wireless's
    // module, the USB Wi-Fi adapter or printer and the IR printer.
    enum class Poll { Module, UsbWifi, UsbPrinter, IrPrinter, PcPrinter, SerialPrinter,
                      WaveLan, NetPadGsm, NetPadDisplay, PsionPcModem, NetBookEthernet };
    QList<Poll> wanted;
    if (caps.builtInWifi && moduleStartSent) wanted << Poll::Module;
    if (port == "wifi" && caps.usbWifi) wanted << Poll::UsbWifi;
    const frondPrint::Printers printers{caps.usbPrinter,
        deviceProfileInfraredPrinter5(frondFirmware::profile(runningDevice)),
        frondFirmware::psionLink(runningDevice), frondFirmware::serialPrinter(runningDevice)};
    const auto poll = [&](frondPrint::Source source) {
        return printers.poll(source, port == "printer", runningPreferences.infrared == "printer");
    };
    if (poll(frondPrint::Source::Usb)) wanted << Poll::UsbPrinter;
    if (poll(frondPrint::Source::Infrared)) wanted << Poll::IrPrinter;
    if (poll(frondPrint::Source::ViaPc)) wanted << Poll::PcPrinter;
    if (poll(frondPrint::Source::Serial)) wanted << Poll::SerialPrinter;
    if ((int(runningDevice) == deviceTypePsionNetBook || int(runningDevice) == deviceTypePsionNetPad) &&
        waveLanState != "off") wanted << Poll::WaveLan;
    if (frondFirmware::isNetPad(runningDevice)) {
        if (netPadGsmState != "off" && netPadGsmState != "unsupported") wanted << Poll::NetPadGsm;
        wanted << Poll::NetPadDisplay;
    }
    if (deviceTypeIsPsionThera5(int(runningDevice)) && psionPcModemState.isEmpty()) wanted << Poll::PsionPcModem;
    if (frondFirmware::isNetBook(runningDevice) && netBookEthernetState.isEmpty()) wanted << Poll::NetBookEthernet;
    if (wanted.isEmpty()) return;
    switch (wanted[pollTurn++ % unsigned(wanted.size())]) {
        case Poll::Module: client.request("wifi-module-state"); break;
        case Poll::UsbWifi: client.request("usb-port-state"); break;
        case Poll::UsbPrinter: usbPrint.stage = PrinterStage::None; client.request(usbPrint.command, "status"); break;
        case Poll::IrPrinter: irPrint.stage = PrinterStage::None; client.request(irPrint.command, "status"); break;
        case Poll::SerialPrinter: serialPrint.stage = PrinterStage::None; client.request(serialPrint.command, "status"); break;
        case Poll::PcPrinter: pcPrint.stage = PrinterStage::None; client.request(pcPrint.command, "status"); break;
        case Poll::WaveLan: client.request("wavelan-card-state"); break;
        case Poll::NetPadGsm: client.request("netpad-gsm-card-state"); break;
        case Poll::NetPadDisplay: client.request("netpad-display"); break;
        case Poll::PsionPcModem: client.request("series7-modem-state"); break;
        case Poll::NetBookEthernet: client.request("netbook-ethernet-state"); break;
    }
}
// The reply to usb-port or usb-port-state. A switch has taken effect; a state reply updates the readout, and
// after a failed switch also shows which port the core kept.
void MainWindow::usbPortReply(bool switched, const QString& message) {
    const auto state = frondPrint::parseUsbPort(message);
    if (!state.valid) return;
    if (usbPortResync) {
        usbPortResync = false;
        runningPreferences.usbPort = state.port;
        printerPanel->setPort(state.port);
        savePeripherals();
    }
    if (state.port == "wifi" && printerPanel->port() == "wifi") printerPanel->setLinkReadout(frondPrint::wifiReadout(state));
    if (switched && !stopping) notify(tr("Running. Machines save automatically on close."));
}
frond::PrintText MainWindow::printerText(const PrintSource& src) const {
    const auto* bytes = reinterpret_cast<const uint8_t*>(src.held.constData());
    const auto source = &src == &pcPrint ? frondPrint::Source::ViaPc :
                        &src == &irPrint ? frondPrint::Source::Infrared :
                        &src == &serialPrint ? frondPrint::Source::Serial : frondPrint::Source::Usb;
    return frondPrint::preview(source, bytes, size_t(src.held.size()));
}
void MainWindow::printerShow(PrintSource& src) {
    const qint64 total = src.held.size() + (src.status.valid ? src.status.bytes : 0);
    if (&src == &irPrint) {
        if (irdaChoice() == "printer")
            irdaState->setText(total > 0 ? tr("Printer: %n byte(s) received", nullptr, int(total)) : tr("Printer: ready"));
    } else if (&src == &serialPrint) {
        if (serialChoice() == "printer")
            serialState->setText(src.status.state == "receiving" ? tr("Printer: receiving") : tr("Printer: ready"));
    } else if (&src == &pcPrint) {
        if (serialChoice() == "plp-printer")
            serialState->setText(src.status.state == "ready"       ? tr("Printer via PC: ready")
                                 : src.status.state == "receiving" ? tr("Printer via PC: receiving")
                                                                   : tr("Printer via PC: waiting for Remote link"));
    } else if (src.panel->plugged()) src.panel->setReadout(src.status.attached, total);
    // Say which printer a job came from only when another printer could also have sent one: the infrared
    // printer's jobs while the Dana has a USB printer or the serial port is a printer, the others' while
    // infrared is a printer.
    const bool serialPrinter = serialChoice() == "printer" || serialChoice() == "plp-printer";
    const bool both = &src == &irPrint ? frondFirmware::capabilities(runningDevice).usbPrinter || serialPrinter
                                       : irdaChoice() == "printer";
    src.panel->setSource(!both ? QString() : &src == &irPrint ? tr("infrared printer") :
                         &src == &pcPrint ? tr("PC printer") : &src == &serialPrint ? tr("serial printer") : tr("USB printer"));
    if (&src == &pcPrint || &src == &serialPrint) src.panel->setVisible(!src.held.isEmpty());
    if (src.held.isEmpty()) src.panel->hideReceived();
    else src.panel->showReceived(src.held.size(), printerText(src).renderable);
}
// The held job also lives in src.dir/held.raw, which Save raw publishes from; it goes with the
// held bytes, and with src.dir when the machine stops or the app exits.
void MainWindow::printerClearHeld(PrintSource& src, frondPrint::Outcome outcome) {
    src.ledger.finish(src.ledger.version, outcome);
    src.held.clear();
    if (src.dir) QFile::remove(src.dir->filePath("held.raw"));
    printerShow(src);
}
// Takes the job out of the core into a private temp file, reads it and deletes the file.
void MainWindow::printerCollect(PrintSource& src) {
    if (!src.dir) src.dir = std::make_unique<QTemporaryDir>();
    if (!src.dir->isValid()) { failure(tr("Couldn't make a folder for the print.")); return; }
    src.stage = PrinterStage::Collect;
    if (!send(src.command, "save " + src.dir->filePath("job.raw"))) src.stage = PrinterStage::None;
}
// Returns true when this was the reply that ends the start-up checks.
bool MainWindow::printerResult(PrintSource& src, bool ok, const QString& message) {
    const auto stage = std::exchange(src.stage, PrinterStage::None);
    const auto status = frondPrint::parseStatus(message);
    if (status.valid) src.status = status;
    if (stage == PrinterStage::Collect) {
        const auto path = src.dir ? src.dir->filePath("job.raw") : QString();
        QByteArray bytes;
        QFile file(path);
        const bool read = ok && !path.isEmpty() && file.open(QIODevice::ReadOnly);
        if (read) bytes = file.readAll();
        file.close();
        if (!path.isEmpty()) QFile::remove(path);
        bool kept = read;
        if (read) {
            QFile held(src.dir->filePath("held.raw"));
            kept = held.open(QIODevice::WriteOnly | QIODevice::Append) && held.write(bytes) == bytes.size();
            if (kept) held.close();
            else { held.close(); QFile::remove(held.fileName()); }
        }
        if (kept) {
            src.held += bytes;
            src.ledger.received(src.held.size());
        }
        else if (read) failure(tr("The print couldn't be kept in the temporary folder."));
        else {
            const auto text = status.error.isEmpty() ? message : status.error;
            failure(status.valid && (status.last == "rejected" || status.last == "uncertain")
                        ? tr("The print couldn't be saved (%1): %2").arg(status.last, text)
                        : tr("The print couldn't be saved: %1").arg(text));
        }
    } else if (stage == PrinterStage::Attach || stage == PrinterStage::Chain) {
        if (!ok) {
            failure(message);
            usbPortResync = true;
            send("usb-port-state");
        }
    } else if (!ok) {
        if (stage == PrinterStage::Discard) failure(message);
        return false;
    }
    printerShow(src);
    if (stage == PrinterStage::None && !stopping && frondPrint::received(status)) printerCollect(src);
    return stage == PrinterStage::Chain;
}
bool MainWindow::printerJobCurrent(const PrintSource& src, int64_t snapshot) {
    const auto notice = frondPrint::jobChangeNotice(src.ledger, snapshot, false);
    if (!notice.isEmpty()) notify(notice);
    return notice.isEmpty();
}
void MainWindow::printerFinished(PrintSource& src, int64_t snapshot, frondPrint::Outcome outcome, const QString& message) {
    const auto notice = frondPrint::jobChangeNotice(src.ledger, snapshot, true);
    if (src.ledger.canFinish(snapshot)) printerClearHeld(src, outcome);
    notify(notice.isEmpty() ? message : message + " " + notice);
}
void MainWindow::printerSavePdf(PrintSource& src) {
    const auto snapshot = src.ledger.version;
    const auto path = outputFile(tr("Save as PDF"), tr("PDF files (*.pdf)"), "Print.pdf");
    if (path.isEmpty() || !printerJobCurrent(src, snapshot)) return;
    QPrinter printer(QPrinter::HighResolution);
    frondPrint::pdfOutput(&printer, path);
    if (frondPrint::drawPages(&printer, printerText(src)) == 0) { failure(tr("Couldn't write %1.").arg(path)); return; }
    printerFinished(src, snapshot, frondPrint::Outcome::Pdf, tr("Saved %1.").arg(path));
}
void MainWindow::printerPrint(PrintSource& src) {
    const auto snapshot = src.ledger.version;
    QPrinter printer(QPrinter::HighResolution);
    QPrintDialog dialog(&printer, this);
    if (dialog.exec() != QDialog::Accepted || !printerJobCurrent(src, snapshot)) return;
    if (frondPrint::drawPages(&printer, printerText(src)) == 0) { failure(tr("Couldn't print.")); return; }
    printerFinished(src, snapshot, frondPrint::Outcome::Printed, tr("Sent to the printer."));
}
void MainWindow::printerSaveRaw(PrintSource& src) {
    const auto snapshot = src.ledger.version;
    // The dialog has already asked about replacing an existing file.
    const auto path = QFileDialog::getSaveFileName(this, tr("Save raw file"), QDir::homePath() + "/Print.raw");
    if (path.isEmpty() || !printerJobCurrent(src, snapshot)) return;
    // QSaveFile writes a temporary file in the target folder and renames it over the target on
    // commit, so a failed or interrupted save leaves no partial file.
    QFile source(src.dir ? src.dir->filePath("held.raw") : QString());
    QSaveFile file(path);
    bool done = source.open(QIODevice::ReadOnly) && file.open(QIODevice::WriteOnly);
    while (done && !source.atEnd()) {
        const auto chunk = source.read(1 << 16);
        done = !chunk.isEmpty() && file.write(chunk) == chunk.size();
    }
    if (!done || !file.commit()) {
        file.cancelWriting();
        failure(tr("Couldn't write %1.").arg(path));
        return;
    }
    printerFinished(src, snapshot, frondPrint::Outcome::Raw, tr("Saved %1.").arg(path));
}
QString MainWindow::outputFile(const QString& title, const QString& filter, const QString& defaultName) {
    QFileDialog dialog(this, title, QDir::homePath() + '/' + defaultName, filter);
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix(filter.contains("*.frondms") ? "frondms" : filter.contains("*.frondsd") ? "frondsd" : filter.contains("*.frond") ? "frond" : filter.contains("*.img") ? "img" : "zip");
    if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty()) return {};
    return QFileInfo(dialog.selectedFiles().first()).absoluteFilePath();
}
void MainWindow::save(bool saveAs) {
    if (!client.available() || (stopping && !zaurusRemoteKey.isEmpty())) return;
    if (stopping && danaView.finishChanges()) return;
    if (stopping && !nokiaLinkJob.isEmpty()) {
        client.request(nokiaLinkJob + "-cancel");
        return;
    }
    if (!saveAs) {
        savingPath = sessionPath; send("save", sessionPath);
        return;
    }
    if (frondFirmware::isZaurus(runningDevice)) return;
    const auto path = outputFile(tr("Save a copy"), tr("Frond machines (*.frond)"), deviceLabel() + ".frond");
    if (path.isEmpty()) return;
    saveCopyTo(path);
}
void MainWindow::saveCopyTo(const QString& path) {
    if (!client.available() || frondFirmware::isZaurus(runningDevice)) return;
    if (frondFirmware::linkedCards(runningDevice)) {
        const bool two = deviceProfileCardSlotCount5(frondFirmware::profile(runningDevice)) > 1;
        const bool stick = deviceProfileLinkedStick5(frondFirmware::profile(runningDevice));
        for (const auto* slot : {stick ? "ms-state" : "sd-state", "sd2-state"}) {
            if (!two && QLatin1String(slot) == QLatin1String("sd2-state")) break;
            const auto result=frondDanaCards::request(client,slot);
            if (!result.ok) return failure(result.message);
            const auto state=frondDanaCards::state(result.message);
            if (!state.known) return failure(two ? tr("Couldn't read both card slots.") : tr("Couldn't read the card slot."));
            if (state.present) return failure(stick ? tr("Take the Memory Stick out, then save a copy.") :
                                              two ? tr("Use Export portable folder to copy this machine with its cards.") :
                                                    tr("Use Export portable folder to copy this machine with its card."));
        }
    }
    const auto dest = frondSessions::exportDestDir(path);
    if (QFileInfo(dest).canonicalFilePath() == QFileInfo(frondSessions::machineDirOf(sessionPath)).canonicalFilePath() &&
        QFileInfo(dest).exists())
        return failure(tr("That is the machine itself."));
    if (!confirmReplace(dest)) return;
    const auto name = QFileInfo(dest).fileName();
    const auto destFrond = dest + '/' + name + ".frond";
    copyLock = std::make_unique<QLockFile>(destFrond + ".lock"); copyLock->setStaleLockTime(0);
    if (frondSessions::isMachineFolder(dest) && !frondSessions::tryLockSession(*copyLock, destFrond)) { copyLock.reset(); return failure(tr("This machine is open in another Frond.")); }
    // The core saves the copy into a staging folder; the working session's files stay as they are.
    copyStaging = frondSessions::makeStaging(dest);
    if (copyStaging.isEmpty() || !QDir().mkdir(copyStaging + '/' + name)) {
        frondSessions::removeStaging(copyStaging); copyStaging.clear(); copyLock.reset();
        return failure(tr("Couldn't save the machine."));
    }
    pendingCopy = dest;
    savingPath = copyStaging + '/' + name + '/' + name + ".frond";
    if (!send("save", savingPath)) {
        frondSessions::removeStaging(copyStaging); copyStaging.clear(); pendingCopy.clear(); savingPath.clear(); copyLock.reset();
    }
}
// False when `dest` can't be written, or is a session the user doesn't want replaced.
bool MainWindow::confirmReplace(const QString& dest) {
    bool existing = false;
    if (const auto error = frondSessions::exportTargetError(dest, &existing); !error.isEmpty()) {
        failure(error);
        return false;
    }
    if (!existing) return true;
    return QMessageBox::question(this, tr("Replace"), tr("Replace the machine %1?").arg(QFileInfo(dest).fileName()),
                                 QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes;
}
// Asks the core for the RAM databases when the Applications panel is open and the core is free.
void MainWindow::listApps() {
    if (!appsStale || panels->current() != 0 || !frondFirmware::palmOs(currentDevice()) || !frondFirmware::guestServices(currentDevice()) || !client.available() || busy || stopping || exchangeStage != ExchangeStage::None) return;
    appsStale = false;
    if (client.request("db-list")) { busy = true; refresh(); }
}
void MainWindow::databasesReply(bool ok, const QString& code, const QString& message) {
    const auto all = ok ? runningRules::parseDatabases(message) : std::vector<runningRules::Database>{};
    if (keyboardDriverCheck) {
        keyboardDriverCheck = false;
        if (ok && !runningRules::keyboardDriverInstalled(all))
            notify(tr("No keyboard driver in the device: install Palm's Universal Wireless Keyboard driver 1.13 and turn it on in Keyboard."), 15000);
        else notify(QString());
    }
    if (deleteApp.active && deleteApp.lookup) { deleteLookup(ok, message, all); return; }
    if (palmBackup.active) { palmBackupListed(ok, message, all); return; }
    if (internalFiles) {
        // A failed list keeps the last one and says why; it isn't asked for again until the next change.
        internalFiles->setDatabases(ok ? all : knownDatabases);
        if (!ok) internalFiles->note->setText(message);
    }
    // A list isn't asked for on a sleeping Palm, which would wake it; the panel says it's asleep.
    if (!ok && code == "asleep") {
        knownDatabases.clear();
        appsPanel->setDatabases({}, tr("The device is asleep"));
        // A plain db-list never wakes it; ask again until the Palm is on, while the panel stays open.
        retryApps();
        return;
    }
    if (appsRetryTimer) appsRetryTimer->stop();
    // A list that can't be had (Palm OS still starting) is left as it was.
    // After a delete the launcher starts again first, so it's asked for a few more times.
    if (!ok) {
        log->appendPlainText("db-list: " + message);
        if (appsRetries > 0) { --appsRetries; retryApps(); }
        return;
    }
    appsRetries = 0;
    knownDatabases = all;
    if (int(runningDevice) == deviceTypeTX && panels->current() == 0 && !stopping) {
        if (!send("applications-list")) appsStale = true;
        return;
    }
    if (int(runningDevice) != deviceTypeTX) appsPanel->setDatabases(all);
}
void MainWindow::retryApps() {
    if (!appsRetryTimer) {
        appsRetryTimer = new QTimer(this);
        appsRetryTimer->setSingleShot(true);
        connect(appsRetryTimer, &QTimer::timeout, this, [this] {
            appsStale = true;
            listApps();
            if (appsStale && client.available()) retryApps(); // busy with something else
        });
    }
    if (panels->current() == 0) appsRetryTimer->start(2000);
}
void MainWindow::openInternal() {
    if (!client.running()) return;
    if (int(runningDevice) == deviceTypeAximX51v) {
        editSyncSettings(sessionPath, this);
        return;
    }
    if (internalFiles) { internalFiles->raise(); internalFiles->activateWindow(); return; }
    if (frondFirmware::isPsion(runningDevice)) {
        if (frondFirmware::psionLink(runningDevice)) openPsionFiles();
        return;
    }
    CardFilesWindow::Databases d;
    d.list = [this] { internalListWanted = true; listInternal(); };
    d.install = [this](const QStringList& files) {
        QList<QPair<QString, QString>> commands;
        for (const auto& f : files) commands << qMakePair(QStringLiteral("install"), f);
        startInternal("install", commands);
    };
    d.exportTo = [this](const QStringList& names, const QString& folder) {
        internalJob.temp = std::make_shared<QTemporaryDir>();
        QList<QPair<QString, QString>> commands;
        for (int i = 0; i < names.size(); ++i)
            commands << qMakePair(QStringLiteral("export-db"), internalJob.temp->filePath(QString::number(i) + ".zip") + "\n" + names[i]);
        startInternal("export", commands, folder);
    };
    d.remove = [this](const QStringList& names) {
        QList<QPair<QString, QString>> commands;
        for (const auto& n : names) commands << qMakePair(QStringLiteral("delete-db"), n);
        startInternal("delete", commands);
    };
    internalFiles = new CardFilesWindow(std::move(d), tr("Internal"), this);
    internalFiles->setObjectName("internalFilesWindow");
    internalFiles->deleteOnClose = true;
    connect(internalFiles, &QDialog::finished, this, [this] {
        // The window is deleted later; without it Files, Back up and Restore are free again.
        internalFiles.clear();
        refresh();
    });
    internalFiles->show();
    refresh();
    // The window asked for the list while it was being built, before internalFiles was set.
    listInternal();
}
// Hexadecimal UTF-8, as the core's two-path file commands take each path.
static QString hexPath(const QString& path) { return QString::fromLatin1(path.toUtf8().toHex()); }

void MainWindow::openPsionFiles() {
    CardFilesWindow::Drive d;
    d.list = [this](const QString& path) { psionListPath = path; internalListWanted = true; listInternal(); };
    d.add = [this](const QStringList& files, const QString& folder) {
        QList<QPair<QString, QString>> commands;
        QStringList labels;
        for (const auto& f : files) {
            const auto name = QFileInfo(f).fileName();
            commands << qMakePair(QStringLiteral("psion-put"), hexPath(f) + '\n' + hexPath(frondCardFile::FatImage::joined(folder, name)));
            labels << name;
        }
        startInternal("add", commands, {}, labels);
    };
    d.exportTo = [this](const QStringList& paths, const QString& folder) {
        QList<QPair<QString, QString>> commands;
        QStringList labels;
        for (const auto& p : paths) {
            const auto name = p.section('/', -1);
            commands << qMakePair(QStringLiteral("psion-get"), hexPath(QDir(folder).filePath(name)) + '\n' + hexPath(p));
            labels << name;
        }
        startInternal("get", commands, folder, labels);
    };
    d.makeFolder = [this](const QString& path) {
        startInternal("mkdir", {qMakePair(QStringLiteral("psion-mkdir"), path)}, {}, {path.section('/', -1)});
    };
    d.remove = [this](const QStringList& paths) {
        QList<QPair<QString, QString>> commands;
        QStringList labels;
        for (const auto& p : paths) { commands << qMakePair(QStringLiteral("psion-delete"), p); labels << p.section('/', -1); }
        startInternal("delete", commands, {}, labels);
    };
    d.rename = [this](const QString& path, const QString& name) {
        startInternal("rename", {qMakePair(QStringLiteral("psion-rename"), hexPath(path) + '\n' + hexPath(name))}, {},
                      {path.section('/', -1)});
    };
    psionListPath = QStringLiteral("/");
    internalFiles = new CardFilesWindow(std::move(d), tr("C: drive"), this);
    internalFiles->setObjectName("internalFilesWindow");
    internalFiles->deleteOnClose = true;
    connect(internalFiles, &QDialog::finished, this, [this] {
        // The window is deleted later; without it Files, Back up and Restore are free again.
        internalFiles.clear();
        refresh();
    });
    internalFiles->show();
    refresh();
    listInternal();
}
// psion-files: "space\tUSED\tTOTAL", then a line per entry, "d" or "f", its size and its hexadecimal name.
void MainWindow::psionFilesReply(bool ok, const QString& message) {
    if (!internalFiles || !internalFiles->remote()) return;
    if (!ok) { internalFiles->driveFailed(message); return; }
    std::vector<frondCardFile::Entry> entries;
    qint64 used = 0, total = 0;
    for (const auto& line : message.split('\n', Qt::SkipEmptyParts)) {
        const auto parts = line.split('\t');
        if (parts.size() != 3) continue;
        if (parts[0] == "space") { used = parts[1].toLongLong(); total = parts[2].toLongLong(); continue; }
        frondCardFile::Entry e;
        e.directory = parts[0] == "d";
        e.size = parts[1].toLongLong();
        e.name = QString::fromUtf8(QByteArray::fromHex(parts[2].toLatin1()));
        if (!e.name.isEmpty()) entries.push_back(e);
    }
    internalFiles->setDriveFiles(psionListPath, entries, used, total);
}
QString MainWindow::newtonCardName(newtonCard::Media media) const {
    using newtonCard::Media;
    switch (media) {
        case Media::sram: return tr("SRAM card");
        case Media::flash: return tr("Linear flash card");
        case Media::flash5v: return tr("5 V linear flash card");
        case Media::modem: return tr("PC Card modem");
        case Media::ethernet: return tr("Ethernet card");
        case Media::none: return {};
    }
    return {};
}

void MainWindow::showNewtonCards(const QString& states) {
    for (const auto& line : states.split('\n')) {
        const auto fields = line.split(' ');
        bool valid = false;
        const auto slot = fields.value(0).toUInt(&valid);
        if (fields.size() == 4 && valid && slot >= 1 && slot <= 2)
            newtonCardStates[slot - 1] = fields;
    }
    refresh();
}

void MainWindow::newtonCardMenu(QMenu* menu, unsigned slot) {
    using newtonCard::Media;
    menu->clear();
    const auto state = newtonCardStates[slot - 1];
    if (state.isEmpty()) {
        menu->addAction(tr("Read PC Card"), this, [this] { send("newton-card-state"); });
        return;
    }
    const auto media = newtonCard::fromKey(state[1].toStdString());
    const bool inserted = state[2] == "inserted";
    const bool locked = state[3] == "locked";
    const QString prefix = QString::number(slot);
    menu->addSection(media == Media::none ? tr("Empty") :
                     inserted ? tr("Inserted: %1").arg(newtonCardName(media)) : tr("Ejected: %1").arg(newtonCardName(media)));
    const auto add = [&](const QString& title, const QString& reason, auto action) {
        auto* row = menu->addAction(title, this, std::move(action));
        row->setEnabled(reason.isEmpty());
        row->setToolTip(reason);
    };
    const auto gate = [&](Media kind) { return runningRules::newtonCardReason(runningDevice, emateDiagnostics, slot, kind); };
    if (inserted)
        add(tr("Eject"), {}, [this, prefix] { send("newton-card-eject", prefix); });
    else if (media != Media::none)
        add(tr("Reinsert"), gate(media), [this, prefix] { send("newton-card-reinsert", prefix); });
    if (newtonCard::storage(media)) {
        add(tr("Export image…"), {}, [this, prefix] {
            const auto path = outputFile(tr("Export PC Card image"), tr("Raw images (*.img)"), "Newton card.img");
            if (!path.isEmpty()) send("newton-card-export", prefix + " " + path);
        });
        if (!inserted)
            add(locked ? tr("Remove write protection") : tr("Write protect"), {}, [this, prefix, locked] {
                send("newton-card-protect", prefix + (locked ? " unlocked" : " locked"));
            });
    }
    if (inserted) return;
    const auto confirm = [this, media] {
        return !newtonCard::storage(media) || QMessageBox::question(this, tr("Replace the saved PC Card?"),
            tr("Export the current image first to keep a copy."), QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            == QMessageBox::Yes;
    };
    const QString mode = newtonCard::storage(media) ? " replace-unlocked" : " unlocked";
    for (const auto kind : newtonCard::types) {
        const auto key = newtonCard::key(kind);
        const QString argument = prefix + " " + QString::fromLatin1(key.data(), qsizetype(key.size())) + mode;
        const auto reason = gate(kind);
        if (newtonCard::storage(kind)) {
            const auto newTitle = kind == Media::sram ? tr("New SRAM card…") :
                                  kind == Media::flash ? tr("New linear flash card…") : tr("New 5 V linear flash card…");
            const auto importTitle = kind == Media::sram ? tr("Import SRAM card…") :
                                     kind == Media::flash ? tr("Import linear flash card…") : tr("Import 5 V linear flash card…");
            add(newTitle, reason, [this, argument, kind, confirm] {
                if (!confirm()) return;
                unsigned size = 1u << 20;
                if (kind == Media::flash) {
                    bool accepted = false;
                    const auto selection = QInputDialog::getItem(this, tr("New linear flash card"), tr("Size"),
                        {tr("2 MiB"), tr("4 MiB")}, 0, false, &accepted);
                    if (!accepted) return;
                    size = (selection == tr("2 MiB") ? 2u : 4u) << 20;
                }
                send("newton-card-create", argument + " " + QString::number(size));
            });
            add(importTitle, reason, [this, argument, confirm] {
                if (!confirm()) return;
                const auto path = QFileDialog::getOpenFileName(this, tr("Import PC Card image"), {}, tr("All files (*)"));
                if (!path.isEmpty()) send("newton-card-insert", argument + " " + path);
            });
        } else {
            const auto title = kind == Media::modem ? tr("Insert PC Card modem") : tr("Insert Ethernet card");
            add(title, reason, [this, argument, confirm] {
                if (confirm()) send("newton-card-insert", argument);
            });
        }
    }
}

void MainWindow::newtonDock(const QString& action) {
    if (!deviceTypeIsNewton5(int(runningDevice)) ||
        !runningRules::newtonGuestReason(runningDevice, emateDiagnostics, action).isEmpty() ||
        !client.available() || busy || stopping) return;
    QString path;
    if (action == "install") {
        path = QFileDialog::getOpenFileName(this, tr("Install Newton package"), {}, tr("Newton packages (*.pkg)"));
    } else if (action == "restore") {
        path = QFileDialog::getOpenFileName(this, tr("Restore Newton backup"), {}, tr("Newton backups (*.newtonbackup)"));
        if (!path.isEmpty() && QMessageBox::question(this, tr("Restore"),
                tr("Replace the backed-up soups on the Newton?"), QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No) != QMessageBox::Yes) return;
    } else if (action == "backup") {
        path = outputFile(tr("Back up Newton"), tr("Newton backups (*.newtonbackup)"), "Newton.newtonbackup");
    } else if (action == "notes") {
        path = outputFile(tr("Export Notes"), tr("Text files (*.txt)"), "Notes.txt");
    } else if (action == "names") {
        path = outputFile(tr("Export Names"), tr("vCard files (*.vcf)"), "Names.vcf");
    } else if (action == "dates") {
        path = outputFile(tr("Export Dates"), tr("Calendar files (*.ics)"), "Dates.ics");
    }
    if (action != "applications" && path.isEmpty()) return;
    panels->open(-1);
    send("newton-dock-" + action, path);
}
void MainWindow::psionBackup(bool restore) {
    if (!client.available() || busy || stopping || internalJob.active || !frondFirmware::psionLink(runningDevice)) return;
    const auto folder = QFileDialog::getExistingDirectory(this, restore ? tr("Restore C: from a backup folder") : tr("Back up C: to a folder"));
    if (folder.isEmpty()) return;
    if (restore && QMessageBox::question(this, tr("Restore"), tr("Replace the files on C: with the backup's?"),
                                         QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    send(restore ? "psion-restore" : "psion-backup", folder);
}
void MainWindow::phoneBackup(bool restore) {
    if (!client.available() || busy || stopping || internalJob.active || syncRunning || !syncAssigned()) return;
    send(restore ? "phone-backups" : "phone-backup");
}
void MainWindow::phoneBackupsListed(const QString& message) {
    QStringList names;
    for (const auto& name : message.split('\n', Qt::SkipEmptyParts)) names << QString::fromUtf8(QByteArray::fromHex(name.toLatin1()));
    if (names.isEmpty()) return failure(tr("This phone's sync profile has no backup."));
    bool chosen = false;
    const auto name = QInputDialog::getItem(this, tr("Restore"), tr("Backup"), names, 0, false, &chosen);
    if (!chosen || QMessageBox::question(this, tr("Restore"), tr("Replace everything on C: with the backup's, and put its card files back?"),
                                         QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (client.available() && !busy && !stopping) send("phone-restore", name);
}
// A question from the phone's installer. The job goes on once it has the answer.
void MainWindow::askJobQuestion(const QString& question) {
    const auto lines = question.split('\n');
    const auto kind = lines[0];
    const auto decoded = [](const QString& hex) { return QString::fromUtf8(QByteArray::fromHex(hex.toLatin1())); };
    QWidget* owner = this;
    if (cardProgress) owner = cardProgress;
    auto* dialog = new QDialog(owner);
    dialog->setObjectName("jobQuestion");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Install application"));
    auto* layout = new QVBoxLayout(dialog);
    auto* label = new QLabel(decoded(lines.value(1)), dialog);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    layout->addWidget(label);
    QComboBox* combo = nullptr;
    QList<QCheckBox*> checks;
    if (kind == "choose") layout->addWidget(combo = new QComboBox(dialog));
    for (const auto& line : lines.mid(2)) {
        if (combo) combo->addItem(decoded(line));
        else {
            checks << new QCheckBox(decoded(line.mid(1)).replace('&', "&&"), dialog);
            checks.last()->setChecked(line.startsWith('1'));
            layout->addWidget(checks.last());
        }
    }
    auto* buttons = new QDialogButtonBox(kind == "notice" ? QDialogButtonBox::StandardButtons(QDialogButtonBox::Ok) :
                                         kind == "confirm" ? QDialogButtonBox::Yes | QDialogButtonBox::No :
                                                             QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this, combo, checks](int result) {
        QString answer = result == QDialog::Accepted ? "yes " : "no";
        if (result == QDialog::Accepted) {
            if (combo) answer += QString::number(combo->currentIndex());
            for (auto* check : checks) answer += check->isChecked() ? '1' : '0';
        }
        client.answerJob(answer);
    });
    dialog->open();
}
// Back up… and Restore… on a Palm: pick the folder, then read the machine's database list, which
// decides what is exported or installed.
void MainWindow::palmBackupStart(bool restore) {
    if (!client.available() || busy || stopping || internalJob.active || palmBackup.active || deleteApp.active ||
        exchangeStage != ExchangeStage::None || installTotal > 0)
        return;
    const auto folder = QFileDialog::getExistingDirectory(this, restore ? tr("Restore from a backup folder") : tr("Back up to a folder"));
    if (folder.isEmpty()) return;
    palmBackup = {};
    palmBackup.active = true;
    palmBackup.restore = restore;
    palmBackup.folder = folder;
    if (!send("db-list", "wake")) palmBackup = {};
}
void MainWindow::palmBackupListed(bool ok, const QString& message, const std::vector<runningRules::Database>& all) {
    const auto job = palmBackup;
    palmBackup = {};
    if (!ok) { refresh(); return failure(message); }
    if (!job.restore) {
        if (all.empty()) { refresh(); return failure(tr("There are no databases to back up.")); }
        const auto name = tr("Palm backup %1").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd HHmmss"));
        // A new folder: one that exists already gets " 2" and so on.
        auto target = QDir(job.folder).filePath(name);
        for (int n = 2; QFileInfo::exists(target); ++n) target = QDir(job.folder).filePath(name + QStringLiteral(" %1").arg(n));
        if (!QDir().mkpath(target)) { refresh(); return failure(tr("Couldn't make the folder %1.").arg(target)); }
        palmBackup.all = all;
        palmBackup.done.clear();
        palmBackup.target = target;
        internalJob.temp = std::make_shared<QTemporaryDir>();
        QList<QPair<QString, QString>> commands;
        for (size_t i = 0; i < all.size(); ++i)
            commands << qMakePair(QStringLiteral("export-db"), internalJob.temp->filePath(QString::number(i) + ".zip") + "\n" + all[i].name);
        startInternal("backup", commands, target);
        return;
    }
    const auto files = runningRules::backupFiles(QDir(job.folder).entryList(QDir::Files));
    if (files.isEmpty()) { refresh(); return failure(tr("That folder has no PRC or PDB files.")); }
    auto plan = runningRules::restorePlan(files, [&](const QString& f) {
        QFile file(QDir(job.folder).filePath(f));
        return file.open(QIODevice::ReadOnly) ? runningRules::headerName(file.read(32)) : QString();
    }, all);
    if (!plan.present.isEmpty()) {
        QMessageBox box(QMessageBox::Question, tr("Restore"),
                        tr("%1 of %2 databases are already on this machine. Replace them with the backup's?").arg(plan.present.size()).arg(files.size()),
                        QMessageBox::NoButton, this);
        box.setObjectName("palmRestoreAsk");
        auto* skip = box.addButton(tr("Skip them"), QMessageBox::NoRole);
        auto* replace = box.addButton(tr("Replace them"), QMessageBox::YesRole);
        auto* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
        box.setDefaultButton(skip);
        box.setEscapeButton(cancel);
        box.exec();
        if (box.clickedButton() == cancel || !box.clickedButton()) { refresh(); return; }
        if (box.clickedButton() == replace) { plan.fresh = files; plan.present.clear(); }
    }
    palmBackup.skipped = plan.present;
    if (plan.fresh.isEmpty()) {
        const auto skipped = palmBackup.skipped;
        palmBackup = {};
        refresh();
        return notify(tr("Nothing to restore: %1 already on this machine.").arg(skipped.join(", ")), 10000);
    }
    QList<QPair<QString, QString>> commands;
    QStringList labels;
    if (frondFirmware::runs68k(runningDevice)) {
        auto temp = std::make_shared<QTemporaryDir>();
        if (!temp->isValid()) {
            palmBackup = {};
            refresh();
            return failure(tr("Couldn't prepare the restore."));
        }
        QSaveFile list(temp->filePath("restore-list"));
        QByteArray paths;
        for (const auto& file : plan.fresh) {
            paths += QFileInfo(QDir(job.folder).filePath(file)).absoluteFilePath().toUtf8();
            paths += '\0';
        }
        if (!list.open(QIODevice::WriteOnly) || list.write(paths) != paths.size() || !list.commit()) {
            palmBackup = {};
            refresh();
            return failure(tr("Couldn't prepare the restore."));
        }
        commands << qMakePair(QStringLiteral("restore-databases"), list.fileName());
        labels << tr("Restore");
        internalJob.temp = std::move(temp);
    } else {
        for (const auto& file : plan.fresh)
            commands << qMakePair(QStringLiteral("install"), QDir(job.folder).filePath(file));
    }
    startInternal("restore", commands, {}, labels);
}
// Asks for db-list for the Internal window (psion-files for a Psion's C: drive) once the core is free.
void MainWindow::listInternal() {
    if (!internalListWanted || !internalFiles || !client.available() || busy || stopping || internalJob.active ||
        exchangeStage != ExchangeStage::None || deleteApp.active || installTotal > 0)
        return;
    internalListWanted = false;
    if (!(internalFiles->remote() ? send("psion-files", psionListPath) : send("db-list"))) internalListWanted = true;
}
void MainWindow::startInternal(const QString& kind, const QList<QPair<QString, QString>>& commands, const QString& folder,
                               const QStringList& labels) {
    if (!client.available() || busy || stopping || internalJob.active || exchangeStage != ExchangeStage::None || deleteApp.active ||
        installTotal > 0) {
        if (internalFiles && internalFiles->remote()) internalFiles->driveDone(tr("Frond is busy. Try again in a moment."));
        else if (internalFiles) internalFiles->databasesDone(tr("Frond is busy. Try again in a moment."));
        return;
    }
    const auto temp = internalJob.temp;
    internalJob = {};
    internalJob.active = true;
    internalJob.kind = kind;
    internalJob.folder = folder;
    internalJob.queue = commands;
    internalJob.labels = labels;
    internalJob.temp = temp;
    internalNext();
}
void MainWindow::internalNext() {
    while (!internalJob.queue.isEmpty()) {
        const auto [command, argument] = internalJob.queue.takeFirst();
        internalJob.current = !internalJob.labels.isEmpty() ? internalJob.labels.takeFirst()
                            : command == "install" ? QFileInfo(argument).fileName() : argument.section('\n', -1);
        if (command == "export-db") internalJob.zips << argument.section('\n', 0, 0);
        if (send(command, argument)) return;
        if (command == "export-db") internalJob.zips.removeLast();
        internalJob.failed << internalJob.current + ": " + tr("Couldn't send it to the emulator.");
    }
    internalDone();
}
void MainWindow::internalReply(bool ok, const QString& message, bool cancelled) {
    if (cancelled) internalJob.queue.clear();
    if (ok) {
        internalJob.done++;
        if (internalJob.kind == "backup")
            for (const auto& d : palmBackup.all)
                if (d.name == internalJob.current) { palmBackup.done.push_back(d); break; }
    } else {
        internalJob.failed << internalJob.current + ": " + message;
        if (internalJob.kind == "export" || internalJob.kind == "backup") internalJob.zips.removeLast();
    }
    internalNext();
}
void MainWindow::internalDone() {
    auto job = internalJob;
    internalJob = {};
    appsStale = true;
    QString message;
    if (job.kind == "export" || job.kind == "backup") {
        int files = 0;
        if (job.kind == "backup") {
            // Each database unpacks on its own, then goes into the folder under a name not used yet.
            QSet<QString> taken;
            std::vector<std::pair<runningRules::Database, QString>> written;
            for (int i = 0; i < job.zips.size() && i < int(palmBackup.done.size()); ++i) {
                const auto scratch = QDir(job.folder).filePath(QStringLiteral(".unpack"));
                QDir(scratch).removeRecursively();
                if (!QDir().mkpath(scratch)) { job.failed << tr("Couldn't make the folder %1.").arg(scratch); break; }
                QString error;
                if (frondCardFiles::unzipInto(job.zips[i], scratch, &error) < 0) { job.failed << error; continue; }
                for (const auto& f : QDir(scratch).entryList(QDir::Files, QDir::Name)) {
                    const auto name = runningRules::uniqueFile(f, &taken);
                    if (QFile::rename(QDir(scratch).filePath(f), QDir(job.folder).filePath(name))) {
                        written.emplace_back(palmBackup.done[i], name);
                        files++;
                    } else job.failed << tr("Couldn't write %1.").arg(name);
                }
                QDir(scratch).removeRecursively();
            }
            QFile list(QDir(job.folder).filePath(runningRules::backupListName()));
            if (!list.open(QIODevice::WriteOnly) || list.write(runningRules::backupList(written).toUtf8()) < 0)
                job.failed << tr("Couldn't write %1.").arg(runningRules::backupListName());
            message = tr("Backed up %1 files to %2").arg(files).arg(job.folder);
        } else {
            for (const auto& zip : job.zips) {
                QString error;
                const int n = frondCardFiles::unzipInto(zip, job.folder, &error);
                if (n < 0) job.failed << error;
                else files += n;
            }
            message = files == 1 ? tr("1 file copied") : tr("%1 files copied").arg(files);
        }
    } else if (job.kind == "restore") {
        message = tr("%1 restored").arg(job.done);
        if (job.restoreNeedsReset) message += ". " + tr("Reset the Palm to finish installation.");
    } else if (job.kind == "install" || job.kind == "add") {
        message = tr("%1 added").arg(job.done);
        if (job.restoreNeedsReset) message += ". " + tr("Reset the Palm to finish installation.");
    } else if (job.kind == "get") {
        message = job.done == 1 ? tr("1 file copied") : tr("%1 files copied").arg(job.done);
    } else if (job.kind == "mkdir" || job.kind == "rename") {
        message = QString();
    } else {
        message = job.done == 1 ? tr("1 deleted") : tr("%1 deleted").arg(job.done);
    }
    job.temp.reset();
    if (job.kind == "backup" || job.kind == "restore") {
        const auto skipped = palmBackup.skipped;
        palmBackup = {};
        QStringList lines{message};
        if (!skipped.isEmpty()) lines << tr("Left alone, already on the machine: %1").arg(skipped.join(", "));
        if (!job.failed.isEmpty()) lines << (job.kind == "backup" ? tr("Not backed up:") : tr("Not restored:")) << job.failed;
        if (job.failed.isEmpty() && skipped.isEmpty()) notify(message, 10000);
        else {
            QMessageBox box(job.failed.isEmpty() ? QMessageBox::Information : QMessageBox::Warning,
                            job.kind == "backup" ? tr("Back up") : tr("Restore"), lines.join('\n'), QMessageBox::Ok, this);
            box.setObjectName("palmBackupResult");
            box.exec();
        }
        refresh();
        return;
    }
    if (!job.failed.isEmpty())
        QMessageBox::warning(internalFiles ? static_cast<QWidget*>(internalFiles) : this,
                             job.kind == "install" || job.kind == "add" ? tr("Couldn't add the files")
                             : job.kind == "export" || job.kind == "get" ? tr("Couldn't copy to the folder")
                             : job.kind == "mkdir" ? tr("Couldn't make the folder")
                             : job.kind == "rename" ? tr("Couldn't rename") : tr("Couldn't delete"),
                             job.failed.join('\n'));
    if (internalFiles && internalFiles->remote()) internalFiles->driveDone(message);
    else if (internalFiles) internalFiles->databasesDone(message);
}
// Deletes an application and the RAM databases with its creator. The application goes first: if
// the core refuses it (ROM, running, open) nothing else is touched.
void MainWindow::deleteApplication(const QString& name) {
    if (!client.available() || busy || stopping || deleteApp.active) return;
    if (int(runningDevice) == deviceTypeTX) {
        ++deleteGeneration;
        deleteApp = {};
        deleteApp.active = true;
        deleteApp.name = name;
        removeListedApplication();
        return;
    }
    if (QMessageBox::question(this, tr("Delete"), tr("Delete %1 and its data?").arg(name),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    deleteApp = {};
    ++deleteGeneration;
    deleteApp.active = deleteApp.lookup = true;
    deleteApp.name = name;
    if (!send("db-list", "wake")) deleteApp = {};
}
void MainWindow::removeListedApplication() {
    const auto [token, names] = applicationListing.value(deleteApp.name);
    if (token.isEmpty()) {
        deleteApp = {};
        appsStale = true;
        failure(tr("This application can't be deleted. Check the list again."));
        return;
    }
    const auto generation = deleteGeneration;
    busy = true;
    const auto agreed = confirmApplication(this, tr("Delete"), tr("Delete these databases?\n%1").arg(names.join('\n')));
    if (generation != deleteGeneration) return;
    if (agreed && !stopping && send("applications-remove", token + " confirmed")) return;
    deleteApp = {};
    busy = false;
    refresh();
    if (agreed && !stopping) failure(tr("Couldn't send the delete request."));
    else notify(QString());
}

void MainWindow::deleteLookup(bool ok, const QString& message, const std::vector<runningRules::Database>& all) {
    if (!ok) { deleteApp = {}; failure(message); return; }
    const runningRules::Database* app = nullptr;
    for (const auto& d : all) if (d.name == deleteApp.name && d.application()) app = &d;
    if (!app) {
        const auto name = deleteApp.name;
        deleteApp = {};
        appsStale = true;
        failure(tr("There is no application named \"%1\".").arg(name));
        return;
    }
    deleteApp.lookup = false;
    deleteApp.queue << app->name;
    for (const auto& d : runningRules::dataOf(all, *app)) deleteApp.queue << d.name;
    deleteApp.first = true;
    deleteNext();
}
void MainWindow::deleteNext() {
    if (deleteApp.queue.isEmpty()) {
        const auto name = deleteApp.name;
        const auto failed = deleteApp.failed;
        deleteApp = {};
        appsStale = true;
        appsRetries = 5;
        if (failed.isEmpty()) notify(tr("Deleted %1.").arg(name));
        else failure(tr("%1 was deleted, but its data was not all: %2").arg(name, failed.join("; ")));
        return;
    }
    deleteApp.current = deleteApp.queue.takeFirst();
    deleteApp.retries = 5;
    if (!send("delete-db", deleteApp.current)) { deleteApp = {}; appsStale = true; }
}
void MainWindow::deleteReply(bool ok, const QString& code, const QString& message) {
    if (!ok && deleteApp.first) {
        deleteApp = {};
        appsStale = true;
        failure(message);
        return;
    }
    // The launcher starts again once the application is gone, so its data can be asked for too soon.
    if (!ok && code == "not-ready" && deleteApp.retries > 0) {
        --deleteApp.retries;
        QTimer::singleShot(2000, this, [this, generation = deleteGeneration, message] {
            if (generation != deleteGeneration || !deleteApp.active || stopping) return;
            if (!busy && client.available()) {
                if (send("delete-db", deleteApp.current)) return;
            } else if (deleteApp.retries > 0) {
                deleteReply(false, "not-ready", message);
                return;
            }
            if (deleteApp.active && generation == deleteGeneration) {
                const auto name = deleteApp.name;
                deleteApp = {};
                appsStale = true;
                failure(tr("Could not finish deleting the data for %1.").arg(name));
            }
        });
        return;
    }
    if (!ok) deleteApp.failed << message;
    deleteApp.first = false;
    deleteNext();
}
void MainWindow::exportDatabase(const QString& name) {
    const auto path = outputFile(tr("Export database"), tr("ZIP archives (*.zip)"), name + ".zip");
    if (!path.isEmpty()) send("export-db", path + "\n" + name);
}
// Any RAM database by name: launch it or export it.
void MainWindow::otherDatabase() {
    QDialog dialog(this);
    dialog.setObjectName("otherDialog");
    dialog.setWindowTitle(tr("Other database"));
    auto* layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(tr("Palm database name"), &dialog));
    auto* name = new QComboBox(&dialog);
    name->setObjectName("otherName");
    name->setEditable(true);
    for (const auto& d : knownDatabases) name->addItem(d.name);
    name->setCurrentIndex(-1);
    layout->addWidget(name);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* launchButton = buttons->addButton(tr("Launch"), QDialogButtonBox::AcceptRole);
    auto* exportButton = buttons->addButton(tr("Export…"), QDialogButtonBox::ActionRole);
    buttons->addButton(QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    launchButton->setObjectName("otherLaunch");
    exportButton->setObjectName("otherExport");
    QAbstractButton* chosen = nullptr;
    connect(buttons, &QDialogButtonBox::clicked, &dialog, [&](QAbstractButton* b) { chosen = b; if (b != buttons->button(QDialogButtonBox::Cancel)) dialog.accept(); else dialog.reject(); });
    if (dialog.exec() != QDialog::Accepted || name->currentText().trimmed().isEmpty()) return;
    const auto value = name->currentText().trimmed();
    if (chosen == launchButton) send("launch-app", value);
    else exportDatabase(value);
}
void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (installDropAllowed() && !installPaths(event->mimeData()).isEmpty()) event->acceptProposedAction();
}
void MainWindow::dropEvent(QDropEvent* event) {
    const auto paths = installPaths(event->mimeData());
    if (!installDropAllowed() || paths.isEmpty()) return;
    event->acceptProposedAction();
    installFiles(paths);
}
// Drops install on the same devices as Ctrl+I.
bool MainWindow::installDropAllowed() const {
    const auto device = currentDevice();
    return client.running() && ((frondFirmware::palmOs(device) && frondFirmware::guestServices(device)) ||
                                frondFirmware::installsToCard(device) || frondFirmware::isZaurus(device) ||
                                frondFirmware::psionLink(device) || runningRules::phoneLink(device) || frondFirmware::isMde(device) ||
                                int(device) == deviceTypeAximX51v);
}
// Palm databases, or any file for a device that installs onto its SD card.
QStringList MainWindow::installPaths(const QMimeData* data) const {
    const auto device = currentDevice();
    const bool anyFile = frondFirmware::installsToCard(device);
    const bool sis = frondFirmware::psionLink(device) || runningRules::phoneLink(device);
    const bool zaurus = frondFirmware::isZaurus(device);
    const bool installCab = frondFirmware::isMde(device) || int(device) == deviceTypeAximX51v;
    QStringList out;
    for (const auto& url : data->urls()) {
        const auto path = url.toLocalFile();
        const auto suffix = QFileInfo(path).suffix().toLower();
        if (path.isEmpty() || !QFileInfo(path).isFile()) continue;
        if (anyFile || (sis ? suffix == "sis" : zaurus ? suffix == "ipk" :
                        installCab ? suffix == "cab" : suffix == "prc" || suffix == "pdb" || suffix == "pqa")) out << path;
    }
    if (installCab && out.size() != 1) return {};
    return out;
}
void MainWindow::installFrondBench() {
    if (!benchDir) benchDir = std::make_unique<QTemporaryDir>();
    const auto path = benchDir->filePath("FrondBench.prc");
    if (!benchDir->isValid() || !saveFrondBench(path)) { failure(tr("Couldn't prepare FrondBench.")); return; }
    installFiles({path});
}
bool MainWindow::saveFrondBench(const QString& path) {
    QFile in(":/frondbench/FrondBench.prc");
    if (!in.open(QIODevice::ReadOnly)) return false;
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) return false;
    out.write(in.readAll());
    return out.commit();
}
bool MainWindow::canQueueZaurus(int slot) const {
    if (slot == compactFlashSlot) return zaurusCfKnown && zaurusCfPresent && !zaurusCfInserted &&
        zaurusCfProtectKnown && !zaurusCfProtect->isChecked();
    return sdKnown && cardPresent && !cardInserted && protectionKnown && !cardReadOnly->isChecked();
}

bool MainWindow::sendInstall(const QString& path) {
    if (!zaurusInstallSlot.isEmpty()) return send("zaurus-install", zaurusInstallSlot + ' ' + path);
    return send(frondFirmware::installsToCard(runningDevice) ? "install-copy" : "install", path);
}

void MainWindow::installFiles(const QStringList& paths) {
    if (paths.isEmpty() || busy || installTotal > 0) return;
    if (runningRules::phoneLink(runningDevice) && !syncAssigned()) return;
    zaurusInstallSlot.clear();
    if (frondFirmware::isZaurus(runningDevice)) {
        const bool sd = canQueueZaurus(0), cf = canQueueZaurus(compactFlashSlot);
        if (!sd && !cf)
            return failure(tr("Unmount and eject a writable SD or CompactFlash card before queuing packages."));
        if (sd && cf) {
            const QStringList names{tr("SD card"), tr("CompactFlash")};
            bool chosen = false;
            const auto card = QInputDialog::getItem(this, tr("Queue IPK packages"), tr("Card"), names, 0, false, &chosen);
            if (!chosen) return;
            zaurusInstallSlot = card == names.first() ? "sd" : "cf";
        } else {
            zaurusInstallSlot = sd ? "sd" : "cf";
        }
    } else if (paths.size() == 1) {
        send("install", QFileInfo(paths.first()).absoluteFilePath());
        return;
    }
    installQueue.clear(); installFailed.clear(); installHint = 0;
    for (const auto& path : paths) installQueue << QFileInfo(path).absoluteFilePath();
    installTotal = installQueue.size();
    while (installTotal > 0 && !installNext()) {}
}
// Sends the next file; false when it couldn't be sent (counted as failed), true once one is in
// flight or the batch has ended.
bool MainWindow::installNext() {
    if (installQueue.isEmpty()) return true;
    installCurrent = installQueue.takeFirst();
    const int number = installTotal - installQueue.size();
    if (sendInstall(installCurrent)) {
        notify((zaurusInstallSlot.isEmpty() ? tr("Installing %1 of %2…") : tr("Queuing %1 of %2…"))
                   .arg(number).arg(installTotal));
        return true;
    }
    installFailed << QFileInfo(installCurrent).fileName() + ": " + tr("Couldn't send it to the emulator.");
    if (!installQueue.isEmpty()) return false;
    installTotal = 0;
    failure(installFailed.join('\n'));
    installFailed.clear();
    return true;
}
// Takes a batch install's reply. True when it is dealt with: more files follow, or the summary
// was shown. False lets the usual handling run (cancelled, or the window is closing).
bool MainWindow::installResult(bool ok, const QString& code, const QString& message) {
    if (!ok && (code == "cancelled" || stopping)) { installQueue.clear(); installTotal = 0; return false; }
    if (!ok) {
        installFailed << QFileInfo(installCurrent).fileName() + ": " + message;
        if (code == "not-ready") ++installHint;
    }
    while (!installQueue.isEmpty()) {
        if (installNext()) return true;
    }
    if (installTotal == 0) return true;
    const auto failed = installFailed;
    const int hint = installHint, total = installTotal;
    installTotal = 0; installFailed.clear(); installHint = 0;
    if (failed.isEmpty()) return false;
    if (!zaurusInstallSlot.isEmpty()) {
        notify(tr("Queued %1 of %2.").arg(total - failed.size()).arg(total));
        failure(failed.join('\n') + (total > failed.size()
            ? tr("\n\nInsert the card and open Add/Remove Software on the Zaurus.") : QString()));
        return true;
    }
    notify(tr("Installed %1 of %2.").arg(total - failed.size()).arg(total));
    failure(failed.join('\n') + (hint ? tr("\n\nWait for Palm OS to finish its current activity, then try again.") : QString()));
    return true;
}
// Goes in the background slot, so a switch between apps never holds up a command the user just gave.
void MainWindow::sendAppActive() {
    if (appActiveUnsent.isEmpty() || !client.running() || stopping || !client.available()) return;
    if (client.requestBackground("app-active", appActiveUnsent)) appActiveUnsent.clear();
}
// Asked once the start's own requests are done: there's one request slot, and taking it earlier stops them,
// the one that shows the machine's window too.
void MainWindow::askMagicCapPackage() {
    const bool magicCap = int(runningDevice) == deviceTypeMagicLinkPic2000 || int(runningDevice) == deviceTypeMotorolaEnvoy;
    if (!magicCap || magicCapPackageAsked || !client.running() || stopping || !client.available()) return;
    // Not through send(), so the line that says the machine runs stays.
    if (client.request("magiccap-package")) { magicCapPackageAsked = busy = true; refresh(); }
}
bool MainWindow::sendControl(frondControl::Action action, bool on, const QString& value) {
    const auto request = frondControl::MachineControl(int(runningDevice)).request(action, on, value.toStdString());
    if (!request) {
        if (action == frondControl::Action::Remote && !on) {
            zaurusRemoteKey.clear();
            refresh();
        }
        failure(request.result == frondControl::Result::Unsupported
                    ? tr("This control is unavailable on this machine.")
                    : tr("This control setting is invalid."));
        return false;
    }
    return send(QString::fromLatin1(request.command), QString::fromStdString(request.argument));
}
void MainWindow::stageApplication(const QString& path) {
    busy = true;
    refresh();
    auto* watcher = new QFutureWatcher<std::shared_ptr<ApplicationFile>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation = deleteGeneration] {
        watcher->deleteLater();
        if (generation != deleteGeneration) return;
        stagedApp = watcher->result();
        if (!stopping && stagedApp && send("applications-install", "- " + stagedApp->path())) return;
        emit client.result("applications-install", false, "failed", tr("Couldn't prepare the Palm database."));
    });
    watcher->setFuture(QtConcurrent::run(&ApplicationFile::copy, path));
}

bool MainWindow::send(const QString& command, const QString& argument) {
    if (command == "install" && (int(runningDevice) == deviceTypeTX || int(runningDevice) == deviceTypeIIIx)) {
        if (!client.available() || stopping) return false;
        stageApplication(argument);
        return true;
    }
    if (!client.request(command, argument)) return false;
    busy = true; refresh(); notify(tr("Working…"));
    const bool msCard = command == "ms-create" || command == "ms-insert" || command == "ms-export";
    const bool jacketCard = command == "jacket-cf-insert" || command == "jacket-cf-export";
    const bool cfCard = command == "cf-create" || command == "cf-insert" || command == "cf-export" || jacketCard;
    if (command == "sd-create" || command == "sd-insert" || command == "sd-export" || msCard || cfCard) {
        // Large cards take a while; the core reports each percent and stops on cancel.
        delete cardProgress;
        cardProgress = new QProgressDialog(command.endsWith("-create") ? tr("Making the card…") :
                                           command.endsWith("-insert") ? tr("Inserting the image…") : tr("Exporting the image…"),
                                           tr("Cancel"), 0, 1000, this);
        cardProgress->setObjectName("cardProgress");
        cardProgress->setWindowTitle(jacketCard ? tr("Jacket CompactFlash") : msCard ? tr("Memory Stick")
                                     : cfCard ? cfHeading->text() : tr("SD card"));
        cardProgress->setWindowModality(Qt::WindowModal);
        cardProgress->setAutoClose(false); cardProgress->setAutoReset(false);
        cardProgress->setMinimumDuration(500);
        cardProgress->setValue(0);
        connect(cardProgress, &QProgressDialog::canceled, this, [this] { client.cancelFiles(); });
    } else if (command.startsWith("newton-dock-")) {
        delete cardProgress;
        cardProgress = new QProgressDialog(tr("Tap Connect in Connection on the Newton."), tr("Cancel"), 0, 0, this);
        cardProgress->setObjectName("cardProgress");
        cardProgress->setWindowTitle(tr("Newton Dock"));
        cardProgress->setWindowModality(Qt::NonModal);
        cardProgress->setAutoClose(false);
        cardProgress->setAutoReset(false);
        cardProgress->setMinimumDuration(0);
        connect(cardProgress, &QProgressDialog::canceled, this, [this] { client.cancelFiles(); });
        cardProgress->show();
    } else if (QStringList{"psion-sync", "phone-sync", "geos-sync", "psion-backup", "psion-restore", "psion-put", "psion-get", "phone-backup", "phone-restore"}.contains(command) ||
               (command == "install" && runningRules::phoneLink(runningDevice))) {
        // The core stops these between slices; no percent is reported, so the bar just runs.
        delete cardProgress;
        cardProgress = new QProgressDialog(command == "geos-sync" ? tr("Receiving contacts…") :
                                           command == "psion-sync" || command == "phone-sync" ? tr("Syncing…") :
                                           command == "phone-backup" ? tr("Backing up…") :
                                           command == "phone-restore" ? tr("Restoring…") :
                                           command == "install" ? tr("Installing…") :
                                           command == "psion-backup" ? tr("Backing up C:…") :
                                           command == "psion-restore" ? tr("Restoring C:…") : tr("Copying files…"),
                                           tr("Cancel"), 0, 0, this);
        cardProgress->setObjectName("cardProgress");
        cardProgress->setWindowTitle(command == "phone-sync" || command == "geos-sync" ? tr("Sync") : runningRules::phoneLink(runningDevice) ? frondFirmware::deviceName(runningDevice) : tr("Psion"));
        cardProgress->setWindowModality(Qt::WindowModal);
        cardProgress->setAutoClose(false); cardProgress->setAutoReset(false);
        cardProgress->setMinimumDuration(500);
        connect(cardProgress, &QProgressDialog::canceled, this, [this] { client.cancelFiles(); });
    }
    return true;
}
void MainWindow::stop(bool closeApp) {
    closeAfterStop = closeAfterStop || closeApp;
    if (!client.running()) { if (closeApp) { allowClose = true; close(); } return; }
    if (stopping) return;
    stopping = true; client.cancelFiles(); refresh();
    if (zaurusPcLink->isVisible()) zaurusPcLink->reject();
    if (exchangeDialog) exchangeDialog->reject();
    else if (client.available() && exchangeStage == ExchangeStage::None && zaurusRemoteKey.isEmpty()) save();
    else notify(tr("Waiting to save the machine…"));
}
void MainWindow::askStop(const QString& message) {
    const auto answer = QMessageBox::warning(this, tr("Machine was not saved"),
        message + "\n\n" + tr("Retry saving, keep Frond open, or discard changes?"),
        QMessageBox::Retry | QMessageBox::Cancel | QMessageBox::Discard, QMessageBox::Retry);
    if (answer == QMessageBox::Retry) save();
    else if (answer == QMessageBox::Discard) send("quit");
    else {
        stopping = closeAfterStop = false;
        refresh();
    }
}
// The device the controls follow: the running one, else the TX (nothing greyed).
frondFirmware::Device MainWindow::currentDevice() const {
    if (client.running()) return runningDevice;
    return frondFirmware::Device::tx;
}
QString MainWindow::deviceLabel() const {
    return frondFirmware::deviceName(runningDevice);
}
bool MainWindow::event(QEvent* event) {
    if (event->type() == QEvent::ScreenChangeInternal) danaView.setDensity(devicePixelRatioF());
    return QMainWindow::event(event);
}
void MainWindow::showRitaFlip(const QString& state) {
    if (state != "open" && state != "closed") return;
    ritaFlip = state;
    ritaFlipButton->setText(state == "open" ? tr("Close flip") : tr("Open flip"));
    refresh();
}

void MainWindow::showTreoLid(const QString& state) {
    if (state != "open" && state != "closed") return;
    // The core starts a window for the open view, so only a first answer of closed changes it.
    const bool turned = frondFirmware::folds(currentDevice()) && state != (treoLid.isEmpty() ? "open" : treoLid);
    treoLid = state;
    treoLidButton->setText(state == "open" ? tr("Close lid") : tr("Open lid"));
    refresh();
    if (!turned) return;
    resolvedScale = sizeQuartersFor(runningPreferences, currentDevice());
    resizeToLayout();
}
QString MainWindow::lidCommand() const {
    if (frondFirmware::isNokiaGeos(currentDevice())) return "geos-lid";
    return frondFirmware::folds(currentDevice()) ? "fold" : "treo-lid";
}
bool MainWindow::foldedShut() const {
    return frondFirmware::folds(currentDevice()) && treoLid == "closed";
}
void MainWindow::showPsionCase(const QString& state) {
    if (state != "open" && state != "closed") return;
    psionCase = state;
    psionCaseButton->setText(state == "open" ? tr("Close case") : tr("Open case"));
    refresh();
}

void MainWindow::showZaurusHardware(const QString& state) {
    if (!frondFirmware::isZaurus(runningDevice)) return;
    const auto lid = zaurusLid->findData(state.section(' ', 0, 0));
    const bool locked = state.section(' ', 1, 1) == "locked";
    // The reset count moves when the guest reboots itself: its update and USB drive state are asked for again.
    for (const auto& word : state.split(' '))
        if (word.startsWith("reset=")) {
            if (zaurusResetCount != word && !zaurusResetCount.isEmpty()) { zaurusUsbDriveKnown = false; zaurusUpdateState.clear(); if (!stopping) send("zaurus-cf-network"); }
            zaurusResetCount = word;
        }
    if (lid == zaurusLid->currentIndex() && locked == zaurusBatteryDoor->isChecked()) return;
    zaurusLid->setCurrentIndex(lid);
    zaurusBatteryDoor->setChecked(locked);
    refresh();
}

void MainWindow::showDevice(const QString& id) {
    runningDevice = frondFirmware::deviceFromId(id);
    if (runningDevice == frondFirmware::Device::automatic) runningDevice = frondFirmware::Device::tx;
    if (!frondFirmware::capabilities(runningDevice).serial) showSerial("off");
    refresh();
}
// Shown without a nested event loop, so it can be called from the client's process and socket
// signals: an exec() there let the client delete its socket while the socket was still in use.
void MainWindow::failure(const QString& message, const QString& details) {
    if (failureBox && failureBox->isVisible()) {
        if (!failureBox->text().contains(message)) failureBox->setText(failureBox->text() + "\n\n" + message);
        if (!details.isEmpty() && failureBox->detailedText().isEmpty()) failureBox->setDetailedText(details);
        return;
    }
    auto* box = new QMessageBox(QMessageBox::Critical, tr("Frond"), message, QMessageBox::Ok, this);
    if (!details.isEmpty()) box->setDetailedText(details);
    connect(box, &QDialog::finished, box, &QObject::deleteLater);
    failureBox = box;
    box->open();
}
void MainWindow::closeEvent(QCloseEvent* event) {
    if (allowClose || !client.running()) {
        settings.setValue("windowGeometry", listGeometry.isEmpty() ? saveGeometry() : listGeometry);
        event->accept();
        return;
    }
    event->ignore(); stop(true);
}

bool MainWindow::memoryStick() const {
    return deviceProfileStorageSlot5(frondFirmware::profile(currentDevice())) == DeviceStorageSlot5::memoryStick;
}
bool MainWindow::storageSupported() const {
    if (frondFirmware::linkedCards(currentDevice())) return true;
    const auto& frontend = frondFirmware::profile(currentDevice()).frontend;
    return memoryStick() ? frontend.memoryStick : frontend.sdSlot || frontend.storageSlot == DeviceStorageSlot5::mmc ||
           frontend.storageSlot == DeviceStorageSlot5::pcCard;
}
QString MainWindow::cardCommand(const char* operation, int n) const {
    QString op = QLatin1String(operation);
    if (n == compactFlashSlot) return QStringLiteral("cf-") + op;
    // frond-68k inserts an ejected card with insert and takes a card file in with attach.
    if (frondFirmware::runs68k(currentDevice())) {
        if (op == "reinsert") op = QStringLiteral("insert");
        else if (op == "put-in") op = QStringLiteral("attach");
    }
    return (n ? QStringLiteral("sd2-") : memoryStick() ? QStringLiteral("ms-") : QStringLiteral("sd-")) + op;
}
const char* MainWindow::cfNetworkCommand() const {
    return frondFirmware::isIpaq210(runningDevice) ? "ipaq-cf-network"
         : frondFirmware::isClieNx73(runningDevice) ? "clie-cf-network" : "zaurus-cf-network";
}
QString MainWindow::putInArgument(int n, const QString& identity, bool protect, bool inserted) const {
    if (frondFirmware::runs68k(currentDevice())) return frondCards::attachArgument(sessionFolder(), runningMachineDir(), n);
    auto argument = identity + (protect ? QStringLiteral(" protected") : QStringLiteral(" writable"));
    if (!inserted && (n == compactFlashSlot || frondFirmware::isZaurus(runningDevice))) argument += QStringLiteral(" ejected");
    return argument;
}
bool MainWindow::secondSlot() const { return frondCards::secondSlot(currentDevice()); }
bool MainWindow::putInStartCard() {
    if (stopping || busy || secondStartPending || firstStartPending || cardMove.stage != CardMove::None || exchangeStage != ExchangeStage::None) return false;
    while (!startCards.isEmpty()) {
        const int n = frondCards::slotCount - int(startCards.size());
        const auto id = startCards.takeFirst();
        if (id.isEmpty() || present(n) || cfModemBlocks(n) || (n ? !sd2Known : !sdKnown)) continue;
        cardSlot = n;
        changeCard(id);
        if (cardMove.stage != CardMove::None) return true;
    }
    return false;
}
void MainWindow::beginExchange(int n) {
    if (!client.available() || stopping || !present(n) || exchangeStage != ExchangeStage::None || cardMove.stage != CardMove::None) return;
    if (frondFirmware::isZaurus(runningDevice) && inserted(n)) return;
    if (inserted(n) && QMessageBox::question(this, tr("Open the card's files?"),
            tr("Close any files open on the device first. The card is ejected while Files is open and goes back in when you close it."),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
    // The Palm window can request shutdown while the confirmation is open.
    if (!client.available() || stopping || !present(n) || exchangeStage != ExchangeStage::None || cardMove.stage != CardMove::None) return;
    cardSlot = n;
    exchangeWasInserted = inserted(n);
    exchangeIdentity.clear();
    if (inserted(n)) { exchangeStage = ExchangeStage::Eject; send(cardCommand("eject")); }
    else { exchangeStage = ExchangeStage::Save; savingPath = sessionPath; send("save", sessionPath); }
}
void MainWindow::endExchange() {
    if (exchangeDialog) {
        // Closing it here must not start a put-in.
        auto* dialog = exchangeDialog.data();
        exchangeDialog = nullptr;
        dialog->closeCard();
        dialog->disconnect(this);
        dialog->close();
    }
    exchangeStage = ExchangeStage::None; exchangeIdentity.clear();
    if (cardSlot == compactFlashSlot) cardSlot = 0;
    busy = false; refresh();
    if (cardsWindow) cardsWindow->refresh();
}
void MainWindow::exchangeResult(bool ok, const QString& message) {
    const auto stage = exchangeStage;
    if (ok && stage == ExchangeStage::TakeOut) {
        const auto parts = message.split(' ');
        exchangeIdentity = parts.value(0).size() == 64 ? parts.value(0) : QString(64, '0');
        exchangeProtected = parts.value(1) == "protected";
        // frond-68k only says taken-out: the card's protection is its Cards entry's.
        if (frondFirmware::runs68k(runningDevice)) {
            frondCards::Card card;
            const auto slot = frondCards::readSlot(runningMachineDir(), cardSlot);
            exchangeProtected = frondCards::readCard(frondCards::entryDir(frondCards::libraryFor(sessionFolder()), slot.card), &card) &&
                                card.writeProtected;
        }
    }
    // Stopping with the card out: it goes back in before the final save.
    if (ok && stopping && stage == ExchangeStage::TakeOut) {
        exchangeStage = ExchangeStage::PutIn;
        if (!send(cardCommand("put-in", cardSlot), putInArgument(cardSlot, exchangeIdentity, exchangeProtected, exchangeWasInserted))) { endExchange(); save(); }
        return;
    }
    if (!ok || stopping) {
        const bool reinsert = !ok && !stopping && exchangeWasInserted && (stage == ExchangeStage::Save || stage == ExchangeStage::TakeOut);
        const int n = cardSlot;
        endExchange();
        if (!ok && stage == ExchangeStage::PutIn)
            failure(tr("Couldn't put the card back in. It's kept in the machine and goes in at the next start. %1").arg(message));
        else if (!ok) failure(message);
        if (reinsert && client.available()) send(cardCommand("reinsert", n));
        if (stopping) save();
        return;
    }
    if (stage == ExchangeStage::Eject) {
        exchangeStage = ExchangeStage::Save; savingPath = sessionPath; send("save", sessionPath);
    } else if (stage == ExchangeStage::Save) {
        // The working session is saved; as for any save, except that swap stays set from here
        // until the card is back in, so a machine that dies meanwhile loads it from the folder.
        savingPath.clear();
        settings.setValue("lastSession", sessionPath); settings.sync();
        QFile::remove(frondSessions::markerPath(sessionPath));
        QFile::remove(frondSessions::workPath(sessionPath));
        const auto dir = runningMachineDir();
        if (frondFirmware::psionBootSetup(runningDevice)) frondSessions::clearPsionProBootInputs(dir);
        if (cardSlot == compactFlashSlot) {
            const auto cards = frondCards::descriptorsOf(sessionPath);
            const auto cf = std::find_if(cards.cbegin(), cards.cend(), [](const auto& d) { return d.kind == 6; });
            if (cf == cards.cend() || !frondSessions::writeZaurusCfSwap(dir,
                    {cf->identity.toHex(), cf->writeProtected, exchangeWasInserted})) {
                exchangeResult(false, tr("Couldn't open the card."));
                return;
            }
        } else {
            auto slot = frondCards::readSlot(dir, cardSlot);
            if (!slot.swap) {
                slot.present = true;
                slot.swap = true;
                if (!frondCards::writeSlot(dir, slot, cardSlot)) { exchangeResult(false, tr("Couldn't open the card.")); return; }
            }
        }
        exchangeStage = ExchangeStage::TakeOut;
        if (!send(cardCommand("take-out"))) exchangeResult(false, tr("Couldn't reach the emulator."));
    } else if (stage == ExchangeStage::TakeOut) {
        exchangeStage = ExchangeStage::Open;
        openExchangeCard();
    } else if (stage == ExchangeStage::PutIn) {
        if (!exchangeWasInserted && cardSlot != compactFlashSlot && !frondFirmware::isZaurus(runningDevice)) {
            exchangeStage = ExchangeStage::EjectAgain;
            if (!send(cardCommand("eject"))) exchangeResult(false, tr("Couldn't reach the emulator."));
            return;
        }
        const bool compactFlash = cardSlot == compactFlashSlot;
        endExchange();
        if (compactFlash) save();
        else notify(exchangeWasInserted ? tr("Card put back in.") : tr("Card put back in, ejected."));
    } else if (stage == ExchangeStage::EjectAgain) {
        endExchange();
        notify(tr("Card put back in, ejected."));
    }
}
// The card is out of the core in the machine folder's card file (sd.frondsd, ms.frondms or
// ms.frondmsp): opens it in Files.
void MainWindow::openExchangeCard() {
    const auto dir = runningMachineDir();
    const auto path = cardSlot == compactFlashSlot ? dir + '/' + frondSessions::zaurusExternalCf
                      : cardSlot ? dir + "/sd2.frondsd" : !memoryStick() ? dir + "/sd.frondsd"
                      : QFileInfo::exists(dir + "/ms.frondms") ? dir + "/ms.frondms" : dir + "/ms.frondmsp";
    std::unique_ptr<frondCardFile::CardFile> card;
    QString error;
    try {
        card = frondCardFile::CardFile::open(path, !exchangeProtected);
        frondCardFile::FatImage check(*card);
    } catch (const frondCardFile::Error& e) {
        error = e.message;
        card.reset();
    }
    if (!error.isEmpty()) {
        // The card goes back in as it was.
        failure(error);
        exchangeClosed();
        return;
    }
    auto* dialog = new CardFilesWindow(std::move(card), runningCardName(cardSlot), this);
    dialog->deleteOnClose = true;
    dialog->setWindowModality(Qt::WindowModal);
    exchangeDialog = dialog;
    connect(dialog, &QDialog::finished, this, &MainWindow::exchangeClosed);
    refresh();
    dialog->QDialog::open();
}
// Files closed: the card file is closed and goes back in the Palm.
void MainWindow::exchangeClosed() {
    if (exchangeDialog) exchangeDialog->closeCard();
    exchangeDialog = nullptr;
    if (exchangeStage != ExchangeStage::Open) return;
    if (!client.available()) {
        endExchange();
        failure(tr("The emulator stopped. The card is kept in the machine and goes in at the next start."));
        return;
    }
    exchangeStage = ExchangeStage::PutIn;
    if (!send(cardCommand("put-in", cardSlot), putInArgument(cardSlot, exchangeIdentity, exchangeProtected, exchangeWasInserted)))
        exchangeResult(false, tr("Couldn't reach the emulator."));
}

// ---- Cards on the running machine ----

QString MainWindow::runningMachineDir() const {
    return client.running() && !sessionPath.isEmpty() ? frondSessions::machineDirOf(sessionPath) : QString();
}
// The card in slot n by its Cards name; one that isn't in Cards yet by its type.
QString MainWindow::runningCardName(int n) const {
    // Files names the card while it's taken out for the exchange.
    if (!present(n) && (exchangeStage == ExchangeStage::None || cardSlot != n)) return tr("No card");
    if (n == compactFlashSlot) {
        if (frondFirmware::isGeofox(runningDevice)) return tr("PC Card");
        return tr("CompactFlash");
    }
    const auto dir = runningMachineDir();
    const auto slot = frondCards::readSlot(dir, n);
    frondCards::Card card;
    if (!slot.card.isEmpty() && frondCards::readCard(frondCards::entryDir(frondCards::libraryFor(sessionFolder()), slot.card), &card))
        return card.name;
    if (deviceProfileStorageSlot5(frondFirmware::profile(runningDevice)) == DeviceStorageSlot5::mmc) return tr("MMC");
    if (deviceTypeIsPsionThera5(int(runningDevice))) return tr("PC Card");
    const auto file = frondCards::cardFileIn(dir, n);
    return frondCards::kindName(file.isEmpty() ? (memoryStick() && !n ? QStringLiteral("ms") : QStringLiteral("sd")) : frondCards::kindOfFile(file));
}
CardsWindow* MainWindow::showCards() {
    if (!cardsWindow) {
        auto* w = new CardsWindow(sessionFolder(), this);
        w->setAttribute(Qt::WA_DeleteOnClose);
        w->runningMachine = [this] { return runningMachineDir(); };
        w->exchangeOpen = [this] { return exchangeStage != ExchangeStage::None || cardMove.stage != CardMove::None; };
        w->takeOutRunning = [this](const QString& id) {
            if (!client.available() || busy || cardMove.stage != CardMove::None || exchangeStage != ExchangeStage::None) return;
            for (int n = 0; n < frondCards::slotCount; ++n)
                if (present(n) && frondCards::readSlot(runningMachineDir(), n).card == id) {
                    cardSlot = n;
                    changeCard({});
                    return;
                }
        };
        w->changed = [this] { refreshSessions(); refresh(); };
        cardsWindow = w;
        // The rows were made before the window knew its running machine.
        w->refresh();
    }
    cardsWindow->show();
    cardsWindow->raise();
    cardsWindow->activateWindow();
    return cardsWindow;
}
// Import image… beside an empty slot: the image goes into Cards, then the picker opens with it chosen.
void MainWindow::importIntoSlot(int n) {
    if (!client.available() || busy || stopping || exchangeStage != ExchangeStage::None || cardMove.stage != CardMove::None) return;
    QString id;
    const auto error = importCardImage(this, sessionFolder(), runningDevice, &id, n);
    if (cardsWindow) cardsWindow->refresh();
    if (!error.isEmpty()) {
        if (error != "Cancelled.") failure(error);
        return;
    }
    pickCard(n, id);
}
void MainWindow::pickCard(int n, const QString& start) {
    if (cfModemBlocks(n)) return;
    if (!client.available() || busy || stopping || exchangeStage != ExchangeStage::None || cardMove.stage != CardMove::None) return;
    if (!n && deviceTypeIsPsionThera5(int(runningDevice))) {
        if (cardInserted || psionPcModemState == "modem" || netBookEthernetState == "ethernet" ||
            waveLanState == "inserted" || waveLanState == "connected") return;
        QMenu menu(this);
        const auto choose = menu.addAction(tr("Choose from Cards…"));
        const auto importImage = cardPresent ? nullptr : menu.addAction(tr("Import PC Card image…"));
        const auto chosen = menu.exec(cardPick->mapToGlobal(QPoint(0, cardPick->height())));
        if (importImage && chosen == importImage) {
            const auto file = QFileDialog::getOpenFileName(this, tr("Import PC Card image"), {}, tr("Disk images (*.img);;All files (*)"));
            if (file.isEmpty() || !client.available() || busy || stopping || cardPresent) return;
            send("sd-insert", file);
            return;
        }
        if (chosen != choose) return;
    }
    const auto dir = runningMachineDir();
    // A card kept where an older Frond left it can't be changed from here.
    if (present(n) && frondCards::cardFileIn(dir, n).isEmpty() && frondFirmware::runs68k(runningDevice)) return;
    const auto slot = frondCards::readSlot(dir, n);
    const auto current = present(n) ? slot.card : QString();
    CardPickerDialog dialog(sessionFolder(), dir, runningDevice, current, this, n, start);
    if (dialog.exec() != QDialog::Accepted) return;
    if (cardsWindow) cardsWindow->refresh();
    if (!client.available() || busy || stopping || exchangeStage != ExchangeStage::None || cardMove.stage != CardMove::None) return;
    const auto chosen = dialog.chosen();
    if (chosen == current && (present(n) || chosen.isEmpty())) return refresh();
    cardSlot = n;
    changeCard(chosen);
}
// A Psion lists its C: drive before the CompactFlash slot; other devices keep it last.
void MainWindow::placeInternalGroup(bool psion) {
    if (psion == psionDriveFirst) return;
    psionDriveFirst = psion;
    int at = psion ? storageLayout->indexOf(zaurusCfPanel) : storageLayout->count() - 1;
    for (QWidget* w : {static_cast<QWidget*>(internalHeading), static_cast<QWidget*>(internalButton),
                       static_cast<QWidget*>(psionBackupButton), static_cast<QWidget*>(psionRestoreButton),
                       static_cast<QWidget*>(palmBackupButton), static_cast<QWidget*>(palmRestoreButton)}) {
        storageLayout->removeWidget(w);
        if (!psion) --at;
        storageLayout->insertWidget(at++, w);
    }
}

bool MainWindow::confirmEject(bool zaurus) {
    QMessageBox box(QMessageBox::Question, tr("Eject the card?"),
                    zaurus ? tr("Unmount the card in Qtopia first.") : tr("Close any files open on the device first."),
                    QMessageBox::NoButton, this);
    auto* eject = box.addButton(tr("Eject"), QMessageBox::YesRole);
    auto* cancel = box.addButton(tr("Cancel"), QMessageBox::NoRole);
    box.setDefaultButton(cancel);
    box.exec();
    return box.clickedButton() == eject;
}
// Each step goes through the core so the card's writes reach its file before it moves: eject (with
// the usual confirmation), take out, then put the new card in.
void MainWindow::changeCard(const QString& in) {
    if (frondFirmware::isZaurus(runningDevice) && inserted(cardSlot))
        return failure(tr("Unmount the SD card in the Zaurus and eject it before changing cards."));
    cardMove = {CardMove::None, in};
    if (present(cardSlot) && inserted(cardSlot)) {
        if (!confirmEject(false)) {
            cardMove = {};
            return refresh();
        }
        if (!client.available() || busy) { cardMove = {}; return; }
        cardMove.stage = CardMove::Eject;
        if (!send(cardCommand("eject"))) cardMove = {};
        return;
    }
    if (present(cardSlot)) {
        cardMove.stage = CardMove::TakeOut;
        if (!send(cardCommand("take-out"))) cardMove = {};
        return;
    }
    if (!in.isEmpty()) putInCard(in);
    else cardMove = {};
}
void MainWindow::putInCard(const QString& in) {
    const auto library = frondCards::libraryFor(sessionFolder());
    QString error;
    frondCards::Card card;
    {
        frondCards::LibraryLock lock(library);
        error = !lock.ok ? frondCards::busyMessage() : frondCards::toMachine(library, in, runningMachineDir(), cardSlot);
        if (error.isEmpty() && !frondCards::readCard(frondCards::entryDir(library, in), &card)) error = tr("Couldn't find that card.");
    }
    if (!error.isEmpty()) {
        cardMove = {};
        refresh();
        return failure(error);
    }
    cardMove = {CardMove::PutIn, in};
    const auto argument = putInArgument(cardSlot, QString::fromLatin1(card.identity.leftJustified(32, '\0', true).toHex()), card.writeProtected);
    if (!send(cardCommand("put-in"), argument)) cardMoveFailed(cardCommand("put-in"), tr("Couldn't reach the device."));
    if (cardsWindow) cardsWindow->refresh();
}
// True when the result was a step of a card move and has been dealt with.
bool MainWindow::continueCardMove(const QString& command, const QString& message) {
    if (cardMove.stage == CardMove::Eject && command == cardCommand("eject")) {
        cardMove.stage = CardMove::TakeOut;
        if (!send(cardCommand("take-out"))) cardMove = {};
        return true;
    }
    if (cardMove.stage == CardMove::TakeOut && command == cardCommand("take-out")) {
        // The core settled the card in the folder's file: it goes to the drawer with the serial and
        // protection the core reports. A card that isn't in Cards yet gets its entry first.
        const auto dir = runningMachineDir();
        const auto library = frondCards::libraryFor(sessionFolder());
        const auto parts = message.split(' ');
        QString error;
        {
            frondCards::LibraryLock lock(library);
            if (!lock.ok) error = frondCards::busyMessage();
            else {
                auto slot = frondCards::readSlot(dir, cardSlot);
                frondCards::Card card;
                const auto file = frondCards::cardFileIn(dir, cardSlot);
                if (file.isEmpty()) error = tr("Couldn't find the card's file.");
                else if (slot.card.isEmpty() || !frondCards::readCard(frondCards::entryDir(library, slot.card), &card)) {
                    slot.present = true;
                    if (!frondCards::moveIn(library, dir, file, slot, {}, &card, false, cardSlot)) error = tr("Couldn't move the card into Cards.");
                }
                if (error.isEmpty()) {
                    // The core's serial, unless another card has it (then the card keeps the new one it got).
                    if (parts.size() == 2 && parts[0].size() == 64) {
                        const auto reported = QByteArray::fromHex(parts[0].toLatin1());
                        if (!frondCards::identityUsed(library, reported, card.id)) card.identity = reported;
                    }
                    // frond-68k only says taken-out; the entry keeps its protection.
                    if (parts.size() == 2) card.writeProtected = parts.value(1) == "protected";
                    const auto type = frondCards::fixedCardType(frondFirmware::profile(runningDevice), cardSlot);
                    if (card.kind == "sd" && !type.isEmpty()) card.type = type;
                    frondCards::writeCard(frondCards::entryDir(library, card.id), card);
                    error = frondCards::toDrawer(library, dir, card.id, cardSlot);
                }
            }
        }
        const auto in = cardMove.in;
        cardMove = {};
        if (!error.isEmpty()) {
            refresh();
            failure(error);
            return true;
        }
        if (cardsWindow) cardsWindow->refresh();
        if (!in.isEmpty()) putInCard(in);
        else {
            refresh();
            notify(tr("Card taken out."));
        }
        return true;
    }
    if (cardMove.stage == CardMove::PutIn && command == cardCommand("put-in")) {
        cardMove = {};
        if (cardsWindow) cardsWindow->refresh();
        return false;  // the usual follow-ups (protection for a stick) run
    }
    return false;
}
void MainWindow::cardMoveFailed(const QString& command, const QString& message) {
    // A card moved in that the core couldn't open goes back to the drawer.
    if (cardMove.stage == CardMove::PutIn && command == cardCommand("put-in")) {
        const auto library = frondCards::libraryFor(sessionFolder());
        frondCards::LibraryLock lock(library);
        if (lock.ok) frondCards::toDrawer(library, runningMachineDir(), cardMove.in, cardSlot);
    }
    cardMove = {};
    refresh();
    if (cardsWindow) cardsWindow->refresh();
    failure(message);
}
