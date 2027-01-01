#pragma once
#include <functional>
#include <QDialog>
#include <QSettings>
#include <QTemporaryDir>
#include "FirmwareInput.h"
#include "SessionStore.h"
#include "SizeBox.h"
#include "ControlsEditor.h"
#include <QWidget>
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSlider;
class QSpinBox;
class QGroupBox;
class QScrollArea;
class DanaViewControls;

// The device's size in the window's pixels at 1x: its layout with the keyboard, jog controls and screen-only choices,
// for the netPad its case orientation, and for a machine that folds shut its closed view.
QSize deviceWindowSize(frondFirmware::Device device, bool keyboard, frondSessions::JogControls jog, bool screenOnly = false,
                       bool portrait = false, bool closed = false);
// The window scale in quarter steps for a Size choice (Fit and Whole steps look at the screen).
int sizeChoiceQuarters(int size, frondFirmware::Device device, bool keyboard, frondSessions::JogControls jog, bool screenOnly = false,
                       bool portrait = false, bool closed = false);
// Window scale in quarters that fits the screen, from the layout the core draws for the device.
int fittingScaleQuarters(frondFirmware::Device device, bool keyboard, frondSessions::JogControls jog, bool screenOnly = false,
                         bool portrait = false);

// Fills a speed combo with the choices for the device family (data is the core's name), keeping name selected.
void fillSpeedBox(QComboBox* box, bool m68k, const QString& name);
void fillJogPlacementBox(QComboBox* box, frondFirmware::Device device);
QString clieSerialSyncTip(frondFirmware::Device device);
// A greyed row's title with its reason after it, shown dim beside the row.
QString greyedTitle(const QString& title, const QString& reason);
QLabel* cliePendingRow(QWidget* parent, const char* name);
void updateCliePendingRows(QWidget* parent, frondFirmware::Device device);

// The core that lists the MIDI output ports for the Zodiac's Music output (its --music-midi-ports).
void setMidiPortsCore(const QString& core);
// Asks the core for the MIDI output port names in the background; done gets them on context's thread, empty when
// it has none or can't run (5 s at most). Nothing comes if context goes first.
void listMidiOutputPorts(QObject* context, std::function<void(const QStringList&)> done);
// A port's name without the numbers that change with plug order (as the core's zodiacMidiPortKey), in lower case.
QString midiPortKey(const QString& name);

