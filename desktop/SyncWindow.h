#pragma once

#include <QDialog>
#include <QHash>
#include <QString>

#include "FirmwareInput.h"
#include "sync/SyncStore.h"
#include "sync/InstallerFiles.h"

class QCheckBox;
class QComboBox;
class QPushButton;
class QTableWidget;
class QTabWidget;

namespace frondDesktopSync {
enum class Protocol { none, hotSync, activeSync, psion, magicCap, newton, pcLink, geos };
// HotSync on a Palm OS device over USB, serial or infrared, ActiveSync on supported iPAQs, the
// Psion's Contacts and Agenda over its PLP link (psion-sync) on a Revo.
Protocol protocol(frondFirmware::Device device);
QString geosContactsCommand(frondFirmware::Device device);
// HotSync over the serial or USB cradle, started with the HotSync button.
bool cradleHotSync(frondFirmware::Device device);
// These connections can start from the device's HotSync app.
bool serialHotSync(frondFirmware::Device device);
bool usbHotSync(frondFirmware::Device device);
// The bar's sync button and sync-start.
bool startsFromBar(frondFirmware::Device device);
bool available(Protocol protocol);
QString readMachineId(const QString& session);
QString machineId(const QString& session, QString& error);  // the caller owns the session lock
bool openLibrary(frondSync::SyncLibrary& library, QString& error);
bool editMachine(QWidget* parent, const QString& machineId, Protocol protocol, bool networkHotSync, bool hasContacts, bool machineTransport = false);
}

class SyncWindow : public QDialog {
    Q_OBJECT

 public:
    explicit SyncWindow(QWidget* parent = nullptr);
    void refresh();
    // The device the window is for: palm, winmo, psion or newton. Empty shows the whole profile.
    void setDeviceKind(const std::string& kind, bool phoneFiles = false);
    void setRunningMachine(const QString& id);
    void setPcLinkBusy(bool busy);
    QHash<QString, QString> machineNames;

 signals:
    void startSyncRequested();
    void phoneFilesRequested(const QString& folder);

 private:
    void changeProfile();
    void nameProfile(bool rename);
    void deleteProfile();
    void showRecords();
    void editRecord(bool existing);
    void deleteRecords();
    void findDuplicates();
    void importRecords();
    void exportRecords();
    void showBackups();
    void showRecoveryCopies();
    std::string backupSource() const;
    void exportBackup();
    void restoreBackups();
    void showQueue();
    void queueFiles();
    void runWindowsInstaller();
    void showPalmConduits();
    void setPalmConduits(bool enabled);
    void choosePayloads(std::vector<frondSync::InstallerFile>& candidates, std::vector<frondSync::InstallerFile>& selected);
    void queuePayloads(const std::vector<frondSync::InstallerFile>& files, QStringList failed);
    void removeQueued();
    void showLog();
    frondSync::PimKind kind() const;
    frondSync::SyncLibrary library;
    frondSync::SyncProfile profile;
    int64_t profileId{0};
    std::string deviceKind, runningMachineKey;
    bool pcLinkBusy{false};
    QWidget* filesPage;
    QPushButton* browsePhone;
    QComboBox *profiles, *recordKind, *backupDevice, *recoveryCopy;
    QTabWidget* tabs;
    QCheckBox *showPrivate, *showArchived, *palmConduits;
    QTableWidget *records, *backups, *queue, *log;
    QPushButton *startSync, *rename, *remove, *edit, *deleteRecord, *exportFile, *exportDb, *restore, *removeFiles;
};
