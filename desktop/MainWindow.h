#pragma once
#include "MachineControl.h"
#include <QFutureWatcher>
#include <QJsonObject>
#include "HostBattery.h"
#include <QMainWindow>
#include <QSet>
#include <QSettings>
#include <QLockFile>
#include <QPointer>
#include <QProgressDialog>
#include "DesktopClient.h"
#include "GdbRelay.h"
#include "DanaViewController.h"
#include "SdExchange.h"
#include "FirmwareInput.h"
#include "SessionStore.h"
#include "SizeBox.h"
#include "ControlsEditor.h"
#include "LinkClient.h"
#include "RunningBar.h"
#include "RunningPanels.h"
#include "PalmView.h"
#include "PrinterPanel.h"
#include "PrintJob.h"
#include <QTemporaryDir>
#include <QMap>
class ConnectionsWindow;
class CardsWindow;
class SyncWindow;
class CardFilesWindow;
class ZaurusPcLinkDialog;
class QGroupBox;
class QFileSystemWatcher;
class QDialog;
class QMessageBox;
class SettingsDialog;
class QHBoxLayout;
class QGridLayout;
class QTimer;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QMimeData;
class QDragEnterEvent;
class QDropEvent;

class QLineEdit;
class QComboBox;
class QPushButton;
class QCheckBox;
class QPlainTextEdit;
class QLabel;
class QSpinBox;
class QSlider;
class DanaViewControls;
class MainWindow : public QMainWindow {
    Q_OBJECT
 public:
    // 'core68k' runs the DragonBall devices; empty finds it beside 'core' (frond-68k, frond-68k-core).
    explicit MainWindow(const QString& core, const QString& core68k = {});
    // frond-68k for DragonBall devices, else the ARM core.
    QString coreFor(frondFirmware::Device device) const;
    // Starts (or with launch false, imports) a session file; the command line and resume use it.
    void openSession(const QString& path, bool launch = false);
    // Copies a session file into the managed folder. Returns an error message, or empty.
    QString importSession(const QString& path);
    // Installs the files on the running device one after the other, in order. A failure doesn't
    // stop the rest; the failures are listed together at the end.
    void installFiles(const QStringList& paths);
    // Puts the Storage page's C: drive group before or after the CompactFlash slot.
    void placeInternalGroup(bool psion);
    // Writes the bundled FrondBench.prc to path.
    bool saveFrondBench(const QString& path);
 protected:
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    bool event(QEvent* event) override;
 private:
    void start();
    void startSession(const frondSessions::Info& info);
    void launch(const QString& sessionPath, QStringList arguments, frondFirmware::Device device);
    void addDevice();
    bool ensureFirmware(frondFirmware::Device device);
    void importSessionDialog();
    void machineBackup(bool restore);
    // Settings export and import: the app's and each machine's, in the file SettingsFile.h describes.
    void exportSettings();
    void importSettingsDialog();
    void exportMachineSettings(const QString& path);
    void importMachineSettings(const QString& path);
    QJsonObject appSettingsObject() const;
    void applyAppSettings(const QJsonObject& object);
    QList<ControlsSource> controlsSources(const QString& excludePath, frondFirmware::Device device);
    void showFirmware(frondFirmware::Device device = frondFirmware::Device::automatic);
    void refreshSessions(const QString& select = {});
    void updateRowColours();
    void renameSession(const QString& path);
    void duplicateSession(const QString& path);
    void editSession(const QString& path);
    void changeNokiaMmc(const QString& path, bool remove);
    frondSessions::Preferences defaultPreferences(frondFirmware::Device device) const;
    // `source` is the saved session to go by when the machine has no settings yet and its own file isn't there either.
    QString loadPreferences(const QString& path, frondFirmware::Device device, frondSessions::Preferences* prefs,
                            const QString& source = {});
    void exportSession(const QString& path);
    void deleteSession(const QString& path);
    QMenu* rowMenu(const QString& path, QWidget* parent);
    QString sessionFolder() const;
    QString firmwareRoot() const;
    frondSessions::Info infoFor(const QString& path) const;
    void save(bool saveAs = false);
    bool confirmReplace(const QString& dest);
    void stop(bool closeApp);
    void askStop(const QString& message);
    void refresh();
    bool memoryStick() const;
    bool storageSupported() const;
    // The core command for a card operation in slot `n`, or in cardSlot.
    QString cardCommand(const char* operation, int n) const;
    const char* cfNetworkCommand() const;
    QString cardCommand(const char* operation) const { return cardCommand(operation, cardSlot); }
    void beginExchange(int n = 0);
    void exchangeResult(bool ok, const QString& message);
    void endExchange();
    QString sessionFile() const;
    bool sendControl(frondControl::Action action, bool on = false, const QString& value = {});
    bool send(const QString& command, const QString& argument = {});
    bool installNext();
    bool canQueueZaurus(int slot) const;
    std::shared_ptr<struct ApplicationFile> stagedApp;
    void stageApplication(const QString& path);
    struct ListedApplication { QString token; QStringList databases; };
    QMap<QString, ListedApplication> applicationListing;
    void removeListedApplication();
    bool sendInstall(const QString& path);
    bool installResult(bool ok, const QString& code, const QString& message);
    QString serialArgument() const;
    void showSerial(const QString& state);
    void loadSerialSettings();
    QString bluetoothArgument() const;
    void showBluetooth(const QString& state);
    void loadBluetoothSettings();
    // off, radio (This Frond), socket:/abs, or link:<id>. This Frond and connections go through
    // the hub, which listens for the core on a socket per window.
    QString bluetoothChoice() const;
    bool bluetoothViaHub() const;
    void attachBluetooth();
    void applyBluetoothLink();
    QString phoneRadioName() const;
    void showBluetoothLink(const QJsonObject& status);
    QString irdaArgument() const;
    void showIrda(const QString& state);
    void loadIrdaSettings();
    QString usbArgument() const;
    void showUsb(const QString& state);
    void loadUsbSettings();
    // The Dana's USB printer. A received job is saved out of the core into printerHeld, so the
    // choices work on the bytes in hand; more printing adds to them.
    enum class PrinterStage { None, Collect, Discard, Attach, Chain };
    void printerPoll();
    void usbPortReply(bool switched, const QString& message);
    bool usbPortResync{false};
    // The start-up USB port choice and the state read after it are in flight.
    bool usbPortStart{false};
    // The Dana Wireless's radio choice goes to the core once at start (moduleStartSent), ahead of the USB port.
    bool moduleStartSent{false}, moduleStartPending{false};
    // One source of print jobs: the USB printer (command printer) or the infrared printer (irprinter).
    struct PrintSource {
        QString command;
        PrinterPanel* panel{nullptr};
        QByteArray held;
        frondPrint::Status status;
        PrinterStage stage{PrinterStage::None};
        std::unique_ptr<QTemporaryDir> dir;
        frondPrint::Ledger ledger;
    };
    bool printerResult(PrintSource& src, bool ok, const QString& message);
    void printerCollect(PrintSource& src);
    void printerShow(PrintSource& src);
    bool printerJobCurrent(const PrintSource& src, int64_t snapshot);
    void printerFinished(PrintSource& src, int64_t snapshot, frondPrint::Outcome outcome, const QString& message);
    void printerClearHeld(PrintSource& src, frondPrint::Outcome outcome = frondPrint::Outcome::Discarded);
    void printerSavePdf(PrintSource& src);
    void printerPrint(PrintSource& src);
    void printerSaveRaw(PrintSource& src);
    frond::PrintText printerText(const PrintSource& src) const;
    // Asks before the infrared printer's unsaved output is thrown away by another choice.
    bool leavePrinterOk();
    bool leaveSerialPrinterOk();
    // Which wanted source printerPoll asks next.
    unsigned pollTurn{0};
    // Peripheral choices are per machine, in its settings file; machines from before take the
    // old global choices once.
    void migratePeripherals(frondSessions::Preferences* prefs);
    void savePeripherals();
    QString irdaChoice() const;  // off, pty, tcp:PORT, link:local or link:<id>
    void refreshIrdaChoices();
    void attachInfrared();
    void showIrdaLink(const QJsonObject& status);
    QString cardChange(const char* name, bool insert) const;
    void changeUsbHost(const QString& choice, const QString& image = {});
    QString serialChoice() const;  // off, pty, tcp:PORT, link:local or link:<id>
    void attachSerial();
    void showSerialLink(const QJsonObject& status);
    void showConnections();
    QString messagingRoot() const;
    void showMessages(const QString& selected = {}, bool showFaxes = false);
    void failure(const QString& message, const QString& details = {});
    // A status message: beside the name in the bar while a machine runs, else in the status bar.
    int panelWidthNow() const;
    void notify(const QString& text, int ms = 5000);
    void barChosen(runningRules::Id id);
    void barPressed(RunningBar::Button button);
    void sendVoiceKey();
    void runShortcut(runningRules::Shortcut what);
    void togglePanel(int page);
    void panelChanged(int page);
    void fitWindow();
    // The core's reply to window-id: embeds the Palm, or keeps its own window.
    void embedReply(bool ok, const QString& message);
    void afterEmbedding();
    void afterDevice();
    void afterIrSync();
    void afterCradle();
    void showCradle(const QString& state);
    void pollGamepad();
    QCheckBox* maemoSwitchFor(const QString& command) const;
    void pollMaemoSwitches();
    void gamepadReply(const QString& message);
    void setBarShown(bool shown);
    // Full screen: the Palm fills the screen, the bar and an open panel float over it.
    void toggleFullScreen();
    void enterFullScreen();
    void leaveFullScreen();
    void showOverlayBar(bool on);
    void placeOverlays();
    bool barFloats() const;
    bool edgeReveals() const;
    void setBarFloating(bool on);
    void setPanelOpen(bool open);
    void liveDisplay(const QString& what);
    void updateMips();
    void pollMips();
    void batteryChanged();
    void batteryTick();
    void applyBattery();
    void readHostBattery();
    void showBattery();
    QString batterySpec() const;
    void listApps();
    void retryApps();
    void databasesReply(bool ok, const QString& code, const QString& message);
    void deleteApplication(const QString& name);
    void deleteLookup(bool ok, const QString& message, const std::vector<runningRules::Database>& all);
    void deleteNext();
    void deleteReply(bool ok, const QString& code, const QString& message);
    // Internal on the Storage panel: Files… on the running machine's RAM databases, each change one
    // queued run of install, export-db or delete-db.
    void openInternal();
    void listInternal();
    void startInternal(const QString& kind, const QList<QPair<QString, QString>>& commands, const QString& folder = {},
                       const QStringList& labels = {});
    // A Psion's C: drive in the Files window, over the core's psion-* commands.
    void openPsionFiles();
    void psionFilesReply(bool ok, const QString& message);
    // Backs C: up to, or restores it from, a folder the user picks.
    void psionBackup(bool restore);
    // A Sony Ericsson phone's backups, kept in its sync profile.
    void phoneBackup(bool restore);
    void phoneBackupsListed(const QString& message);
    void askJobQuestion(const QString& question);
    // Asks for the machine's sync profile when it has none. False when there still is none.
    bool syncAssigned();
    void newtonDock(const QString& action);
    void internalNext();
    void internalReply(bool ok, const QString& message, bool cancelled = false);
    void internalDone();
    void exportDatabase(const QString& name);
    void otherDatabase();
    QStringList installPaths(const QMimeData* data) const;
    bool installDropAllowed() const;
    // Runs `lines` as an input replay, for Screenshot and Power.
    bool replay(const QString& lines, const QString& kind);
    void screenshot();
    void showDevice(const QString& id);
    QString deviceLabel() const;
    frondFirmware::Device currentDevice() const;
    // The window scale in quarter steps of the Size choice in prefs; resolvedScale is what the running window uses.
    int sizeQuartersFor(const frondSessions::Preferences& prefs, frondFirmware::Device device) const;
    void followLayout(int oldQuarters, const frondSessions::Preferences& before);
    void resizeToLayout();
    int resolvedScale{4};
    QString outputFile(const QString& title, const QString& filter, const QString& defaultName);
    DesktopClient client;
    DanaViewController danaView{client, this};
    DanaViewControls* danaControls;
    LinkClient link;
    QPointer<ConnectionsWindow> connectionsWindow;
    QPushButton* messagesButton = nullptr;
    QString runningMessagingId;
    RunningBar* runningBar{nullptr};
    PanelHost* panels{nullptr};
    AppsPanel* appsPanel{nullptr};
    QWidget* newtonApps{nullptr};
    QWidget* newtonStorage{nullptr};
    QPushButton* newtonCards[2]{};
    QStringList newtonCardStates[2];
    QPushButton* newtonRadio{};
    QPushButton* newtonTelephone{};
    QPushButton* newtonTvRemote{};
    void showNewtonCards(const QString& states);
    void newtonCardMenu(QMenu* menu, unsigned slot);
    QString newtonCardName(newtonCard::Media media) const;
    QWidget *magicCapApps{}, *magicCapStorage{};
    QLabel* magicCapNote{};
    bool magicCapPackage{false}, magicCapPackageAsked{false};
    QListWidget *magicCapInstalled{}, *magicCapCardApps{};
    QWidget* drivers{nullptr};  // hidden home of the controls the bar and the menu use
    QWidget* runArea{nullptr};  // the handle strip, the Palm and the panels
    PalmHolder* palmHolder{nullptr};
    BarHandle* barHandle{nullptr};
    QHBoxLayout* bodyLayout{nullptr};  // the Palm and, outside full screen, the panel
    QTimer* overlayTimer{nullptr};     // hides the bar 3 s after the pointer leaves it
    QTimer* edgeTimer{nullptr};        // watches for the pointer at the top edge while the bar is hidden
    bool fullScreenOn{false}, overlayBarShown{false};
    // Top bar Auto-hide with the Palm embedded in a window: the bar floats over it (setBarFloating).
    bool barFloating{false};
    // Touch controls: a game controller is plugged in (the core's controller event), and the device's
    // on-screen buttons, keyboards and jog panels are hidden by the Touch controls choice now.
    // buttonsHiddenSent is what the core has, so a buttons= the busy core missed goes later.
    bool controllerConnected{false}, touchHiddenNow{false}, buttonsHiddenSent{false};
    bool buttonsHidden() const { return runningPreferences.screenOnly || touchHiddenNow; }
    QString appTouchControls() const;
    // Works out whether the touch controls are hidden and tells the core when that changes.
    void applyTouchControls();
    void sendButtons();
    bool fullScreenWasMaximized{false};
    QSize fullScreenReturnSize;  // the window's size to go back to, without a panel
    bool embedWanted{false}, embedTried{false}, embedded{false};
    bool showPending{false};  // window-show sent after the embedding failed
    bool fitOffPending{false};  // `display fit=none` sent after the embedding failed
    bool panelWasOpen{false};
    int baseWidth{0};  // the window's width with no panel open, while the Palm is embedded
    bool contrastPending{false};
    QCheckBox *smoothToggle{nullptr}, *mipsToggle{nullptr}, *keyboardShow{nullptr}, *screenOnlyToggle{nullptr};
    // Saved to the machine and used at the next start: Revo Plus model, Rumble or Vibrate, Low-latency audio.
    QLabel* psionModelLabel{nullptr};
    QComboBox* psionModelBox{nullptr};
    QCheckBox *rumbleToggle{nullptr}, *fastAudioToggle{nullptr};
    SizeBox* sizeSlider{nullptr};
    QComboBox *jogBox{nullptr}, *jogLandscapeBox{nullptr}, *speedBox{nullptr}, *engineBox{nullptr};
    QLabel *sizeLabel{nullptr}, *jogLabel{nullptr}, *jogLandscapeLabel{nullptr}, *speedLabel{nullptr}, *engineLabel{nullptr}, *engineNote{nullptr};
    QByteArray listGeometry;    // the list window's geometry while a machine runs
    std::vector<runningRules::Database> knownDatabases;
    bool appsStale{false};      // the Applications list needs a fresh db-list
    int appsRetries{};          // tries left to list again after a delete
    quint64 deleteGeneration{};
    struct DeleteApp {
        bool active{false}, lookup{false}, first{false};
        QString name, current;
        QStringList queue, failed;
        int retries{};
    } deleteApp;
    QPointer<CardFilesWindow> internalFiles;
    QLabel* internalHeading{nullptr};
    QPushButton* internalButton{nullptr};
    bool internalListWanted{false};
    QString psionListPath{QStringLiteral("/")};  // the C: folder the Files window wants listed
    QPushButton *psionBackupButton{nullptr}, *psionRestoreButton{nullptr};
    class QBoxLayout* storageLayout{nullptr};
    bool psionDriveFirst{false};
    bool keyboardDriverCheck{false};  // the next db-list answer says whether the keyboard driver is in the Palm
    struct InternalJob {
        bool active{false};
        QString kind, folder;  // "install", "export" or "delete" (Psion: "add", "get", "mkdir", "rename"); where an export goes
        QList<QPair<QString, QString>> queue;
        QStringList labels;    // each command's file name for messages, when given
        QString current;
        QStringList failed, zips;
        int done{0};
        bool restoreNeedsReset{false};
        std::shared_ptr<QTemporaryDir> temp;
    } internalJob;
    // Back up… and Restore… on a Palm: waiting for the database list, then what the job needs afterwards.
    struct PalmBackup {
        bool active{false}, restore{false};
        QString folder, target;
        std::vector<runningRules::Database> all, done;  // the machine's databases, and those exported so far
        QStringList skipped;
    } palmBackup;
    QPushButton *palmBackupButton{nullptr}, *palmRestoreButton{nullptr};
    void palmBackupStart(bool restore);
    void palmBackupListed(bool ok, const QString& message, const std::vector<runningRules::Database>& all);
    QPushButton *saveButton{nullptr}, *saveCopyButton{nullptr}, *logButton{nullptr}, *resetButton{nullptr}, *hardResetButton{nullptr};
    QMenu* helpMenu{nullptr};
    bool machineMenuShown{false};
    std::unique_ptr<QTemporaryDir> replayFiles;  // the replay file the core is reading
    QString replayKind, replayShot;              // "screenshot" or "power", and the screenshot's file name
    bool replayMicrophone{false};                // the microphone was on, and the replay turned it off
    QFileSystemWatcher* storeWatcher{nullptr};
    QString irdaSocket;   // the core's IR socket while Infrared uses a connection
    QString irdaLinkText; // the hub's status for it
    QString serialLinkText; // the same for Serial
    QString bluetoothLinkText; // and for Bluetooth through the hub
    QJsonObject bluetoothAttach;  // the bt-attach sent, so an unchanged one isn't sent again
    bool bluetoothImageMissing{false};
    bool bluetoothListening{false};  // the hub listens on this window's socket
    QString bluetoothCore{"off"};  // what the core's Bluetooth is set to now
    QString bluetoothCoreChoice{"off"};  // the choice that gave it
    QString bluetoothSent;  // the bluetooth-mode argument waiting for its reply
    QString bluetoothGpsReplay;  // attached for this run
    int bluetoothGpsRun{0};      // each picked replay gets its own socket, so the core connects again
    bool irdaQueued = false;  // an infrared choice waiting for the core to finish a request
    bool serialQueued = false;  // the same for a serial choice
    QSettings settings;
    GdbRelay gdbRelay;
    QString core, core68k, sessionPath, savingPath, pendingCopy, copyStaging;
    bool hardResetAfterSave{false};
    std::unique_ptr<QLockFile> sessionLock, copyLock, firmwareLaunchLock;
    QComboBox *network, *serial, *usb, *irda;
    QSpinBox* serialPort;
    QSpinBox* usbPort;
    QSpinBox* irdaPort;
    QLineEdit* irdaUnix;
    QLabel* irdaState;
    QLabel* serialState;
    QLabel* usbState;
    QWidget* ipaqUsbHostPanel;
    QComboBox* ipaqUsbHost;
    QPushButton *ipaqUsbHostImage, *ipaqUsbHostSave;
    QString ipaqUsbHostState;
    PrinterPanel* printerPanel;
    QTimer* appsRetryTimer{nullptr};   // lists again in 2 s while the Applications panel shows
    QTimer* printerTimer;
    QTimer* mipsTimer;
    // Battery: live in the Display panel; the host's battery is read about once a minute.
    QComboBox* batteryBox{nullptr};
    QSlider* batteryLevel{nullptr};
    QLabel *batteryLabel{nullptr}, *batteryLevelLabel{nullptr};
    QCheckBox* batteryCharging{nullptr};
    QTimer* batteryTimer{nullptr};
    QString batterySent;  // the last text the core was given
    QFutureWatcher<frondBattery::HostState>* hostWatcher{nullptr};
    frondBattery::HostState hostBattery;
    bool batteryRetry{false};
    bool voiceWanted{false}, voiceSent{false};  // the Record button, and what the core was last told
    bool batteryKnown{false}, batterySupported{false}, batteryChargingSupported{true};
    QString speedText;
    void updateBarMachine();
    PrintSource usbPrint, irPrint, pcPrint, serialPrint;
    QLineEdit* bluetoothSocket;
    QComboBox* bluetooth;
    QLabel* bluetoothState;
    QListWidget* sessionList;
    QWidget* emptyBox;
    QLabel* emptyNote;
    QPushButton* addButton;
    SettingsDialog* settingsDialog;
    QTimer* autosaveTimer;
    bool autosaving{false};
    QPushButton *startButton, *stopButton, *forceButton;
    QCheckBox* keyboard;
    frondSessions::Preferences runningPreferences;
    QPlainTextEdit* log;
    QList<QWidget*> runningButtons;
    QAction* importAction;
    QAction* backupAction;
    QAction* restoreAction;
    // Installs the bundled FrondBench.prc through the same path as a chosen file.
    void installFrondBench();
    QAction* installBenchAction = nullptr;
    QAction* saveBenchAction = nullptr;
    std::unique_ptr<QTemporaryDir> benchDir;  // holds the PRC the core installs from
    QPushButton *cardPick, *sdImport, *sd2Import, *sdEject, *sdReinsert, *sdExport, *sdExchange, *sdRetry, *sdUnlink, *linkedInsert;
    QLabel* linkedState;
    // The second SD slot (the Zodiac's): the same row as the first.
    QPushButton *card2Pick, *sd2Eject, *sd2Reinsert, *sd2Export, *sd2Exchange, *sd2Retry, *sd2Unlink, *linked2Insert;
    QLabel *linked2State, *sd2Status, *storage2Heading;
    QCheckBox *microphoneToggle, *soundToggle, *headphonesToggle, *holdToggle, *cardReadOnly, *card2ReadOnly;
    QLabel *serialLabel, *networkLabel, *keyboardLabel, *usbLabel, *bluetoothLabel, *irdaLabel, *contrastLabel;
    QSlider* contrast;
    QPushButton *hotSyncButton;
    QGroupBox* phoneGroup{};
    QCheckBox *phonePower{}, *phoneSim{};
    QSlider* phoneSignal{};
    QLabel* phoneSignalValue{};
    std::optional<bool> phonePowered, phoneSimIn, phonePowerTarget;
    int phoneStrength{};
    unsigned phoneOperation{};
    void pollPhone();
    void phoneReply(const QString& message);
    void changePhonePower(bool on);
    QGroupBox* controllerGroup{};
    QPushButton* psionCaseButton{nullptr};
    QString psionCase;
    QPushButton* treoLidButton{nullptr};
    QPushButton* ritaFlipButton{nullptr};
    QString ritaFlip;
    QPushButton* swivelButton{nullptr};
    bool emateDiagnostics{false};
    QString treoLid;  // open or closed; empty until the core answers
    void showRitaFlip(const QString& state);
    void showTreoLid(const QString& state);
    // The core's command that opens and closes this device.
    QString lidCommand() const;
    bool foldedShut() const;
    void showPsionCase(const QString& state);
    QLabel* zaurusLidLabel{nullptr};
    QComboBox* zaurusLid{nullptr};
    QLabel *locationLabel{}, *locationState{};
    QComboBox* location{};
    void addLocation(QWidget* root, QGridLayout* grid);
    void showLocation(const QString& state);
    QString locationSource, locationPosition;  // the source is empty until the core answers
    QCheckBox* zaurusBatteryDoor{nullptr};
    QPushButton *maemoTemperature{}, *maemoLight{}, *maemoAcceleration{}, *maemoProximity{};
    QCheckBox *maemoCameraOpen{}, *maemoCameraTurn{}, *maemoKeyboardLock{};
    QPushButton *maemoFm{}, *maemoGps{}, *maemoGpsHost{}, *maemoGpsOff{}, *maemoFmOff{};
    QLabel *maemoLiveFm{}, *maemoUsbHighSpeed{}, *maemoGpsInternal{}, *maemoGpsHeading{};
    QLabel *n900Cellular{}, *n900DspVideo{}, *n900TvOut{};
    QCheckBox* h4350BatteryDoor{};
    QString h4350BatteryDoorState;
    QCheckBox* zaurusRemoteToggle{};
    QWidget* zaurusRemoteKeys{};
    QTimer* zaurusRemoteRelease{};
    QString zaurusRemoteState, zaurusRemoteKey, zaurusUpdateState, zaurusResetCount;
    QWidget *siboKeys{}, *siboStorage{}, *siboFax{};
    QPushButton *siboDoor{}, *siboSlotA{}, *siboSlotB{};
    QStringList siboSsd;
    bool siboFactorySpell{false};
    QCheckBox* waveLanCard{};
    QString waveLanState;
    QCheckBox* netPadGsmCard{};
    QString netPadGsmState;
    QCheckBox* cfModem{};
    QString cfModemState;
    bool cfModemStartup{};
    bool cfModemBlocks(int slot) const;
    QCheckBox *psionPcModem{}, *netBookEthernet{};
    QString psionPcModemState, netBookEthernetState;
    QPushButton* netPadPower{};
    QGroupBox* keysGroup{};
    QLabel* danaPending{};
    QWidget* netPadConnections{};
    QWidget *hpPanelKeys{}, *hpCfSocketRow{}, *hpPcCardRow{};
    QCheckBox *hpCfAdapter{}, *hpPcModem{}, *hpPcEthernet{};
    QString hpCfSocketState, hpPcCardState;
    QWidget* zaurusCfPanel{};
    QWidget* tosaJacketPanel{};
    QCheckBox* tosaJacketToggle{};
    QPushButton *tosaJacketImport{}, *tosaJacketEject{}, *tosaJacketReinsert{}, *tosaJacketExport{};
    QString tosaJacketState, tosaJacketCfState;
    QWidget* springboardPanel{};
    QLabel* cfHeading{};
    QPushButton* geofoxModem{};
    QString geofoxModemState;
    QLabel* zaurusCfState{};
    QPushButton *cfCreate{}, *zaurusCfAttach{}, *zaurusCfReinsert{}, *zaurusCfEject{}, *zaurusCfFiles{}, *zaurusCfExport{}, *zaurusCfRetry{};
    QCheckBox* zaurusCfProtect{};
    QPushButton *zaurusEthernet{}, *zaurusWifi{}, *zaurusCfNetworkEject{}, *zaurusCfReconnect{};
    QPushButton *casioLan{}, *casioCamera{}, *casioModem{};
    QString casioCameraState, casioModemState;
    QString zaurusCfNetwork, zaurusCfNetworkStatus;
    QWidget* zaurusUsbDrivePanel{};
    ZaurusPcLinkDialog* zaurusPcLink{};
    QLabel* zaurusUsbDriveState{};
    QPushButton *zaurusUsbDriveInsert{}, *zaurusUsbDriveEject{}, *zaurusUsbDriveRetry{};
    bool zaurusUsbCableAttached{false};
    bool zaurusUsbDriveKnown{false}, zaurusUsbDriveAttached{false}, zaurusUsbDriveStartup{false};
    QWidget* zaurusSdFamilyRow{};
    QComboBox* zaurusSdFamily{};
    QString zaurusSdFamilyState;
    bool zaurusCfKnown{false}, zaurusCfPresent{false}, zaurusCfInserted{false}, zaurusCfProtectKnown{false};
    QString zaurusInstallSlot;
    static constexpr int compactFlashSlot = 2;
    void showZaurusHardware(const QString& state);
    QCheckBox* cradleToggle;
    QString cradleSetting;
    bool outOfCradle() const;
    bool cradleStartupPending{false};
    // frond-68k's irda-sync-support answer: whether the running ROM takes IR HotSync, asked at each
    // start. Sessions whose ROM said no, so Edit settings doesn't offer it either.
    bool irSyncWorks{true}, irSyncStartupPending{false};
    QSet<QString> irSyncRefused;
    bool protectionKnown{false}, protection2Known{false}, protectionStartPending{false}, protection2StartPending{false};
    QLabel* holdLabel;
    bool holdKnown{false}, holdOn{false};
    // The CLIÉ game controller as the core last said: empty unknown, attached, detached or busy.
    QString gamepadState;
    QLabel *sdStatus, *storageHeading;
    QPushButton* palmWifiCard;
    bool palmWifiInserted{false};
    // A Dana or VZ Palm's portable folder: the session with copies of its cards.
    QPushButton* portableExport;
    // Files… on the running machine's SD card: eject, save, take the card out into the machine
    // folder's sd.frondsd, edit it there in place, then put it back in (ejected again if it was out).
    enum class ExchangeStage { None, Eject, Save, TakeOut, Open, PutIn, EjectAgain };
    ExchangeStage exchangeStage{ExchangeStage::None};
    QString exchangeIdentity;           // what the take-out reported, for the put-in
    bool exchangeProtected{false}, exchangeWasInserted{false};
    QPointer<CardFilesWindow> exchangeDialog;
    void openExchangeCard();
    void exchangeClosed();
    QStringList installQueue, installFailed;  // files waiting, and "name: reason" for those that failed
    int installTotal{0}, installHint{0};
    QString installCurrent;
    QProgressDialog* nokiaLinkProgress{nullptr};
    QTimer* nokiaLinkPoll{nullptr};
    bool nokiaLinkCancelling{false};
    QString nokiaLinkJob;
    QProgressDialog* cardProgress{nullptr};  // shown while an SD create, import or export runs
    QPointer<QMessageBox> failureBox;  // the error showing now; later errors are added to it
    bool cardPresent{false}, cardInserted{false}, sdKnown{false};
    bool card2Present{false}, card2Inserted{false}, sd2Known{false};
    bool present(int n) const { return n == compactFlashSlot ? zaurusCfPresent : n ? card2Present : cardPresent; }
    bool inserted(int n) const { return n == compactFlashSlot ? zaurusCfInserted : n ? card2Inserted : cardInserted; }
    // The slot a card move, Files… or the picker works on; changed only while none is under way.
    int cardSlot{0};
    // Start: slot 2's card goes in once the core is up, if the core left it out; on a 68k device
    // slot 1's too (firstStartPending), as frond-68k takes its cards by path after start.
    bool secondStartPending{false}, firstStartPending{false};
    // The core's put-in for slot n: put-in with the serial, or on a 68k device an attach of the
    // slot's card file by path with its key.
    QString putInArgument(int n, const QString& identity, bool protect, bool inserted = true) const;
    // Add device: the cards picked per slot, put in once the new machine runs; empty when none.
    QStringList startCards;
    bool putInStartCard();
    bool secondSlot() const;
    bool msExportPending{false};
    // The running device selects the available peripheral controls.
    frondFirmware::Device runningDevice{frondFirmware::Device::tx};
    bool microphoneArmed{false};
    QLabel* microphoneState;
    QLabel* audioNote{nullptr};
    QComboBox* cameraBox; QLabel *cameraLabel, *cameraState;
    bool cameraRead{false};  // camera-state is to be asked once the running commands are done
    bool springboardCameraFitted{false};
    QString cameraWebcam;  // the webcam last chosen
    void fillCamera();
    void showCamera(const QString& state);
    void chooseCamera(int index);
    QStringList networkModes;
    bool networkApplied{false}, networkStartPending{false}, networkStartReply{false};
    void fillNetworkModes(const QStringList& modes);
    QString networkTip, keyboardTip, serialTip, usbTip, irdaTip;
    QWidget* home;
    bool startupHandled{false}, busy{false}, stopping{false}, closeAfterStop{false}, allowClose{false};
    // False when the running firmware ignores the Power button (the de-NVFS E2).
    bool powerSupported{true}, rumbleCue{false};
    // Cards: the final save before quit succeeded, so a linked card can go back to the drawer.
    bool finalSaved{false};
    // A linked card held by another machine while this one runs with an empty slot.
    std::unique_ptr<frondCards::FreeWatcher> linkedWatcher, linked2Watcher;
    QString linkedHolder, linkedWatcherId, linked2WatcherId;
    // A card change on the running machine: eject, take out to the drawer, put the next one in.
    struct CardMove {
        enum Stage { None, Eject, TakeOut, PutIn } stage{None};
        QString in;  // the card going in, empty for none
    } cardMove;
    QPointer<CardsWindow> cardsWindow;
    QPointer<SyncWindow> syncWindow;
    QString syncMachineId, syncMachineError;
    bool syncRunning{false};
    QPushButton* syncSettingsButton{nullptr};
    void showSyncManager();
    QString modemSyncArgument();
    // The running machine's controller map, saved and sent to the core on each change.
    void showControls();
    // A map the core hasn't taken yet, sent once its request slot is free; empty for none.
    QString controllerMapUnsent;
    // Whether Frond is the active app ("on" or "off") when the core hasn't been told yet; empty for
    // nothing to send. Controllers only drive the Palm while it's "on" or the Palm window has focus.
    QString appActiveUnsent;
    void sendAppActive();
    void askMagicCapPackage();
    bool editSyncSettings(const QString& session, QWidget* parent);
    void clearNokiaLinkJob();
    void startSync();
    void showSyncStatus(const QString& state);
    // The core's ActiveSync partnership question: shown while the sync waits at it, answered
    // through the background slot once it's free.
    QPointer<QDialog> matchDialog;
    void askMatch(const QString& question);
    QPointer<QMessageBox> partnershipBox;
    QString partnershipUnsent;
    bool partnershipAnswered{false};  // until the core leaves the question
    void askPartnership(bool open);
    void sendPartnershipAnswer();
    QString runningMachineDir() const;
    QString runningCardName(int n = 0) const;
    void pickCard(int n = 0, const QString& start = {});
    void importIntoSlot(int n);
    void changeCard(const QString& in);
    bool confirmEject(bool zaurus);
    void putInCard(const QString& in);
    bool continueCardMove(const QString& command, const QString& message);
    void cardMoveFailed(const QString& command, const QString& message);
 public:
    // File > Cards: one window, raised if open.
    CardsWindow* showCards();
    // Save a Copy to `path` once its file dialog has picked it.
    void saveCopyTo(const QString& path);
    // Tests: called on the export's worker before it copies anything.
    std::function<void()> exportHook;
    // Whether the running machine's linked card is in the drawer now (C5 shows "Insert").
    bool linkedCardFree() const { return linkedWatcher && linkedWatcher->lastState(); }
};