class QPushButton;
class MachineSettings : public QWidget {
    Q_OBJECT
 public:
    // Other machines of this device, for Copy from… in the controls.
    QList<ControlsSource> controlsSources;
    MachineSettings(const frondSessions::Preferences& prefs, bool automaticScale, QWidget* parent = nullptr);
    frondSessions::Preferences values() const;
    void setDevice(frondFirmware::Device device);
    void setFirmwareRoot(const QString& root) {
        firmwareRoot = root;
        setMdeImage(mdeImage);
    }
    SizeBox* windowScale;
    QLabel* scaleLabel;
    QLabel* audioNote;
    // Battery: Maximum, Set level or Host battery, its level, and the Charging switch.
    QComboBox* batteryMode;
    QSlider* batteryLevel;
    QCheckBox* batteryCharging;
    QCheckBox *smoothLcd, *showMips, *audio, *headphonesIn, *fastAudio, *rumble, *showKeyboard, *screenOnly;
    // Touch controls: App setting (empty), Show, Hide or Hide with a controller. Top bar where the Palm is embedded.
    QComboBox *touchControls, *barMode;
    QLabel *touchControlsLabel, *barModeLabel;
    // Psion Revo Plus: Revo Plus or Diamond Mako.
    QComboBox* psionModel;
    QLabel* psionModelLabel;
    QComboBox* siboRam;
    QLabel* siboRamLabel;
    QWidget* workaboutSettings;
    QComboBox* workaboutSerial;
    QComboBox* workaboutBattery;
    QWidget* sienaSettings;
    QComboBox* sienaLanguage;
    QWidget* romLanguageSettings;
    QComboBox* romLanguage;
    QLabel* romLanguageNote;
    QComboBox* series5Ram;
    QLabel* series5RamLabel;
    QComboBox* osarisRam;
    QLabel* osarisRamLabel;
    QComboBox* geofoxRam;
    QLabel* geofoxRamLabel;
    QComboBox* strongArmRam;
    QLabel* strongArmRamLabel;
    QWidget* netPadSettings;
    QComboBox *netPadPanel, *netPadOrientation;
    QComboBox* geofoxKeyboard;
    QLabel* geofoxKeyboardLabel;
    bool newMachine{false};
    void setMdeImage(const QString& id);
    QGroupBox* mdeSettings;
    QScrollArea* mdeScroll;
    QLabel* mdeImageLabel;
    QComboBox *mdeRam, *mdeStorage, *mdeNetwork, *mdeSync, *mdeScreen, *mdeEdition, *mdeBar;
    bool mdeStorageShown() const;
    // For the labels of images with no profile (FirmwareStore.h mdeOtherImageInfo).
    QString firmwareRoot;
    // A warning under Storage when RAM leaves no room for the store.
    QLabel* mdeStorageNote;
    void updateMdeStorage();
    QLineEdit *mdeFolder;
    // Serial choices: Off, ActiveSync (COM1), Terminal (PTY), Wait for a peer (with the port), a stored Unix socket.
    QComboBox *mdeCom1, *mdeCom2, *mdeCom3, *mdeInfrared, *mdeCellular;
    QSpinBox *mdeCom1Port, *mdeCom2Port, *mdeCom3Port, *mdeInfraredPort, *mdeCellularLocal, *mdeCellularPeer;
    QCheckBox* mdeSpeakerphone;
    QString mdeImage;
    // Zodiac: Music output (the game's own FM, a SoundFont or a MIDI device), the SoundFont file and the port.
    QComboBox* musicOutput;
    QLineEdit* soundFont;
    QPushButton* soundFontChoose;
    QComboBox* midiPort;
    DanaViewControls* danaView;
    QComboBox* jogControls;
    QLabel* jogControlsLabel;
    // TG50: the jog controls in landscape with the game controller.
    QComboBox* jogLandscape;
    QLabel* jogLandscapeLabel;
    // Never shown for 68k devices.
    QComboBox* engine;
    // Zodiac only, used in Fast only.
    QCheckBox* directStick;
    // X51v only, used in Fast only.
    QCheckBox* hostGpu3d;
    // 68k devices only.
    QSlider* contrast;
    QComboBox* speed;
    // What the user chose, kept while a 68k device hides 8x.
    QString chosenSpeed;
    // Infrared, Serial and Bluetooth: the local choices and the connections. Shown once showPeripherals() is called.
    QComboBox* infrared;
    QSpinBox* infraredPort;
    QLineEdit* infraredUnix;
    QComboBox* serial;
    QSpinBox* serialPort;
    // Bluetooth: Off, This Frond, a controller socket, the connections.
    QComboBox* bluetooth;
    QLineEdit* bluetoothSocket;
    // Network: the emulated network's mode, for a device that has one.
    QComboBox *network, *wifiSecurity;
    QLabel *wifiLabel, *wifiPassword;
    void showWifiSecurity();
    QComboBox* nokiaPhonePeer;
    QLabel* nokiaPhonePeerLabel;
    // Treo 180, 180g, 270 and 300: Blazer's web pages, and local sites blocked.
    QCheckBox *webPages, *webBlockLocal;
    void showPeripherals(bool shown);
    // Sync Manager (data "sync") on the serial and infrared pickers, where the main window offers it.
    void offerSync(bool serialSync, bool infraredSync);
    // Puts a button under the Connections rows.
    void addToConnections(QWidget* widget);
    // A new machine: the Engine follows the chosen device's default until it is changed by hand.
    void setNewMachine();
 private:
    QLabel *batteryLevelLabel;
    QLabel* musicOutputLabel;
    QWidget *soundFontRow, *midiPortRow;
    bool midiPortsListed{false};
    void showMusic();
    QLabel *contrastLabel, *engineLabel, *speedLabel, *infraredLabel, *serialLabel, *bluetoothLabel, *networkLabel;
    QGroupBox* deviceGroup;
    QGroupBox* peripherals;
    bool peripheralsShown{false};
    frondFirmware::Device device{frondFirmware::Device::automatic};
    QWidget* speedGroup;
    bool automaticScale;
    bool automaticEngine{false};
    frondSessions::Preferences originalPreferences;
    // The controller map being edited (controllerMapSet and controllerMap only).
    frondSessions::Preferences controllerPrefs;
    QGroupBox* controllerGroup;
};

class MachineSettingsDialog : public QDialog {
    Q_OBJECT
 public:
    MachineSettingsDialog(frondFirmware::Device device, const frondSessions::Preferences& prefs, QWidget* parent = nullptr);
    MachineSettings* controls;
};

// Lists the stored firmware under 'root' and removes what the user picks.
void showStoredFirmware(QWidget* parent, const QString& root, const QString& sessionsFolder);

// Copies firmware images into the firmware folder under 'root'.
class QFormLayout;
class FirmwareDialog : public QDialog {
    Q_OBJECT
 public:
    FirmwareDialog(const QString& root, frondFirmware::Device preselect, QWidget* parent = nullptr,
                   const frondSessions::Preferences* initialSettings = nullptr, bool automaticScale = false);
    MachineSettings* machineSettings{nullptr};
    // Validates and copies; returns an error message, or empty once the images are stored.
    QString importImages();
    // Ignored while the copy runs, so the machine isn't added after a cancel.
    void reject() override;
    QComboBox* mdeChoice;
    QComboBox* treoChoice = nullptr;
    frondFirmware::Device imported() const { return stored; }
    // A card for each slot of a two-slot machine, from the drawer of the Cards library beside
    // `sessions`; chosenCards() has a card id or an empty string per slot.
    void offerCards(const QString& sessions);
    QStringList chosenCards() const;
    QString psionBootSource() const;
    QString netBookCardSource() const;
    QString nokiaGeosMmcSource() const;
    bool psionBootUsesCard() const;
    QString storeZaurus(QString& path);
    QString storeSiboAccessories(const QString& folder) const;
 private:
    QString prepareZaurus();
    QString prepareSiboAccessories();
    void fillCards();
    QString root, sessions;
    QFormLayout* form{nullptr};
    QComboBox* cards[2]{};
    QComboBox* device;
    QLineEdit *nor, *nand, *ritaLanguage, *ritaDrive;
    QLabel *ritaLanguageLabel, *ritaDriveLabel;
    QLineEdit *threeLinkRom{nullptr}, *threeFaxRom{nullptr}, *acornSpell{nullptr};
    QLabel *threeLinkRomLabel{nullptr}, *threeFaxRomLabel{nullptr}, *acornSpellLabel{nullptr};
    QComboBox* cfMode{nullptr};
    QComboBox* psionBootMode{nullptr};
    QLineEdit* psionBoot{nullptr};
    QLabel* psionBootLabel{nullptr};
    QLineEdit* netBookCard{nullptr};
    QLabel* netBookCardLabel{nullptr};
    QLineEdit* nokiaGeosMmc{nullptr};
    QLabel* nokiaGeosMmcLabel{nullptr};
    QLineEdit *cfImage{nullptr}, *cfArchive{nullptr};
    QSpinBox* cfSize{nullptr};
    QLabel* cfWarning{nullptr};
    bool norAfterCf{false};
    void showCfWarning();
    std::unique_ptr<QTemporaryDir> zaurusStage, siboStage;
    QLabel* norLabel{nullptr};
    QLabel* nandLabel{nullptr};
    QLabel *cfImageLabel{nullptr}, *cfArchiveLabel{nullptr};
    // The "Allow unsupported ROMs" setting; importedUnsupported says the last import needed it.
    static bool allowUnsupportedRoms() { return QSettings().value("allowUnsupportedRoms", false).toBool(); }
    bool importedUnsupported{false};
    bool importing{false};
    frondFirmware::Device stored{frondFirmware::Device::automatic};
};

// Only builds the controls; MainWindow keeps the settings.
class SettingsDialog : public QDialog {
    Q_OBJECT
 public:
    explicit SettingsDialog(QWidget* parent = nullptr);
    QComboBox* autosave;
    QCheckBox* resume;
    QCheckBox* allowUnsupportedRoms;
    QCheckBox* palmClipboard;
    QCheckBox* txClipboard;
    QCheckBox* h4350Clipboard;
    QCheckBox* aximX51vClipboard;
    QCheckBox* ipaq210Clipboard;
    // Show, Hide or Hide with a controller, for machines without their own choice.
    QComboBox* touchControls;
    QCheckBox* gdbServer;
    QSpinBox* gdbPort;
    QCheckBox* gdbNetwork;
};
